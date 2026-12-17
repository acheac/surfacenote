#!/bin/bash
# Drives the real app with real X11 input events (XTest via xdotool) and checks the saved note.
out=${1:-/tmp/xin}; bin=${2:-build/surfacenote}
rm -rf "$out"; mkdir -p "$out"
export XDG_DATA_HOME=$out/data XDG_CONFIG_HOME=$out/config XDG_RUNTIME_DIR=/tmp/xdg-x$$ LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_A11Y=none
mkdir -p $XDG_RUNTIME_DIR; chmod 700 $XDG_RUNTIME_DIR
Xvfb :98 -screen 0 1400x900x24 -nolisten tcp >/dev/null 2>&1 & XPID=$!
sleep 1
export DISPLAY=:98 GDK_BACKEND=x11
dbus-run-session -- "$bin" > "$out/app.log" 2>&1 & APP=$!
sleep 5
WID=$(xdotool search --name '^SurfaceNote$' | head -1)
echo "window: $WID $(xdotool getwindowgeometry $WID | tr '\n' ' ')"
xdotool mousemove 1127 727 click 1          # FAB: new note
sleep 2
stroke() { # x0 y0 dx dy steps
  xdotool mousemove $1 $2 mousedown 1
  for i in $(seq 1 $5); do xdotool mousemove $(( $1 + i * $3 )) $(( $2 + (i % 8) * $4 )); done
  xdotool mouseup 1
}
stroke 150 300 12 3 60
stroke 150 380 12 3 60
stroke 150 460 12 3 60
sleep 1
import -window root "$out/1_drawn.png"
xdotool mousemove 322 69 click 1            # eraser tool
sleep 0.5
xdotool mousemove 500 260 mousedown 1
for i in $(seq 1 40); do xdotool mousemove 500 $((260 + i * 6)); done
xdotool mouseup 1
sleep 0.5
xdotool key ctrl+z; sleep 0.3; xdotool key ctrl+shift+z; sleep 0.3
xdotool mousemove 277 69 click 1            # back to pen
xdotool mousemove 150 560 mousedown 1 mousemove 400 560 mousemove 700 600 mouseup 1
sleep 0.5
xdotool key ctrl+s
sleep 1
import -window root "$out/2_erased.png"
kill $APP; sleep 1; kill $XPID 2>/dev/null
for f in $out/data/surfacenote/notes/*.snote; do "$bin" --dump "$f"; done
grep -iE "critical|warning" "$out/app.log" | sort | uniq -c | head
