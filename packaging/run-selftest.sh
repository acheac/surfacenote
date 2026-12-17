#!/bin/bash
# Runs the end-to-end GUI self test inside the build container.
# usage: run-selftest.sh x11|wayland|x11-hidpi OUTDIR [binary]
mode=$1; out=$2; bin=${3:-build/surfacenote}
export XDG_RUNTIME_DIR=/tmp/xdg-$$; mkdir -p $XDG_RUNTIME_DIR; chmod 700 $XDG_RUNTIME_DIR
export LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_A11Y=none
rm -rf "$out"; mkdir -p "$out"
case $mode in
  x11|x11-hidpi)
    Xvfb :99 -screen 0 1280x860x24 -nolisten tcp >/dev/null 2>&1 & XPID=$!
    sleep 1
    export DISPLAY=:99 GDK_BACKEND=x11 SN_REAL_SHOT=1
    [ $mode = x11-hidpi ] && export GDK_SCALE=2
    ;;
  wayland)
    weston --backend=$(weston --version | grep -q "weston 9" && echo headless-backend.so || echo headless) --width=1800 --height=1200 --socket=wl-sn --idle-time=0 >"$out/weston.log" 2>&1 & XPID=$!
    sleep 2
    export WAYLAND_DISPLAY=wl-sn GDK_BACKEND=wayland
    ;;
esac
timeout 300 dbus-run-session -- "$bin" --selftest "$out" > "$out/stdout.log" 2>&1
rc=$?
kill $XPID 2>/dev/null
echo "exit code: $rc"
grep -E "FAIL|RESULT|INFO" "$out/stdout.log"
grep -iE "critical|warning" "$out/stdout.log" | sort | uniq -c | head -20
exit $rc
