# Desktop input diagnostic: the 60-second routine

Problem: with fast mouse movement the pointer leaves the game window, and capture/release around the
weapon wheel, console, menu and workspace switches is unreliable. This step changes no behaviour; it only
logs (`in_debug_capture`, default 0) and gives you two launchers that differ in one thing, the SDL video
backend.

## Run

    cd ~/code/Quakespasm-VR-mon-input
    tests/try-input-x11.sh         # XWayland (what your client uses today)
    tests/try-input-wayland.sh     # native Wayland

Each starts a private server on port 26020 (never 26000), joins it, and turns the log on. Leave with
`quit` in the console; the launcher stops its server and prints the log path and a four-number summary.
Logs are in `/tmp/utw-input-try/<time>-<backend>/client.log`.

For the fullscreen pass: `TRY_ARGS="+vid_fullscreen 1" tests/try-input-x11.sh` (same for wayland).

## The routine, once per launcher (about a minute)

Do this three times in a row, without restarting:

1. Spin the mouse fast, hard flicks left/right and up/down, 5 seconds. Does the pointer ever leave the window
   (does the view stop turning, or can you see the pointer on another monitor/window)?
2. Hold the weapon-wheel key, flick the mouse fast in a circle, release. Did the wheel select what you
   pointed at? Did it keep tracking or freeze? Did looking resume with the mouse locked after release?
3. Open the console (`` ` ``), close it. Does the look resume without a click?
4. Open and close the main menu (Esc) the same way.
5. Switch niri workspace away and back (or alt-tab to another window and back). Does looking resume
   without clicking the window?

Note which numbered step failed and on which pass (1st/2nd/3rd). If it went wrong, say so with the time on
the clock; the log has timestamps (seconds since game start, not wall time), so also note roughly how many
seconds into the run.

Then once more in fullscreen (`TRY_ARGS` above), only steps 1, 2 and 5.

## What to send back

- Both `client.log` files (paths are printed when the game ends).
- One line per launcher: "x11: pointer escaped in steps ..., wheel ..., workspace ..." or "x11: clean".
- Whether it was windowed or fullscreen.

## How to read the log (for the coordinator)

All lines start `[incap <sec>]`.
- `drv=x11` or `drv=wayland` on every state line is the SDL backend actually in use.
- `rel(want=1 sdl=0)` or a `STATE-CHANGE (want!=sdl relative mode)` line: the engine asked for relative mode and
  SDL does not report it. That is the capture failing silently.
- `SDL event: WINDOW_MOUSE_LEAVE` while `rel(sdl=1)` and `dest=game`: the pointer left although relative mode
  is on. While `wheel=1`: the wheel's free pointer left the window (the wheel turns relative mode off).
- `motion 1s:` lines: events, summed and largest delta, pointer position range and how many positions were
  outside the window.
- `WHEEL OPEN/CLOSE` lines, `FOCUS gained/lost (before|after)` and `IN_Activate`/`IN_Deactivate` lines give the order
  of transitions with the SDL result after each.
- `key down ... key_dest=N` lines (level 2): 0 game, 1 console, 2 message, 3 menu. Typed console text is logged at this level (the log is local, in /tmp).
