# Build in MSYS2 MINGW64 shell:
#   pacman -S --needed mingw-w64-x86_64-gcc mingw-w64-x86_64-ffmpeg mingw-w64-x86_64-SDL2 make
#   make
CC ?= gcc
PKGS = sdl2 libavcodec libavutil
CFLAGS += -std=c11 -O2 -Wall $(shell pkg-config --cflags $(PKGS))
LDLIBS += $(filter-out -mwindows -lSDL2main,$(shell pkg-config --libs $(PKGS))) -lws2_32

iphone-mirror.exe: main.c usbmux.c usbmux.h
	$(CC) $(CFLAGS) -o $@ main.c usbmux.c $(LDLIBS)

clean:
	rm -f iphone-mirror.exe
