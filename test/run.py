"""The engine on made-up cards. In a privileged container: run.py CASE...

Loop devices stand in for the two cards and a made-up /sys says which is which.
Two threads play stock: one is Leaf's daemon, the other mounts any partition the
kernel shows on the new card, lock or no lock, as jawakad does."""
import hashlib, json, os, pathlib, re, shutil, signal, socket, struct, subprocess, sys, threading, time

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
        self.sectors = sectors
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
        while not self.stop:
            there = {p.name.replace(self.n, "mmcblk3") for p in real.glob(self.n + "p*")}
            shown = {p.name for p in self.newsys.glob("mmcblk3p*")}
            for p in there - shown:
                part = real / p.replace("mmcblk3", self.n)
                (self.newsys / p).mkdir()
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
            for p in shown - there:
                shutil.rmtree(self.newsys / p, ignore_errors=True)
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

    def start(self, card_id=None, copy=True, extra=None, cut=None, leaf=None):
        args = [ENGINE, "make", "--leaf", leaf or self.card, "--id", card_id or self.find()[1], "--pair", T / "pair",
                "--state", self.state, "--tools", TOOLS]
        args += ["--copy"] if copy else []
        args += ["--list", extra] if extra else []
        return subprocess.Popen([str(a) for a in args], stdout=subprocess.PIPE, text=True,
                                env=self.env(**({"NC_CUT": cut} if cut else {})))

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
        mounts = [l for l in open("/proc/self/mountinfo") if "newcard-leaf" in l]
        loops = [l for l in sh("losetup", "-n", "-O", "NAME,BACK-FILE", "-a").splitlines() if f"{T}/dev" in l]
        return mounts + loops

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
    lines = b.make(on=lambda l, p: seen.append(l[1]) if l[0] == "step" and l[1] != "prepare" and os.path.ismount(T / "media") else None)
    ok("the card gets made", lines[-1] == ["done", str(len(want)), "0"], lines[-3:])
    ok("stock mounted nothing of it", not seen and not os.path.ismount(T / "media"), seen)
    ok("Leaf was asked to stay awake and to unmount, and was let go",
       b.asked == ["suspend-inhibit-acquire", "storage-action:safe-unmount", "suspend-inhibit-release"], b.asked)
    ok("the bar goes up to the end", (p := [int(l[1]) for l in lines if l[0] == "progress"]) == sorted(p) and p[-1] == 1000, p)
    ok("the engine keeps the card", b.last.poll() is None)
    b.last.send_signal(signal.SIGTERM)
    time.sleep(1.2)
    ok("and doesn't stop at that", b.last.poll() is None)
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
        p.send_signal(signal.SIGKILL)
        p.wait()
        reader.join()
        steps.append(last[-1].replace("step\t", "").split("\t")[0])
        # A card an earlier run finished stays one until this run takes it
        whole = last[-1].startswith("done") or (whole and last[-1] in ("-", "step\tprepare"))
        if b.boots() and not whole and last[-1] != "step\tfinish":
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
