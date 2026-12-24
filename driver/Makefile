# SPDX-License-Identifier: GPL-2.0
# External module Makefile for the TwT driver (kernel 4.14.186-esp)

obj-m += twt_driver.o

twt_driver-objs := \
	twt_main.o \
	twt_hook.o \
	twt_mem.o \
	twt_touch.o \
	twt_gyro.o \
	twt_filehide.o \
	twt_udpcap.o \
	twt_bp.o \
	twt_sf.o

# Older out-of-tree trees may not know -mno-outline-atomics
ccflags-y += $(call cc-option,-mno-outline-atomics,)
ccflags-y += -Wno-error
ccflags-y += -Wno-unused-function -Wno-unused-variable

