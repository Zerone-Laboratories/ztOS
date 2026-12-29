#!/usr/bin/python3
"""A stand-in for Telegram: a list, and a message box that takes the cursor when
a chat is opened. Says its height in OUT/height-ID, what is typed in OUT/typed.
FLOOR=n: it refuses to be less than n high."""
import os, sys
import gi
gi.require_version("Gtk", "4.0")
from gi.repository import Gtk, GLib
GLib.set_prgname(sys.argv[1])	# (its app_id, with no session bus to register on)
OUT = "/tmp/out"


def start(app):
    win = Gtk.ApplicationWindow(application=app, decorated=False)
    box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL)
    box.append(Gtk.Label(label="TOP OF THE CHAT", height_request=40))
    chat = Gtk.Button(label="open a chat", height_request=120)
    room = Gtk.Label(label="messages", vexpand=True, height_request=int(os.environ.get("FLOOR", "0")))
    entry = Gtk.Entry(height_request=44)
    chat.connect("clicked", lambda *_: entry.grab_focus())
    entry.connect("changed", lambda e: open(f"{OUT}/typed", "w").write(e.get_text()))
    for w in (chat, room, entry):
        box.append(w)
    win.set_child(box)
    win.present()
    chat.grab_focus()
    GLib.timeout_add(100, lambda: open(f"{OUT}/height-{sys.argv[1]}", "w").write(str(win.get_height())) or True)


app = Gtk.Application(application_id=sys.argv[1])
app.connect("activate", start)
app.run([])
