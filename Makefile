CC ?= gcc
CFLAGS ?= -g -Wall -std=gnu11

.PHONY: all clean
all: rsh server

rsh: rsh.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -pthread -o $@ $< $(LDLIBS)

server: server.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

clean:
	$(RM) rsh server
