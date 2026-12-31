"""The app's screens, driven with keys in a virtual display, with an engine that
plays a part. In the newcard-ui container: ui.py CASE... Screens go to build/ui."""
import json, os, pathlib, shutil, signal, subprocess, sys, time, struct

W = pathlib.Path("/w")
APP = os.environ.get("APP", "newcard-linux")
OUT = W / "build/ui" / APP
NAME = os.environ.get("NAME", "1")
T = pathlib.Path(f"/tmp/ui-{NAME}")
ENV = dict(os.environ, DISPLAY=f":{NAME}", CAT_WINDOW_WIDTH="960", CAT_WINDOW_HEIGHT="720", SDL_RENDER_DRIVER="software",
           NEWCARD_PAK_DIR=str(T / "pak"), NEWCARD_STATE=str(T / "state"), SDCARD_PATH=str(T / "card"),
           UMRK_DAEMON_SOCKET=str(T / "leaf.sock"), CAT_INPUT_WAKE_EVENT=str(T / "pad"), LOGS_PATH=str(T))
# Leaf's own look, as the launcher hands it to an app
C = W / "build/catastrophe/res"
ENV.update(CAT_THEME_NAME="Leaf", CAT_FONTS_DIR=str(C / "fonts"), CAT_FONT_PATH="Nunito/Nunito-Bold.ttf", CAT_STATUS_ASSETS_DIR=str(C / "assets"),
           CAT_PILL_CORNER_MASK="9", CAT_PILL_RADIUS_RATIO="0.50", CAT_COLOR_ACCENT="#1E331E", CAT_COLOR_BACKGROUND="#0F160E",
           CAT_COLOR_TEXT="#E8F1E3", CAT_COLOR_HINT="#7E9579", CAT_COLOR_HIGHLIGHT="#7FB069", CAT_COLOR_BUTTON_LABEL="#0F160E",
           CAT_COLOR_BUTTON_GLYPH_BG="#7FB069", ASAN_OPTIONS="detect_leaks=0")
passed = failed = 0

FAKE = """#!/usr/bin/env python3
import pathlib, signal, sys, time
t = pathlib.Path(%r)
(t / "calls").open("a").write(" ".join(sys.argv[1:]) + "\\n")
def stop(*a):
    (t / "stopped").write_text("1")
    print("error\\tstopped\\t", flush=True)
    sys.exit(1)
if sys.argv[1] in ("card", "size"):
    print((t / (sys.argv[1] + ".line")).read_text().strip(), flush=True)
    (t / ("told-" + sys.argv[1])).write_text("1")
else:
    signal.signal(signal.SIGTERM, stop)
    said = 0
    while True: # says what the test puts in the file, when it does
        lines = (t / sys.argv[1]).read_text().split("\\n")[:-1]
        for line in lines[said:]:
            print(line, flush=True)
            if line.startswith("error") or (line == "done" and sys.argv[1] == "fetch"):
                (t / sys.argv[1]).write_text("")
                sys.exit()
            if line.startswith("done"):
                signal.signal(signal.SIGTERM, signal.SIG_IGN)
                sys.stdout.close()
                time.sleep(15)
                (t / "outlived").write_text("1")
                sys.exit()
        said = len(lines)
        time.sleep(0.05)
""" % str(T)

FILES = "card\tcid-1-2\t127865454592\tSD128\tfiles\t23400000000"
SIZE = "size\t9468\t41800000000\t46000000000\t3700000000\t119\t3452\t1\t1\t0\t0"
PAIR = "image\txylem-mlp1.img.xz\t-\t1\tab\t1\nleaf\tLeaf-1.0.0-xylem-mlp1.zip\t-\t1\tab\t1\n"


def ok(what, good, more=""):
    global passed, failed
    passed, failed = passed + bool(good), failed + (not good)
    print(f"  {'ok  ' if good else 'FAIL'} {what}{'' if good else '   ' + str(more)[:600]}", flush=True)


def until(true, seconds=15):
    """Wait for something, so that a busy computer only makes it take longer"""
    end = time.time() + seconds
    while not (good := true()) and time.time() < end:
        time.sleep(0.03)
    return good


def picture():
    """The screen without the top, where a clock may be"""
    with open("/tmp/Xvfb_screen0", "rb") as f:
        f.seek(960 * 4 * 80)
        return hash(f.read())


class App:
    def __init__(self, card=FILES, size=SIZE, make="", release='{"version": "0.14.0"}', **env):
        shutil.rmtree(T, ignore_errors=True)
        for d in ("pak/bin", "pak/res", "state", "card/.umrk/mlp1"):
            (T / d).mkdir(parents=True)
        (T / "pak/bin/newcard-engine").write_text(FAKE)
        (T / "pak/bin/newcard-engine").chmod(0o755)
        (T / "pak/res/pair").write_text(PAIR)
        (T / "card/.umrk/mlp1/release.json").write_text(release)
        self.put_card(card)
        (T / "size.line").write_text(size)
        (T / "make").write_text(make)
        (T / "fetch").write_text("")
        # The device build sleeps on the pad's event node, not on X: a pipe stands in for one
        os.mkfifo(T / "pad")
        self.pad = os.open(T / "pad", os.O_RDWR | os.O_NONBLOCK)
        black = picture()
        self.p = subprocess.Popen([str(W / "build" / APP)], env=dict(ENV, **env), stderr=open(T / "err", "w"))
        # A press before the first screen is up gets lost. What the app asks the engine before it:
        asks = None if "0.13" in release else "card" if "finished" in card.split("\t") else "size"
        until(lambda: asks is None or (T / f"told-{asks}").exists(), 60)
        self.settle(black, still=1.2) # longer than the dots of "Reading your card" take

    def settle(self, before=None, seconds=15, still=0.3):
        """Wait until the screen isn't as before any more, and then until it stays as it is"""
        if before is not None:
            until(lambda: picture() != before, seconds)
        last, since = picture(), time.time()
        end = since + 5
        while time.time() - since < still and time.time() < end:
            time.sleep(0.03)
            if (now := picture()) != last:
                last, since = now, time.time()

    def put_card(self, line):
        (T / "card.tmp").write_text(line)
        os.rename(T / "card.tmp", T / "card.line")

    def card(self, line):
        """Another card: the screen has to change"""
        before = picture()
        self.put_card(line)
        self.settle(before)

    def say(self, *lines, to="make"):
        before = picture()
        with open(T / to, "a") as f:
            f.write("".join(l + "\n" for l in lines))
        self.settle(before)

    def erase(self):
        """A down until the engine makes a card. The app counts from when it sees the press"""
        subprocess.run(["xdotool", "keydown", "a"], env=ENV, check=True)
        until(self.makes)
        subprocess.run(["xdotool", "keyup", "a"], env=ENV, check=True)
        self.settle()

    def hold(self, seconds, shot=None):
        """A down for this long, whatever a screenshot takes"""
        t = time.time()
        subprocess.run(["xdotool", "keydown", "a"], env=ENV, check=True)
        if shot:
            time.sleep(1)
            self.shot(shot)
        time.sleep(max(0, seconds - (time.time() - t)))
        subprocess.run(["xdotool", "keyup", "a"], env=ENV, check=True)
        took = time.time() - t
        self.settle()
        return took

    def key(self, *names, nothing=None):
        """Press these. Each has to change the screen, except with nothing: that many seconds to wait instead"""
        for n in names:
            before = picture()
            subprocess.run(["xdotool", "key", n], env=ENV, check=True)
            time.sleep(0.02)
            os.write(self.pad, struct.pack("llHHi", 0, 0, 1, 0x130, 1)) # EV_KEY, BTN_SOUTH
            if nothing is None:
                self.settle(before)
            else:
                time.sleep(nothing)

    def shot(self, name):
        OUT.mkdir(parents=True, exist_ok=True)
        subprocess.run(["import", "-window", "root", str(OUT / f"{name}.png")], env=ENV, check=True)

    def calls(self):
        return (T / "calls").read_text().splitlines() if (T / "calls").exists() else []

    def fetches(self):
        return [c for c in self.calls() if c.startswith("fetch")]

    def makes(self):
        return [c for c in self.calls() if c.startswith("make")]

    def ended(self, seconds=15):
        try:
            return self.p.wait(timeout=seconds)
        except subprocess.TimeoutExpired:
            return None

    def close(self):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()
        os.close(self.pad)


def case_path():
    """From the first screen to turning off, with Copy"""
    a = App()
    a.shot("1-start")
    a.key("a")
    a.shot("2-choose")
    a.key("Right")
    a.shot("3-choose-keep")
    a.key("Right", "a")
    a.shot("4-erase")
    # Many: a clock mistake once made every other press erase
    for i in range(40):
        a.key("a", nothing=0.02 + i / 1000)
    time.sleep(0.5)
    a.settle()
    ok("forty short presses don't erase", not a.makes())
    took = a.hold(2.4, "5-erase-held")
    ok(f"nor does {took:.1f} s", took < 3 and not a.makes(), took)
    a.erase()
    ok("three seconds do, for the card on the screen, with a copy",
       len(a.makes()) == 1 and "--id cid-1-2" in a.makes()[0] and "--copy" in a.makes()[0], a.makes())
    a.say("step\timage", "progress\t20\t3480")
    a.shot("6-image")
    a.say("step\tcopy", "progress\t430\t1930",
          "file\t4210\t9468\tRoms/PSX/Final Fantasy IX (Europe) (Disc 2) (Track 1 of 1) with a rather long name.bin")
    a.shot("7-copy")
    a.say("pause\tbattery")
    a.shot("7b-paused")
    a.say("resume", "step\tcheck", "progress\t870\t410", "file\t812\t9468\tImages/SNES/Chrono Trigger (USA).png")
    a.shot("8-check")
    a.say("step\tfinish", "progress\t1000\t0", "done\t9468\t2")
    a.shot("9-swap")
    a.key("a")
    a.shot("9b-no-answer")
    a.key("a", "b")
    ok("the app closes", a.ended() == 0, a.p.poll())
    ok("the engine lives on and keeps the card", until((T / "outlived").exists, 30))
    a.close()


def case_stop():
    """Stop asks first, then stops the engine"""
    a = App()
    a.key("a")
    a.key("a")
    a.erase()
    a.say("step\tcopy", "progress\t430\t1930")
    a.key("b")
    a.shot("stop-ask")
    a.key("b")
    ok("Keep Going goes on", not (T / "stopped").exists() and a.p.poll() is None)
    a.key("b", "a")
    a.shot("stop-done")
    ok("Stop stops the engine", until((T / "stopped").exists))
    a.put_card(FILES.replace("files\t23400000000", "unfinished\t0")) # the app looks at it after OK
    a.key("a")
    a.shot("unfinished")
    a.key("a")
    a.shot("unfinished-go-on")
    a.key("b", "b")
    ok("the app closes", a.ended() == 0, a.p.poll())
    a.close()


def case_cards():
    """No card, wrong cards, and a card that changes under the screens"""
    a = App(card="none\tno-card")
    a.key("a")
    a.shot("wait")
    a.card("none\tsmall")
    a.shot("wait-small")
    a.card(FILES.replace("127865454592", "31914983424"))
    a.shot("choose-too-small-for-copy")
    a.key("Right", "a")
    a.shot("too-much")
    a.key("a")
    a.card("none\tno-card")
    a.shot("pulled")
    until(lambda: all(c.startswith("card") for c in a.calls()[-3:]))
    ok("a pulled card is noticed", len([c for c in a.calls()[-3:] if c.startswith("card")]) == 3, a.calls()[-3:])
    a.card(FILES.replace("files\t23400000000", "xylem\t0"))
    a.shot("holds-leaf-1.0")
    a.key("a")
    a.shot("erase-everything")
    a.key("b")
    a.card("none\tseveral")
    a.shot("several")
    a.key("b")
    ok("the app closes", a.ended() == 0, a.p.poll())
    a.close()


def case_refuse():
    """Reasons not to start"""
    for name, k in (("old-leaf", {"release": '{"version": "0.13.2"}'}), ("old-leaf-v", {"release": '{"version": "v0.13.2"}'}), ("no-files", {"size": SIZE[:-7] + "0\t0\t0\t0"}),
                    ("one-file", {"size": SIZE[:-7] + "1\t0\t0\t0"}), ("finished", {"card": FILES.replace("files", "finished")})):
        a = App(**k)
        a.shot(f"refuse-{name}")
        if name.endswith(("files", "file")):
            a.key("a")
            a.shot(f"refuse-{name}")
        a.key(*(["b", "b"] if name == "finished" else ["b"])) # Not Now, then Exit
        ok(f"{name}: the app closes", a.ended() == 0, a.p.poll())
        ok(f"{name}: nothing was made", not a.makes())
        if name.startswith("old-leaf"):
            ok(f"{name}: the first thing it says", a.calls() == [], a.calls())
        a.close()
    a = App()
    a.p.send_signal(signal.SIGTERM)
    ok("SIGTERM closes the app", a.ended() == 0, a.p.poll())
    a.close()


def case_fetch():
    """The files from the internet: stopped, gone on with, no Wi-Fi, and then a card"""
    def size(*rest):
        return SIZE[:-7] + "\t".join(map(str, rest))
    a = App(size=size(0, 0, 0, 0, 408424615, 0))
    a.key("a")
    a.shot("fetch-offer")
    a.key("a")
    until(lambda: a.fetches())
    ok("asks the engine for them", len(a.fetches()) == 1 and "--tools" in a.fetches()[0], a.calls())
    a.say("step\tdownload", "got\t0\t408424615\t-1", to="fetch")
    a.shot("fetch-start")
    a.say("got\t121000000\t408424615\t95", to="fetch")
    a.shot("fetch-going")
    a.say("pause\tnetwork", to="fetch")
    a.shot("fetch-waiting")
    a.say("resume", "step\tcheck-files", to="fetch")
    a.shot("fetch-checking")
    (T / "size.line").write_text(size(1, 0, 0, 0, 328832467, 121000000))
    a.key("b")
    ok("Stop stops the engine", until((T / "stopped").exists))
    a.settle(still=1.2)
    a.shot("fetch-go-on")
    a.key("a")
    until(lambda: len(a.fetches()) == 2)
    for code in ("network", "unsafe", "gone", "room", "download"):
        n = len(a.fetches())
        a.say(f"error\t{code}\tdetail", to="fetch")
        a.shot(f"fetch-{code}")
        a.key("a")
        a.settle(still=1.2)
        a.key("a")
        ok(f"{code}: can be tried again", until(lambda: len(a.fetches()) == n + 1), a.calls())
    a.say("done", to="fetch")
    a.shot("fetch-then-choose")
    a.key("a")
    a.erase()
    ok("then the card gets made", len(a.makes()) == 1, a.calls())
    # What was downloaded went bad since: back to the download
    (T / "size.line").write_text(size(1, 0, 0, 0, 328832467, 0))
    n = len(a.fetches())
    a.say("error\tdownload\tdetail")
    a.settle(still=1.2)
    a.key("a")
    a.settle(still=1.2)
    a.shot("fetch-again")
    a.key("a")
    ok("a damaged download gets downloaded again", until(lambda: len(a.fetches()) == n + 1), a.calls())
    a.p.send_signal(signal.SIGTERM)
    ok("SIGTERM closes the app", a.ended() == 0, a.p.poll())
    ok("and stops the download first", until((T / "stopped").exists, 1))
    a.close()


def case_states():
    """Save states that Leaf 1.0 can't load, and saves that Keep adds"""
    a = App(size=SIZE[:-3] + "3\t7")
    a.key("a")
    a.shot("states")
    a.key("b")
    ok("Exit closes the app, to save first", a.ended() == 0 and not a.makes(), a.p.poll())
    a.close()
    a = App(size=SIZE[:-3] + "3\t4")
    a.key("a")
    a.shot("states-saturn")
    a.key("a")
    a.key("Right", "a")
    a.shot("erase-keep-adds")
    a.erase()
    ok("Next goes on", len(a.makes()) == 1 and "--copy" not in a.makes()[0], a.makes())
    a.close()


def case_goon():
    """An unfinished card for Keep goes on as one. And a card that is too small for that"""
    a = App(card="card\tcid-1-2\t127865454592\tSD128\tunfinished\t0\t1\t1", size=SIZE[:-3] + "3\t0")
    a.key("a")
    a.shot("go-on-choose")
    a.key("a")
    a.shot("go-on-keep")
    a.key("a")
    until(a.makes)
    ok("goes on with Keep", len(a.makes()) == 1 and "--copy" not in a.makes()[0], a.makes())
    a.close()
    a = App(card="card\tcid-1-2\t127865454592\tSD128\tunfinished\t0\t1\t0")
    a.key("a")
    a.key("a")
    a.shot("go-on-copy")
    a.key("a")
    until(a.makes)
    ok("goes on with Copy", len(a.makes()) == 1 and "--copy" in a.makes()[0], a.makes())
    a.close()
    a = App(card=FILES.replace("127865454592", "31914983424"), size=SIZE.replace("3700000000", "33700000000"))
    a.key("a")
    a.shot("too-small-for-keep")
    a.key("a")
    a.shot("too-much-for-keep")
    a.key("a")
    a.hold(3.4)
    ok("too small for either: nothing was made", not a.makes(), a.makes())
    a.close()


def case_device():
    """The device build waits in poll(), not in SDL: a card that comes and goes, and SIGTERM"""
    a = App()
    a.key("a")
    a.shot("device-list")
    a.key("Right", "Left") # a button used to use up the list's one refresh
    before = len(a.calls())
    a.card("none\tno-card")
    until(lambda: len(a.calls()) >= before + 3)
    ok("the list looks at the card on its own", len(a.calls()) >= before + 3, a.calls()[before:])
    a.shot("device-pulled")
    a.card(FILES)
    a.shot("device-back")
    a.p.send_signal(signal.SIGTERM)
    ok("SIGTERM closes the app", a.ended() == 0, a.p.poll())
    a.close()


def case_term():
    """Leaf ends the app while the engine works"""
    a = App()
    a.key("a")
    a.key("a")
    a.erase()
    a.say("step\tcopy", "progress\t430\t1930")
    a.p.send_signal(signal.SIGTERM)
    ok("SIGTERM closes the app", a.ended() == 0, a.p.poll())
    ok("and stops the engine first", until((T / "stopped").exists, 1))
    a.close()


if __name__ == "__main__":
    x = subprocess.Popen(["Xvfb", f":{NAME}", "-screen", "0", "960x720x24", "-fbdir", "/tmp"], stderr=subprocess.DEVNULL)
    until(lambda: os.path.exists(f"/tmp/.X11-unix/X{NAME}") and os.path.exists("/tmp/Xvfb_screen0"))
    for name in sys.argv[1:]:
        print(f"== {name}", flush=True)
        globals()["case_" + name]()
        err = (T / "err").read_text()
        ok("nothing on stderr", "Sanitizer" not in err and "runtime error" not in err, err)
    x.kill()
    print(f"{passed} passed, {failed} failed")
    sys.exit(failed > 0)
