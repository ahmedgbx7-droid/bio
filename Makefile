CC ?= cc
CFLAGS ?= -O2 -Wall

# bio.c plus every .c file under src/ becomes the one bio binary
SRCS = bio.c $(wildcard src/*.c src/*/*.c)
HDRS = $(wildcard src/*.h src/*/*.h)

# the plugin header is built into bio from bio_plugin.h
bio: $(SRCS) $(HDRS) bio_plugin.h
	sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' bio_plugin.h > plugin_h.inc
	$(CC) $(CFLAGS) -DBIO_USE_INC -o bio $(SRCS) -ldl

# the copy of the header inside bio.c (used by a plain "cc bio.c") must match bio_plugin.h
check: $(SRCS) $(HDRS) bio_plugin.h
	$(CC) $(CFLAGS) -o bio-embedded $(SRCS) -ldl
	./bio-embedded --plugin-header | cmp - bio_plugin.h
	rm -f bio-embedded
	@echo "ok: embedded header matches bio_plugin.h"

install: bio
	install -m 755 bio $(PREFIX)/bin/bio

clean:
	rm -f bio bio-embedded plugin_h.inc
