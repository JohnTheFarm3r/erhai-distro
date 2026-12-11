# SPDX-License-Identifier: GPL-2.0-only
CFLAGS ?= -O2
CFLAGS += -Wall -Wextra -Wno-unused-parameter -fPIC -ffp-contract=off
LDFLAGS += -shared
LDLIBS += -lm

erhai-speaker-dsp.so: erhai-speaker-dsp.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LDLIBS)

install: erhai-speaker-dsp.so
	install -D -m 0644 erhai-speaker-dsp.so $(DESTDIR)/usr/lib/ladspa/erhai-speaker-dsp.so

clean:
	rm -f erhai-speaker-dsp.so

.PHONY: install clean
