# Lock screen integration spec: ztmetro.c and zrn-passcoded

This spec is for the agent that owns `ztmetro.c`. Nothing here has been applied yet. Line numbers are from ztmetro.c as of 21 Nov 2026 (22534 lines); search for the quoted code if the lines have moved.

## The rule that comes before everything

**The shell never blocks an unlock on the daemon.** The shell lets the owner in with a plain swipe, and logs `wlr_log(WLR_ERROR, "passcode: ... falling back to swipe")`, in each of these cases:

- `zrn-passcoded` is not running;
- the socket is missing, or the connection is refused;
- the daemon does not answer `status` within 700 ms (`PC_TIMEOUT_STATUS_MS`);
- the daemon answers with anything other than `ok`;
- a `verify` gets no reply within `PC_TIMEOUT_CHECK_MS` (15 s).

A passcode is required **only** when the most recent `status` said `enabled=1`, and that answer is less than 10 s old.

## 1. State (struct zt_server, near `bool lock_enabled;` around line 866)

```c
#include "passcoded/passcode-proto.h"
	/* zrn-passcoded */
	bool pc_required;		/* the last status said enabled=1 */
	uint32_t pc_status_ms;		/* when that status came */
	int pc_kind_pin;		/* 1 PIN (number pad), 0 password (keyboard) */
	int pc_length;			/* the PIN's length: as many dots */
	char pc_typed[72];		/* wiped (explicit_bzero) after every send */
	bool pc_pad;			/* the pad is up over the lock */
	int pc_fd;			/* a verify in flight, -1 none */
	struct wl_event_source *pc_watch;
	long pc_locked_until, pc_skew;	/* the daemon's wait and clock skew */
	int pc_failures;
	char pc_note[96];		/* "wrong PIN", "try again in 0:30" */
	float pc_flash;			/* the white bar on a wrong PIN, 1 to 0 */
```

Initialise `pc_fd = -1`.

## 2. Asking for the status

Call `pc_status_refresh(server)` at two moments:

- **when the lock goes up:** in `lock()` (line ~8409), after `server->locked = true;`;
- **when the screen turns on while locked:** in the screen-on path (line ~14544, `bool locking = ...`).

Use a **non-blocking** `SOCK_SEQPACKET` connection, registered with `wl_event_loop_add_fd`. Never use a blocking `pc_request` on the compositor thread. The reply handler parses `enabled`, `kind`, `length`, `failures`, `locked_until` and `now` with `pc_get`/`pc_get_long`, and sets `pc_required = enabled == 1`. A timer of 700 ms clears `pc_required` (falling back to swipe) if no reply has come by then.

The PIN length is known **before** the owner types, so the PIN is sent at its last digit, with no `ok` key, as Windows Phone did.

## 3. Where the unlock happens: ROLE_LOCK release (line ~16262)

The success branch is:

```c
if (dm_swiped || (!retro_on(server) && !cancelled && p->py - p->py0 < -server->height / 5.0)) {
	server->locked = false;
	...
```

Change it to:

```c
if (... the same swipe test ...) {
	if (pc_needed(server)) {		/* required, status fresh, daemon answered */
		pc_pad_open(server);		/* the lock rises and the pad comes up: below */
		break;
	}
	server->locked = false;			/* unchanged: the swipe unlock */
	...
```

`pc_needed()` returns `server->pc_required && now_ms() - server->pc_status_ms < 10000`.

**Factor the existing unlock body** (from `server->locked = false;` through `wlr_log(WLR_INFO, "unlocked");`) into a function `lock_open(server)`. The swipe path and a right passcode both call it. **This is the only place that sets `locked = false`** (it was the only one at the time of writing). Check for any other unlock path, such as ztmetro.ctl commands or devtest hooks, and route it through `pc_needed()` too. **Exception:** an incoming call keeps its current behaviour (`call_over_lock`). The call screen may cover the lock, but answering a call must never unlock the phone.

## 4. The passcode screen (Windows Phone 8.1)

Built to match the owner's reference (an HTC 8X on WP 8.1, `enter your password`) and a Lumia
on WP 8.1 (youtube ml1r27HPnLs, 0:41–0:42 the unlock, 1:01–1:10 typing and a wrong PIN). Revised
23 Nov 2026; the first version (a pad drawn over the lock, boxes for the digits) is gone.

- **Motion: the lock lifts off its passcode screen, one sheet.** The passcode screen lies under
  the lock. The swipe lifts the lock with the finger as it always does; the panel (bar, keypad,
  button) rides up on the lock's bottom edge until its top reaches its place, then stops, and the
  lock goes on up and off the top (`lock_y` to `-height`, 200 ms, the unlock's own ease). The
  photo above the panel stays still, the lock's status row over it. Let go short of the
  threshold and the lock drops back, pushing the panel down before it. Back (nav bar or key) or a
  swipe down on the screen brings the lock down the same way (220 ms). Nothing under the lock
  (Start, an app) is drawn while the screen shows (`pc_sheet_shown`, `lock_covers`).
- **Layout, from the bottom up** (parts of the screen width W, measured on the HTC 8X, 213 px across):
  the nav bar (black in dark, its own buttons); the panel, `#424949`, ending on the nav bar:
  1. a bar 0.1784 W tall, `enter your password` centred in white Segoe UI Semibold, sized to be
     0.568 W wide;
  2. directly under it a 3×4 keypad edge to edge: keys 0.163 W tall, gaps 0.013 W both ways (the
     panel shows through), keys `#A4AFB1`, white Segoe UI digits 0.0657 W tall, the last row
     blank, 0, backspace (an outlined key glyph with an x, 0.0986 W wide);
  3. 0.028 W under the keys, `emergency call`: a white outline box at x 0.0516 W, 0.4366 W wide,
     0.108 W tall, Semibold text 0.326 W wide; 0.0376 W of panel under it.
  On the S9 (360 × 740 points, nav bar 40) the panel is 376 points tall and rests at y 324; the
  photo is 0–324 (the lock wallpaper without the lock's shades; the lock's accent fade without one).
- **Typing.** A key turns the accent colour on press, not on release, with `ui_sound(UIS_KEY)` and
  `HAP_TAP`. The bar shows a white dot per digit, centred, in place of the label. There is no `ok`:
  the PIN goes at its last digit (`pc_length` from `status`). The dots stay while the daemon checks;
  the keys go dim (40 % of the way to the key colour, digits at half) until the answer.
- **Wrong PIN.** The bar turns white with grey text (`incorrect password`; at 3–4 failures
  `incorrect. N more tries before a wait`) for 1 s, then fades back in 150 ms; typing again clears it
  at once. `HAP_HEAVY`. A wait holds the white bar with `try again in M:SS`, counting down, the keys
  dim; `emergency call` stays live.
- **Draw it on the GPU** (`layer_draw`): four layers drawn once per change, ahead of the swipe
  (`pc_prepare` from `draw_lock`, the status reply and the touch-down): the photo
  (`pc_back_layer`), the bar (`pc_box_layer`), the white bar (`pc_note_layer`, drawn at `pc_flash`)
  and the keys with the button (`pc_layer`). `pc_sheet_render` places them each frame.
- **Under DotMatrix** (`retro_on`) none of this is drawn; that style's lock is unchanged.

## 5. The verify call flow

1. Send `verify\npass=<typed>` with `pc_build` on a non-blocking socket, then immediately `explicit_bzero(pc_typed)`. The bar keeps the dots (`pc_dots`, a count only). Disable the pad until the reply comes. While the check runs, send a `zrnperfd` tickle (`/run/zrnperfd.ctl`) so Argon2 does not run on screen-off clock caps (0.5 s with the boost against more than 2 s without).
2. On the reply `ok`: call `lock_open(server)`, which runs the normal unlock animation and sound.
3. On `error code=wrong`: the white bar (section 4), the `HAP_HEAVY` haptic, the dots cleared. Set `pc_note`:
   - `incorrect password`;
   - or, once `failures` ≥ 3, `incorrect. N more tries before a wait`.
4. On `error code=locked` (or a `wrong` reply that carries a future `locked_until`): disable the pad (keys dimmed to 40 %). Show `try again in M:SS`, counting down on a 1 s timer from `locked_until - (now + skew)`. **Emergency call stays live.** When the wait ends, re-enable the pad.
5. **Fallbacks** (the rule at the top):
   - On `error code=not-set` (the passcode was turned off meanwhile), or a connection failure, or no reply within 15 s: log the error and call `lock_open(server)`. The owner is never trapped.
   - On a timeout, close the fd so a late reply is ignored.

## 6. Emergency call

The `emergency call` button runs the same command the shell already uses for the call screen:

```c
run_detached("/bin/sh", "-c", "exec env ZTMETRO_NO_ENTRANCE=1 ztphone --emergency", NULL);
```

ztphone would need a `--emergency` mode: a dial pad that allows only emergency numbers (112, 911, 119 and the SIM's ECC list from the modem). That mode is a ztphone task. Until it exists, open `ztphone --call-screen`'s dialer.

Set `call_over_lock = true` so the dialer may cover the lock. **The lock stays locked** underneath the dialer, and closing the dialer returns to the pad.

## 7. Other paths to check

- **Notifications on the lock:** with a passcode set, a tap on a notification opens the pad first. The notification opens only after a right passcode.
- **The shade over the lock:** quick toggles stay usable (as on Windows Phone). Settings and apps launched from it need the passcode.
- **The double-tap wake and the camera shortcut** (if any) must not bypass the pad.
- **`lock_enabled = false`** (the developer setting "Lock screen on wake" off): there is then no lock at all, so the passcode cannot apply. Settings could warn about this when the passcode is on.
- **After an unlock,** keep no secret in memory (`explicit_bzero`). Log only `passcode ok`, `passcode wrong (n)` and `passcode fallback: reason`, never the digits.

## 8. Testing

- **Looking at the screen on the phone without the owner's PIN:** `echo "pctest on" > $XDG_RUNTIME_DIR/ztmetro.ctl`
  while locked, then swipe up (`down`/`move`/`up` on the same pipe). What is typed is judged in the
  shell against the test PIN `1234` and never sent to the daemon, so no try of the owner's is
  counted; five wrong wait 30 s. The test PIN opens the lock only when no passcode is set; with one
  set it only closes the screen. The test ends at the first real finger on the glass (the owner's
  PIN is then checked by the daemon again), at the unlock, at `pctest off`, or after 5 minutes.
  `state` on the pipe logs `locked`, `passcode screen`, `lock_y` and `pctest`.

- Test with a test daemon, never the owner's:
  - start it with `zrn-passcoded --dir /run/zrn-pc-test/state --socket /run/zrn-pc-test/sock --allow-exe <test ztmetro path>`;
  - start the test ztmetro with `ZRN_PASSCODE_SOCKET=/run/zrn-pc-test/sock` (`passcode-proto.h` reads it).
- Cases to cover:
  - the daemon is stopped (swipe works, error logged);
  - the daemon is hung (`kill -STOP`: swipe after 700 ms);
  - a wrong PIN 6 times (wait shown, emergency call works);
  - the daemon restarted during a wait (the wait is still shown);
  - `zrn-passcode recover` while locked (the next status allows the swipe).
