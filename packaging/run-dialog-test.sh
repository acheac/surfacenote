#!/bin/bash
# Drives the dialogs (new folder, import PDF file chooser, rename, empty recycle bin, custom colour)
# with real X11 input events and checks the results on disk.
out=${1:-/tmp/dlg}; bin=${2:-build/surfacenote}
rm -rf "$out"; mkdir -p "$out"
export XDG_DATA_HOME=$out/data XDG_CONFIG_HOME=$out/config XDG_RUNTIME_DIR=/tmp/xdg-d$$ LANG=C.UTF-8 NO_AT_BRIDGE=1 GTK_A11Y=none
mkdir -p $XDG_RUNTIME_DIR; chmod 700 $XDG_RUNTIME_DIR
NOTES=$out/data/surfacenote/notes
fails=0
check() { if eval "$2"; then echo "PASS $1"; else echo "FAIL $1"; fails=$((fails + 1)); fi; }
shot() { import -window root "$out/$1.png"; }

# a small one-page PDF to import
python3 - "$out/sample.pdf" <<'EOF'
import sys
objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 400] /Contents 4 0 R >>"]
s = b"0.2 0.4 0.9 rg 40 60 220 280 re f"
objs.append(b"<< /Length %d >>\nstream\n" % len(s) + s + b"\nendstream")
pdf, offs = b"%PDF-1.4\n", []
for i, o in enumerate(objs):
    offs.append(len(pdf)); pdf += b"%d 0 obj\n" % (i + 1) + o + b"\nendobj\n"
x = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % o for o in offs)
pdf += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
open(sys.argv[1], "wb").write(pdf)
EOF

Xvfb :97 -screen 0 1400x900x24 -nolisten tcp >/dev/null 2>&1 & XPID=$!
sleep 1
export DISPLAY=:97 GDK_BACKEND=x11
dbus-run-session -- "$bin" > "$out/app.log" 2>&1 & APP=$!
sleep 5
shot 00_start

# 1. new folder dialog (sidebar button)
xdotool mousemove 77 773 click 1; sleep 1.5
shot 01_folder_dialog
xdotool type --delay 40 "Work"; xdotool key Return; sleep 1
shot 02_folder_created
check "new-folder dialog created folder 'Work'" "grep -q 'Work' $out/config/surfacenote/settings.ini"

# 2. import PDF through the menu and the file chooser
xdotool mousemove 1058 28 click 1; sleep 1
shot 03_menu
xdotool key Return; sleep 2                  # first item: 导入 PDF…
shot 04_file_chooser
xdotool key ctrl+l; sleep 0.5
xdotool type --delay 0 "$out/sample.pdf"; sleep 0.5; xdotool key Return; sleep 3
shot 05_imported
check "file chooser imported the PDF as a note" "[ \$(ls $NOTES/*.pdf 2>/dev/null | wc -l) -eq 1 ]"

# 3. custom colour dialog from the pen popover
xdotool mousemove 281 81 click 1; sleep 1    # pen tool is active: opens its popover
shot 06_pen_popover
xdotool mousemove 445 510 click 1; sleep 2   # 自定义颜色 (last colour segment)
shot 07_color_dialog
xdotool mousemove 241 93 click 1; sleep 0.5  # a red swatch (#e01b24)
xdotool mousemove 437 286 click 1; sleep 1   # Select
shot 08_color_chosen
xdotool mousemove 1058 28 click 1; sleep 1      # editor menu
xdotool key Return; sleep 2                       # first item: 导出为 PDF…
shot 08b_save_dialog
xdotool key ctrl+a; xdotool type --delay 0 "$out/exported.pdf"; xdotool key Return; sleep 2
check "save dialog exported a PDF" "head -c 5 $out/exported.pdf 2>/dev/null | grep -q '%PDF'"
xdotool mousemove 28 28 click 1; sleep 2     # back to the library (saves settings)
shot 09_library
check "colour dialog set the pen colour" "grep -qi 'fountain-color=FFE01B24' $out/config/surfacenote/settings.ini"

# 4. rename through the card menu
xdotool mousemove 374 258 click 3; sleep 1
shot 10_card_menu
xdotool mousemove 350 325 click 1; sleep 1.5  # 重命名…
shot 11_rename_dialog
xdotool key ctrl+a; xdotool type --delay 40 "Renamed"; xdotool key Return; sleep 1
check "rename dialog renamed the note" "\"$bin\" --dump $NOTES/*.snote | grep -q 'title=Renamed '"

# 5. move to folder (drop-down inside the dialog)
xdotool mousemove 374 258 click 3; sleep 1
xdotool mousemove 370 389 click 1; sleep 1.5  # 移动到文件夹…
shot 12_move_dialog
xdotool mousemove 103 59 click 1; sleep 1      # open the drop-down
shot 13_dropdown
xdotool mousemove 65 144 click 1; sleep 0.5    # "Work"
xdotool mousemove 104 124 click 1; sleep 1     # 移动 (dialog shrinks once "Work" is chosen)
shot 14_moved
check "move dialog put the note into folder 'Work'" "grep -aq 'Work' $NOTES/*.snote"

# 6. recycle bin: trash the note, then empty the bin through the confirmation dialog
xdotool mousemove 374 258 click 3; sleep 1
xdotool mousemove 357 453 click 1; sleep 1     # 移到回收站
xdotool mousemove 70 232 click 1; sleep 1      # sidebar: 回收站
shot 15_trash_view
xdotool mousemove 945 28 click 1; sleep 1.5     # 清空回收站
shot 16_confirm_dialog
xdotool key Escape; sleep 1                       # cancel keeps the note
check "cancelling the confirmation keeps the note" "ls $NOTES/*.snote >/dev/null 2>&1"
xdotool mousemove 945 28 click 1; sleep 1.5
xdotool mousemove 141 114 click 1; sleep 1         # 永久删除
shot 17_emptied
check "confirming permanently deletes the note and its PDF" "! ls $NOTES/*.snote $NOTES/*.pdf >/dev/null 2>&1"

kill $APP 2>/dev/null; sleep 1; kill $XPID 2>/dev/null
for f in $NOTES/*.snote; do [ -f "$f" ] && "$bin" --dump "$f"; done
grep -iE "critical|warning" "$out/app.log" | sort | uniq -c | head
echo "DIALOG TESTS: $fails failed"
exit $fails
