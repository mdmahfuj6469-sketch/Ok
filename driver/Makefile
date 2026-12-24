# SPDX-License-Identifier: GPL-2.0
#
# paradise external module Makefile
#
#   make KERNEL_SRC=/path/to/kernel O=/path/to/out ARCH=arm64 \
#        CROSS_COMPILE=aarch64-linux-gnu-
#
ifneq ($(KERNELRELEASE),)

obj-m		+= paradise.o
paradise-y	:= paradise_main.o paradise_mem.o paradise_touch.o \
		   paradise_ipi.o paradise_bp.o

# clang <= 12 emits outline atomics for the armv8-a baseline that the 4.14
# runtime does not provide; keep them off.
ccflags-y	+= $(call cc-option,-mno-outline-atomics,)
ccflags-y	+= -Wno-unused-parameter -Wno-unused-variable -Wno-unused-function

else

KERNEL_SRC	?= /lib/modules/$(shell uname -r)/build
PWD		:= $(shell pwd)

all:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) modules

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) clean

.PHONY: all clean

endif
