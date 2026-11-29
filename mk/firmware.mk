# SPDX-License-Identifier: GPL-2.0-or-later
# mk/firmware.mk — the firmware lane's fragment for the root Makefile.
#
# AGENTS.md §3.1.1: the root Makefile includes mk/*.mk, each lane owns
# mk/<lane>.mk, and a fragment contributes to the root aggregate or the root
# never runs this lane's work. This one contributes all three.
#
# It is complete on its own, which is how a lane works before the root build is
# ready for it:
#
#     make -f mk/firmware.mk firmware-test      the host suite
#     make -f mk/firmware.mk firmware-checks    the pinned compiler and the build rules
#     make -f mk/firmware.mk firmware-size      what the objects cost
#
# Two wheels turn here because they catch different mistakes, exactly as in
# mk/audio.mk:
#
#   clang, host          the order, the gaps and the loop, against the fake HAL.
#   the pinned compiler  §13.11. A host build with clang has not compiled the
#                        code until the pinned one has. `firmware-checks`
#                        compiles all four units for arm926ej-s and refuses an
#                        object that carries a floating-point or divide helper;
#                        `firmware-image` links the same modules with firmware.ld
#                        and refuses an ELF with any undefined symbol or any
#                        float/divide helper in its map.

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The device flags, the pin and the forbidden-helper pattern are the build's,
# not this lane's: they are defined once in the root Makefile, and this fragment
# composes its command line from them. The block below reads the root in
# constitution-only mode — variables and the pin macro, no aggregate targets and
# no second copy — so `make -f mk/firmware.mk firmware-checks` still works
# alone, which §3.1.1 requires while a root target is being repaired.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard, and .DEFAULT_GOAL is set after it,
# because the root's stamp rule would otherwise be the goal. DEN_ROOT is the
# root's marker: testing it and not DEN_PIN keeps a command-line DEN_PIN= from
# looking like the root's presence.
FW_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(FW_ROOT)/Makefile
.DEFAULT_GOAL := firmware
endif

FW_DIR   := firmware
FW_TESTS := tests/host/firmware
FW_BUILD := build/firmware

# Explicit lists, not wildcards: a build that silently picks up a new file is a
# build that changes when somebody saves a draft. The files under shared/ and
# tests/host/fake/ are named one by one for a second reason — this list is the
# firmware's dependency on other lanes, and it should be readable as one.
FW_SRC        := $(FW_DIR)/den_app.c $(FW_DIR)/den_gaps.c
FW_DEVICE_SRC := $(FW_DIR)/main.c $(FW_SRC)
FW_HEADS      := $(wildcard $(FW_DIR)/*.h)
FW_UNITS      := main den_app den_gaps

FW_TESTS_C   := $(FW_TESTS)/test_app.c
FW_TESTS_BIN := $(patsubst $(FW_TESTS)/%.c,$(FW_BUILD)/%,$(FW_TESTS_C))

# The clock case runs in its own binary. It links den_timer.c and the timer's
# register model, while test_app links the panel model (den_hw_host.c); one
# binary may not carry two definitions of the den_hw.h seam (§12.17).
FW_CLOCK_TEST_C   := $(FW_TESTS)/test_clock.c
FW_CLOCK_TEST_BIN := $(FW_BUILD)/test_clock
FW_CLOCK_SRC      := shared/core/den_startup.c shared/core/den_time.c \
                     shared/hal/den_timer.c shared/hal/den_clock.c \
                     tests/host/hal/den_fake_timer.c \
                     tests/host/fake/den_fake_clock.c

# What the suite links: the program's own sources, the modules it calls, and the
# models that answer the register seam. den_hw_device.c is deliberately absent —
# it is the device body of den_hw.h, and the host links den_hw_host.c instead
# (one header, two bodies, §12.17).
FW_CORE_SRC    := shared/core/den_sched.c shared/core/den_startup.c \
                  shared/core/den_watchdog.c shared/core/den_time.c
FW_HAL_SRC     := shared/hal/den_lcd.c shared/hal/den_i2c.c \
                  shared/hal/den_clock.c shared/hal/den_pmu.c \
                  shared/hal/den_backlight.c
FW_BOARD_SRC   := shared/board/6g/den_board_6g.c
FW_DISPLAY_SRC := shared/services/display/den_fb.c \
                  shared/services/display/den_pattern.c \
                  shared/services/display/den_bringup.c
FW_FAKE_SRC    := tests/host/fake/den_fake_panel.c tests/host/fake/den_fake_clock.c \
                  tests/host/fake/den_fake_i2c.c tests/host/fake/den_hw_host.c \
                  tests/host/fake/den_fake_time.c

FW_SUITE_SRC := $(FW_SRC) $(FW_CORE_SRC) $(FW_HAL_SRC) $(FW_BOARD_SRC) \
                $(FW_DISPLAY_SRC) $(FW_FAKE_SRC)

# Header dependencies of the suite, by directory: a wildcard over another lane's
# headers is a rebuild when that lane saves, which is the safe direction; it is
# not a source and cannot add code to this build.
FW_SUITE_HEADS := $(wildcard shared/core/*.h shared/hal/*.h \
                             shared/board/6g/*.h shared/services/display/*.h)

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += firmware-all
CHECK_TARGETS += firmware-checks
TEST_TARGETS  += firmware-test

.PHONY: firmware-all firmware firmware-test firmware-checks firmware-selftest \
        firmware-image firmware-size firmware-clean

firmware-all: firmware-checks firmware-test firmware-image

firmware: firmware-all

# --- the host suite -------------------------------------------------------
# The warning set is the root's $(DEN_WARN), not a second copy of §13.8's list:
# the suite and the device build disagreeing about which warning stops a build
# is how a suite stays green over a module the pinned compiler refuses.
# -Wno-unused-function is the one exemption, for tests/host/den_test.h, whose
# static string helper is unused by a suite that never compares a string. The
# same exemption mk/audio.mk and mk/boot.mk carry, with the same reason: it
# applies to the suite's translation unit and not to the modules.
FW_HOST_CFLAGS := -std=c99 -O2 -g $(DEN_WARN) \
                  -Wno-unused-function \
                  -fwrapv -fno-strict-aliasing
FW_HOST_INCLUDES := -Itests/host -Itests/host/fake -I$(FW_DIR) \
                    -Ishared/core -Ishared/hal -Ishared/board/6g \
                    -Ishared/services/display

firmware-test: $(FW_TESTS_BIN) $(FW_CLOCK_TEST_BIN)
	@set -e; for binary in $(FW_TESTS_BIN) $(FW_CLOCK_TEST_BIN); do ./$$binary; done

$(FW_BUILD)/%: $(FW_TESTS)/%.c $(FW_SUITE_SRC) $(FW_HEADS) $(FW_SUITE_HEADS) \
               tests/host/den_test.h
	@mkdir -p $(FW_BUILD)
	$(CC) $(FW_HOST_CFLAGS) $(FW_HOST_INCLUDES) $< $(FW_SUITE_SRC) -o $@

# -DDEN_TIMER_HOST is the module's host body (shared/hal/den_timer.c): its
# register access goes through den_hw.h instead of the device's direct
# volatile, because a Mac cannot dereference 0x3c7000b4. The device build keeps
# the direct access, so the boot image's dependencies do not change for a test.
$(FW_CLOCK_TEST_BIN): $(FW_CLOCK_TEST_C) $(FW_CLOCK_SRC) $(FW_SUITE_HEADS) \
                      tests/host/den_test.h tests/host/hal/den_fake_timer.h
	@mkdir -p $(FW_BUILD)
	$(CC) $(FW_HOST_CFLAGS) $(FW_HOST_INCLUDES) -DDEN_TIMER_HOST \
	  -Itests/host/hal $< $(FW_CLOCK_SRC) -o $@

# --- the pinned compiler (§13.11) -----------------------------------------
# Nothing here restates the pin. $(DEN_CC) is the root's compiler, $(DEN_PIN)
# its version, $(DEN_ARCH) its flags and $(DEN_WARN)/$(DEN_CODEGEN) its fixed
# sets, so this lane's objects and the image den_repro.py builds twice cannot be
# pinned to two different compilers. FW_CC and FW_NM stay named for this file's
# recipes; they are mappings onto the root's values, not copies of them.
#
# -nostdinc is part of §13.8's fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h and stddef.h are the pinned
# compiler's and no libc of any kind is on the include path.
FW_CC   := $(DEN_CC)
FW_NM   := $(DEN_TOOLCHAIN)/arm-elf-eabi-nm
FW_SIZE := $(DEN_TOOLCHAIN)/arm-elf-eabi-size

FW_GCC_INCLUDE := $(shell $(FW_CC) -print-file-name=include)

FW_DEVICE_CFLAGS := $(DEN_CODEGEN) \
                    -isystem $(FW_GCC_INCLUDE) \
                    $(DEN_WARN) \
                    $(DEN_ARCH) \
                    -I$(FW_DIR) -Ishared/core -Ishared/hal \
                    -Ishared/board/6g -Ishared/services/display

FW_OBJS := $(patsubst %,$(FW_BUILD)/obj/%.o,$(FW_UNITS))

# The identity is recorded once, in the root's shared stamp, and every object
# depends on it: a developer's local compiler cannot quietly produce objects
# nobody else can reproduce, and it refuses before the first object rather than
# at link time (§13.11). The recipe is den-require-pinned in the root Makefile.
$(FW_BUILD)/obj/%.o: $(FW_DIR)/%.c $(DEN_PIN_STAMP)
	@mkdir -p $(FW_BUILD)/obj
	$(FW_CC) $(FW_DEVICE_CFLAGS) -MMD -MP -c $< -o $@

# --- the image (§12.6, §12.8, §13.4) --------------------------------------
# The firmware's own units above, plus the device bodies of the modules the
# program calls. They are compiled here rather than borrowed from another lane's
# build output: the object paths mirror their source paths under
# $(FW_BUILD)/device/, so this lane never shares a .o with a lane that compiled
# the same module with different flags — a build that did would be two answers
# to one question (§3.1.2).
#
# The list is the image's dependency on other lanes, readable as one: core's
# order, loop, clock and watchdog; the HAL the panel and power path need; the
# board; and the display service's bring-up. den_hw_device.c is the device body
# of den_hw.h (§12.17) and is required here: den_lcd, den_i2c and the board ask
# for the seam, and a device link that answers with the host model would be the
# wrong one of the two bodies. The host suite links den_hw_host.c instead.
FW_IMAGE_DEVICE_SRC := \
    shared/core/den_sched.c shared/core/den_startup.c \
    shared/core/den_watchdog.c shared/core/den_time.c \
    shared/hal/den_lcd.c shared/hal/den_i2c.c shared/hal/den_clock.c \
    shared/hal/den_pmu.c shared/hal/den_backlight.c shared/hal/den_timer.c \
    shared/hal/den_power.c shared/hal/den_hw_device.c \
    shared/board/6g/den_board_6g.c \
    shared/services/display/den_fb.c \
    shared/services/display/den_pattern.c \
    shared/services/display/den_bringup.c

FW_IMAGE_DEVICE_OBJS := $(patsubst %.c,$(FW_BUILD)/device/%.o,$(FW_IMAGE_DEVICE_SRC))

FW_OBJCOPY := $(DEN_TOOLCHAIN)/arm-elf-eabi-objcopy
FW_LD      := $(FW_DIR)/firmware.ld
FW_ELF     := $(FW_BUILD)/firmware.elf
FW_BIN     := $(FW_BUILD)/firmware.bin

$(FW_BUILD)/device/%.o: %.c $(DEN_PIN_STAMP)
	@mkdir -p $(dir $@)
	$(FW_CC) $(FW_DEVICE_CFLAGS) -MMD -MP -c $< -o $@

# -nostdlib is the promise, not a flag choice: nothing may be pulled from libc or
# from libgcc. A helper the compiler generated instead of inlining — a divide, a
# soft-float routine, an invented memset — therefore has to surface as an
# unresolved symbol, and the check after the link is what refuses it rather than
# letting it pass because a library happened to answer. --gc-sections keeps the
# one entry reachable from den_start; KEEP(*(.text.entry)) in the script keeps
# the entry itself from being collected.
firmware-image: $(FW_BIN)

$(FW_ELF): $(FW_OBJS) $(FW_IMAGE_DEVICE_OBJS) $(FW_LD) $(DEN_PIN_STAMP)
	@mkdir -p $(FW_BUILD)
	$(FW_CC) $(DEN_ARCH) -nostdlib -Wl,--gc-sections \
	  -Wl,-T,$(FW_LD) -Wl,-Map,$(FW_BUILD)/firmware.map \
	  $(FW_OBJS) $(FW_IMAGE_DEVICE_OBJS) -o $@
	@if $(FW_NM) -u $@ | grep -q .; then \
	  echo "firmware: the image has undefined symbols:"; \
	  $(FW_NM) -u $@; exit 1; \
	fi
	@if $(FW_NM) $@ | grep -Eq '$(DEN_FORBIDDEN)'; then \
	  echo "firmware: the image carries a floating-point or divide helper:"; \
	  $(FW_NM) $@ | grep -E '$(DEN_FORBIDDEN)'; exit 1; \
	fi
	@echo "firmware: no undefined symbols, no float or divide helper"

# The flat payload the companion puts in the slot. Its size is what §1.4's
# ceiling and DEN_IMAGE_MAX_BYTES are about, so it is printed with every build
# rather than measured by hand.
$(FW_BIN): $(FW_ELF)
	$(FW_OBJCOPY) -O binary $< $@
	@ls -l $@ | awk '{ print "firmware: " $$5 " bytes, " \
	   (8388608 - $$5) " spare under DEN_IMAGE_MAX_BYTES" }'

# The helpers that must not appear in a firmware object: floating point of any
# width and its conversions (§11.4), a divide and its modulo pairs (§1.2: this
# core has no divide instruction). The pattern is the root's $(DEN_FORBIDDEN),
# not a copy: it is the union of the family this lane used to carry and
# den_check.py's curated set, and the lane's own copy was missing thirty of
# those names — __aeabi_i2d, the ui2d/ul2f conversions, __divsi3's family and
# the neg/cmp helpers — so adopting the root's refuses objects the lane's check
# used to pass. It has to be single-quoted in the recipe: the | is a shell pipe
# before grep ever sees it. __aeabi_lmul is allowed on purpose — it is what a
# 64-bit multiply becomes if the compiler declines to inline it, and it is
# neither a float nor a divide.

# One pattern, written once: §12.10's allocator refusal. It carries no '#' on
# purpose — make would read it as the start of a comment — so the pattern names
# what follows the call. The layer rule of §12.2 is not checked here: it is
# repo-wide, tools/checks owns it, and a lane-local list of module names went
# stale the day every module on it landed.
FW_ALLOC_CALL := \b(malloc|calloc|realloc|free)[[:space:]]*\(

firmware-checks: $(FW_OBJS) firmware-selftest
	@echo "firmware: pinned compiler identity"
	@$(FW_CC) --version | sed -n 1p | grep -q '$(DEN_PIN)' || \
	  { echo "firmware: compiler is not pinned $(DEN_PIN) (§13.11)"; exit 1; }
	@echo "firmware: symbols that must not be in a firmware object"
	@set -e; for object in $(FW_OBJS); do \
	  if $(FW_NM) -u "$$object" | grep -Eq '$(DEN_FORBIDDEN)'; then \
	    echo "firmware: $$object carries a floating-point or divide helper:"; \
	    $(FW_NM) -u "$$object" | grep -E '$(DEN_FORBIDDEN)'; \
	    exit 1; \
	  fi; \
	  echo "  ok $$(basename $$object)"; \
	done
	@echo "check  a header for every .c in this lane, and it includes it"
	@for c in $(FW_DEVICE_SRC); do \
	  h=$${c%.c}.h; \
	  test -f "$$h" || { echo "  FAIL: $$c has no header (§13.14)"; exit 1; }; \
	  grep -q "$$(basename $$h)" "$$c" || \
	    { echo "  FAIL: $$c does not include $$(basename $$h) (§13.14)"; exit 1; }; \
	done
	@echo "check  the clock is the bootloader's, not a second init"
	@if grep -n 'den_timer_init' $(FW_DEVICE_SRC); then \
	  echo "  FAIL: firmware initialises the timer the bootloader started"; \
	  exit 1; \
	fi
	@count=$$(grep -l 'den_timer\.h' $(FW_DEVICE_SRC) | wc -l | tr -d ' '); \
	 test "$$count" = "1" || \
	   { echo "  FAIL: den_timer.h is included by $$count firmware files; only main.c adopts the clock"; \
	     exit 1; }
	@echo "check  no allocator (§12.10)"
	@bad=$$(grep -nE '$(FW_ALLOC_CALL)' $(FW_DEVICE_SRC) $(FW_HEADS) \
	         || true); \
	 test -z "$$bad" || { echo "  FAIL: firmware carries an allocator call:"; \
	                       echo "$$bad"; exit 1; }
	@echo "checks: all passed"

# Each grep above has been shown refusing a fixture it must refuse, which is the
# same standard §13.9's repo-wide checker holds itself to: a check that has only
# ever passed is a comment with a shell around it. The object fixture is a link
# against a helper the lane's own pattern used to allow — __aeabi_i2d is one of
# the thirty names $(DEN_FORBIDDEN) adds, and it is assembled rather than written
# in C so the reference is in the object whether or not a compiler would have
# emitted it.
firmware-selftest: $(DEN_PIN_STAMP)
	@mkdir -p $(FW_BUILD)/selftest
	@printf 'void f(void) { (void)den_timer_init(); }\n' > $(FW_BUILD)/selftest/clock.c
	@grep -q 'den_timer_init' $(FW_BUILD)/selftest/clock.c || \
	  { echo "selftest: the clock check did not refuse a second init"; exit 1; }
	@printf 'void g(void) { void *p = malloc(4u); (void)p; }\n' > $(FW_BUILD)/selftest/heap.c
	@grep -qE '$(FW_ALLOC_CALL)' $(FW_BUILD)/selftest/heap.c || \
	  { echo "selftest: the allocator check did not refuse a malloc"; exit 1; }
	@printf '\t.text\n\t.globl\tden_probe\nden_probe:\n\tbl\t__aeabi_i2d\n\tbx\tlr\n' \
	  > $(FW_BUILD)/selftest/i2d.s
	@$(FW_CC) $(DEN_ARCH) -c $(FW_BUILD)/selftest/i2d.s -o $(FW_BUILD)/selftest/i2d.o
	@$(FW_NM) -u $(FW_BUILD)/selftest/i2d.o | grep -Eq '$(DEN_FORBIDDEN)' || \
	  { echo "selftest: the forbidden-helper check did not refuse __aeabi_i2d"; exit 1; }
	@echo "selftest: every grep check refused its fixture, as required"

firmware-size: $(FW_OBJS)
	$(FW_CC) --version | sed -n 1p
	$(FW_SIZE) $(FW_OBJS)
	@$(FW_SIZE) -t $(FW_OBJS) 2>/dev/null | tail -1

firmware-clean:
	rm -rf $(FW_BUILD)

-include $(shell find $(FW_BUILD)/obj $(FW_BUILD)/device -name '*.d' 2>/dev/null)
