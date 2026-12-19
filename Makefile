CC ?= cc
CFLAGS ?= -O2 -Wall

# the plugin header is built into bio from bio_plugin.h
bio: bio.c bio_plugin.h
	sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n"/' bio_plugin.h > plugin_h.inc
	$(CC) $(CFLAGS) -DBIO_USE_INC -o bio bio.c -ldl

# the copy of the header inside bio.c (used by a plain "cc bio.c") must match bio_plugin.h
check: bio.c bio_plugin.h
	$(CC) $(CFLAGS) -o bio-embedded bio.c -ldl
	./bio-embedded --plugin-header | cmp - bio_plugin.h
	rm -f bio-embedded
	@echo "ok: embedded header matches bio_plugin.h"

install: bio
	install -m 755 bio $(PREFIX)/bin/bio

clean:
	rm -f bio bio-embedded plugin_h.inc
