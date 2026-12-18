# SurfaceNote

[中文](README.md) | **English**

A handwriting note-taking app for **Linux tablets**, built for the **Microsoft Surface Go running Ubuntu 22.04 LTS** (24.04 works too). It is modelled on the way Samsung Notes works, and its main goal is **pen input with the lowest possible latency and natural-looking ink**.

If you are looking for a **Samsung Notes or OneNote-style handwriting app on Linux**, for a Surface Go, Surface Pro or any other pen tablet running Ubuntu or GNOME, this is it. It is written in C with GTK 4 and libadwaita.

---

## 1. Install (one minute)

1. On the Surface Go, open the **[latest release page](https://github.com/acheac/surfacenote/releases/latest)** and download `surfacenote_1.0.4_amd64.deb`. It goes into your Downloads folder.
2. In Downloads, right-click an empty area, choose "Open in Terminal" and run:

   ```bash
   sudo apt install ./surfacenote_1.0.4_amd64.deb
   ```

   Enter your password. `apt` installs any missing system libraries (a stock Ubuntu 22.04 or 24.04 desktop already has them).
3. Open **"SurfaceNote"** from the app grid.

To uninstall, run `sudo apt remove surfacenote`. Your notes are kept.

---

## 2. Features, compared with Samsung Notes

| Samsung Notes feature | SurfaceNote | Notes |
|---|---|---|
| Pressure-sensitive pens | ✅ | Ballpoint, fountain pen, pencil, brush, calligraphy pen and highlighter. Size and colour are remembered per pen. Pressure sensitivity is adjustable. |
| Colour palette, custom colours, recent colours | ✅ | 24-colour palette plus any custom colour. The toolbar shows the 6 most recent colours. |
| Eraser (partial or whole stroke) | ✅ | Flipping the Surface pen to its eraser end switches to the eraser automatically. Holding the pen's side button also erases; it can be set to lasso instead. |
| Lasso selection | ✅ | Move, resize by the corners, delete, cut, copy, paste, duplicate and recolour. |
| Auto shapes | ✅ | Hand-drawn circles, ellipses, rectangles, triangles and lines are straightened. |
| Text boxes | ✅ | Tap the page to type. Mixed Chinese and English text works. Tap existing text to edit it. |
| Images | ✅ | Inserted images are selected right away so you can move and resize them. |
| Paper templates and colours | ✅ | Blank, lined, grid or dotted paper, with 6 paper colours (one dark). Apply to one page or all pages. |
| Multiple pages | ✅ | Pages scroll vertically. "+ Add page" sits at the bottom. |
| Undo / redo | ✅ | Up to 300 steps per note, including adding and deleting pages. |
| PDF annotation | ✅ | Import a PDF and write or highlight on it. You can also choose "Open with SurfaceNote" in the file manager. |
| Export to PDF / image | ✅ | Notes export as vector PDF; the current page exports as PNG. |
| Folders, favourites, search, sorting | ✅ | Managed from the sidebar. Sort by modified date, created date or title. |
| Recycle bin | ✅ | Deleted notes go to the bin first and can be restored or deleted for good. |
| Pinch zoom, finger scrolling, palm rejection | ✅ | Fingers are ignored while the pen touches the screen; finger drawing is optional. |
| Auto-save | ✅ | Saves about 1.5 s after you stop writing and makes a thumbnail when you leave the note. |
| Full-screen writing | ✅ | F11 or the toolbar button. |
| Handwriting recognition (OCR) | ❌ | Needs a large recognition model; not included. |
| Voice recording | ❌ | Not included. |
| Cloud sync and sharing | ❌ | Notes are local files. You can sync the folder with any cloud drive. |
| AI features (summaries, translation) | ❌ | Not included. |
| Note locking, page reordering | ❌ | Not included. |

---

## 3. How to use it

The **toolbar** is a translucent rounded bar floating over the page, as in Samsung Notes; you can see the page through it as you scroll. From left to right it holds pen, eraser, lasso, text and insert image; then the recent colours; then auto shapes, finger drawing, page settings and full screen. The pen icon shows the current ink colour.

- **Tap a tool that is already selected** to open its settings, as in Samsung Notes. The pen panel follows Samsung Notes too:
  - **Pens:** a row of pens across the top; tap one to choose it. The chosen pen stands taller and writes a sample stroke.
  - **Size and pressure:** a size slider with − and + buttons, and the pressure slider.
  - **Colours:** two colour bars. The last square, with four colours, opens the custom colour picker.
- **Hovering the pen** shows a small transparent ring where the ink will land.
- **Pressure**: the "压感" slider in the pen panel. The default is 50. Higher makes strokes swell more when you press harder; 0 gives a constant width, like a OneNote ballpoint.
- **Eraser end**: flip the pen over and it erases.
- **Side button**: hold it while writing to erase. The menu → "笔侧键功能" can make it lasso or do nothing.
- **Fingers**: one finger scrolls and two fingers zoom by default; fingers never draw unless you turn on finger drawing.
  - Fingers are ignored while the pen touches the screen.
  - While the pen hovers nearby, a finger has to swipe clearly before the page scrolls. If the pen then lands, any movement your palm caused is undone.
- **Title**: tap the title at the top to rename the note.

**Keyboard shortcuts** (with the Type Cover attached):

| Keys | Action |
|---|---|
| Ctrl+Z / Ctrl+Shift+Z (or Ctrl+Y) | Undo / redo |
| Ctrl+C / X / V, Delete | Copy / cut / paste, delete the selection |
| Ctrl+A | Select everything on the page |
| Ctrl+S | Save now |
| Ctrl+0 / Ctrl+plus / Ctrl+minus | Fit width / zoom in / zoom out |
| F11 | Full screen |
| PageUp / PageDown | Previous / next page |
| Ctrl+F (note list) | Search notes |

---

## 4. How it keeps the pen responsive

1. **Only the new bit is redrawn.** Each pen sample re-renders and uploads only the 256×256 tiles under the newest piece of the stroke, never the whole page.
2. **Every sample is used.** The system bundles several pen samples into one event per frame; SurfaceNote unpacks all of them, so fast writing never turns into straight segments.
3. **Ink prediction.**
   - **What it does:** while the pen moves steadily in one direction, the app looks at the last ~30 ms of samples and draws a short segment about 18 ms ahead of the tip. Windows Ink uses a similar technique.
   - **No stray lines (fixed in 1.0.4):** there is no prediction while the pen turns, slows down, zig-zags or pauses. The prediction is never longer than the distance the pen really covered over the same time, and it vanishes within ~30 ms of the pen stopping.
   - **Turning it off:** menu → "笔迹预测".
4. **No cursor while writing.** The pointer is hidden while the pen is down, so the compositor has one less layer to draw.
5. **Steady line width.** Pressure is smoothed, so strokes do not start with a thin tail. Speed does not thin the line. The pressure curve is tuned to feel like OneNote and Samsung Notes.
6. **What you see is what is saved.** The live stroke matches the saved stroke pixel for pixel, so nothing jumps when you lift the pen.
7. **Smooth curves.** Strokes use centripetal Catmull-Rom splines, which stay round without overshooting.

**To be honest:** on Windows, OneNote's ink is drawn straight to the screen by a dedicated high-priority system thread (DirectInk). On the Ubuntu desktop (GNOME), every app's output goes through the compositor first, which adds roughly 1–2 frames. That happens at the system level and no app can avoid it. The prediction above is there to hide that gap visually.

**Tips**

- Write in **full screen (F11)**. With less to composite, the system may be able to show the app's output directly, which can cut latency further.
- **Performance overlay:** menu → "显示性能 / 延迟信息" shows the frame rate and processing time.
  - Its second line is a touch diagnostic: how many touches arrived, and whether the last one scrolled or was ignored as a palm.
  - If finger scrolling misbehaves, a screenshot of this line is the most useful bug report.
- **Optional, advanced: turn off triple buffering.**
  - **Why:** Ubuntu's GNOME turns on triple buffering when it thinks it helps. That makes animation smoother but can add a frame of latency, and some users say the pen feels more direct with it off.
  - **How:** run this, then reboot:

    ```bash
    echo 'MUTTER_DEBUG_TRIPLE_BUFFERING=never' | sudo tee -a /etc/environment
    ```

  - **Caveat:** this is a system setting, not part of SurfaceNote. Results vary from machine to machine, and it has not been verified on real hardware.
  - **Undo:** if animations feel worse, delete that line with `sudo nano /etc/environment` and reboot.

---

## 5. Where your data lives

- Notes: `~/.local/share/surfacenote/notes/` (one `.snote` file per note; imported PDFs are stored there too)
- Settings: `~/.config/surfacenote/settings.ini`

To back up, copy the whole `~/.local/share/surfacenote` folder.

---

## 6. If the pen does nothing

SurfaceNote uses the standard pen input that Ubuntu provides. First check that the system sees the pen:

```bash
sudo apt install libinput-tools && sudo libinput list-devices | grep -i -A3 -E "pen|stylus|tablet"
```

If no pen device is listed, the problem is the kernel driver, not this app. Try the community-maintained **[linux-surface](https://github.com/linux-surface/linux-surface)** kernel.

---

## 7. Testing

The package is built on **Ubuntu 22.04 LTS** (GTK 4.6, libadwaita 1.1). It was tested in clean 22.04 and 24.04 systems on x86_64, the same architecture as the Surface Go:

- **40 unit tests:** shape recognition, erasing, lasso, undo, save and load, corrupt-file detection, rendering consistency and the pressure curve.
- **87 end-to-end UI tests**, all passing under X11, Wayland and a 2× HiDPI display. They cover:
  - all 6 pens, auto shapes, both erasers, and lasso move, resize, copy and paste;
  - text, images, templates, multiple pages and zoom;
  - finger scrolling, pinch zoom and finger drawing, including finger scrolling after writing and palm rejection;
  - ink prediction: straight lines, pauses and zig-zags;
  - undo everything and redo everything, save and reopen, PDF export and PDF annotation;
  - folders, favourites and the recycle bin.
- **Small screen:** every tool panel and menu was opened at the Surface Go's common 200% scaling (900×600 logical pixels) to check that it fits.
- **Real input events:** real X11 mouse events drive writing, erasing, undo and save.
- **Dialogs:** real mouse and keyboard events go through every dialog: new folder, import PDF, export PDF, custom colour, rename, move to folder, and empty the recycle bin (including cancel).
- **Clean installs:** all of the above passed after installing only this `.deb` on fresh Ubuntu 22.04 and fresh Ubuntu 24.04, which shows the dependencies are complete.

**Not tested here:** real Surface Go hardware and the Surface Pen (pressure, eraser end, side button, palm rejection). That code uses GTK's standard stylus API; in the tests, pressure comes from simulated input.

---

## 8. Building from source (optional)

```bash
sudo apt install build-essential libgtk-4-dev libadwaita-1-dev libpoppler-glib-dev
make && make check && sudo make install
```

---

SurfaceNote is not affiliated with Samsung or Microsoft. "Samsung Notes", "OneNote" and "Surface" are mentioned only to describe features and the intended hardware.
