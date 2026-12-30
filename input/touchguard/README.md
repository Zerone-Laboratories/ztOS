# zrn-touchguard

Filters ghost touches from a faulty touchscreen. It grabs the touchscreen
(found by name, default "Wacom Multitouch sensor Finger"; the pen is a separate
device and is never touched), creates a uinput clone named
"<name> (zrn-touchguard)" and forwards every frame minus the ghost contacts.
If the daemon dies the grab is released and the raw device works again.

## Rules

The panel reports only positions (no size or pressure), so each contact is
judged from how it moves and where it lands. Every contact is **held, not
dropped**: it goes out, from its start point, as soon as it is judged a finger,
at most `hold-ms` (50 ms) after it touched down. Ghosts never go out.

- **Moves like a finger**: a held contact that moves `move-mm` (0.5 mm) is a
  finger at once. One that lasts `hold-ms` is a finger unless something below
  marks it suspect. A still finger is normal: taps on this panel are often
  60-130 ms without a single coordinate change, long presses a second or more.
- **Stuck**: not one coordinate change for `stuck-ms` (4 s) is no finger. The
  contact is cut and its spot learnt. A cut contact that moves `release-mm`
  (3 mm) comes back.
- **Ghost spot**: the panel's stuck ghosts come back to the same spot, to
  0.1 mm, again and again. A spot is learnt from a stuck contact, or from
  `repeat-n` (4) motionless touch-downs within `repeat-mm` (0.5 mm) in
  `window-s` (60 s). Contacts starting within `spot-mm` (1.5 mm) of a learnt
  spot must move `release-mm` (3 mm) to count. A spot is forgotten
  `spot-hold-s` (300 s) after its last ghost; at most 32 spots, so the guard
  can never make more than a few square millimetres hard to use.
- **Edge**: a contact starting within `edge-mm` (1.5 mm) of the border (where
  the stuck ghosts sit) must change position twice or move 0.5 mm; edge swipes
  do that at once.
- **Split blink**: a motionless contact gone within `tap-ms` (25 ms) is held
  `merge-ms` (30 ms) more. If a contact lands within `merge-mm` (2 mm) in that
  time, it was the first half of that finger's touch-down and is dropped;
  otherwise it was a quick tap and goes out as one.
- **Ghost line**: `line-n` (3) or more contacts starting in one frame along a
  row or column (`line-mm` 3 mm across, `line-gap-mm` 8 mm apart) are suspect.
  A pair alone never is: two fingers often land in line.
- **Jump**: a held contact stepping more than `jump-mm` (40 mm) in one frame
  is a ghost.

No rule masks a band or a large area: a region of this panel can really go
dead, and the guard must never be what makes one dead.

## Replay

    zrn-touchguard --replay raw.bin

runs the same classifier over a raw dump of the device (a byte copy of the
evdev node, e.g. `cat /dev/input/eventN > raw.bin`) and prints one line per
contact: verdict, reason, duration, start (mm), movement, coordinate changes,
longest still gap, and how late it went out. No devices are opened. Used to
tune the rules on the owner's recordings of 28 Nov 2026: 326 contacts, every
touch the shell logged (nav buttons, divider taps, launches, long press) passed;
the 16 blocked were all the stuck ghost at (204.2,163.8) mm.

## Use

    make && sudo make install PREFIX=/usr/local
    sudo zrn-touchguard --dry-run --verbose     # log only, no grab
    sudo systemctl enable --now zrn-touchguard
    sudo pkill -USR1 zrn-touchguard             # stats to the journal

Options are `--name value` / `--name=value` or `name = value` lines in
`/etc/zrn-touchguard.conf`; `--help` lists them.
