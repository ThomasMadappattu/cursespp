# cursespp - build with:  make        install with:  sudo make install
#
# Needs: a C99 compiler, ncursesw (wide-character curses) and zlib.
#   Debian/Ubuntu/Mint : sudo apt install build-essential libncurses-dev zlib1g-dev
#   Fedora             : sudo dnf install gcc ncurses-devel zlib-devel
#   Arch               : sudo pacman -S base-devel ncurses zlib
#   Tiny Core          : tce-load -wi compiletc ncursesw-dev zlib_base-dev
#   macOS (Homebrew)   : brew install ncurses   (then: make PKG_CONFIG_PATH=$(brew --prefix ncurses)/lib/pkgconfig)
# Optional at run time: espeak-ng or piper (speech), ffmpeg or lame (mp3),
#   mpg123 / ffplay / mpv (playback), curl (LLM + speech APIs), ImageMagick (images without ffmpeg)

PREFIX  ?= /usr/local
CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra
PKG     ?= pkg-config

CURSES_CFLAGS := $(shell $(PKG) --cflags ncursesw 2>/dev/null)
CURSES_LIBS   := $(shell $(PKG) --libs ncursesw 2>/dev/null || echo -lncursesw)

CPPFLAGS += -D_DEFAULT_SOURCE -D_XOPEN_SOURCE_EXTENDED $(CURSES_CFLAGS)
LDLIBS   += $(CURSES_LIBS) -lz -lm

SRC := $(wildcard src/*.c)
OBJ := $(SRC:.c=.o)

cursespp: $(OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJ) $(LDLIBS)

src/%.o: src/%.c src/*.h
	$(CC) -std=c99 $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

static: CFLAGS += -static
static: cursespp

install: cursespp
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 cursespp $(DESTDIR)$(PREFIX)/bin/cursespp

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/cursespp

clean:
	rm -f cursespp src/*.o

.PHONY: install uninstall clean static
