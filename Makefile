CC      ?= gcc
CFLAGS  ?= -Wall -Wextra -O2 -std=gnu11
PREFIX  ?= /usr/local

all: crescosd crescli

crescosd: main.o health.o
	$(CC) $(CFLAGS) -o $@ $^

crescli: crescli.o health.o
	$(CC) $(CFLAGS) -o $@ $^

%.o: %.c health.h
	$(CC) $(CFLAGS) -c -o $@ $<

install: all
	install -m 755 crescosd crescli $(DESTDIR)$(PREFIX)/bin/
	install -m 644 crescosd.service $(DESTDIR)/etc/systemd/system/

clean:
	rm -f *.o crescosd crescli

.PHONY: all install clean
