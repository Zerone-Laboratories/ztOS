"""Runs inside box.sh's box (APPS="ztfiles chat-app.py"): the Files app
on a home folder of its own, and Files as the chooser of another app."""
import os, shutil, subprocess, sys, time
OUT, HOME = "/tmp/out", "/tmp/home"
os.makedirs(f"{HOME}/.config/ztmetro", exist_ok=True)
open(f"{HOME}/.config/ztmetro/config", "w").write("lock = off\ntheme = dark\n")
for d in ("Downloads", "Pictures", "Documents/work"):
    os.makedirs(f"{HOME}/{d}")
open(f"{HOME}/notes.txt", "w").write("hello")
open(f"{HOME}/.secret", "w").write("x")
for i in range(700):
    open(f"{HOME}/Downloads/file {i:03}.txt", "w").write("x" * i)
bus = subprocess.Popen(["dbus-daemon", "--session", "--nofork", "--print-address=1"], stdout=subprocess.PIPE, text=True)
env = {**os.environ, "DBUS_SESSION_BUS_ADDRESS": bus.stdout.readline().strip(), "GSK_RENDERER": "cairo", "GTK_A11Y": "none"}
log = open(f"{OUT}/log", "wb")
p = subprocess.Popen([f"{OUT}/ztmetro"], stdout=log, stderr=log, env=env)
bad = 0


def tell(*lines):
    for line in lines:
        with open("/tmp/run/ztmetro.ctl", "w") as f:
            f.write(line + "\n")
        time.sleep(.05)


def check(what, good):
    global bad
    print("PASS" if good else "FAIL", what, flush=True)
    bad |= not good


def picture(name):
    if not os.environ.get("LOOK"):
        return
    tell("screenshot"); time.sleep(1.1)
    d = f"{HOME}/Pictures/Screenshots"
    shutil.move(max((f"{d}/{f}" for f in os.listdir(d)), key=os.path.getmtime), f"{OUT}/{name}.png")
    shutil.rmtree(d)


def tap(x, y, wait=1.0):
    tell(f"tap {x} {y}"); time.sleep(wait)


ROW = lambda n, top=246: top + 58 * n + 22
def hold(n, top=246):
    tell(f"down 1 180 {ROW(n, top)}"); time.sleep(.8); tell("up 1"); time.sleep(.5)
def item(n, count, i, top=246):	# the i'th line of the menu under row n
    tap(100, min(top + 58 * n + 50, 692 - 50 * count - 16) + 33 + 50 * i, 1.2)


text = lambda: open(f"{OUT}/log", errors="replace").read()
shown = lambda: [l.split("'")[1] if "'" in l else "Start" for l in text().split("\n") if "] showing " in l][-1]
has = lambda path: os.path.lexists(f"{HOME}/{path}")
for _ in range(100):
    if os.path.exists("/tmp/run/ztmetro.ctl"): break
    time.sleep(.1)
time.sleep(8)
tell("down 1 180 600"); [tell(f"move 1 180 {y}") for y in range(560, 100, -60)]; tell("up 1"); time.sleep(1.3)
tell("launch ztfiles"); time.sleep(2.2)
hold(3); picture("menu"); item(3, 7, 3)			# notes.txt: copy
tap(180, ROW(0, 339)); picture("put")				# into Documents
tap(90, 200, 1.2); picture("copied")
check("copy, and put elsewhere", has("Documents/notes.txt") and has("notes.txt"))
tell("nav back"); time.sleep(1.2)
hold(3); item(3, 7, 1)						# notes.txt: rename
tap(108, 616, .4); picture("rename"); tap(331, 670, 1.4)
check("rename", has("notes.txtx") and not has("notes.txt"))
hold(0); item(0, 6, 4); picture("deleted")			# Documents: delete
check("delete: into the trash", not has("Documents") and has(".local/share/Trash/files/Documents/work"))
tap(253, 180); picture("places")				# places
os.system(f"ls {HOME} > {OUT}/listing")
tell("nav back"); time.sleep(1)
tell("nav start"); time.sleep(1)
subprocess.run(["pkill", "-x", "ztfiles"]); time.sleep(1)
tell(f"launch ztfiles {HOME}/.local/share/Trash/files"); time.sleep(2)
picture("trash"); hold(0); item(0, 2, 0)			# put back
check("put back from the trash", has("Documents/notes.txt") and not has(".local/share/Trash/info/Documents.trashinfo"))
subprocess.run(["pkill", "-x", "ztfiles"]); time.sleep(1)
tell(f"launch ztfiles {HOME}/Downloads"); time.sleep(2.2)
hold(0); item(0, 7, 0); tap(180, ROW(1, 268), .5); tap(180, ROW(2, 268), .5); picture("select")
tap(330, 180, 1.4); picture("three")				# delete
check("three at once", sum(1 for i in range(3) if not has(f"Downloads/file {i:03}.txt")) == 3 and has("Downloads/file 003.txt"))
subprocess.run(["pkill", "-x", "ztfiles"]); time.sleep(1)

# another app asks for a file
tell("launch python3 /tmp/out/bin/chat-app.py org.asker.app"); time.sleep(3)
tell("launch true")
portal = subprocess.Popen(["ztfiles", "--portal"], env={**env, "WAYLAND_DISPLAY": next(f for f in os.listdir("/tmp/run") if f.startswith("wayland-") and "." not in f)})
time.sleep(1)


ASK = """
import sys
from gi.repository import Gio, GLib
options = GLib.Variant.parse(GLib.VariantType("a{sv}"), sys.argv[2], None, None)
args = GLib.Variant.new_tuple(GLib.Variant("o", "/org/freedesktop/portal/desktop/request/x/y"), GLib.Variant("s", "org.asker.app"),
    GLib.Variant("s", ""), GLib.Variant("s", "Send a file"), options)
print(Gio.bus_get_sync(Gio.BusType.SESSION).call_sync("org.freedesktop.impl.portal.desktop.ztos", "/org/freedesktop/portal/desktop",
    "org.freedesktop.impl.portal.FileChooser", sys.argv[1], args, None, 0, 60000).print_(True))
"""


def ask(method, options):	# (not gdbus call: it sends b'...' as rubbish)
    return subprocess.Popen(["python3", "-c", ASK, method, options], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


a = ask("OpenFile", "{'filters': <[('Text', [(uint32 0, '*.txt')])]>}"); time.sleep(2.5); picture("choose")
check("the chooser opens", shown() == "ztfiles-pick")
tap(180, ROW(1, 302)); picture("choose2")			# Downloads: one tap
tap(180, ROW(0, 302)); time.sleep(1)
said = a.communicate(timeout=20)[0]
check("one tap a folder, one a file: " + said.strip()[:90], "uint32 0" in said and "Downloads/file%20003.txt" in said)
check(f"and back to the app that asked ({shown()})", shown() == "org.asker.app")
a = ask("OpenFile", "{}"); time.sleep(2); tell("nav back"); said = a.communicate(timeout=20)[0]
check("put away: nothing chosen", "uint32 1" in said)
a = ask("SaveFile", "{'current_name': <'new.txt'>, 'current_folder': <b'/tmp/home/Pictures'>}"); time.sleep(2.2); picture("save")
tap(180, 266, 1.5); said = a.communicate(timeout=20)[0]
check("save: " + said.strip()[:80], "Pictures/new.txt" in said and "uint32 0" in said)
check("still running", p.poll() is None)
for q in (p, portal, bus):
    q.terminate()
sys.exit(bad)
