#!/usr/bin/env bash
# The SDL window on a real X server (SPDX-License-Identifier: GPL-3.0-or-later).
#   window_real.sh TEST_WINDOW_REAL
# Starts a private X server (Xvfb, Xephyr, or a rootful Xwayland nested in the running Wayland session), runs `test_window_real x11 --input` on it and sends
# real key and mouse events with xdotool, then grabs the window with ImageMagick `import` and checks its colours (top screen red, bottom blue).
# Skipped (exit 77) without an X server of those kinds; the capture and the input are skipped without xdotool / import + python3.
set -u
bin="$1"
dir="$(mktemp -d /tmp/window-real.XXXXXX)"
srv=""
cleanup() { [ -n "$srv" ] && kill "$srv" 2>/dev/null; wait 2>/dev/null; rm -rf "$dir"; }
trap cleanup EXIT
disp=":$((90 + $$ % 100))"
if command -v Xvfb >/dev/null; then Xvfb "$disp" -screen 0 1280x1024x24 >"$dir/x.log" 2>&1 & srv=$!
elif command -v Xephyr >/dev/null && [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then Xephyr "$disp" -screen 1280x1024 >"$dir/x.log" 2>&1 & srv=$!
elif command -v Xwayland >/dev/null && [ -n "${WAYLAND_DISPLAY:-}" ]; then Xwayland "$disp" -geometry 1280x1024 -noreset >"$dir/x.log" 2>&1 & srv=$!
else echo "window_real: no Xvfb, Xephyr or nested Xwayland: skipped"; exit 77; fi
for _ in $(seq 100); do [ -e "/tmp/.X11-unix/X${disp#:}" ] && break; sleep 0.1; done
[ -e "/tmp/.X11-unix/X${disp#:}" ] || { echo "window_real: the X server did not start"; cat "$dir/x.log"; exit 1; }
sleep 0.5
export DISPLAY="$disp" SDL_AUDIODRIVER=dummy
unset WAYLAND_DISPLAY
mode=""; command -v xdotool >/dev/null && mode="--input"
"$bin" x11 $mode >"$dir/out.log" 2>"$dir/err.log" & pid=$!
if [ -n "$mode" ]; then
  for _ in $(seq 100); do grep -q SHOWN "$dir/out.log" && break; sleep 0.1; done
  wid=$(xdotool search --name window-real | head -1)
  [ -n "$wid" ] || { echo "window_real: no window found"; cat "$dir/out.log" "$dir/err.log"; kill $pid; exit 1; }
  if command -v import >/dev/null && command -v python3 >/dev/null; then
    import -window "$wid" -depth 8 rgb:"$dir/w.rgb"
    python3 - "$dir/w.rgb" <<'PY' || { kill $pid; exit 1; }
import sys
px = open(sys.argv[1], 'rb').read()
w, h = 400, 480
assert len(px) == w * h * 3, len(px)
def at(x, y): i = (y * w + x) * 3; return tuple(px[i:i + 3])
print("capture", w, h, "top", at(200, 100), "bottom", at(200, 360))
assert at(200, 100) == (255, 0, 0) and at(200, 360) == (0, 0, 255)
PY
  fi
  xdotool windowfocus "$wid" 2>/dev/null
  xdotool mousemove --window "$wid" 50 260
  sleep 0.2
  xdotool keydown Return; sleep 0.2; xdotool mousedown 1; sleep 0.3; xdotool keyup Return; xdotool mouseup 1
fi
wait $pid; rc=$?
cat "$dir/out.log" "$dir/err.log"
exit $rc
