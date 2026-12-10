CC ?= cc
CFLAGS ?= -O2 -Wall

bio: bio.c
	$(CC) $(CFLAGS) -o bio bio.c -ldl

install: bio
	install -m 755 bio $(PREFIX)/bin/bio

clean:
	rm -f bio
