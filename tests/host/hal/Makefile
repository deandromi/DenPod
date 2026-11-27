# SPDX-License-Identifier: GPL-2.0-or-later
# tests/host/hal/Makefile — the hal lane's host build, runnable on its own.
#
# This lane owns tests/host/hal/ and tests/host/fake/ (AGENTS.md §3.1.1). The
# root Makefile and its includes belong to the tools lane; mk/hal.mk is this
# lane's fragment, and until it is included this file is how the lane proves
# itself.
#
# Two builds from one source tree: the host build runs the HAL against the panel
# model, and the ARM build compiles the same files with the pinned compiler so
# every size quoted in a PR comes from arm-elf-eabi-gcc 9.5.0 (§13.11) rather
# than from clang.

HOST_CC ?= clang
ARM_CC ?= $(HOME)/.rockbox-toolchain/bin/arm-elf-eabi-gcc
ARM_SIZE ?= $(HOME)/.rockbox-toolchain/bin/arm-elf-eabi-size
ARM_NM ?= $(HOME)/.rockbox-toolchain/bin/arm-elf-eabi-nm
GCC_INCLUDE ?= $(HOME)/.rockbox-toolchain/lib/gcc/arm-elf-eabi/9.5.0/include

BUILD ?= ../../../build/host/hal
ARMBUILD ?= ../../../build/arm/hal

WARN = -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef -Wpointer-arith
INCLUDES = -I../../../shared/core -I../../../shared/hal \
           -I../../../shared/board/6g -I../../../shared/services/display \
           -I../fake -I..

# tests/host/den_test.h is shared and defines a string helper this suite has no
# use for; the header is not this lane's to change, so the warning is silenced
# here and named rather than left to surprise the next reader (§13.8).
HOST_CFLAGS = -std=c99 -O2 $(WARN) -Wno-unused-function -fno-strict-aliasing \
              $(INCLUDES)
ARM_CFLAGS = -std=c99 -O2 -mcpu=arm926ej-s -marm -mno-thumb-interwork \
             -mfloat-abi=soft -ffreestanding -fno-builtin -nostdinc \
             -isystem $(GCC_INCLUDE) $(WARN) -ffunction-sections \
             -fdata-sections -fno-common -fno-stack-protector \
             -fno-unwind-tables -fno-asynchronous-unwind-tables -fwrapv \
             -fno-strict-aliasing $(INCLUDES)

SHARED = ../../../shared/hal/den_lcd.c \
         ../../../shared/board/6g/den_board_6g.c \
         ../../../shared/services/display/den_fb.c \
         ../../../shared/services/display/den_pattern.c \
         ../../../shared/services/display/den_bringup.c

HOST_SRC = ../fake/den_fake_panel.c ../fake/den_hw_host.c test_display.c
RENDER_SRC = ../fake/den_fake_panel.c ../fake/den_hw_host.c render_patterns.c

ARM_OBJS = $(ARMBUILD)/den_lcd.o $(ARMBUILD)/den_board_6g.o \
           $(ARMBUILD)/den_fb.o $(ARMBUILD)/den_pattern.o \
           $(ARMBUILD)/den_bringup.o $(ARMBUILD)/den_hw_device.o

HEADERS = $(wildcard ../../../shared/*/*.h ../../../shared/*/*/*.h)

.PHONY: all test render size checks clean

all: checks test

$(BUILD)/test_display: $(HOST_SRC) $(SHARED) $(HEADERS) ../den_test.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(HOST_SRC) $(SHARED)

$(BUILD)/render_patterns: $(RENDER_SRC) $(SHARED) $(HEADERS)
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(RENDER_SRC) $(SHARED)

test: $(BUILD)/test_display
	./$(BUILD)/test_display

render: $(BUILD)/render_patterns
	@mkdir -p $(BUILD)/render
	./$(BUILD)/render_patterns $(BUILD)/render

# Every object depends on every header: dependency files are the tool's job and
# this lane has no tool yet (tools lane), and a stale object is how a check
# passes over a file that no longer says what the object says (§13.12).
$(ARMBUILD)/%.o: ../../../shared/hal/%.c $(HEADERS)
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

$(ARMBUILD)/%.o: ../../../shared/board/6g/%.c $(HEADERS)
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

$(ARMBUILD)/%.o: ../../../shared/services/display/%.c $(HEADERS)
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

# The sizes, from the pinned compiler, in the form §14.2 asks for.
size: $(ARM_OBJS)
	$(ARM_CC) --version | head -1
	$(ARM_SIZE) $(ARM_OBJS)
	@$(ARM_SIZE) -t $(ARM_OBJS) 2>/dev/null | tail -1

# The §13.9 checks this lane can already enforce, as targets rather than habits.
# The header check has one exemption and it is named: den_hw_device.c is one of
# two implementations of den_hw.h — the seam has one header and two bodies
# (§12.17), which is the only shape in which the rule "one header per module"
# cannot be literal.
checks: $(ARM_OBJS)
	@echo "check  no libgcc helper (float or divide) is referenced"
	@! $(ARM_NM) -u $(ARM_OBJS) | grep -qE '__aeabi|__div|__float|__mul' \
	  || (echo "  FAIL: a helper was pulled in" && exit 1)
	@echo "check  a header for every .c under shared/, and one only"
	@for c in $$(find ../../../shared -name '*.c'); do \
	  case "$$(basename $$c)" in \
	    den_hw_device.c) continue ;; \
	  esac; \
	  test -f $${c%.c}.h || { echo "  FAIL: $$c has no header"; exit 1; }; \
	done
	@echo "check  a register address becomes a pointer in exactly one file"
	@bad=$$(grep -rlnF '*(volatile' ../../../shared \
	         | grep -v 'den_hw_device.c' || true); \
	 test -z "$$bad" || { echo "  FAIL: a register outside the HAL seam: $$bad"; exit 1; }
	@echo "checks: all passed"

clean:
	rm -rf $(BUILD) $(ARMBUILD)
