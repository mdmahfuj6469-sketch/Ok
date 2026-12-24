# SPDX-License-Identifier: GPL-2.0
#
# Builds the userspace checker. For a phone build use build_checker.sh, this
# Makefile is for a quick host build that verifies the ABI stays portable.

CC	?= cc
CFLAGS	?= -O2 -Wall -Wextra -std=c11
CPPFLAGS += -I../driver

all: paradise_check

paradise_check: paradise_check.c ../driver/paradise_abi.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ paradise_check.c $(LDFLAGS)

clean:
	rm -f paradise_check

.PHONY: all clean
