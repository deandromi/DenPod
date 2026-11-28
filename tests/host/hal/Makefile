# SPDX-License-Identifier: GPL-2.0-or-later
# tests/host/hal/Makefile — the hal lane's host build, runnable on its own.
#
# This lane owns tests/host/hal/ and tests/host/fake/ (AGENTS.md §3.1.1). The
# root Makefile and its includes belong to the tools lane; mk/hal.mk is this
# lane's fragment, and until it is included this file is how the lane proves
# itself.
#
# Two branches of this lane wrote the two halves of this file — the panel's
# display build and the wheel's core build. They are one file because a lane has
# one build, and two Makefiles in one directory is the same mistake as two
# mk/hal.mk.
#
# Two builds from one source tree: the host build runs the HAL against the
# fakes, and the ARM build compiles the same files with the pinned compiler so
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
           -I../../../shared/services/input -I../fake -I.. -I.

# tests/host/den_test.h is shared and defines a string helper some suites have no
# use for; the header is not this lane's to change, so the warning is silenced
# here and named rather than left to surprise the next reader (§13.8).
#
# -DDEN_TIMER_HOST is the HAL's one host/device switch (§12.17): den_timer.c
# and den_clock.c reach the chip directly in an image, and through den_hw.h on
# a Mac, because a Mac cannot dereference 0x3c7000b4. The name belongs to the
# timer but the choice is the seam's, so it is passed to every host build here.
# -fwrapv matches §13.8 on the host: den_input's 8.8 multiply relies on it.
HOST_CFLAGS = -std=c99 -O2 $(WARN) -Wno-unused-function -fwrapv \
              -fno-strict-aliasing -DDEN_TIMER_HOST $(INCLUDES)
ARM_CFLAGS = -std=c99 -O2 -mcpu=arm926ej-s -marm -mno-thumb-interwork \
             -mfloat-abi=soft -ffreestanding -fno-builtin -nostdinc \
             -isystem $(GCC_INCLUDE) $(WARN) -ffunction-sections \
             -fdata-sections -fno-common -fno-stack-protector \
             -fno-unwind-tables -fno-asynchronous-unwind-tables -fwrapv \
             -fno-strict-aliasing $(INCLUDES)

# The bus, the PMU, the light, and the one clock block they all open a gate
# through. The panel fake comes along because the model that judges *when* a
# light may come on is the panel's (see den_fake_panel.h); den_hw_host.c is the
# decoder that sends each address to the right model, and den_fake_clock.c is
# the one gate model both den_hw bodies share.
I2C_SHARED = ../../../shared/hal/den_i2c.c \
             ../../../shared/hal/den_clock.c \
             ../../../shared/hal/den_pmu.c \
             ../../../shared/hal/den_backlight.c
I2C_FAKES  = ../fake/den_fake_i2c.c ../fake/den_fake_panel.c \
             ../fake/den_fake_clock.c ../fake/den_hw_host.c

# The panel and what it draws on, and the light it is seen by: the bring-up
# switches the backlight, so the host build of the panel carries the bus too.
# den_hw_device.c is deliberately absent: it is the device body of the den_hw.h
# seam, and the host build links den_hw_host.c instead — one header, two bodies
# (§12.17).
DISPLAY_SHARED = ../../../shared/hal/den_lcd.c \
                 ../../../shared/core/den_time.c \
                 ../../../shared/board/6g/den_board_6g.c \
                 ../../../shared/services/display/den_fb.c \
                 ../../../shared/services/display/den_pattern.c \
                 ../../../shared/services/display/den_bringup.c \
                 $(I2C_SHARED)

# The core and the wheel. A wildcard over shared/core because that directory is
# the core's, not this lane's: a module added there arrives without an edit here.
CORE_SHARED = $(wildcard ../../../shared/core/*.c) \
              ../../../shared/hal/den_wheel.c \
              ../../../shared/hal/den_wheel_bar.c

# The input service: layer 3 on the wheel HAL, the policy half of §6.2 and
# §6.6. It has its own list because the core suites do not link it, and one
# suite of its own because the wheel's suite must stay unable to express the
# curve (den_wheel.h says so, on purpose).
INPUT_SHARED = ../../../shared/services/input/den_input.c

# The clock: §10.8's first item, and the one module whose read the firmware
# depends on before it has initialised anything. den_timer.c addresses timer E
# directly on the device; the host build compiles the same source with
# -DDEN_TIMER_HOST, which routes that access through den_hw.h because a Mac
# cannot dereference 0x3c7000b4. den_clock.c is the gate writer both timer and
# bus use; on the host it also goes through den_hw.h, and den_fake_timer.c is
# this suite's den_hw body. den_fake_clock.c is the shared gate model, so the
# binary does not link den_hw_host.c.
TIMER_SHARED = ../../../shared/hal/den_timer.c \
               ../../../shared/hal/den_clock.c
TIMER_FAKES  = den_fake_timer.c ../fake/den_fake_clock.c
TIMER_TESTS  = $(BUILD)/den_test_timer

DISPLAY_FAKES = ../fake/den_fake_panel.c ../fake/den_hw_host.c \
                ../fake/den_fake_i2c.c ../fake/den_fake_clock.c \
                ../fake/den_fake_time.c

CORE_FAKES    = ../fake/den_fake_time.c ../fake/den_fake_wheel.c

CORE_SUITES  = wheel bar sched watchdog startup
CORE_TESTS   = $(addprefix $(BUILD)/den_test_,$(CORE_SUITES))
INPUT_SUITES = input
INPUT_TESTS  = $(addprefix $(BUILD)/den_test_,$(INPUT_SUITES))

ARM_OBJS = $(ARMBUILD)/den_lcd.o $(ARMBUILD)/den_board_6g.o \
           $(ARMBUILD)/den_fb.o $(ARMBUILD)/den_pattern.o \
           $(ARMBUILD)/den_bringup.o $(ARMBUILD)/den_hw_device.o \
           $(ARMBUILD)/den_wheel.o $(ARMBUILD)/den_wheel_bar.o \
           $(ARMBUILD)/den_i2c.o $(ARMBUILD)/den_clock.o \
           $(ARMBUILD)/den_pmu.o \
           $(ARMBUILD)/den_backlight.o $(ARMBUILD)/den_input.o \
           $(ARMBUILD)/den_timer.o

HEADERS = $(wildcard ../../../shared/*/*.h ../../../shared/*/*/*.h)

.PHONY: all test render measure size checks clean

all: checks test

# --- the panel -------------------------------------------------------------

$(BUILD)/test_display: test_display.c $(DISPLAY_SHARED) $(DISPLAY_FAKES) \
                       $(HEADERS) ../den_test.h ../fake/den_fake_clock.h \
                       ../fake/den_fake_time.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ test_display.c $(DISPLAY_SHARED) $(DISPLAY_FAKES)

# --- the bus, the PMU and the light ---------------------------------------

$(BUILD)/den_test_i2c: den_test_i2c.c $(I2C_SHARED) $(I2C_FAKES) $(HEADERS) \
                       ../den_test.h ../fake/den_fake_clock.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_i2c.c $(I2C_SHARED) $(I2C_FAKES)

$(BUILD)/render_patterns: render_patterns.c $(DISPLAY_SHARED) $(DISPLAY_FAKES) \
                          $(HEADERS)
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ render_patterns.c $(DISPLAY_SHARED) $(DISPLAY_FAKES)

# --- the core and the wheel ------------------------------------------------

$(BUILD)/den_test_%: den_test_%.c $(CORE_SHARED) $(CORE_FAKES) $(HEADERS) \
                     ../den_test.h den_check.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_$*.c $(CORE_SHARED) $(CORE_FAKES)

$(BUILD)/den_measure_loop: den_measure_loop.c $(CORE_SHARED) $(CORE_FAKES) \
                           $(HEADERS) den_check.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_measure_loop.c $(CORE_SHARED) $(CORE_FAKES)

# --- the input service ------------------------------------------------------

$(BUILD)/den_test_input: den_test_input.c $(INPUT_SHARED) $(CORE_SHARED) \
                         $(CORE_FAKES) $(HEADERS) ../den_test.h den_check.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_input.c $(INPUT_SHARED) \
	  $(CORE_SHARED) $(CORE_FAKES)

# --- the clock --------------------------------------------------------------

$(BUILD)/den_test_timer: den_test_timer.c $(TIMER_SHARED) $(TIMER_FAKES) \
                         $(HEADERS) ../den_test.h den_check.h den_fake_timer.h \
                         ../fake/den_fake_clock.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -DDEN_TIMER_HOST -o $@ den_test_timer.c \
	  $(TIMER_SHARED) $(TIMER_FAKES)

# --- the targets -----------------------------------------------------------

test: $(BUILD)/test_display $(BUILD)/den_test_i2c $(CORE_TESTS) \
      $(INPUT_TESTS) $(TIMER_TESTS)
	@set -e; for suite in $(BUILD)/test_display $(BUILD)/den_test_i2c \
	  $(CORE_TESTS) $(INPUT_TESTS) $(TIMER_TESTS); do \
	  echo "== $$suite"; ./$$suite; done

render: $(BUILD)/render_patterns
	@mkdir -p $(BUILD)/render
	./$(BUILD)/render_patterns $(BUILD)/render

measure: $(BUILD)/den_measure_loop
	@./$(BUILD)/den_measure_loop

# --- the ARM build, for the sizes -----------------------------------------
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

$(ARMBUILD)/%.o: ../../../shared/services/input/%.c $(HEADERS)
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

# The sizes, from the pinned compiler, in the form §14.2 asks for.
size: $(ARM_OBJS)
	$(ARM_CC) --version | head -1
	$(ARM_SIZE) $(ARM_OBJS)
	@$(ARM_SIZE) -t $(ARM_OBJS) 2>/dev/null | tail -1

# --- the §13.9 checks this lane can enforce --------------------------------
# Scoped to this lane's own sources, and the scope is the point: shared/ holds
# three lanes' files after the merges, and a check that reads another lane's
# source is a check that fails on work this lane cannot fix. A register pointer
# in shared/services/storage/ is the storage lane's business.
LANE_SRC = ../../../shared/hal/den_lcd.c \
           ../../../shared/hal/den_i2c.c \
           ../../../shared/hal/den_pmu.c \
           ../../../shared/hal/den_backlight.c \
           ../../../shared/hal/den_clock.c \
           ../../../shared/hal/den_wheel.c \
           ../../../shared/hal/den_wheel_bar.c \
           ../../../shared/hal/den_hw_device.c \
           ../../../shared/hal/den_timer.c \
           ../../../shared/board/6g/den_board_6g.c \
           ../../../shared/services/display/den_fb.c \
           ../../../shared/services/display/den_pattern.c \
           ../../../shared/services/display/den_bringup.c \
           ../../../shared/services/input/den_input.c

checks: $(ARM_OBJS)
	@echo "check  no libgcc helper (float or divide) is referenced"
	@! $(ARM_NM) -u $(ARM_OBJS) | grep -qE '__aeabi|__div|__float|__mul' \
	  || (echo "  FAIL: a helper was pulled in" && exit 1)
	@echo "check  a header for every .c in this lane, and one only"
	@for c in $(LANE_SRC); do \
	  case "$$(basename $$c)" in \
	    den_hw_device.c) continue ;; \
	  esac; \
	  test -f $${c%.c}.h || { echo "  FAIL: $$c has no header"; exit 1; }; \
	done
	@echo "check  a register address becomes a pointer in exactly one file"
	@bad=$$(grep -lnF '*(volatile' $(LANE_SRC) \
	         | grep -v 'den_hw_device.c' || true); \
	 test -z "$$bad" || { echo "  FAIL: a register outside the HAL seam: $$bad"; exit 1; }
	@echo "checks: all passed"

clean:
	rm -rf $(BUILD) $(ARMBUILD)
