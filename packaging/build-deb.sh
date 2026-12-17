#!/bin/bash
# Builds dist/surfacenote_<ver>_amd64.deb inside the Ubuntu 24.04 build container.
set -e
VER=$(grep -oP 'SN_VERSION "\K[^"]+' src/app.h)
make clean >/dev/null
make -j"$(nproc)" >/dev/null
make check >/dev/null
rm -rf build/pkg build/shlib && mkdir -p build/pkg/DEBIAN build/shlib/debian dist
make install DESTDIR="$PWD/build/pkg" PREFIX=/usr >/dev/null
strip build/pkg/usr/bin/surfacenote
install -Dm644 README.md build/pkg/usr/share/doc/surfacenote/README.md
printf 'Source: surfacenote\n\nPackage: surfacenote\nArchitecture: amd64\n' > build/shlib/debian/control
DEPS=$(cd build/shlib && dpkg-shlibdeps -O ../pkg/usr/bin/surfacenote 2>/dev/null | sed 's/^shlibs:Depends=//')
SIZE=$(du -sk build/pkg/usr | cut -f1)
cat > build/pkg/DEBIAN/control <<CTRL
Package: surfacenote
Version: $VER
Architecture: amd64
Maintainer: SurfaceNote <surfacenote@localhost>
Installed-Size: $SIZE
Depends: $DEPS, librsvg2-common, adwaita-icon-theme
Recommends: fonts-noto-cjk
Section: graphics
Priority: optional
Description: Low-latency handwriting notes for pen tablets (Surface Go)
 SurfaceNote is a Samsung-Notes-style handwriting app built for pen
 tablets such as the Microsoft Surface Go running Ubuntu 24.04 LTS:
 pressure-sensitive pens (ballpoint, fountain, pencil, brush,
 calligraphy, highlighter), partial/stroke eraser, lasso selection,
 shape recognition, text boxes, images, page templates, PDF import,
 annotation and export, folders, favourites and recycle bin.
CTRL
dpkg-deb --root-owner-group -Zxz --build build/pkg "dist/surfacenote_${VER}_amd64.deb" >/dev/null
echo "built dist/surfacenote_${VER}_amd64.deb"
grep Depends build/pkg/DEBIAN/control
