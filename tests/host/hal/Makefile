# SPDX-License-Identifier: GPL-2.0-or-later
# tests/host/hal/Makefile — the hal lane's host build, runnable on its own.
#
# This lane owns tests/host/hal/ and tests/host/fake/ (AGENTS.md §3.1.1). The
# root Makefile and its includes belong to the tools lane; mk/hal.mk is this
# lane's fragment and names the entry points for the root build, and this file is
# the build itself — the one a person runs directly when a root target is being
# repaired, and the one that says what "green" means in this lane.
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
#
# Neither build states its own flags. The warning set, the code-generation set,
# the architecture, the pin and the forbidden-helper pattern are the build's,
# defined once in the root Makefile (§13.8, §13.11), and both command lines below
# are composed from them.

# --- the build's constitution (§13.8, §13.11) ------------------------------
# A lane whose copy of §13.8's list can differ from the root's is a lane that
# stays green over a module the image build refuses, which is the failure this
# block exists to prevent. The root is read in constitution-only mode: variables
# and the pin macro, no aggregate targets and no second copy.
#
# DEN_CONSTITUTION_ONLY is set before the include so the root cannot re-enter
# this file or any other lane's fragment. DEN_PIN_STAMP is set before it too, and
# absolutely, because this file runs in tests/host/hal: the root's relative
# build/toolchain.stamp would name a directory that does not exist here, and the
# stamp rule — the one that refuses a compiler that is not the pin — would then
# be a rule about the wrong file. .DEFAULT_GOAL is set after the include because
# the root's stamp rule would otherwise be this file's goal.
HAL_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../../..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
DEN_PIN_STAMP := $(HAL_ROOT)/build/toolchain.stamp
include $(HAL_ROOT)/Makefile
.DEFAULT_GOAL := all
endif

# clang for the suites, because a host build is a second opinion and §13.11's
# pinned compiler is the one that proves the device build. The cross tools are
# taken from DEN_TOOLCHAIN, the compiler's own directory, so one build cannot mix
# two toolchains; the -isystem path is the compiler's own answer instead of a
# version number copied into this file.
HOST_CC   ?= clang
ARM_CC    := $(DEN_CC)
ARM_CROSS := $(DEN_TOOLCHAIN)/arm-elf-eabi-
ARM_SIZE  := $(ARM_CROSS)size
ARM_NM    := $(ARM_CROSS)nm

ARM_GCC_INCLUDE := $(shell $(ARM_CC) -print-file-name=include)

BUILD ?= ../../../build/host/hal
ARMBUILD ?= ../../../build/arm/hal

INCLUDES = -I../../../shared/core -I../../../shared/hal \
           -I../../../shared/board/6g -I../../../shared/services/display \
           -I../../../shared/services/input -I../fake -I.. -I.

# tests/host/den_test.h is shared and defines a string helper some suites have no
# use for; the header is not this lane's to change, so the warning is silenced
# here and named rather than left to surprise the next reader (§13.8). It is the
# same exemption mk/audio.mk, mk/boot.mk and mk/firmware.mk carry, for the same
# reason: it applies to the suite's translation unit and not to the modules.
#
# -DDEN_TIMER_HOST is the HAL's one host/device switch (§12.17): den_timer.c,
# den_clock.c and the receive-buffer read in den_usb.c reach the chip directly
# in an image, and through den_hw.h (or a plain read, for the alias) on a Mac,
# because a Mac cannot dereference 0x3c7000b4 or 0x48xxxxxx. The name belongs to
# the timer but the choice is the seam's, so it is passed to every host build
# here.
# -fwrapv matches §13.8 on the host: den_input's 8.8 multiply relies on it.
#
# The device line is the constitution's three pieces in §13.8's order, plus this
# lane's include paths. -isystem follows -nostdinc because DEN_CODEGEN carries
# it, and -mno-thumb-interwork is in DEN_ARCH because §13.11 says so.
HOST_CFLAGS = -std=c99 -O2 $(DEN_WARN) -Wno-unused-function -fwrapv \
              -fno-strict-aliasing -DDEN_TIMER_HOST $(INCLUDES)
ARM_CFLAGS  = $(DEN_CODEGEN) -isystem $(ARM_GCC_INCLUDE) $(DEN_WARN) \
              $(DEN_ARCH) $(INCLUDES)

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
                ../fake/den_fake_time.c ../fake/den_fake_hw.c

CORE_FAKES    = ../fake/den_fake_time.c ../fake/den_fake_wheel.c

CORE_SUITES  = wheel bar sched watchdog startup
CORE_TESTS   = $(addprefix $(BUILD)/den_test_,$(CORE_SUITES))
INPUT_SUITES = input
INPUT_TESTS  = $(addprefix $(BUILD)/den_test_,$(INPUT_SUITES))

# The USB device: the controller, its PHY, the two gates it opens, and the board
# function that reads VBUS from the PMU. The PMU's I2C model comes along because
# the VBUS bit is one register behind that bus; the OTG/PHY model is in
# test_usb.c itself, because it is this suite's chip and no other suite's. The
# panel model is linked only because den_fake_i2c.c reports a backlight write to
# it, which is the I2C fake's one cross-model hook.
USB_SHARED = ../../../shared/hal/den_usb.c \
             ../../../shared/core/den_time.c \
             ../../../shared/hal/den_clock.c \
             ../../../shared/hal/den_i2c.c \
             ../../../shared/hal/den_pmu.c \
             ../../../shared/board/6g/den_board_6g.c
USB_FAKES  = ../fake/den_fake_clock.c ../fake/den_fake_i2c.c \
             ../fake/den_fake_panel.c ../fake/den_fake_hw.c

CODEC_SHARED = ../../../shared/hal/den_codec.c \
               ../../../shared/hal/den_i2c.c \
               ../../../shared/hal/den_pmu.c \
               ../../../shared/hal/den_clock.c
CODEC_FAKES  = ../fake/den_fake_i2c.c ../fake/den_fake_panel.c \
               ../fake/den_fake_clock.c

# The I2S transmitter and its DMA: registers and a descriptor chain, no I2C and
# no PMU. The suite's own file is the model of both blocks.
I2S_SHARED = ../../../shared/hal/den_i2s.c \
             ../../../shared/hal/den_clock.c
I2S_FAKES  = ../fake/den_fake_clock.c

# The battery: the board module, the bus and the PMU. The ADC is modelled in the
# PMU model, so the driver's arm/poll/split-read sequence is what runs.
BATTERY_SHARED = ../../../shared/board/6g/den_board_6g.c \
                 ../../../shared/core/den_time.c \
                 ../../../shared/hal/den_i2c.c \
                 ../../../shared/hal/den_pmu.c \
                 ../../../shared/hal/den_clock.c
BATTERY_FAKES  = ../fake/den_fake_i2c.c ../fake/den_fake_panel.c \
                 ../fake/den_fake_clock.c ../fake/den_fake_hw.c

# The Wave 1A power primitives: perf levels, the WFI idle and the peripheral
# gates. The board module, the bus, the PMU, the clock block and the ATA gate
# they move; the suite's own file is the den_hw body for the clock/timer/VIC
# registers, and den_fake_hw.c is its den_hw_wfi.
POWER_SHARED = ../../../shared/board/6g/den_board_6g.c \
               ../../../shared/core/den_time.c \
               ../../../shared/hal/den_i2c.c \
               ../../../shared/hal/den_pmu.c \
               ../../../shared/hal/den_clock.c \
               ../../../shared/hal/den_ata_6g.c
POWER_FAKES  = ../fake/den_fake_i2c.c ../fake/den_fake_panel.c \
               ../fake/den_fake_clock.c ../fake/den_fake_hw.c

ARM_OBJS = $(ARMBUILD)/den_lcd.o $(ARMBUILD)/den_board_6g.o \
           $(ARMBUILD)/den_fb.o $(ARMBUILD)/den_pattern.o \
           $(ARMBUILD)/den_bringup.o $(ARMBUILD)/den_hw_device.o \
           $(ARMBUILD)/den_wheel.o $(ARMBUILD)/den_wheel_bar.o \
           $(ARMBUILD)/den_i2c.o $(ARMBUILD)/den_clock.o \
           $(ARMBUILD)/den_pmu.o \
           $(ARMBUILD)/den_backlight.o $(ARMBUILD)/den_input.o \
           $(ARMBUILD)/den_timer.o $(ARMBUILD)/den_usb.o \
           $(ARMBUILD)/den_ata_6g.o $(ARMBUILD)/den_codec.o \
           $(ARMBUILD)/den_i2s.o $(ARMBUILD)/den_power.o \
           $(ARMBUILD)/den_mmu.o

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

# --- the 6G ATA block -------------------------------------------------------
# The suite is its own fake HAL: it defines the two den_hw functions, so
# den_hw_host.c must stay out of this binary — linking it would be a second
# definition of den_hw_read32 and den_hw_write32. den_clock.c and its gate model
# come along because the power sequence turns the ATA gate through them.

ATA_6G_SHARED = ../../../shared/hal/den_ata_6g.c \
                ../../../shared/hal/den_clock.c
ATA_6G_FAKES  = ../fake/den_fake_clock.c

$(BUILD)/test_ata_6g: test_ata_6g.c $(ATA_6G_SHARED) $(ATA_6G_FAKES) \
                      $(HEADERS) ../den_test.h den_check.h \
                      ../fake/den_fake_clock.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ test_ata_6g.c $(ATA_6G_SHARED) \
	  $(ATA_6G_FAKES)

# --- the USB device ---------------------------------------------------------

$(BUILD)/den_test_usb: test_usb.c $(USB_SHARED) $(USB_FAKES) $(HEADERS) \
                       ../den_test.h ../fake/den_fake_clock.h \
                       ../fake/den_fake_i2c.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ test_usb.c $(USB_SHARED) $(USB_FAKES)

# --- the audio codec --------------------------------------------------------

$(BUILD)/den_test_codec: den_test_codec.c $(CODEC_SHARED) $(CODEC_FAKES) \
                         $(HEADERS) den_check.h ../fake/den_fake_clock.h \
                         ../fake/den_fake_i2c.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_codec.c $(CODEC_SHARED) \
	  $(CODEC_FAKES)

# The volume-pair rollback suite is standalone: it provides its own bus and
# PMU stubs so it can refuse a named codec register, which the shared register-
# level fake cannot express. Only den_codec.c is linked — no den_i2c.c, no
# den_pmu.c, no fakes.
$(BUILD)/den_test_codec_volume: den_test_codec_volume.c \
                                ../../../shared/hal/den_codec.c \
                                $(HEADERS) den_check.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_codec_volume.c \
	  ../../../shared/hal/den_codec.c

# --- the I2S transmitter and its DMA ----------------------------------------

$(BUILD)/den_test_i2s: den_test_i2s.c $(I2S_SHARED) $(I2S_FAKES) $(HEADERS) \
                       den_check.h ../fake/den_fake_clock.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_i2s.c $(I2S_SHARED) \
	  $(I2S_FAKES)

# --- the battery ------------------------------------------------------------

$(BUILD)/den_test_battery: den_test_battery.c $(BATTERY_SHARED) \
                           $(BATTERY_FAKES) $(HEADERS) den_check.h \
                           ../fake/den_fake_clock.h ../fake/den_fake_i2c.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_battery.c $(BATTERY_SHARED) \
	  $(BATTERY_FAKES)

# --- the power primitives ----------------------------------------------------

$(BUILD)/den_test_power: den_test_power.c $(POWER_SHARED) $(POWER_FAKES) \
                         $(HEADERS) den_check.h ../fake/den_fake_clock.h \
                         ../fake/den_fake_i2c.h ../fake/den_fake_hw.h
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ den_test_power.c $(POWER_SHARED) \
	  $(POWER_FAKES)

# --- the targets -----------------------------------------------------------

test: $(BUILD)/test_display $(BUILD)/den_test_i2c $(CORE_TESTS) \
      $(INPUT_TESTS) $(TIMER_TESTS) $(BUILD)/den_test_usb \
      $(BUILD)/test_ata_6g $(BUILD)/den_test_codec $(BUILD)/den_test_i2s \
      $(BUILD)/den_test_battery $(BUILD)/den_test_power \
      $(BUILD)/den_test_codec_volume
	@set -e; for suite in $(BUILD)/test_display $(BUILD)/den_test_i2c \
	  $(CORE_TESTS) $(INPUT_TESTS) $(TIMER_TESTS) $(BUILD)/den_test_usb \
	  $(BUILD)/test_ata_6g $(BUILD)/den_test_codec $(BUILD)/den_test_i2s \
	  $(BUILD)/den_test_battery $(BUILD)/den_test_power \
	  $(BUILD)/den_test_codec_volume; do \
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
#
# Every object also depends on the root's $(DEN_PIN_STAMP), which is the record
# of which compiler is allowed to make it. The stamp is a prerequisite so the
# refusal happens before the first object rather than after eighteen of them
# (§13.11); its recipe is den-require-pinned in the root Makefile, and the path
# is absolute because this file's working directory is the lane's.
$(ARMBUILD)/%.o: ../../../shared/hal/%.c $(HEADERS) $(DEN_PIN_STAMP)
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

$(ARMBUILD)/%.o: ../../../shared/board/6g/%.c $(HEADERS) $(DEN_PIN_STAMP)
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

$(ARMBUILD)/%.o: ../../../shared/services/display/%.c $(HEADERS) $(DEN_PIN_STAMP)
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

$(ARMBUILD)/%.o: ../../../shared/services/input/%.c $(HEADERS) $(DEN_PIN_STAMP)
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
           ../../../shared/hal/den_usb.c \
           ../../../shared/hal/den_ata_6g.c \
           ../../../shared/hal/den_codec.c \
           ../../../shared/hal/den_i2s.c \
           ../../../shared/hal/den_power.c \
           ../../../shared/hal/den_mmu.c \
           ../../../shared/board/6g/den_board_6g.c \
           ../../../shared/services/display/den_fb.c \
           ../../../shared/services/display/den_pattern.c \
           ../../../shared/services/display/den_bringup.c \
           ../../../shared/services/input/den_input.c

# Derive the lvalue-macro names from the header instead of carrying a second
# list that silently drifts when a register is added. An empty result is a
# check failure below, not permission to skip the scan.
REG_LVALUE_MACROS := $(shell awk '/^\#define DEN_[A-Z0-9_]+ / && /DEN_REG/ {print $$2}' ../../../shared/hal/den_regs_s5l8702.h | paste -sd'|' -)

# The helpers that must not appear in a firmware object: floating point of any
# width and its conversions (§11.4), a divide and its modulo pairs (§1.2: this
# core has no divide instruction). The pattern is the root's $(DEN_FORBIDDEN),
# not this lane's: the copy that stood here was `__aeabi|__div|__float|__mul`,
# which misses __modsi3 and __umodsi3, the whole __fix family, and the
# neg/compare/convert helpers — so adopting the root's refuses objects the lane's
# check used to pass. It has to be single-quoted in the recipe, because the | is
# a pipe to the shell before grep ever sees it. __aeabi_lmul is allowed on
# purpose: a 64-bit multiply is neither a float nor a divide.
checks: $(ARM_OBJS)
	@echo "check  no libgcc helper (float or divide) is referenced"
	@set -e; for object in $(ARM_OBJS); do \
	  if $(ARM_NM) -u "$$object" | grep -Eq '$(DEN_FORBIDDEN)'; then \
	    echo "  FAIL: $$object carries a floating-point or divide helper:"; \
	    $(ARM_NM) -u "$$object" | grep -E '$(DEN_FORBIDDEN)'; \
	    exit 1; \
	  fi; \
	  echo "  ok $$(basename $$object)"; \
	done
	@echo "check  a header for every .c in this lane, and one only"
	@for c in $(LANE_SRC); do \
	  case "$$(basename $$c)" in \
	    den_hw_device.c) continue ;; \
	  esac; \
	  test -f $${c%.c}.h || { echo "  FAIL: $$c has no header"; exit 1; }; \
	done
	@echo "check  raw register dereferences stay in named device bodies"
	@if [ -z "$(REG_LVALUE_MACROS)" ]; then echo "  FAIL: no register lvalue macros derived from den_regs_s5l8702.h"; exit 1; fi
	@bad=$$(grep -lnE '\*[(]volatile|DEN_REG(16|32)[ (]|($(REG_LVALUE_MACROS))([^A-Za-z0-9_]|$$)' $(LANE_SRC)); \
	 status=$$?; \
	 if [ $$status -gt 1 ]; then exit $$status; fi; \
	 bad=$$(printf '%s\n' "$$bad" | grep -vE 'den_(hw_device|clock|timer|power)\.c' || true); \
	 test -z "$$bad" || { echo "  FAIL: a raw register dereference outside the named device bodies: $$bad"; exit 1; }
	@echo "checks: all passed"

clean:
	rm -rf $(BUILD) $(ARMBUILD)
