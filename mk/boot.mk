# DenPod — the boot lane's fragment (§3.1.1). Owned by the boot lane.
#
# The lane has two builds and this file carries both, because the branch that
# wrote the image and the branch that wrote the verification modules met here:
#
#   the image        bootloader/entry.S, main.c, bootloader.ld — §12.14's
#                    program at 0x22020800, inside §1.4's 129,024 bytes, with
#                    the flags of §13.8 and the pinned compiler of §13.11.
#   the modules      bootloader/den_*.c — records, bootstate, verify, sha256,
#                    ed25519, key, boot_info, boot_flow — with their suites,
#                    built by bootloader/Makefile (§13.12: one hand-written
#                    Makefile per program).
#
# It is written to be included by the root Makefile and to be invoked on its
# own, as §3.1.1 asks while the root does not exist:
#
#   make -f mk/boot.mk                    the image, the modules and every check
#   make -f mk/boot.mk boot-test          the host suites of both
#   make -f mk/boot.mk boot-modules-check the module lane's own checks
#
# Every path here is either the boot lane's own (bootloader/, mk/boot.mk,
# tests/host/boot/) or a tools-lane path that no branch has claimed yet
# (tools/image/, tools/checks/).

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += boot-all
CHECK_TARGETS += boot-checks boot-modules-check
TEST_TARGETS  += boot-test boot-modules-host

# --- the toolchain, pinned (§13.11) ---------------------------------------
# A different compiler invalidates every size in DenPod.md: 129,024, the
# reference image sizes of §1.4, the 8,976 bytes of §13.10. The build records
# the identity and refuses anything else.
BOOT_TOOLCHAIN ?= $(HOME)/.rockbox-toolchain/bin
BOOT_CROSS     := $(BOOT_TOOLCHAIN)/arm-elf-eabi-
BOOT_CC        := $(BOOT_CROSS)gcc
BOOT_OBJCOPY   := $(BOOT_CROSS)objcopy
BOOT_OBJDUMP   := $(BOOT_CROSS)objdump
BOOT_NM        := $(BOOT_CROSS)nm
BOOT_SIZE      := $(BOOT_CROSS)size
BOOT_PINNED    := 9.5.0

BOOT_PYTHON  ?= python3
BOOT_HOST_CC ?= cc

BOOT_BUILD := build/boot

# --- the flags of §13.8, all of them --------------------------------------
# -nostdinc is part of the fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h and stdbool.h are the pinned
# compiler's, and no libc of any kind is on the include path.
BOOT_GCC_INCLUDE := $(shell $(BOOT_CC) -print-file-name=include)

BOOT_WARNINGS := -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef \
                 -Wpointer-arith

# §1.2's core: ARMv5TE, built for ARM state, soft-float, no interworking.
BOOT_ARCH := -mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft

BOOT_CFLAGS := -std=c99 -O2 -ffreestanding -fno-builtin -nostdinc \
               -isystem $(BOOT_GCC_INCLUDE) \
               $(BOOT_WARNINGS) \
               -ffunction-sections -fdata-sections -fno-common \
               -fno-stack-protector -fno-unwind-tables \
               -fno-asynchronous-unwind-tables \
               -fwrapv -fno-strict-aliasing \
               $(BOOT_ARCH) \
               -Ishared/board/6g -Ishared/core -Ishared/hal \
               -Ishared/services/state -Ibootloader

# -nostdlib on purpose: a soft-float helper or a divide helper has no
# definition to link against, so a floating-point operation or a division that
# reaches the image fails here as well as in the check. §13.9 and the link
# refuse the same mistake, and the second refusal costs nothing.
BOOT_LDFLAGS := -nostdlib -Wl,--gc-sections \
                -Wl,-Map,$(BOOT_BUILD)/bootloader.map \
                -Wl,-T,bootloader/bootloader.ld

# --- sources --------------------------------------------------------------
# Explicit lists, not a wildcard: a build that silently picks up a new file is
# a build that changes when somebody saves a draft.
BOOT_IMAGE_C := bootloader/main.c \
                shared/hal/den_mmu.c \
                shared/hal/den_timer.c \
                shared/hal/den_power.c

BOOT_IMAGE_S := bootloader/entry.S

# Device code that is compiled and checked but not linked into this image:
# §9.5's log has no transport yet, and dead code in the image would only hide
# the ceiling (§1.4).
BOOT_UNLINKED_C := shared/services/state/den_crc32c.c \
                   shared/services/state/den_state_log.c

BOOT_DEVICE_C := $(BOOT_IMAGE_C) $(BOOT_UNLINKED_C)
BOOT_DEVICE_S := $(BOOT_IMAGE_S)

BOOT_OBJS := $(patsubst %.c,$(BOOT_BUILD)/obj/%.o,$(BOOT_IMAGE_C)) \
             $(patsubst %.S,$(BOOT_BUILD)/obj/%.o,$(BOOT_IMAGE_S))

# Modules that build on a Mac: no register access, no cp15.
BOOT_HOST_MODULES := shared/hal/den_mmu.c \
                     shared/services/state/den_crc32c.c \
                     shared/services/state/den_state_log.c

BOOT_HOST_SRC   := $(wildcard tests/host/boot/test_*.c)
BOOT_HOST_TESTS := $(patsubst tests/host/boot/%.c,$(BOOT_BUILD)/host/%, \
                     $(BOOT_HOST_SRC))

BOOT_ELF  := $(BOOT_BUILD)/bootloader.elf
BOOT_IPOD := $(BOOT_BUILD)/bootloader-ipod6g.ipod

.PHONY: boot-all boot-image boot-checks boot-selftest boot-test boot-clean \
        boot-modules-host boot-modules-device boot-modules-check boot-modules-clean

boot-all: boot-image boot-checks boot-modules-check

boot-image: $(BOOT_IPOD)

# --- the compiler's identity (§13.11) -------------------------------------
$(BOOT_BUILD)/toolchain.stamp:
	@mkdir -p $(BOOT_BUILD)
	@test -x $(BOOT_CC) || { \
	  echo "no compiler at $(BOOT_CC)"; \
	  echo "set BOOT_TOOLCHAIN= to the pinned arm-elf-eabi 9.5.0 toolchain"; \
	  exit 1; }
	@version="$$($(BOOT_CC) -dumpversion)"; \
	 identity="$$($(BOOT_CC) --version | head -1)"; \
	 if [ "$$version" != "$(BOOT_PINNED)" ]; then \
	   echo "REFUSED: compiler is $$version, the pin is $(BOOT_PINNED) (§13.11)"; \
	   echo "         $$identity"; \
	   exit 1; \
	 fi; \
	 echo "toolchain: $$identity"; \
	 echo "$$identity" > $@

# --- objects --------------------------------------------------------------
$(BOOT_BUILD)/obj/%.o: %.c $(BOOT_BUILD)/toolchain.stamp
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/obj/%.o: %.S $(BOOT_BUILD)/toolchain.stamp
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_CFLAGS) -MMD -MP -c $< -o $@

# --- the image ------------------------------------------------------------
$(BOOT_ELF): $(BOOT_OBJS) bootloader/bootloader.ld $(BOOT_BUILD)/toolchain.stamp
	@mkdir -p $(BOOT_BUILD)
	$(BOOT_CC) $(BOOT_CFLAGS) $(BOOT_LDFLAGS) -o $@ $(BOOT_OBJS)
	$(BOOT_SIZE) $@

$(BOOT_IPOD): $(BOOT_ELF) tools/image/den_image.py
	$(BOOT_PYTHON) tools/image/den_image.py --elf $< --out $@ \
	  --objcopy $(BOOT_OBJCOPY)

# --- the checks of §13.9 and §13.4 ---------------------------------------
boot-checks: boot-image $(patsubst %.c,$(BOOT_BUILD)/obj/%.o,$(BOOT_DEVICE_C))
	$(BOOT_PYTHON) tools/checks/den_check.py --repo . \
	  --elf $(BOOT_ELF) --ipod $(BOOT_IPOD) --objects $(BOOT_BUILD)/obj \
	  --nm $(BOOT_NM) --objdump $(BOOT_OBJDUMP) \
	  --cc "$(BOOT_CC) $(BOOT_CFLAGS)" \
	  all

# The link is the second guard on §1.4's ceiling: the MOVE region *is* the
# window the first stage leaves, so an image that does not fit cannot be
# linked, let alone flashed. This proves it refuses, because a limit nobody has
# seen refuse is a comment. --no-gc-sections is what makes the fixture reach
# the region: without it the unused array is discarded and the probe proves
# nothing, which is exactly what the first attempt at this test did.
boot-selftest-link: $(BOOT_OBJS) $(BOOT_BUILD)/toolchain.stamp
	@tmp=$$(mktemp -d); \
	trap 'rm -rf "$$tmp"' EXIT; \
	printf 'const unsigned char den_toobig[100000] = {1};\n' > "$$tmp/toobig.c"; \
	$(BOOT_CC) $(BOOT_CFLAGS) -c "$$tmp/toobig.c" -o "$$tmp/toobig.o"; \
	if $(BOOT_CC) $(BOOT_CFLAGS) -nostdlib -Wl,--no-gc-sections \
	     -Wl,-T,bootloader/bootloader.ld -o "$$tmp/toobig.elf" \
	     $(BOOT_OBJS) "$$tmp/toobig.o" > "$$tmp/log" 2>&1; then \
	  echo "  selftest link      DID NOT REFUSE an image over §1.4"; exit 1; \
	elif grep -q overflow "$$tmp/log"; then \
	  echo "  selftest link      refused, as required"; \
	else \
	  echo "  selftest link      failed for another reason:"; cat "$$tmp/log"; exit 1; \
	fi

# Each check against a fixture it must refuse, and one it must allow. A check
# that has never failed is a check nobody has seen work.
boot-selftest: boot-selftest-link $(BOOT_BUILD)/toolchain.stamp
	$(BOOT_PYTHON) tools/checks/den_check.py --repo . \
	  --elf $(BOOT_ELF) --ipod $(BOOT_IPOD) --objects $(BOOT_BUILD)/obj \
	  --nm $(BOOT_NM) --objdump $(BOOT_OBJDUMP) \
	  --cc "$(BOOT_CC) $(BOOT_CFLAGS)" \
	  selftest

# --- the host suites (§14.9) --------------------------------------------
# -Wno-unused-function is for tests/host/den_test.h, whose static string
# helper is unused by a suite that never compares strings; the harness is the
# integrator's file and not this lane's to change. Reported instead.
$(BOOT_BUILD)/host/%: tests/host/boot/%.c $(BOOT_HOST_MODULES) \
                       tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) -std=c99 -O1 -g -Wall -Wextra -Werror \
	  -Wno-unused-function \
	  -Ishared/core -Ishared/hal -Ishared/board/6g \
	  -Ishared/services/state -Itests/host \
	  -o $@ $< $(BOOT_HOST_MODULES)

boot-test: $(BOOT_HOST_TESTS)
	@fail=0; for test in $(BOOT_HOST_TESTS); do \
	  if $$test; then :; else fail=1; fi; \
	done; exit $$fail

# --- the reproducible build (§14.11) ------------------------------------
# The pinned toolchain produces a byte-identical image; that is a test rather
# than a habit. The two builds share the source and nothing else.
boot-reproducible: $(BOOT_BUILD)/toolchain.stamp
	@rm -rf $(BOOT_BUILD)/repro-a $(BOOT_BUILD)/repro-b
	@$(MAKE) --no-print-directory -f mk/boot.mk boot-image \
	  BOOT_BUILD=$(BOOT_BUILD)/repro-a >/dev/null
	@$(MAKE) --no-print-directory -f mk/boot.mk boot-image \
	  BOOT_BUILD=$(BOOT_BUILD)/repro-b >/dev/null
	@a=$$(shasum -a 256 $(BOOT_BUILD)/repro-a/bootloader-ipod6g.ipod \
	      | cut -d' ' -f1); \
	 b=$$(shasum -a 256 $(BOOT_BUILD)/repro-b/bootloader-ipod6g.ipod \
	      | cut -d' ' -f1); \
	 if [ "$$a" = "$$b" ]; then echo "reproducible: $$a"; \
	 else echo "NOT REPRODUCIBLE: $$a vs $$b"; exit 1; fi

# --- the modules, built by their own Makefile (§13.12) --------------------
# bootloader/Makefile owns the den_* programs and their suites; this fragment
# only names them for the root build, so the root has one line per program
# instead of an opinion about each. The pinned compiler is handed down rather
# than rediscovered, so the second Makefile cannot quietly use a different one
# than the image was measured with (§13.11).

BOOT_MODULE_ARGS := CC_ARM=$(BOOT_CC) CC_HOST=$(BOOT_HOST_CC)

boot-modules-host:
	$(MAKE) -C bootloader host $(BOOT_MODULE_ARGS)

boot-modules-device:
	$(MAKE) -C bootloader device $(BOOT_MODULE_ARGS)

boot-modules-check:
	$(MAKE) -C bootloader check $(BOOT_MODULE_ARGS)

boot-modules-clean:
	$(MAKE) -C bootloader clean

boot-clean: boot-modules-clean
	rm -rf $(BOOT_BUILD)

-include $(shell find $(BOOT_BUILD)/obj -name '*.d' 2>/dev/null)
