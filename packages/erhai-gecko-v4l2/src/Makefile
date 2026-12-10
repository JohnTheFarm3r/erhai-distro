# SPDX-License-Identifier: GPL-2.0-only
CFLAGS ?= -O2
CFLAGS += -Wall -Wextra -fPIC -fvisibility=hidden
LIB = liberhai-gecko-v4l2.so
MULTIARCH ?= $(shell $(CC) -print-multiarch)

$(LIB): erhai-gecko-v4l2.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -shared -o $@ $< -ldl

install: $(LIB)
	install -D -m 0644 $(LIB) $(DESTDIR)/usr/lib/$(MULTIARCH)/$(LIB)
	install -d $(DESTDIR)/usr/lib/environment.d
	echo 'LD_PRELOAD=/usr/lib/$(MULTIARCH)/$(LIB)$${LD_PRELOAD:+ $$LD_PRELOAD}' \
		> $(DESTDIR)/usr/lib/environment.d/60-erhai-gecko-v4l2.conf

clean:
	rm -f $(LIB)

.PHONY: install clean
