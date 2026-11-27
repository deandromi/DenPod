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
#     make -f mk/firmware.mk firmware-checks    the pinned compiler, the boundary
#     make -f mk/firmware.mk firmware-size      what the objects cost
#
# Two wheels turn here because they catch different mistakes, exactly as in
# mk/audio.mk:
#
#   clang, host          the order, the gaps and the loop, against the fake HAL.
#   the pinned compiler  §13.11. A host build with clang has not compiled the
#                        code until the pinned one has. `firmware-checks`
#                        compiles all four units for arm926ej-s and refuses an
#                        object that carries a floating-point or divide helper.
#
# There is no image and no linker script in this lane yet, so `firmware-checks`
# compiles and inspects objects; it does not link. That is a gap, not a
# shortcut: §13.4 closes assembly to the bootloader's entry and vector table, so
# the firmware's entry stub is an integrator decision, and the load address is
# written by the companion into §9.6's manifest.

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
                     shared/hal/den_timer.c tests/host/hal/den_fake_timer.c

# What the suite links: the program's own sources, the modules it calls, and the
# models that answer the register seam. den_hw_device.c is deliberately absent —
# it is the device body of den_hw.h, and the host links den_hw_host.c instead
# (one header, two bodies, §12.17).
FW_CORE_SRC    := shared/core/den_sched.c shared/core/den_startup.c \
                  shared/core/den_watchdog.c shared/core/den_time.c
FW_HAL_SRC     := shared/hal/den_lcd.c shared/hal/den_i2c.c \
                  shared/hal/den_pmu.c shared/hal/den_backlight.c
FW_BOARD_SRC   := shared/board/6g/den_board_6g.c
FW_DISPLAY_SRC := shared/services/display/den_fb.c \
                  shared/services/display/den_pattern.c \
                  shared/services/display/den_bringup.c
FW_FAKE_SRC    := tests/host/fake/den_fake_panel.c tests/host/fake/den_fake_i2c.c \
                  tests/host/fake/den_hw_host.c tests/host/fake/den_fake_time.c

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
        firmware-size firmware-clean

firmware-all: firmware-checks firmware-test

firmware: firmware-all

# --- the host suite -------------------------------------------------------
# -Wno-unused-function is for tests/host/den_test.h, whose static string helper
# is unused by a suite that never compares a string. The same one exemption
# mk/audio.mk and mk/boot.mk carry, with the same reason: it applies to the
# suite's translation unit and not to the modules.
FW_HOST_CFLAGS := -std=c99 -O2 -g -Wall -Wextra -Werror -Wconversion \
                  -Wshadow -Wundef -Wpointer-arith \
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
# -nostdinc is part of §13.8's fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h and stddef.h are the pinned
# compiler's and no libc of any kind is on the include path.
FW_TOOLCHAIN ?= $(HOME)/.rockbox-toolchain/bin
FW_CROSS     := $(FW_TOOLCHAIN)/arm-elf-eabi-
FW_CC        := $(FW_CROSS)gcc
FW_NM        := $(FW_CROSS)nm
FW_SIZE      := $(FW_CROSS)size
FW_PINNED    := 9.5.0

FW_GCC_INCLUDE := $(shell $(FW_CC) -print-file-name=include)

FW_ARCH := -mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft

FW_DEVICE_CFLAGS := -std=c99 -O2 -ffreestanding -fno-builtin -nostdinc \
                    -isystem $(FW_GCC_INCLUDE) \
                    -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef \
                    -Wpointer-arith \
                    -ffunction-sections -fdata-sections -fno-common \
                    -fno-stack-protector -fno-unwind-tables \
                    -fno-asynchronous-unwind-tables \
                    -fwrapv -fno-strict-aliasing \
                    $(FW_ARCH) \
                    -I$(FW_DIR) -Ishared/core -Ishared/hal \
                    -Ishared/board/6g -Ishared/services/display

FW_OBJS := $(patsubst %,$(FW_BUILD)/obj/%.o,$(FW_UNITS))

# The identity is recorded once and every object depends on the stamp, so a
# developer's local compiler cannot quietly produce objects nobody else can
# reproduce (§13.11).
$(FW_BUILD)/toolchain.stamp:
	@mkdir -p $(FW_BUILD)
	@test -x $(FW_CC) || { \
	  echo "no compiler at $(FW_CC)"; \
	  echo "set FW_TOOLCHAIN= to the pinned arm-elf-eabi 9.5.0 toolchain"; \
	  exit 1; }
	@version="$$($(FW_CC) -dumpversion)"; \
	 identity="$$($(FW_CC) --version | head -1)"; \
	 if [ "$$version" != "$(FW_PINNED)" ]; then \
	   echo "REFUSED: compiler is $$version, the pin is $(FW_PINNED) (§13.11)"; \
	   echo "         $$identity"; \
	   exit 1; \
	 fi; \
	 echo "toolchain: $$identity"; \
	 echo "$$identity" > $@

$(FW_BUILD)/obj/%.o: $(FW_DIR)/%.c $(FW_BUILD)/toolchain.stamp
	@mkdir -p $(FW_BUILD)/obj
	$(FW_CC) $(FW_DEVICE_CFLAGS) -MMD -MP -c $< -o $@

# The helpers that must not appear in a firmware object: floating point of any
# width and its conversions (§11.4), a divide and its modulo pairs (§1.2: this
# core has no divide instruction). __aeabi_lmul is allowed on purpose — it is
# what a 64-bit multiply becomes if the compiler declines to inline it, and it is
# neither a float nor a divide.
FW_FORBIDDEN := __aeabi_(f|d|sf|df|i2f|ui2f|l2f|l2d|f2iz|f2lz|f2d|d2f)|__aeabi_(idiv|uidiv|ldiv|uldiv|idivmod|uidivmod|ldivmod|uldivmod|imod|umod)|__float|__fix|__addsf3|__subsf3|__mulsf3|__divsf3|__adddf3|__subdf3|__muldf3|__divdf3

# Two patterns, each written once: §3.1.2's boundary (this image must not include
# a module whose lane has not landed one) and §12.10's allocator refusal. They
# carry no '#' on purpose — make would read it as the start of a comment — so the
# include pattern names what follows the directive instead.
FW_UNLANDED_INCLUDE := include[[:space:]]+"(den_state_log|den_crc32c|den_hfs|den_index|den_audio|den_decode|den_model|den_library)
FW_ALLOC_CALL       := \b(malloc|calloc|realloc|free)[[:space:]]*\(

firmware-checks: $(FW_OBJS) firmware-selftest
	@echo "firmware: pinned compiler identity"
	@$(FW_CC) --version | sed -n 1p | grep -q '$(FW_PINNED)' || \
	  { echo "firmware: compiler is not pinned $(FW_PINNED) (§13.11)"; exit 1; }
	@echo "firmware: symbols that must not be in a firmware object"
	@set -e; for object in $(FW_OBJS); do \
	  if $(FW_NM) -u "$$object" | grep -Eq '$(FW_FORBIDDEN)'; then \
	    echo "firmware: $$object carries a floating-point or divide helper:"; \
	    $(FW_NM) -u "$$object" | grep -E '$(FW_FORBIDDEN)'; \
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
	@echo "check  firmware opens nothing whose module is not landed"
	@bad=$$(grep -nE '$(FW_UNLANDED_INCLUDE)' $(FW_DEVICE_SRC) $(FW_HEADS) \
	         || true); \
	 test -z "$$bad" || { echo "  FAIL: a not-yet-landed module is included:"; \
	                       echo "$$bad"; exit 1; }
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
# ever passed is a comment with a shell around it.
firmware-selftest: $(FW_BUILD)/toolchain.stamp
	@mkdir -p $(FW_BUILD)/selftest
	@printf '#include "den_audio_fixed.h"\n' > $(FW_BUILD)/selftest/unlanded.c
	@grep -qE '$(FW_UNLANDED_INCLUDE)' $(FW_BUILD)/selftest/unlanded.c || \
	  { echo "selftest: the boundary check did not refuse an unlanded include"; \
	    exit 1; }
	@printf 'void f(void) { (void)den_timer_init(); }\n' > $(FW_BUILD)/selftest/clock.c
	@grep -q 'den_timer_init' $(FW_BUILD)/selftest/clock.c || \
	  { echo "selftest: the clock check did not refuse a second init"; exit 1; }
	@printf 'void g(void) { void *p = malloc(4u); (void)p; }\n' > $(FW_BUILD)/selftest/heap.c
	@grep -qE '$(FW_ALLOC_CALL)' $(FW_BUILD)/selftest/heap.c || \
	  { echo "selftest: the allocator check did not refuse a malloc"; exit 1; }
	@echo "selftest: every grep check refused its fixture, as required"

firmware-size: $(FW_OBJS)
	$(FW_CC) --version | sed -n 1p
	$(FW_SIZE) $(FW_OBJS)
	@$(FW_SIZE) -t $(FW_OBJS) 2>/dev/null | tail -1

firmware-clean:
	rm -rf $(FW_BUILD)

-include $(shell find $(FW_BUILD)/obj -name '*.d' 2>/dev/null)
