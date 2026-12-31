"""The engine on made-up cards. In a privileged container: run.py CASE...

Loop devices stand in for the two cards and a made-up /sys says which is which.
Two threads play stock: one is Leaf's daemon, the other mounts any partition the
kernel shows on the new card, lock or no lock, as jawakad does."""
import ctypes, hashlib, http.server, json, os, pathlib, re, shutil, signal, socket, ssl, struct, subprocess, sys, threading, time

W = pathlib.Path("/w")
ENGINE = W / "build/newcard-engine-test"
TOOLS = W / "build/tools/bin"
MIB = 1 << 20
NAME = os.environ.get("NAME", "t")
T = pathlib.Path(f"/t-{NAME}")
SECTORS = 31116288  # a 16 GB card
passed = failed = 0


def sh(*a, check=True, **k):
    r = subprocess.run([str(x) for x in a], text=True, capture_output=True, **k)
    if check and r.returncode:
        raise SystemExit(f"{a}: {r.returncode}\n{r.stdout}{r.stderr}")
    return r.stdout.strip()


def ok(what, good, more=""):
    global passed, failed
    if good:
        passed += 1
    else:
        failed += 1
    print(f"  {'ok  ' if good else 'FAIL'} {what}{'' if good else '   ' + str(more)[:1500]}", flush=True)


def tree(root, skip=()):
    out = {}
    for d, dirs, files in os.walk(root):
        for f in files:
            p = os.path.join(d, f)
            rel = os.path.relpath(p, root)
            if rel.startswith(skip):
                continue
            s = os.stat(p)
            out[rel] = (s.st_size, int(s.st_mtime), hashlib.sha256(open(p, "rb").read()).hexdigest())
    return out


class Bench:
    def __init__(self, sectors=SECTORS, old_fs="vfat", games=True):
        shutil.rmtree(T, ignore_errors=True)
        T.mkdir()
        self.asked, self.stop = [], False
        self.sectors, self.old_fs = sectors, old_fs
        self.old_img, self.new_img = T / "old.img", T / "new.img"
        for f, n in ((self.old_img, 6 << 30), (self.new_img, sectors * 512)):
            f.touch()
            os.truncate(f, n)
        self.old = sh("losetup", "-f", "--show", self.old_img)
        self.new = sh("losetup", "-P", "-f", "--show", self.new_img)
        self.n = os.path.basename(self.new)
        if old_fs == "vfat":  # the whole disk, no partitions, like Black's
            sh("mkfs.vfat", "-F", "32", "-s", "64", "-I", self.old)
            sh("mount", "-t", "vfat", "-o", "utf8", self.old, self.mk("oldcard"))
        else:
            sh("mkfs.ext4", "-q", self.old)
            sh("mount", self.old, self.mk("oldcard"))
        self.card = T / "oldcard"
        self.state = self.card / ".userdata/mlp1/newcard"
        self.state.mkdir(parents=True)
        self.sys_tree()
        self.fill(games)
        self.sock = T / "jawakad.sock"
        for f in (self.daemon, self.automount):
            threading.Thread(target=f, daemon=True).start()

    def mk(self, name):
        p = T / name
        p.mkdir(parents=True, exist_ok=True)
        return p

    def disk(self, name, number, sectors, kind, cid):
        host = name.replace("mmcblk", "mmc")
        d = self.mk(f"sys/block/{name}")
        self.mk(f"sys/devices/{host}:0001")
        if not (d / "device").is_symlink():
            (d / "device").symlink_to(f"../../devices/{host}:0001")
        (d / "size").write_text(f"{sectors}\n")
        (d / "ro").write_text("0\n")
        (d / "dev").write_text(number + "\n")
        (d / "device/type").write_text(kind + "\n")
        (d / "device/cid").write_text(cid + "\n")
        (d / "device/name").write_text("SD16G\n")
        link = self.mk("sys/dev/block") / number
        if link.is_symlink():
            link.unlink()
        link.symlink_to(f"../../block/{name}")
        return d

    def number(self, path, rdev=True):
        s = os.stat(path)
        n = s.st_rdev if rdev else s.st_dev
        return f"{os.major(n)}:{os.minor(n)}"

    def sys_tree(self):
        self.disk("mmcblk1", self.number(self.old), (6 << 30) // 512, "SD", "fe34000000000001")
        self.disk("mmcblk2", self.number("/", False), 61071360, "MMC", "eeee00000000")
        self.newsys = self.disk("mmcblk3", self.number(self.new), self.sectors, "SD", "fe34000000000002")
        d = self.mk("dev")
        os.mknod(d / "mmcblk3", 0o600 | 0o060000, os.stat(self.new).st_rdev)
        for name, value in (("battery/capacity", "80"), ("ac/online", "1"), ("usb/online", "0")):
            p = T / "sys/class/power_supply" / name
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(value + "\n")

    def fill(self, games):
        real = pathlib.Path("/leaf.zip")  # test/xylem.sh gives a real one
        zip_ = real.read_bytes() if real.exists() else os.urandom(3 * MIB)
        name = os.environ.get("LEAF_NAME", "Leaf-test.zip")
        (self.card / name).write_bytes(zip_)
        image = W / "build/test/xylem.img.xz"
        shutil.copy(image, self.card / image.name)
        size, sha, raw = json.loads((W / "build/test/xylem.json").read_text())
        (T / "pair").write_text(
            f"image\t{image.name}\thttps://example/\t{size}\t{sha}\t{raw}\n"
            f"leaf\t{name}\thttps://example/\t{len(zip_)}\t{hashlib.sha256(zip_).hexdigest()}\t{900 * MIB if real.exists() else 9 * MIB}\n")
        (self.card / ".system/leaf").mkdir(parents=True)
        (self.card / ".system/leaf/secret").write_text("stays\n")
        if not games:
            return
        for path, n in (("Roms/GBA/Öffnen & Spaß (Ü).gba", 5 * MIB), ("Roms/PSX/Ein Spiel/disc 1.bin", 40 * MIB + 17),
                        ("Roms/PORTS/port.sh", 100), ("Roms/GBA/._junk.gba", 99), ("Roms/.DS_Store", 6), ("Saves/mGBA/a.srm", 32768),
                        ("Saves/mGBA/empty.srm", 0), ("States/mGBA/a.state", 70000), ("Images/GBA/ポケモン.png", 20000),
                        ("BIOS/gba_bios.bin", 16384), ("Music/a.mp3", 3 * MIB), ("Other/file.txt", 10)):
            p = self.card / path
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(os.urandom(n))
        small = self.mk("oldcard/Images/SNES")
        for i in range(400):
            (small / f"{i:04}.png").write_bytes(os.urandom(3000 + i))
        subprocess.run(["sync"])

    # -- stock ----------------------------------------------------------
    def daemon(self):
        s = socket.socket(socket.AF_UNIX)
        s.bind(str(self.sock))
        s.listen()
        s.settimeout(0.2)
        while not self.stop:
            try:
                c, _ = s.accept()
            except TimeoutError:
                continue
            q = json.loads(c.recv(struct.unpack(">I", c.recv(4))[0]))
            self.asked.append(q["type"] + (":" + q["action"] if "action" in q else ""))
            a = {"type": "ok"}
            if q["type"] == "suspend-inhibit-acquire":
                a = {"type": "suspend-inhibit-acquired", "token": "0123456789abcdef0123456789abcdef", "active": 1}
            elif q["type"] == "storage-action":
                done = subprocess.run(f"umount {T}/media", shell=True, capture_output=True).returncode == 0
                a = {"type": "ok" if done else "error", "message": "Secondary SD is busy"}
            b = json.dumps(a, separators=(",", ":")).encode()
            c.sendall(struct.pack(">I", len(b)) + b)
            c.close()

    def automount(self):
        real = pathlib.Path(f"/sys/block/{self.n}")

        def number(p):
            try:
                return (p / "dev").read_text().strip()
            except OSError:
                return None
        while not self.stop:
            # With its number: udev has the table read again after a write, and when another
            # group took the number meanwhile, the partition comes back with a new one
            there = {p.name.replace(self.n, "mmcblk3"): number(p) for p in real.glob(self.n + "p*")}
            shown = {p.name for p in self.newsys.glob("mmcblk3p*")}
            for p in [p for p in shown if there.get(p, "") != number(self.newsys / p)]:
                shutil.rmtree(self.newsys / p, ignore_errors=True)
                shown.discard(p)
            for p in there.keys() - shown:
                part = real / p.replace("mmcblk3", self.n)
                (self.newsys / p).mkdir(exist_ok=True)
                try:
                    (self.newsys / p / "partition").write_text((part / "partition").read_text())
                    (self.newsys / p / "uevent").write_text((part / "uevent").read_text())
                    (self.newsys / p / "size").write_text((part / "size").read_text())
                    (self.newsys / p / "dev").write_text((part / "dev").read_text())
                    n = (part / "dev").read_text().strip()
                    link = T / "sys/dev/block" / n
                    if not link.is_symlink():
                        link.symlink_to(f"../../block/mmcblk3/{p}")
                    os.path.exists(f"/dev/{part.name}") or os.mknod(f"/dev/{part.name}", 0o060600, os.makedev(*map(int, n.split(":"))))
                except OSError:
                    pass
            if there and not os.path.ismount(T / "media") and not getattr(self, "hold_off", False):
                self.mk("media")
                for kind in ("exfat", "vfat"):
                    if subprocess.run(["mount", "-t", kind, f"/dev/{self.n}p1", str(T / "media")], capture_output=True).returncode == 0:
                        break
            time.sleep(0.05)

    # -- the engine -----------------------------------------------------
    def env(self, **more):
        return dict(os.environ, NC_SYS=str(T / "sys"), NC_DEV=str(T / "dev"), UMRK_DAEMON_SOCKET=str(self.sock), **more)

    def find(self):
        return sh(ENGINE, "card", "--leaf", self.card, "--state", self.state, env=self.env()).split("\t")

    def start(self, card_id=None, copy=True, extra=None, cut=None, leaf=None, app=False):
        args = [ENGINE, "make", "--leaf", leaf or self.card, "--id", card_id or self.find()[1], "--pair", T / "pair",
                "--state", self.state, "--tools", TOOLS]
        args += ["--copy"] if copy else []
        args += ["--list", extra] if extra else []
        # From the app it gets two logs on the old card: as its stderr, and one the app forgets to close
        logs = [open(self.state / n, "a") for n in ("app.log", "app.txt")] if app else []
        p = subprocess.Popen([str(a) for a in args], stdout=subprocess.PIPE, text=True, stderr=logs[0] if app else None,
                             pass_fds=[l.fileno() for l in logs[1:]], env=self.env(**({"NC_CUT": cut} if cut else {})))
        for l in logs:
            l.close()
        return p

    def make(self, on=None, **k):
        """Run to the end; on(line, process) sees each line. Returns the lines."""
        p = self.start(**k)
        lines = []
        for line in p.stdout:
            lines.append(line.rstrip("\n").split("\t"))
            if on:
                on(lines[-1], p)
        self.last = p
        if lines and lines[-1][0] != "done":
            p.wait()
        return lines

    def let_go(self):
        """The finished engine holds the card until it is pulled"""
        cid = self.newsys / "device/cid"
        keep = cid.read_text()
        cid.write_text("gone\n")
        self.last.wait(timeout=5)
        cid.write_text(keep)

    def log(self):
        return (self.state / "engine.log").read_text()

    # -- what is on the new card ----------------------------------------
    def bytes(self, at, n):
        with open(self.new_img, "rb") as f:
            f.seek(at)
            return f.read(n)

    def boots(self):
        subprocess.run(["sync"])
        return (self.bytes(512, 8) == b"EFI PART" and self.bytes(8 * MIB, 4) == b"\xd0\x0d\xfe\xed" and any(self.bytes(32768, 512)))

    def left_behind(self):
        """A closed loop device goes once udev has let go of it too, so give it a moment"""
        for _ in range(50):
            left = [l for l in open("/proc/self/mountinfo") if "newcard-leaf" in l]
            left += [l for l in sh("losetup", "-n", "-O", "NAME,BACK-FILE", "-a").splitlines() if f"{T}/dev" in l]
            if not left:
                break
            time.sleep(0.1)
        return left

    def finished(self, want, what="the finished card"):
        """The whole card, as xylem will see it"""
        ok(f"{what}: has its start", self.boots())
        dump = sh("sfdisk", "-d", self.new_img)
        parts = {m[4]: (int(m[1]), int(m[2])) for m in re.finditer(r"start=\s*(\d+), size=\s*(\d+), type=([^,]+).*name=\"([^\"]+)\"", dump)}
        ok(f"{what}: table is sound", "No errors" in sh("sfdisk", "--verify", self.new_img), dump)
        ok(f"{what}: root B and games are where xylem puts them",
           parts.get("rootfs_b") == (2785280, 2097152) and parts.get("games", (0,))[0] == 4882432, parts)
        head = hashlib.sha256(self.bytes(16 * MIB, 1360 * MIB - 16 * MIB)).hexdigest()
        ok(f"{what}: the image is whole", head == json.loads((W / "build/test/body.json").read_text()), head)
        start, size = parts["games"]
        loop = sh("losetup", "-f", "--show", "-o", start * 512, "--sizelimit", size * 512, "-r", self.new_img)
        fsck = subprocess.run(["fsck.exfat", "-n", loop], capture_output=True, text=True)
        ok(f"{what}: fsck.exfat is clean", fsck.returncode == 0, fsck.stdout)
        at = self.mk("look")
        sh("mount", "-t", "exfat", "-o", "ro", loop, at)
        got = tree(at)
        sh("umount", at)
        sh("losetup", "-d", loop)
        got_plain = {k: v for k, v in got.items() if k not in (".metadata_never_index", "Leaf-test.zip")}
        ok(f"{what}: has Leaf's zip and the Spotlight marker", {".metadata_never_index", "Leaf-test.zip"} <= set(got), list(got)[:5])
        ok(f"{what}: {len(want)} files, all right", got_plain == want,
           {"missing": sorted(set(want) - set(got_plain))[:5], "extra": sorted(set(got_plain) - set(want))[:5],
            "differ": [(k, want[k][:2], got_plain[k][:2]) for k in want if k in got_plain and want[k] != got_plain[k]][:5]})

    def want(self):
        t = {k: v for k, v in tree(self.card).items() if k.split("/")[0] in ("Roms", "Images", "BIOS", "Saves", "States", "Music")}
        return {k: v for k, v in t.items() if not k.startswith("Roms/PORTS") and "/._" not in k and not k.endswith(".DS_Store")}

    def old_tree(self):
        return tree(self.card, (".userdata/mlp1/newcard",))

    def close(self):
        self.stop = True
        time.sleep(0.3)
        for m in ("media", "look", "oldcard"):
            subprocess.run(["umount", str(T / m)], capture_output=True)
        for l in (self.old, self.new):
            subprocess.run(["losetup", "-d", l], capture_output=True)
        shutil.rmtree(T, ignore_errors=True)


def used_card(b):
    """A card with a FAT partition and files, mounted by stock"""
    b.hold_off = True
    sh("sfdisk", "-q", b.new, input="label: dos\nstart=2048, type=c\n")
    for _ in range(100):
        if (b.newsys / "mmcblk3p1/uevent").exists():
            break
        time.sleep(0.05)
    sh("mkfs.vfat", "-F", "32", f"{b.new}p1")
    b.hold_off = False
    for _ in range(100):
        if os.path.ismount(T / "media"):
            break
        time.sleep(0.05)
    (T / "media/holiday.jpg").write_bytes(os.urandom(MIB))
    subprocess.run(["sync"])


def case_full():
    """A used card, copied to; everything stock does while it runs"""
    b = Bench()
    ok("an unused card is blank", b.find()[4] == "blank", b.find())
    used_card(b)
    card = b.find()
    ok("a used card shows its files", card[0] == "card" and card[4] == "files" and int(card[5]) > MIB, card)
    before, want = b.old_tree(), b.want()
    seen = []
    lines = b.make(app=True, on=lambda l, p: seen.append(l[1]) if l[0] == "step" and l[1] != "prepare" and os.path.ismount(T / "media") else None)
    ok("the card gets made", lines[-1] == ["done", str(len(want)), "0"], lines[-3:])
    ok("stock mounted nothing of it", not seen and not os.path.ismount(T / "media"), seen)
    ok("Leaf was asked to stay awake and to unmount, and was let go",
       b.asked == ["suspend-inhibit-acquire", "storage-action:safe-unmount", "suspend-inhibit-release"], b.asked)
    ok("the bar goes up to the end", (p := [int(l[1]) for l in lines if l[0] == "progress"]) == sorted(p) and p[-1] == 1000, p)
    ok("the engine keeps the card", b.last.poll() is None)
    b.last.send_signal(signal.SIGTERM)
    time.sleep(1.2)
    ok("and doesn't stop at that", b.last.poll() is None)
    # What Leaf does to turn off. It waits forever for a card with a file open for writing
    busy = subprocess.run(["mount", "-o", "remount,ro", b.card], capture_output=True, text=True).stderr
    ok("Leaf can close the old card and turn off", not busy, (busy, [os.readlink(f) for f in pathlib.Path(f"/proc/{b.last.pid}/fd").iterdir()]))
    sh("mount", "-o", "remount,rw", b.card)
    taken = subprocess.run(["flock", "-n", T / "dev/mmcblk3", "true"]).returncode == 0
    ok("and stock still can't have the new one", not taken)
    ok("no mounts or loop devices left", not b.left_behind(), b.left_behind())
    b.finished(want)
    ok("the old card is unchanged", b.old_tree() == before)
    ok("the engine calls it finished", b.find()[4] == "finished", b.find())
    b.let_go()
    ok("the engine ends when the card comes out", b.last.returncode == 0)
    b.close()


def case_real():
    """A card for xylem's own scripts, with a real Leaf zip"""
    b = Bench()
    lines = b.make()
    ok("made with a real Leaf zip", lines[-1][0] == "done", lines[-3:])
    b.let_go()
    json.dump(b.want(), open(W / "build/test/want.json", "w"))
    subprocess.run(["cp", "--sparse=always", str(b.new_img), str(W / "build/test/card.img")], check=True)
    b.close()


def case_keep():
    """Keep: no games. And what a list adds"""
    b = Bench()
    (T / "list").write_text(f"{b.card}/Other/file.txt\tSaves/moved.txt\n{b.card}/nothing\tSaves/x\n")
    lines = b.make(copy=False, extra=T / "list")
    ok("the card gets made", lines[-1][0] == "done", lines[-3:])
    ok("a file that isn't there is reported", ["skip", "Saves/x", "can't be read"] in lines)
    log = (b.state / "engine.log").read_text()
    ok("the log names it, and the steps", "skip\tSaves/x\tcan't be read" in log and "step\tfinish" in log, log[-600:])
    want = {"Saves/moved.txt": tree(b.card)["Other/file.txt"]}
    b.finished(want)
    b.close()


class Saturn:
    """A YabaSanshiro memory, written the way its BiosBUPWrite does"""
    def __init__(self, data=None):
        self.m = bytearray(data[1::2]) if data else bytearray(b"BackUpRam Format" * 4 + bytes((4 << 20) - 64))

    def blocks(self, b):
        out, i, at = [b], 0, 34
        while True:
            n = self.m[out[i] * 64 + at] << 8 | self.m[out[i] * 64 + at + 1]
            at += 2
            if at == 64:
                i, at = i + 1, 4
            if not n:
                return out, self.m[out[i] * 64 + at:out[i] * 64 + 64] + b"".join(self.m[n * 64 + 4:n * 64 + 64] for n in out[i + 1:]) if i < len(out) else b""
            out.append(n)

    def starts(self):
        return [b for b in range(2, 65536) if self.m[b * 64] & 0x80]

    def saves(self):
        out = {}
        for b in self.starts():
            date, size = (int.from_bytes(self.m[b * 64 + i:b * 64 + i + 4], "big") for i in (26, 30))
            name = bytes(self.m[b * 64 + 4:b * 64 + 15]).split(b"\0")[0].decode()
            out.setdefault(name, []).append((date, bytes(self.blocks(b)[1][:size])))
        return out

    def used(self):
        all_ = [n for b in self.starts() for n in self.blocks(b)[0]]
        assert len(all_) == len(set(all_)), "a block of two saves"
        return set(all_)

    def add(self, name, data, date=0, junk=b""):
        """junk: what a game leaves behind the 0 that ends a name"""
        used = self.used()
        free = [b for b in range(2, 65536) if b not in used][:-(-(len(data) + 29) // 58)]
        b = free[0] * 64
        self.m[b:b + 64] = bytes(64)
        self.m[b] = 0x80
        self.m[b + 4:b + 15] = (name.encode() + b"\0" + junk).ljust(11, b"\0")[:11]
        self.m[b + 26:b + 34] = date.to_bytes(4, "big") + len(data).to_bytes(4, "big")
        stream = b"".join(n.to_bytes(2, "big") for n in free[1:]) + b"\0\0" + data
        self.m[b + 34:b + 64] = stream[:30].ljust(30, b"\0")
        for i, n in enumerate(free[1:]):
            self.m[n * 64:n * 64 + 64] = bytes(4) + stream[30 + 60 * i:90 + 60 * i].ljust(60, b"\0")
        return self

    def drop(self, name):
        for b in range(2, 65536):
            if self.m[b * 64] & 0x80 and self.m[b * 64 + 4:b * 64 + 15].rstrip(b"\0") == name.encode():
                self.m[b * 64] = 0
        return self

    def file(self, between=b"\xff"):
        out = bytearray(between * (8 << 20))
        out[1::2] = self.m
        return bytes(out)


def vmu(*files):
    """A Dreamcast's memory card, with files of these kinds"""
    m = bytearray(256 * 512)
    m[255 * 512:255 * 512 + 16] = b"\x55" * 16
    for at, n in ((0x46, 254), (0x48, 1), (0x4a, 253), (0x4c, 13)):
        m[255 * 512 + at:255 * 512 + at + 2] = n.to_bytes(2, "little")
    for i, kind in enumerate(files):  # the second block, with room before it
        m[252 * 512 + i * 32] = kind
    m[:8] = os.urandom(8)
    return bytes(m)


PSP = ".userdata/mlp1/ppsspp/config/ppsspp/PSP/"
MINE, CORE = "Saves/YabaSanshiro/backup.bin", "Saves/YabaSanshiro/yabasanshiro/backup.bin"
# Where Leaf 1.0 looks: what Leaf 0.14 left there
OWN = {p: p for p in (PSP + "SAVEDATA/ULUS10041/DATA.BIN", PSP + "PPSSPP_STATE/ULUS10041_1.00_0.ppst",
                      ".userdata/mlp1/pico8/cdata/celeste.p8d.txt", ".userdata/mlp1/pico8/favourites.txt")}
MOVED = {"Saves/mGBA/Loose Game.srm": "Saves/Loose Game.srm", "Saves/mGBA/Loose Game.rtc": "Saves/Loose Game.rtc",
         "States/mGBA/Loose Game.state3": "States/Loose Game.state3", "States/mGBA/Loose Game.state3.png": "States/Loose Game.state3.png",
         "States/mGBA/Loose Game.state.auto": "States/Loose Game.state.auto",
         "Saves/Snes9x/Deep.v1.srm": "Saves/Deep.v1.srm",
         "Saves/Mupen64Plus-Next/Loose 64.srm": "Saves/Loose 64.srm", "Saves/arqN64/Loose 64.srm": "Saves/Loose 64.srm",
         "Saves/arqN64/Zelda.srm": "Saves/Mupen64Plus-Next/Zelda.srm",
         "BIOS/dc/flycastrophe/vmu_save_A1.bin": "Saves/Flycast/vmu_save_A1.bin",
         "BIOS/dc/flycastrophe/vmu_save_A2.bin": "Saves/Flycast/vmu_save_A2.bin",
         "BIOS/dc/flycastrophe/vmu_save_B1.bin": "BIOS/dc/vmu_save_B1.bin",
         "BIOS/dc/flycastrophe/vmu_save_C1.bin": "BIOS/dc/vmu_save_C1.bin",
         "BIOS/dc/flycastrophe/vmu_save_D2.bin": "Saves/Flycast/vmu_save_D2.bin", MINE: CORE}
# The one that goes on: the only one, the one with saves though it's older, the newest with saves, the newest of two empty ones
VMUS = {"Saves/Flycast/vmu_save_A1.bin": (vmu(), 5), "Saves/Flycast/vmu_save_A2.bin": (vmu(0x33), 5), "BIOS/dc/vmu_save_A2.bin": (vmu(), 9),
        "BIOS/dc/vmu_save_B1.bin": (vmu(0, 0xcc), 9), "Saves/Flycast/vmu_save_B1.bin": (vmu(0x33, 0x33), 5),
        "BIOS/dc/vmu_save_C1.bin": (vmu(0x33), 5), "Saves/Flycast/vmu_save_C1.bin": (vmu(), 9),
        "Saves/Flycast/vmu_save_D2.bin": (vmu(), 9), "BIOS/dc/vmu_save_D2.bin": (vmu(), 5),
        "Saves/Flycast/vmu_save_D1.bin": (vmu(0x33), 9), "BIOS/dc/flycastrophe/vmu_save_D1.bin": (vmu(), 5)}
# On the new card with Keep too: Leaf 1.0 starts PICO-8 from there
KEPT = (*OWN, "BIOS/PICO8/pico8_64", "BIOS/PICO8/pico8.dat")
DRASTIC = {"Saves/NDS/Mario (Europe).dsv": ".umrk/mlp1/drastic/backup/Mario (Europe).dsv"}
# What stays only where it is
STAYS = ("Saves/Two Owners.srm", "Saves/No Game.srm", "Saves/No Core.srm", "Saves/readme.txt", "Saves/Taken.srm", "Saves/mGBA/Taken.srm",
         "Saves/Mupen64Plus-Next/Both.srm", "Saves/arqN64/Both.srm", "Saves/Mupen64Plus-Next/sub/Under.srm", "Saves/N64/Zelda.sra",
         "Saves/NDS/Old.sram", "Saves/NDS/There.dsv", "Saves/Flycast/dc_nvmem.bin")
ROMS = ("GBA/Loose Game.gba", "GBA/Taken.gba", "snes/usa/Deep.v1.sfc", "N64/Loose 64.z64", "GBA/Two Owners.gba", "MD/Two Owners.md",
        "GBA/No Core.gba", "PSX/No Core.cue", "PORTS/port.sh", "PORTS/data/save.dat")
NEVER = (PSP + "SYSTEM/ppsspp.ini", ".userdata/mlp1/pico8/config.txt", ".umrk/mlp1/drastic/config/drastic.cfg",
         ".umrk/mlp1/drastic/backup/There.dsv", ".umrk/mlp1/drastic/backup/note.txt", ".userdata/mlp1/retroarch/retroarch.cfg")


def old_saves(b):
    names = [*KEPT, *MOVED.values(), *DRASTIC.values(), *STAYS, *("Roms/" + r for r in ROMS), *NEVER]
    for i, path in enumerate(names):
        p = b.card / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(os.urandom(900 + i) if path != CORE else Saturn().add("NIGHTS__01", b"n" * 500).file())
        os.utime(p, (1700000000 + 2 * i,) * 2)
    for path, (data, when) in VMUS.items():
        p = b.card / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        os.utime(p, (1700000000 + 100 * when,) * 2)
    subprocess.run(["sync"])


def size_line(b):
    return sh(ENGINE, "size", "--leaf", b.card, "--pair", T / "pair", "--state", b.state, env=b.env()).split("\t")


def case_moved():
    """Every save the guide moves by hand, with Copy"""
    b = Bench(games=False)
    old_saves(b)
    before, want = b.old_tree(), b.want()
    want |= {to: before[of] for to, of in {**OWN, **MOVED, **DRASTIC}.items()}
    size = size_line(b)
    ok("size counts them, and those Keep would add", size[1] == str(len(want)) and size[9:11] == [str(len(MOVED)), "0"], (len(want), len(MOVED), size))
    lines = b.make()
    ok("the card gets made", lines[-1] == ["done", str(len(want)), "0"], lines[-3:])
    ok("the old card is unchanged", b.old_tree() == before)
    b.finished(want)
    b.let_go()
    b.close()


def case_moved_keep():
    """The same with Keep: the main card's own go over, the rest gets a copy on the old card"""
    b = Bench(games=False)
    old_saves(b)
    before = b.old_tree()
    for where in ("copied", "moved"):
        b.make(copy=False, cut=where)
        ok(f"cut at {where}: was cut, and doesn't boot", b.last.returncode == -9 and not b.boots(), b.last.returncode)
        now = b.old_tree()
        ok(f"cut at {where}: the old card has all it had", {k: now.get(k) for k in before} == before)
        ok(f"cut at {where}: the card remembers it was for Keep", b.find()[4:] == ["unfinished", "0", "1", "1"], b.find())
    lines = b.make(copy=False)
    ok("the card gets made", lines[-1] == ["done", str(len(KEPT)), "0"], lines[-3:])
    now = b.old_tree()
    ok("the old card has the copies, and nothing else is new or different",
       now == before | {to: before[of] for to, of in MOVED.items()}, sorted(set(now) ^ set(before)))
    b.finished({p: before[p] for p in KEPT})
    ok("then there's nothing to add", size_line(b)[9:11] == ["0", "0"], size_line(b))
    b.let_go()
    b.close()


class Full:
    """Takes all but this much of the old card, until it's closed"""
    def __init__(self, b, leave):
        (b.card / "Room.bin").write_bytes(bytes(leave))
        subprocess.run(["sync"])
        libc = ctypes.CDLL(None)
        # They stay open: FAT gives back what is past a file's end. And it has no files over 4 GiB
        self.files = [open(b.card / f"Other{i}.bin", "wb") for i in range(3)]
        for f in self.files:
            at = 0
            for step in (64 * MIB, MIB, 32768):
                while at + step < 3 << 30 and libc.fallocate(f.fileno(), 1, ctypes.c_long(at), ctypes.c_long(step)) == 0:  # 1: keep the size
                    at += step
        (b.card / "Room.bin").unlink()
        room = os.statvfs(b.card)
        room = room.f_bfree * room.f_frsize - (16 * MIB if b.old_fs == "ext4" else 0)  # which it gives to nobody
        ok(f"the old card has {room >> 10} KiB left", leave / 2 < room < 6 * MIB, room)

    def close(self):
        for f in self.files:
            f.close()
            os.unlink(f.name)


def case_old_full(fs):
    """Keep, with no room on the old card: the new card gets made, and nothing half is left"""
    b = Bench(old_fs=fs, games=False)
    old_saves(b)
    before = b.old_tree()
    full = Full(b, 4 * MIB + 32768)  # so that FAT's last cluster is half of what gets written at once
    lines = b.make(copy=False)
    skipped = [l[1:] for l in lines if l[0] == "skip"]
    ok(f"{fs}: the card gets made, and says what is missing, and why",
       lines[-1] == ["done", str(len(KEPT)), "1"] and skipped == [[MINE, "No space left on device"]], (lines[-1], skipped))
    full.close()
    ok("the old card has the rest", b.old_tree() == before | {to: before[of] for to, of in MOVED.items() if to != MINE})
    b.let_go()
    b.close()


def case_saturn():
    """Two Saturn memories get put together"""
    b = Bench(games=False)
    long = os.urandom(9000)  # a table of several blocks
    mine = Saturn().add("ONLY_MINE", b"m" * 336).add("GONE", b"g" * 2000).add("BOTH", b"mine" * 100).add("DATED", b"new" * 90, 900)
    mine.drop("GONE")
    mine.add("TWICE", b"a" * 50, 100).add("TWICE", b"b" * 60, 200, b"zz")
    core = Saturn().add("LONG", long).add("BOTH", b"core" * 100, 0, b"\x5a\xa5").add("DATED", b"old" * 70, 800, b"old").add("EDGE", b"e" * 86).add("SMALL", b"s")
    core.add("TWICE", b"c" * 70, 300)
    want = {"ONLY_MINE": [(0, b"m" * 336)], "LONG": [(0, long)], "DATED": [(900, b"new" * 90)], "EDGE": [(0, b"e" * 86)], "SMALL": [(0, b"s")],
            "TWICE": [(300, b"c" * 70)]}
    ok("the test reads what it writes", core.saves()["LONG"] == [(0, long)] and len(core.saves()) == 6, list(core.saves()))

    def put(mine_time, core_time, a=mine.file(), c=core.file()):
        for path, data, when in ((MINE, a, mine_time), (CORE, c, core_time)):
            p = b.card / path
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
            os.utime(p, (when, when))
        subprocess.run(["sync"])

    def on_new():
        start = 4882432 * 512
        loop = sh("losetup", "-f", "--show", "-o", start, "-r", b.new_img)
        sh("mount", "-t", "exfat", "-o", "ro", loop, b.mk("look"))
        data = [(T / "look" / p).read_bytes() for p in (MINE, CORE)]
        sh("umount", T / "look")
        sh("losetup", "-d", loop)
        return data

    def left():
        return [str(p) for d in (pathlib.Path("/tmp"), b.state) for p in d.glob("*") if "saturn" in p.name or "table" in p.name]

    put(1700000100, 1700000000)
    full = Full(b, 2 * MIB)
    lines = b.make(cut="prepared")
    ok("Copy doesn't need room for it on the old card", b.last.returncode == -9, lines[-1])
    full.close()
    for f in left():  # killed, so nobody took it away
        os.unlink(f)

    for who, times, last in (("the standalone's", (1700000100, 1700000000), b"mine"), ("the core's", (1700000000, 1700000100), b"core")):
        put(*times)
        before = b.old_tree()
        lines = b.make()
        ok(f"{who} was last: made", lines[-1][0] == "done", lines[-2:])
        b.let_go()
        a, c = on_new()
        got = Saturn(a)
        ok(f"{who} was last: every save is in it once", got.saves() == want | {"BOTH": [(0, last * 100)]},
           {k: [(d, len(v)) for d, v in s] for k, s in got.saves().items()})
        ok(f"{who} was last: no block has two owners, and the spaces between stay", len(got.used()) and set(a[::2]) == {255})
        ok(f"{who} was last: the other file is as it was", c == core.file())
        ok(f"{who} was last: the old card is unchanged", b.old_tree() == before)
        ok(f"{who} was last: nothing stays in /tmp, or beside the log", left() == [], left())
    b.make(on=lambda l, p: l == ["step", "check"] and p.send_signal(signal.SIGTERM))
    ok("stopped: nothing stays in /tmp, or beside the log", b.last.returncode == 1 and left() == [], left())
    stray = Saturn(core.file())
    stray.m[stray.blocks(stray.starts()[0])[0][3] * 64] = 0x80
    put(1700000100, 1700000000, c=stray.file(b"\0"))  # and with other bytes in between
    b.make()
    b.let_go()
    ok("a start mark inside a save doesn't come along", Saturn(on_new()[0]).saves() == want | {"BOTH": [(0, b"mine" * 100)]})
    put(1700000000, 1700000100)
    before = b.old_tree()
    lines = b.make(copy=False)
    now = b.old_tree()
    copy = MINE.replace(".bin", "-0.14.bin")
    ok("Keep: made", lines[-1][0] == "done", lines[-2:])
    ok("Keep: put together on the old card", Saturn((b.card / MINE).read_bytes()).saves() == want | {"BOTH": [(0, b"core" * 100)]})
    ok("Keep: the one that was there stays beside it", now[copy] == before[MINE])
    ok("Keep: nothing else is different", {k: v for k, v in now.items() if k not in (MINE, copy)} == {k: v for k, v in before.items() if k != MINE})
    ok("Keep: and that is enough", size_line(b)[9] == "0", size_line(b))
    b.let_go()
    broken = Saturn(core.file())
    broken.m[2 * 64 + 34:2 * 64 + 36] = b"\0\1"  # a table that points into the header
    short = core.file()[:65536]
    for what, a, c, moved in (("the same twice", mine.file(), mine.file(), "0"), ("a short file", mine.file(), short, "0"),
                              ("no memory at all", mine.file(), bytes(8 << 20), "0"), ("a broken last one", mine.file(), broken.file(), "0"),
                              ("a broken first one", broken.file(), mine.file(), "1")):
        put(1700000000, 1700000100, a, c)
        ok(f"{what}: {'the good saves move' if moved == '1' else 'both stay as they are'}", size_line(b)[9] == moved, size_line(b))
    b.close()


def case_states():
    """Which save states come to nothing"""
    b = Bench(games=False)
    seen = 0
    for path, bit in (("States/mGBA/a.state", 0), ("States/Flycastrophe/a.state", 0), ("States/Flycast/note.txt", 0),
                      (".umrk/mlp1/drastic/savestates/Mario_0.dss", 1), ("States/FlyCast Fast UMRK/Crazy.state99", 2),
                      ("States/YabaSanshiro/T-1.yss", 4)):
        p = b.card / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b"x")
        seen |= bit
        ok(f"{path}: {seen}", size_line(b)[10] == str(seen), size_line(b))
    for path, bit in ((".umrk/mlp1/drastic/savestates/Mario_0.dss", 1), ("States/FlyCast Fast UMRK/Crazy.state99", 2)):
        (b.card / path).unlink()
    for path, want in (("Saves/NDS/Mario (Europe).sram", 4), ("Saves/NDS/states/Mario (Europe).st0", 5), ("States/Flycast/Crazy.state.auto", 7)):
        p = b.card / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b"x")
        ok(f"{path}: {want}", size_line(b)[10] == str(want), size_line(b))
    b.close()


def case_twins():
    """Names that are one on the new card, and a run that goes on with another choice"""
    b = Bench(old_fs="ext4", games=False)
    for path in ("Images/GBA/Mario.png", "Images/GBA/mario.png", "Images/GBA/marin.png", "BIOS/DC/dc_boot.bin", "Saves/Flycast/vmu_save_A1.bin",
                 PSP + "SAVEDATA/ULUS10041/DATA.BIN"):
        p = b.card / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(os.urandom(70000))
    want = b.want()
    want[PSP + "SAVEDATA/ULUS10041/DATA.BIN"] = tree(b.card)[PSP + "SAVEDATA/ULUS10041/DATA.BIN"]
    del want["Images/GBA/mario.png"]
    want["BIOS/DC/flycastrophe/vmu_save_A1.bin"] = want["Saves/Flycast/vmu_save_A1.bin"]
    for copy, keeps in ((False, "1"), (True, "0")):
        b.make(copy=copy, cut="copied")
        ok(f"cut with {'Copy' if copy else 'Keep'}: remembered", b.last.returncode == -9 and b.find()[4:] == ["unfinished", "0", "1", keeps], b.find())
    lines = b.make()
    skipped = [l[1] for l in lines if l[0] == "skip"]
    ok("made, without the second of the two", lines[-1] == ["done", str(len(want)), "1"] and skipped == ["Images/GBA/mario.png"], (lines[-1], skipped))
    kept = re.findall(r"(\d+) files are there from an earlier run", b.log())
    ok("nothing had to go over again", len(kept) == 2 and int(kept[-1]) > len(want), (kept, len(want)))  # and Leaf's zip
    b.finished(want)
    b.let_go()
    b.close()


def case_cuts(where):
    """Killed at one place: the card doesn't boot. Then again, to the end"""
    b = Bench()
    used_card(b)
    before, want = b.old_tree(), b.want()
    b.make(cut=where)
    ok(f"cut at {where}: was cut", b.last.returncode == -9, b.last.returncode)
    ok(f"cut at {where}: doesn't boot", not b.boots())
    time.sleep(0.5)
    ok(f"cut at {where}: the old card is unchanged", b.old_tree() == before)
    holds = b.find()[4]
    want_holds = {"prepared": "files", "cleared": "blank", "commit-table": "unknown"}.get(where, "unfinished")
    ok(f"cut at {where}: the card shows as {want_holds}", holds == want_holds, holds)
    # the user played on in between
    (b.card / "Saves/mGBA/a.srm").write_bytes(os.urandom(32768))
    (b.card / "Images/SNES/0007.png").unlink()
    (b.card / "Roms/GBA/new.gba").write_bytes(os.urandom(MIB))
    want = b.want()
    lines = b.make()
    ok(f"cut at {where}: made the second time", lines[-1][0] == "done", lines[-3:])
    went_on = "earlier image: still there" in b.log()
    ok(f"cut at {where}: {'went on' if went_on else 'started over'}",
       went_on == (where not in ("prepared", "cleared", "half-image", "image")), b.log()[-600:])
    ok(f"cut at {where}: nothing left behind", not b.left_behind(), b.left_behind())
    b.finished(want, f"cut at {where}")
    b.let_go()
    b.close()


def cut_off(p):
    """Kill the engine and the tool it runs, as a power cut would. A mount that lived on took the
    loop device of another group of tests: they all share the kernel's"""
    def stat(pid):
        try:
            return pathlib.Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()  # state, parent, ...
        except OSError:
            return ["X", ""]
    p.send_signal(signal.SIGSTOP)  # so it starts no other
    while stat(p.pid)[0] not in "TZX":
        time.sleep(0.001)
    tools = [int(d.name) for d in pathlib.Path("/proc").iterdir() if d.name.isdigit() and stat(d.name)[1] == str(p.pid)]
    p.kill()
    p.wait()
    for tool in tools:
        os.kill(tool, signal.SIGKILL)
        os.waitpid(tool, 0)  # ours now: this is the container's first process


def case_random(seed):
    """Killed at any moment, again and again, then once to the end"""
    import random
    r = random.Random(int(seed))
    b = Bench()
    used_card(b)
    before, want = b.old_tree(), b.want()
    steps, wrong, whole = [], [], False
    order = ["prepare", "image", "check-image", "format", "copy", "check", "finish"]
    for _ in range(9):
        aim, wait = r.randrange(len(order)), r.uniform(0, 0.9)
        p = b.start()
        last = ["-"]
        there = threading.Event()

        def read():
            for l in p.stdout:
                if l.startswith(("step", "done")):
                    last.append(l.strip())
                    name = l.strip().split("\t")[1]
                    if l.startswith("done") or (name in order and order.index(name) >= aim):
                        there.set()
            there.set()

        reader = threading.Thread(target=read)
        reader.start()
        there.wait()
        time.sleep(wait)
        cut_off(p)
        reader.join()
        steps.append(last[-1].replace("step\t", "").split("\t")[0])
        # What makes it boot is written last, so in "finish" one that boots is whole, said or not.
        # A card an earlier run finished stays one until this run takes it
        boots = b.boots()
        whole = last[-1].startswith("done") or (boots and last[-1] == "step\tfinish") or (whole and last[-1] in ("-", "step\tprepare"))
        if boots and not whole:
            wrong.append(last[-1])
    ok(f"seed {seed}: nine kills ({', '.join(steps)}): never boots half done", not wrong, wrong)
    ok(f"seed {seed}: the old card is unchanged", b.old_tree() == before)
    lines = b.make()
    ok(f"seed {seed}: made in the end", lines[-1][0] == "done", lines[-3:])
    ok(f"seed {seed}: nothing left behind", not b.left_behind(), b.left_behind())
    b.finished(want, f"seed {seed}")
    b.let_go()
    b.close()


def case_stop():
    """Stopped by the user while writing, copying and checking"""
    b = Bench()
    used_card(b)
    before = b.old_tree()
    for step in ("image", "copy", "check"):
        b.asked.clear()
        lines = b.make(on=lambda l, p: l == ["step", step] and p.send_signal(signal.SIGTERM))
        ok(f"stop at {step}: says so", lines[-1][:2] == ["error", "stopped"], lines[-2:])
        ok(f"stop at {step}: doesn't boot", not b.boots())
        ok(f"stop at {step}: no mounts or loop devices left", not b.left_behind(), b.left_behind())
        ok(f"stop at {step}: Leaf may sleep again", b.asked[-1] == "suspend-inhibit-release", b.asked)
    power = T / "sys/class/power_supply"

    def low(line, p, then):
        if line == ["step", "image"]:
            (power / "battery/capacity").write_text("10\n")
            (power / "ac/online").write_text("0\n")
        elif line[0] == "pause":
            then(p)

    (b.state / "job").unlink()  # or every file is there already
    lines = b.make(on=lambda l, p: low(l, p, lambda p: p.send_signal(signal.SIGTERM)))
    ok("stop while the battery is low: says so", ["pause", "battery"] in lines and lines[-1][:2] == ["error", "stopped"], lines[-3:])
    ok("stop while the battery is low: nothing left", not b.boots() and not b.left_behind(), b.left_behind())
    (power / "ac/online").write_text("1\n")
    (b.state / "job").unlink()
    want = b.want()
    lines = b.make(on=lambda l, p: low(l, p, lambda p: (power / "ac/online").write_text("1\n")))
    ok("the charger comes back: it goes on by itself", ["pause", "battery"] in lines and ["resume"] in lines
       and lines[-1] == ["done", str(len(want)), "0"], lines[-3:])
    b.let_go()
    ok("the old card is unchanged", b.old_tree() == before)
    b.close()


def case_card():
    """The right card or none"""
    b = Bench(games=False)
    first = b.find()
    ok("finds the card", first[0] == "card" and int(first[2]) == SECTORS * 512, first)
    paces = [first[6]]
    for hz in (200000000, 50000000):
        (b.mk("sys/kernel/debug/mmc3") / "ios").write_text(f"clock:\t\t{hz} Hz\nvdd:\t\t21 (3.3 ~ 3.4 V)\n")
        paces.append(b.find()[6])
    ok("a card at 50 MHz takes twice as long", paces == ["1", "1", "2"], paces)
    shutil.rmtree(T / "sys/kernel")
    start = b.bytes(0, 16 * MIB)

    def why(what, want):
        got = b.find()
        ok(what, got == ["none", want], got)
        lines = b.make(card_id=first[1])
        ok(f"{what}: and nothing is written", lines[-1][:2] == ["error", "card"] and b.bytes(0, 16 * MIB) == start, lines[-1])

    a = b.disk("mmcblk0", "179:200", 1000000, "SD", "aa")
    why("two cards to choose from: neither", "several")
    shutil.rmtree(a)
    b.disk("sda", "8:0", 1000000, "", "")
    (T / "sys/block/sda/device/type").write_text("0\n")
    ok("a USB stick doesn't count", b.find() == first)
    (b.newsys / "ro").write_text("1\n")
    why("a locked card", "read-only")
    (b.newsys / "ro").write_text("0\n")
    (b.newsys / "device/type").write_text("MMC\n")
    why("an eMMC is never a card", "no-card")
    (b.newsys / "device/type").write_text("SD\n")
    (b.newsys / "size").write_text("0\n")
    why("an empty reader", "no-card")
    (b.newsys / "size").write_text(f"{8 * 10**9 // 512}\n")
    why("an 8 GB card", "small")
    (b.newsys / "size").write_text(f"{SECTORS}\n")
    link = T / "sys/dev/block" / b.number("/", False)
    link.unlink()
    why("a root that can't be placed", "unknown-root")
    link.symlink_to("../../block/mmcblk1")
    why("a root on an SD card", "sd-root")
    link.unlink()
    link.symlink_to("../../block/mmcblk2")
    old = T / "sys/dev/block" / b.number(b.old)
    old.unlink()
    why("a Leaf card that can't be placed", "unknown-leaf")
    old.symlink_to("../../block/mmcblk1")

    (b.newsys / "device/cid").write_text("another\n")
    lines = b.make(card_id=first[1])
    ok("another card than the one confirmed", lines[-1][:2] == ["error", "changed"] and b.bytes(0, 16 * MIB) == start, lines[-1])
    (b.newsys / "device/cid").write_text("fe34000000000002\n")
    used_card(b)
    lines = b.make(card_id=first[1])
    ok("the same card id with other contents", lines[-1][:2] == ["error", "changed"], lines[-1])

    now = b.bytes(0, 16 * MIB)
    held = open(T / "media/holiday.jpg", "rb")
    lines = b.make()
    held.close()
    ok("a card in use: refused, unwritten", lines[-1][:2] == ["error", "busy"] and b.bytes(0, 512) == now[:512]
       and os.path.exists(T / "media/holiday.jpg"), lines[-1])
    b.close()


def case_hidden():
    """A second partition stock can't mount: never "nothing on it", and no size that leaves it out"""
    b = Bench(games=False)
    b.hold_off = True
    sh("sfdisk", "-q", b.new, input="label: dos\nstart=2048, size=1G, type=c\ntype=7\n")
    for _ in range(100):
        if (b.newsys / "mmcblk3p2/dev").exists():
            break
        time.sleep(0.05)
    sh("mkfs.vfat", "-F", "32", f"{b.new}p1")
    b.hold_off = False
    for _ in range(100):
        if os.path.ismount(T / "media"):
            break
        time.sleep(0.05)
    card = b.find()
    ok("an empty partition beside one nobody can read", card[4:6] == ["unknown", "0"], card)
    (T / "media/a.jpg").write_bytes(os.urandom(MIB))
    card = b.find()
    ok("files beside one nobody can read: no size", card[4:6] == ["files", "0"], card)
    b.close()


class Github:
    """The releases: an address that points to another server, which can go on halfway.
    What goes wrong is said per request: a list of (what, bytes sent before it)"""
    def __init__(self, b, trusted=True):
        self.files, self.asked, self.faults, self.pace = {}, [], [], 0
        g, home = self, b.mk("github")

        class Answer(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                name = self.path.rsplit("/", 1)[1]
                if self.path.startswith("/release/"):
                    self.send_response(302)
                    self.send_header("Location", f"{g.at}/asset/{name}")
                    self.send_header("Content-Length", "0")
                    return self.end_headers()
                what, after = g.faults.pop(0) if g.faults else ("", 0)
                start = int(m[1]) if (m := re.match(r"bytes=(\d+)-", self.headers.get("Range", ""))) else 0
                g.asked.append((name, start))
                data = g.files.get(name)
                if what.isdigit() or data is None:
                    return self.send_error(int(what or 404))
                if what == "plain": # to an address without encryption
                    self.send_response(302)
                    self.send_header("Location", f"http://127.0.0.1:1/{name}")
                    return self.end_headers()
                if what == "whole": # can't go on halfway
                    start = 0
                self.send_response(206 if start else 200)
                if start:
                    self.send_header("Content-Range", f"bytes {start}-{len(data) - 1}/{len(data)}")
                body = data[start:]
                if what == "other":
                    body = bytes(len(body))
                if what == "longer":
                    body += b"more"
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                end = after if what == "cut" else len(body)
                for i in range(0, end, MIB // 4):
                    self.wfile.write(body[i:min(end, i + MIB // 4)])
                    time.sleep(g.pace)
                self.close_connection = True

            def log_message(self, *a):
                pass

        class Server(http.server.ThreadingHTTPServer):
            def handle_error(self, *a): # the engine hung up
                pass
        sh("openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=127.0.0.1", "-addext", "subjectAltName=IP:127.0.0.1",
           "-keyout", home / "key", "-out", home / "cert")
        self.server = Server(("127.0.0.1", 0), Answer)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(home / "cert", home / "key")
        self.server.socket = tls.wrap_socket(self.server.socket, server_side=True, do_handshake_on_connect=False)
        self.at = f"https://127.0.0.1:{self.server.server_address[1]}"
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        # The files move from the old card to the releases
        lines = []
        for line in (T / "pair").read_text().splitlines():
            f = line.split("\t")
            self.files[f[1]] = (b.card / f[1]).read_bytes()
            (b.card / f[1]).unlink()
            lines.append("\t".join(f[:2] + [f"{self.at}/release/{f[1]}"] + f[3:]))
        (T / "pair").write_text("\n".join(lines) + "\n")
        self.image, self.leaf = self.files
        self.total = sum(map(len, self.files.values()))
        tools = b.mk("tools")
        for p in TOOLS.iterdir():
            (tools / p.name).symlink_to(p)
        (tools / "newcard-get").symlink_to(W / "build/newcard-get-test")
        certs = b.card / ".system/leaf/platforms/mlp1/launcher/res/certs/cacert.pem"
        certs.parent.mkdir(parents=True)
        certs.write_text((home / "cert").read_text() if trusted else pathlib.Path("/etc/ssl/certs/ca-certificates.crt").read_text())
        self.b = b

    def fetch(self, on=None):
        b = self.b
        self.asked.clear()
        p = subprocess.Popen([str(a) for a in (ENGINE, "fetch", "--leaf", b.card, "--pair", T / "pair", "--state", b.state, "--tools", T / "tools")],
                             stdout=subprocess.PIPE, text=True, env=b.env())
        lines = []
        for line in p.stdout:
            lines.append(line.rstrip("\n").split("\t"))
            if on:
                on(lines[-1], p)
        p.wait()
        return lines

    def left(self):
        """What the app hears: have the image, have Leaf, bytes to get, bytes here"""
        f = sh(ENGINE, "size", "--leaf", self.b.card, "--pair", T / "pair", "--state", self.b.state, env=self.b.env()).split("\t")
        return f[7:9] + f[11:13]

    def right(self):
        return all((self.b.state / n).is_file() and (self.b.state / n).read_bytes() == d for n, d in self.files.items()) and not self.parts()

    def parts(self):
        return {p.name[:-5]: p.stat().st_size for p in self.b.state.glob("*.part")}


def case_fetch():
    """The two files from their releases: in one go, stopped and gone on with, and only what is missing"""
    b = Bench(games=False)
    g = Github(b)
    b.asked.clear()
    ok("says what there is to get", g.left() == ["0", "0", str(g.total), "0"], g.left())
    g.pace = 0.02
    lines = g.fetch()
    got = [int(l[1]) for l in lines if l[0] == "got"]
    ok("gets both", lines[-1] == ["done"] and g.right(), lines[-3:])
    ok("says how far it is", got == sorted(got) and all(l[2] == str(g.total) for l in lines if l[0] == "got"), got)
    ok("Leaf stays awake for it", b.asked == ["suspend-inhibit-acquire", "suspend-inhibit-release"], b.asked)
    ok("then there is nothing to get", g.left() == ["1", "1", "0", "0"], g.left())
    ok("and asks for nothing", g.fetch()[-1] == ["done"] and not g.asked, g.asked)
    (b.state / g.leaf).unlink()
    old, others = ["xylem-older.img.xz", "Leaf-older.zip.part"], ["job", "saves.txt"]
    for n in old + others:
        (b.state / n).write_text("x")
    ok("only the one that is missing", g.fetch()[-1] == ["done"] and g.asked == [(g.leaf, 0)] and g.right(), g.asked)
    ok("an earlier New Card's downloads go, nothing else", [(b.state / n).exists() for n in old + others] == [False] * 2 + [True] * 2, list(b.state.iterdir()))

    for n in g.files:
        (b.state / n).unlink()
    g.pace = 0.2
    lines = g.fetch(on=lambda l, p: l[0] == "got" and int(l[1]) > MIB and p.send_signal(signal.SIGTERM))
    parts = g.parts()
    ok("a stop says so", lines[-1][:2] == ["error", "stopped"], lines[-2:])
    ok("and keeps what is there", list(parts) == [g.image] and MIB < parts[g.image] < len(g.files[g.image]), parts)
    ok("which it says", g.left() == ["0", "0", str(g.total), str(parts[g.image])], (g.left(), parts))
    time.sleep(1)
    ok("and nothing adds to it any more", g.parts() == parts, (parts, g.parts()))
    g.pace = 0
    ok("the next goes on from there", g.fetch()[-1] == ["done"] and g.asked == [(g.image, parts[g.image]), (g.leaf, 0)] and g.right(), g.asked)

    # The app, or the engine, gone without a word
    for n in g.files:
        (b.state / n).unlink()
    g.pace = 0.2
    lines = g.fetch(on=lambda l, p: l[0] == "got" and int(l[1]) > MIB and p.send_signal(signal.SIGKILL))
    time.sleep(0.5)
    parts = g.parts()
    time.sleep(1)
    ok("a killed engine takes its download along", parts and g.parts() == parts, (parts, g.parts()))
    g.pace = 0
    ok("and that goes on too", g.fetch()[-1] == ["done"] and g.asked[0] == (g.image, parts[g.image]) and g.right(), g.asked)
    b.close()


def case_fetch_make():
    """A card from downloaded files: gone from the old card once it is finished, and not before"""
    b = Bench()
    g = Github(b)
    before, want = b.old_tree(), b.want()
    ok("gets both", g.fetch()[-1] == ["done"])
    lines = b.make(cut="copied")
    ok("still there after a crash", g.right(), lines[-1:])
    data = bytearray(g.files[g.leaf])
    data[1000] ^= 1
    (b.state / g.leaf).write_bytes(data)
    start = b.bytes(0, 16 * MIB)
    lines = b.make()
    ok("one that went bad: says so, before the card is touched", lines[-1][:2] == ["error", "download"] and b.bytes(0, 16 * MIB) == start, lines[-1])
    ok("and has to be downloaded again", g.left() == ["1", "0", str(len(g.files[g.leaf])), "0"], g.left())
    ok("which works", g.fetch()[-1] == ["done"] and g.asked == [(g.leaf, 0)] and g.right(), g.asked)
    lines = b.make()
    ok("the card gets made", lines[-1][0] == "done", lines[-3:])
    ok("the downloads are gone", not [p.name for p in b.state.iterdir() if p.name in g.files], list(b.state.iterdir()))
    b.finished(want)
    ok("the old card is unchanged", b.old_tree() == before)
    b.let_go()
    b.close()


def case_fetch_wrong():
    """What isn't right never gets the file's name"""
    b = Bench(games=False)
    g = Github(b)

    def bad(what, code, *faults, asked=None):
        g.faults[:] = faults
        lines = g.fetch()
        ok(f"{what}: {code}", lines[-1][:2] == ["error", code] and not (b.state / g.image).exists(), (lines[-2:], g.asked))
        if asked is not None:
            ok(f"{what}: asked {len(asked)} times", [s for _, s in g.asked] == asked, g.asked)
        for p in b.state.glob("*.part"):
            p.unlink()

    def good(what, *faults, asked=None):
        g.faults[:] = faults
        lines = g.fetch()
        ok(what, lines[-1] == ["done"] and g.right() and (asked is None or [s for _, s in g.asked] == asked), (lines[-2:], g.asked))
        for p in b.state.iterdir():
            if p.name in g.files:
                p.unlink()

    bad("another file, twice", "download", ("other", 0), ("other", 0), asked=[0, 0])
    good("another file once: gets it again", ("other", 0), asked=[0, 0, 0])
    bad("more than there should be", "download", ("longer", 0), ("longer", 0))
    bad("a file that is gone", "gone", ("404", 0), asked=[0])
    good("too many requests: later again", ("403", 0), asked=[0, 0, 0])
    bad("no encryption after a redirect", "network", *[("plain", 0)] * 9)
    (b.state / f"{g.image}.part").write_bytes(g.files[g.image][:MIB])
    good("a server that can't go on halfway: from nothing", ("whole", 0), asked=[MIB, 0, 0])
    (b.state / f"{g.image}.part").write_bytes(b"x" * MIB)
    good("a bad first part: from nothing", asked=[MIB, 0, 0])
    (b.state / f"{g.image}.part").write_bytes(b"x" * (len(g.files[g.image]) + 1))
    good("a part that is too long: from nothing", asked=[0, 0])
    (b.state / f"{g.image}.part").write_bytes(g.files[g.image])
    good("a whole part without its name", asked=[0])

    full = b.mk("oldcard/full")
    n = os.statvfs(b.card).f_bavail * os.statvfs(b.card).f_frsize - g.total
    for i in range(3): # FAT holds no file of 4 GB
        with open(full / str(i), "wb") as f:
            os.posix_fallocate(f.fileno(), 0, n // 3)
    lines = g.fetch()
    ok("no room for it: says so and asks for nothing", lines[-1][:2] == ["error", "room"] and not g.asked and not g.parts(), lines[-1])
    shutil.rmtree(full)
    good("with room again")
    text = (T / "pair").read_text()
    (T / "pair").write_text(re.sub(r"\thttps://\S+", "\t-", text))
    ok("without addresses there is nothing to offer", g.left() == ["0", "0", "0", "0"], g.left())
    (T / "pair").write_text(text)
    b.close()
    b = Bench(games=False)
    g = Github(b, trusted=False)
    lines = g.fetch()
    ok("a server nobody vouches for", lines[-1][:2] == ["error", "unsafe"] and not g.asked and not any(g.parts().values()), lines[-1])
    b.close()


def case_fetch_network():
    """Wi-Fi that comes and goes"""
    b = Bench(games=False)
    g = Github(b)
    g.faults[:] = [("cut", MIB), ("503", 0), ("cut", MIB)]
    lines = g.fetch()
    ok("goes on by itself each time", lines[-1] == ["done"] and g.asked == [(g.image, 0), (g.image, MIB), (g.image, MIB), (g.image, 2 * MIB), (g.leaf, 0)] and g.right(), g.asked)
    ok("and says when it waits", [l for l in lines if l[0] in ("pause", "resume")][:2] == [["pause", "network"], ["resume"]], lines)
    for p in b.state.iterdir():
        if p.name in g.files:
            p.unlink()
    g.faults[:] = [("cut", MIB)] + [("503", 0)] * 20
    t = time.time()
    lines = g.fetch()
    ok(f"gives up after a while ({time.time() - t:.0f} s)", lines[-1][:2] == ["error", "network"] and len(g.asked) == 6 and g.parts() == {g.image: MIB}, (lines[-1], g.asked))
    g.faults[:] = [("503", 0)] * 20
    lines = g.fetch(on=lambda l, p: l[0] == "pause" and p.send_signal(signal.SIGTERM))
    ok("a stop while it waits", lines[-1][:2] == ["error", "stopped"] and g.parts() == {g.image: MIB}, lines[-1])
    g.server.shutdown()
    g.server.server_close()
    t = time.time()
    lines = g.fetch()
    ok(f"no network at all: soon ({time.time() - t:.0f} s)", lines[-1][:2] == ["error", "network"] and time.time() - t < 15, lines[-1])
    ok("and what was there still is", g.parts() == {g.image: MIB} and b.asked[-1] == "suspend-inhibit-release", g.parts())
    b.close()


def case_files():
    """Bad payloads, no charger, too much to copy"""
    b = Bench(old_fs="ext4", games=False)
    start = b.bytes(0, 16 * MIB)

    def refused(what, code, **k):
        lines = b.make(**k)
        ok(what, lines[-1][:2] == ["error", code] and b.bytes(0, 16 * MIB) == start, lines[-1])

    zip_ = b.card / "Leaf-test.zip"
    good = zip_.read_bytes()
    zip_.write_bytes(good[:-1] + b"x")
    refused("a damaged Leaf zip", "files")
    zip_.unlink()
    refused("no Leaf zip", "files")
    zip_.write_bytes(good)
    (T / "sys/class/power_supply/ac/online").write_text("0\n")
    refused("no charger", "charger")
    (T / "sys/class/power_supply/ac/online").write_text("1\n")
    big = b.mk("oldcard/Roms/PSX") / "big.bin"
    big.touch()
    os.truncate(big, 15 * 10**9)
    size = sh(ENGINE, "size", "--leaf", b.card, "--pair", T / "pair", "--state", b.state, env=b.env()).split("\t")
    ok("the size is known beforehand", size[1] == "1" and int(size[3]) > SECTORS * 512 > int(size[4]) and size[7:9] == ["1", "1"], size)
    refused("more than the card holds", "small")
    low, high = 10**9 // 32768, 15 * 10**9 // 32768
    while high - low > 1:  # the most that the size says fits
        os.truncate(big, (low + high) // 2 * 32768)
        low, high = ((low + high) // 2, high) if int(size_line(b)[3]) <= SECTORS * 512 else (low, (low + high) // 2)
    os.truncate(big, low * 32768)
    b.make(cut="prepared")
    ok(f"what fits by the size does fit: {low * 32768} bytes", b.last.returncode == -9 and b.bytes(0, 16 * MIB) == start, b.last.returncode)
    os.truncate(big, low * 32768 + 8 * MIB)
    refused("8 MiB more doesn't", "small")
    big.unlink()
    b.sock.unlink()
    refused("Leaf doesn't answer", "leaf")
    b.close()


def case_bad():
    """A card that gives back something else than was written"""
    b = Bench()
    want = b.want()
    marker = b"NEWCARD-MARKER--" * 4096
    (b.card / "Music/zz.bin").write_bytes(marker * 16)
    want = b.want()
    rounds = []

    def damage(line, p):
        if line != ["step", "check"]:
            return
        rounds.append(1)
        if len(rounds) > hurt[0]:
            return
        p.send_signal(signal.SIGSTOP)
        subprocess.run(["sync"])
        with open(b.new_img, "r+b") as f:
            at = 2384 * MIB
            while True:
                try:
                    at = os.lseek(f.fileno(), at, os.SEEK_DATA)
                except OSError:
                    raise SystemExit("marker not found")
                f.seek(at)
                data = f.read(4 * MIB)
                hit = data.find(marker[:4096])
                if hit >= 0:
                    f.seek(at + hit + 100)
                    f.write(b"DAMAGE")
                    break
                at += len(data)
        subprocess.run(["sync"])
        for l in (b.new,):
            subprocess.run(["blockdev", "--flushbufs", l])
        p.send_signal(signal.SIGCONT)

    hurt = [1]
    lines = b.make(on=damage)
    ok("damaged once: found, written again", lines[-1][0] == "done" and "didn't come back right" in b.log(), lines[-1])
    b.finished(want, "after the damage")
    b.let_go()
    rounds.clear()
    hurt = [9]
    lines = b.make(on=damage)
    ok("damaged each time: given up, and it doesn't boot", lines[-1][:2] == ["error", "newcard"] and not b.boots(), lines[-1])
    b.close()


if __name__ == "__main__":
    t = time.time()
    for name in sys.argv[1:]:
        case, _, arg = name.partition(":")
        print(f"== {name}", flush=True)
        globals()["case_" + case](*([arg] if arg else []))
    print(f"{passed} passed, {failed} failed, {time.time() - t:.0f} s")
    sys.exit(failed > 0)
