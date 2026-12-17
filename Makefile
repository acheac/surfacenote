# SurfaceNote build (Ubuntu 24.04: sudo apt install build-essential libgtk-4-dev libadwaita-1-dev libpoppler-glib-dev)
PKGS    := gtk4 libadwaita-1 poppler-glib
CC      ?= gcc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-cast-function-type \
           -fno-strict-aliasing $(shell pkg-config --cflags $(PKGS))
LDLIBS  := $(shell pkg-config --libs $(PKGS)) -lm
PREFIX  ?= /usr
B       := build

SRC := src/main.c src/model.c src/geom.c src/render.c src/settings.c src/widgets.c src/canvas.c \
       src/editor.c src/library.c src/selftest.c src/compat.c
OBJ := $(SRC:src/%.c=$(B)/%.o) $(B)/resources.o

all: $(B)/surfacenote

$(B):
	mkdir -p $(B)

$(B)/resources.c: data/icons/resources.xml $(wildcard data/icons/*.svg) | $(B)
	glib-compile-resources --sourcedir=data/icons --generate-source --target=$@ $<

$(B)/%.o: src/%.c $(wildcard src/*.h) | $(B)
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/resources.o: $(B)/resources.c
	$(CC) $(CFLAGS) -c -o $@ $<

$(B)/surfacenote: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

$(B)/test_core: tests/test_core.c src/model.c src/geom.c src/render.c src/settings.c $(wildcard src/*.h) | $(B)
	$(CC) $(CFLAGS) -Isrc -o $@ tests/test_core.c src/model.c src/geom.c src/render.c src/settings.c $(LDLIBS)

check: $(B)/test_core
	$(B)/test_core

install: $(B)/surfacenote
	install -Dm755 $(B)/surfacenote $(DESTDIR)$(PREFIX)/bin/surfacenote
	install -Dm644 data/io.github.surfacenote.SurfaceNote.desktop $(DESTDIR)$(PREFIX)/share/applications/io.github.surfacenote.SurfaceNote.desktop
	install -Dm644 data/io.github.surfacenote.SurfaceNote.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/io.github.surfacenote.SurfaceNote.svg

clean:
	rm -rf $(B)

.PHONY: all check install clean
