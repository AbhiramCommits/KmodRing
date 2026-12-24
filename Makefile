# SPDX-License-Identifier: GPL-2.0
KDIR ?= /lib/modules/$(shell uname -r)/build
CFLAGS ?= -O2 -Wall -Wextra -Werror
PROGRAMS := user/kmodring_reader user/kmodring_bench tests/selftest tests/stress

all: module programs

module:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/kernel modules

programs: $(PROGRAMS)

$(PROGRAMS): %: %.c user/kmodring.h include/uapi/kmodring_uapi.h
	$(CC) $(CFLAGS) -Iinclude/uapi -Iuser $(LDFLAGS) -o $@ $<

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR)/kernel clean
	rm -f $(PROGRAMS)

.PHONY: all module programs clean
