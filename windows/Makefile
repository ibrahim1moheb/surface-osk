CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -std=gnu11 -mwindows -municode
LDFLAGS ?= -luser32 -lgdi32 -lshell32 -ldwmapi -lm

all: surface-osk.exe

surface-osk.exe: surface-osk.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f surface-osk.exe

.PHONY: all clean
