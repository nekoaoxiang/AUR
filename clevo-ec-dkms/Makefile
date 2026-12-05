# SPDX-License-Identifier: GPL-2.0
#
# Clevo/Colorful EC kernel driver (clevo_ec.ko) + read-only probe (clevo_ec_probe.ko)
#
# Usage:
#   make                # gcc
#   make LLVM=1         # clang (CachyOS default)
#   make LLVM=1 W=1     # strict warning check
#   make clean

obj-m += clevo_ec.o
clevo_ec-y := \
	clevo_ec_main.o \
	clevo_ec_core.o \
	clevo_ec_hwmon.o \
	clevo_ec_led.o \
	clevo_ec_battery.o \
	clevo_ec_profile.o \
	clevo_ec_debug.o

obj-m += clevo_ec_probe.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(shell pwd)

all:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

install:
	$(MAKE) -C $(KDIR) M=$(PWD) modules_install
	depmod -a

MOK_KEY   ?= /var/lib/dkms/mok.key
MOK_PUB   ?= /var/lib/dkms/mok.pub
SIGN_FILE ?= $(KDIR)/scripts/sign-file

sign: all
	@if [ -r "$(MOK_KEY)" ]; then \
		for m in clevo_ec.ko clevo_ec_probe.ko; do \
			"$(SIGN_FILE)" sha512 "$(MOK_KEY)" "$(MOK_PUB)" "$$m" && echo "signed $$m"; \
		done; \
	else \
		echo "Cannot read $(MOK_KEY) -- run with sudo make sign"; \
		exit 1; \
	fi

.PHONY: all clean install sign
