# bootloader/Makefile — the boot chain's one program Makefile.
#
# §13.12: one hand-written Makefile per program, no generator, because a build
# you cannot read is a build you cannot audit. §13.9: the checks are targets
# here, not a checklist in a document — a rule that is only written down is a
# rule that will be broken by someone who has not read it.
#
# **This file is the one authority for the boot chain.** It owns the image and
# its linker script, the verification modules, every host suite and every check
# this lane can run. `mk/boot.mk` only names these targets for the root build:
# two Makefiles with two flag sets and two size checks is how the same program
# came to be measured two ways.
#
# Three kinds of target:
#
#   image     entry.S, main.c and bootloader.ld, with the pinned toolchain
#   modules   den_*.c, on the host and compiled for the device
#   check     §13.9's checks, including the one ceiling check: the link itself
#
#     make -C bootloader              the image and every check
#     make -C bootloader image        the image, the payload and its hash
#     make -C bootloader test         the module host suites
#     make -C bootloader host         the boot-path engine and its suites
#     make -C bootloader check-size   the linked image against LENGTH(MOVE)

BOOT_DIR := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
ROOT     := $(abspath $(BOOT_DIR)/..)

# --- the toolchain, pinned (§13.11) ---------------------------------------
# The identity is recorded once and every object depends on the stamp, so a
# developer's local compiler cannot quietly produce an image nobody else can
# reproduce. This is the firmware's stamp pattern (mk/firmware.mk) until the
# root's shared toolchain variables land.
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

# BOOT_BUILD is the single output-directory seam. mk/boot.mk passes it through
# for §14.11's two-directory comparison, and the default keeps the module host
# suite where run_suites.py has always looked for it.
BOOT_BUILD ?= $(abspath $(BOOT_DIR)/../build/bootloader)

# --- the flags of §13.8, one set -----------------------------------------
# The image and the modules are built from the same tree, in the same
# language and with the same compiler, so they are compiled with the same
# flags. A second device flag set is a second measurement of the same program.
BOOT_GCC_INCLUDE := $(shell $(BOOT_CC) -print-file-name=include)

BOOT_WARNINGS := -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef \
                 -Wpointer-arith

# §1.2's core: ARMv5TE, built for ARM state, soft-float, no interworking.
BOOT_ARCH := -mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft

# -nostdinc is part of the fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h and stdbool.h are the pinned
# compiler's, and no libc of any kind is on the include path.
#
# -Ishared/services/storage is not this lane's directory, and nothing in it is
# compiled here: the state log's header includes den_block.h for den_offset_t,
# a same-layer include the §8 checker decision legalizes, and -nostdinc gives
# the compile nowhere else to find it.
BOOT_CFLAGS := -std=c99 -O2 -ffreestanding -fno-builtin -nostdinc \
               -isystem $(BOOT_GCC_INCLUDE) \
               $(BOOT_WARNINGS) \
               -ffunction-sections -fdata-sections -fno-common \
               -fno-stack-protector -fno-unwind-tables \
               -fno-asynchronous-unwind-tables \
               -fwrapv -fno-strict-aliasing \
               $(BOOT_ARCH) \
               -I$(ROOT)/shared/board/6g -I$(ROOT)/shared/core \
               -I$(ROOT)/shared/hal \
               -I$(ROOT)/shared/services/state \
               -I$(ROOT)/shared/services/storage \
               -I$(BOOT_DIR)

# -nostdlib on purpose: a soft-float helper or a divide helper has no
# definition to link against, so a floating-point operation or a division that
# reaches the image fails here as well as in the check. §13.9 and the link
# refuse the same mistake, and the second refusal costs nothing.
BOOT_LDFLAGS := -nostdlib -Wl,--gc-sections \
                -Wl,-Map,$(BOOT_BUILD)/bootloader.map \
                -Wl,-T,$(BOOT_DIR)/bootloader.ld

# --- sources --------------------------------------------------------------
# Explicit lists, not a wildcard: a build that silently picks up a new file is
# a build that changes when somebody saves a draft.
IMAGE_C := bootloader/main.c \
           shared/hal/den_clock.c \
           shared/hal/den_mmu.c \
           shared/hal/den_timer.c \
           shared/hal/den_power.c

IMAGE_S := bootloader/entry.S

# Device code that is compiled and checked but not linked into this image:
# §9.5's log has no transport yet, and dead code in the image would only hide
# the ceiling (§1.4).
UNLINKED_C := shared/services/state/den_crc32c.c \
              shared/services/state/den_state_log.c

MODULE_UNITS := den_records den_bootstate den_verify den_boot_info \
                den_boot_flow den_sha256 den_ed25519 den_boot_key
MODULE_SRC := $(addprefix $(BOOT_DIR)/,$(addsuffix .c,$(MODULE_UNITS)))

IMAGE_OBJS := $(addprefix $(BOOT_BUILD)/obj/,$(IMAGE_C:.c=.o)) \
              $(patsubst %.S,$(BOOT_BUILD)/obj/%.o,$(IMAGE_S))
UNLINKED_OBJS := $(addprefix $(BOOT_BUILD)/obj/,$(UNLINKED_C:.c=.o))
MODULE_OBJS := $(addprefix $(BOOT_BUILD)/modules/,$(addsuffix .o,$(MODULE_UNITS)))
MODULE_STATE_OBJ := $(BOOT_BUILD)/modules/den_crc32c.o
MODULE_DEVICE_OBJS := $(MODULE_OBJS) $(MODULE_STATE_OBJ)

BOOT_ELF  := $(BOOT_BUILD)/bootloader.elf
BOOT_IPOD := $(BOOT_BUILD)/bootloader-ipod6g.ipod
STAMP     := $(BOOT_BUILD)/toolchain.stamp

# Modules that build on a Mac: no register access, no cp15. den_records is here
# because its wire layout is a contract with the companion (§9.1, §7.3) and the
# suite asserts the published table, not a copy of it.
HOST_SRC   := tests/host/boot/den_fake_disk.c tests/host/boot/den_engine.c
HOST_OBJS  := $(patsubst %.c,$(BOOT_BUILD)/host/%.o,$(notdir $(HOST_SRC)))
SUITE_OBJ  := $(BOOT_BUILD)/host/den_boot_suite.o

HOST_MODULE_OBJS := $(addprefix $(BOOT_BUILD)/host/,$(addsuffix .o,$(MODULE_UNITS))) \
                    $(BOOT_BUILD)/host/den_crc32c.o

# The module suites compile their sources straight into each test binary, as
# mk/boot.mk used to: no object here is shared with `host`, so `test` and
# `host` can be built by two root targets without writing the same file.
HOST_TEST_MODULES := $(ROOT)/bootloader/den_records.c \
                     $(ROOT)/shared/hal/den_mmu.c \
                     $(ROOT)/shared/services/state/den_crc32c.c \
                     $(ROOT)/shared/services/state/den_state_log.c

HOST_TEST_SRC := $(wildcard $(ROOT)/tests/host/boot/test_*.c)
HOST_TESTS := $(patsubst $(ROOT)/tests/host/boot/%.c,$(BOOT_BUILD)/host/%, \
                $(HOST_TEST_SRC))

# -Wno-unused-function is for tests/host/den_test.h, whose static string
# helper is unused by a suite that never compares strings; the harness is the
# integrator's file and not this lane's to change. Reported instead.
HOST_CFLAGS := -std=c99 -O2 -g $(BOOT_WARNINGS) \
               -Wno-unused-function \
               -fwrapv -fno-strict-aliasing -DHOST_TEST \
               -I$(ROOT)/tests/host -I$(BOOT_DIR) \
               -I$(ROOT)/shared/core -I$(ROOT)/shared/hal \
               -I$(ROOT)/shared/board/6g \
               -I$(ROOT)/shared/services/state \
               -I$(ROOT)/shared/services/storage

.PHONY: all image host device check image-check module-check selftest \
        selftest-link check-size check-headers check-float check-divide \
        check-checks check-key measure clean

# Keep objects that a pattern rule built: they are intermediate to make, and a
# second target should not recompile what the first one just produced.
.SECONDARY:

all: image check

# --- the compiler's identity (§13.11) -------------------------------------
$(STAMP):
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

# --- device objects -------------------------------------------------------
$(BOOT_BUILD)/obj/%.o: $(ROOT)/%.c $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/obj/%.o: $(ROOT)/%.S $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/modules/%.o: $(BOOT_DIR)/%.c $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_CFLAGS) -MMD -MP -c $< -o $@

$(MODULE_STATE_OBJ): $(ROOT)/shared/services/state/den_crc32c.c $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_CFLAGS) -MMD -MP -c -o $@ $<

# --- the image ------------------------------------------------------------
image: $(BOOT_IPOD)

$(BOOT_ELF): $(IMAGE_OBJS) $(BOOT_DIR)/bootloader.ld $(STAMP)
	@mkdir -p $(BOOT_BUILD)
	$(BOOT_CC) $(BOOT_CFLAGS) $(BOOT_LDFLAGS) -o $@ $(IMAGE_OBJS)
	$(BOOT_SIZE) $@

$(BOOT_IPOD): $(BOOT_ELF) $(ROOT)/tools/image/den_image.py
	$(BOOT_PYTHON) $(ROOT)/tools/image/den_image.py --elf $< --out $@ \
	  --objcopy $(BOOT_OBJCOPY)

# --- §13.9 — the checks this lane owns -----------------------------------
# The image checks need the linked ELF, not a sum over objects: the linker
# script's ASSERT is the ceiling, and this target reads the same expression
# back from the linked image.
check: image-check module-check

image-check: image check-size $(UNLINKED_OBJS)
	$(BOOT_PYTHON) $(ROOT)/tools/checks/den_check.py --repo $(ROOT) \
	  --elf $(BOOT_ELF) --ipod $(BOOT_IPOD) --objects $(BOOT_BUILD)/obj \
	  --nm $(BOOT_NM) --objdump $(BOOT_OBJDUMP) \
	  --cc "$(BOOT_CC) $(BOOT_CFLAGS)" \
	  all

# §1.4's ceiling as the linker expresses it: text + rodata + data may not
# exceed LENGTH(MOVE), the window below the section table. .ttb's address is
# where that window ends, so the limit is measured from the linked image
# rather than quoted from the script a second time. The link has already
# refused an overlong image; this line is the number and the spare.
check-size: $(BOOT_ELF)
	@$(BOOT_SIZE) -A $(BOOT_ELF) | awk '\
	  $$1 == ".text"   { text = $$2; base = $$3 } \
	  $$1 == ".rodata" { rodata = $$2 } \
	  $$1 == ".data"   { data = $$2 } \
	  $$1 == ".ttb"    { limit = $$3 - base } \
	  END { \
	    used = text + rodata + data; \
	    if (limit == 0) { \
	      print "check-size: no .ttb section in the linked image"; exit 1; \
	    } \
	    printf "check-size: %d bytes of text+rodata+data against LENGTH(MOVE)=%d (%d spare, linked image)\n", \
	           used, limit, limit - used; \
	    if (used > limit) { print "check-size: over the MOVE window"; exit 1; } \
	  }'

module-check: $(MODULE_DEVICE_OBJS) check-headers check-float check-divide \
              check-checks check-key

# "A header for every .c, and one only": a module without a public contract is
# a module nobody can check the layering of.
check-headers:
	@missing=0; for f in $(MODULE_SRC); do h=$${f%.c}.h; \
	  if [ ! -f "$$h" ]; then echo "missing header: $$h"; missing=1; fi; done; \
	  for f in $(BOOT_DIR)/*.h; do c=$${f%.h}.c; \
	  if [ ! -f "$$c" ] && [ "$$(basename $$f)" != "den_boot_types.h" ] \
	     && [ "$$(basename $$f)" != "den_sector_io.h" ]; then \
	    echo "header without a module: $$f"; missing=1; fi; done; \
	  if [ $$missing -ne 0 ]; then exit 1; fi; \
	  echo "check-headers: ok ($(words $(MODULE_SRC)) modules)"

# "No soft-float helpers in the map": floating point anywhere in an image is a
# refusal, not a preference (§11.4). The helpers are the tell, because a float
# operation on this core is a call.
check-float: $(MODULE_DEVICE_OBJS)
	@bad=$$(for o in $(MODULE_DEVICE_OBJS); do \
	  $(BOOT_NM) -u "$$o" 2>/dev/null | \
	    grep -E '__(aeabi_[df]|adddf|subdf|muldf|divdf|addsf|mulsf|divsf|fixdf|floatsi)' ; \
	  done); \
	  if [ -n "$$bad" ]; then echo "floating point in a boot object:"; echo "$$bad"; exit 1; fi; \
	  echo "check-float: ok"

# "Which objects call a divide helper": one named object is enough to find it (§11.4).
check-divide: $(MODULE_DEVICE_OBJS)
	@found=0; for o in $(MODULE_DEVICE_OBJS); do \
	  if $(BOOT_NM) -u "$$o" 2>/dev/null | grep -qE '__aeabi_(i|u)div|__aeabi_uldivmod'; then \
	    echo "divide helper in $$o"; found=1; fi; done; \
	  if [ $$found -ne 0 ]; then exit 1; fi; \
	  echo "check-divide: ok"

# §13.15: a check that has never refused anything is a check in an unknown state, so
# each of these two is shown refusing a probe that really does contain what it looks
# for. If the probe stops being rejected, the check has stopped working.
check-checks: $(BOOT_BUILD)/probe_float.o $(BOOT_BUILD)/probe_divide.o
	@if $(BOOT_NM) -u $(BOOT_BUILD)/probe_float.o | grep -qE '__(aeabi_[df]|adddf|subdf|muldf|divdf)'; then \
	  echo "check-checks: check-float rejects a float"; \
	else echo "check-checks: check-float would NOT reject floating point"; exit 1; fi
	@if $(BOOT_NM) -u $(BOOT_BUILD)/probe_divide.o | grep -qE '__aeabi_(i|u)div|__aeabi_uldivmod'; then \
	  echo "check-checks: check-divide rejects a divide"; \
	else echo "check-checks: check-divide would NOT reject a divide"; exit 1; fi

$(BOOT_BUILD)/probe_float.o: $(ROOT)/tests/host/boot/probe_float.c $(STAMP)
	@mkdir -p $(BOOT_BUILD)
	@$(BOOT_CC) $(BOOT_CFLAGS) -c -o $@ $<

$(BOOT_BUILD)/probe_divide.o: $(ROOT)/tests/host/boot/probe_divide.c $(STAMP)
	@mkdir -p $(BOOT_BUILD)
	@$(BOOT_CC) $(BOOT_CFLAGS) -c -o $@ $<

# §10.4 and the header comment in den_boot_key.c: the development key signs for
# anyone with this repository, so a release build must refuse to be made with it.
# The comparison is the 32 public bytes' SHA-256, not the key id: the id is a label
# (den_boot_key.h), and changing it must not turn a development build into a release.
# The selftest is the §13.15 half: a gate that has never refused anything is a gate
# in an unknown state, so it is shown refusing the development key (with its own id
# and with a changed one) and accepting a different key.
check-key:
	@$(BOOT_PYTHON) $(BOOT_DIR)/check_key.py $(if $(filter 1,$(DEN_RELEASE)),--release,)
	@$(BOOT_PYTHON) $(BOOT_DIR)/check_key.py --selftest

# The link is the second guard on §1.4's ceiling: the MOVE region *is* the
# window the first stage leaves, so an image that does not fit cannot be
# linked, let alone flashed. This proves it refuses, because a limit nobody has
# seen refuse is a comment. --no-gc-sections is what makes the fixture reach
# the region: without it the unused array is discarded and the probe proves
# nothing, which is exactly what the first attempt at this test did.
selftest: selftest-link $(STAMP)
	$(BOOT_PYTHON) $(ROOT)/tools/checks/den_check.py --repo $(ROOT) \
	  --elf $(BOOT_ELF) --ipod $(BOOT_IPOD) --objects $(BOOT_BUILD)/obj \
	  --nm $(BOOT_NM) --objdump $(BOOT_OBJDUMP) \
	  --cc "$(BOOT_CC) $(BOOT_CFLAGS)" \
	  selftest

selftest-link: $(IMAGE_OBJS) $(STAMP)
	@tmp=$$(mktemp -d); \
	trap 'rm -rf "$$tmp"' EXIT; \
	printf 'const unsigned char den_toobig[100000] = {1};\n' > "$$tmp/toobig.c"; \
	$(BOOT_CC) $(BOOT_CFLAGS) -c "$$tmp/toobig.c" -o "$$tmp/toobig.o"; \
	if $(BOOT_CC) $(BOOT_CFLAGS) -nostdlib -Wl,--no-gc-sections \
	     -Wl,-T,$(BOOT_DIR)/bootloader.ld -o "$$tmp/toobig.elf" \
	     $(IMAGE_OBJS) "$$tmp/toobig.o" > "$$tmp/log" 2>&1; then \
	  echo "  selftest link      DID NOT REFUSE an image over §1.4"; exit 1; \
	elif grep -q overflow "$$tmp/log"; then \
	  echo "  selftest link      refused, as required"; \
	else \
	  echo "  selftest link      failed for another reason:"; cat "$$tmp/log"; exit 1; \
	fi

# --- host suites (§14.9) -------------------------------------------------
host: $(BOOT_BUILD)/host/den_engine $(BOOT_BUILD)/host/den_boot_suite
	@$(BOOT_BUILD)/host/den_boot_suite $(ROOT)/tests/host/boot/vectors.txt
	@DEN_BOOT_ENGINE=$(BOOT_BUILD)/host/den_engine \
	  $(BOOT_PYTHON) $(ROOT)/tests/host/boot/run_suites.py

$(BOOT_BUILD)/host/den_engine: $(HOST_OBJS) $(HOST_MODULE_OBJS)
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) -o $@ $^

$(BOOT_BUILD)/host/den_boot_suite: $(SUITE_OBJ) $(HOST_MODULE_OBJS)
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) -o $@ $^

$(BOOT_BUILD)/host/%.o: $(ROOT)/tests/host/boot/%.c
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -MMD -MP -c -o $@ $<

$(BOOT_BUILD)/host/%.o: $(BOOT_DIR)/%.c
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -MMD -MP -c -o $@ $<

$(BOOT_BUILD)/host/%.o: $(ROOT)/shared/hal/%.c
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -MMD -MP -c -o $@ $<

$(BOOT_BUILD)/host/den_crc32c.o: $(ROOT)/shared/services/state/den_crc32c.c
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -MMD -MP -c -o $@ $<

$(BOOT_BUILD)/host/%: $(ROOT)/tests/host/boot/%.c $(HOST_TEST_MODULES) \
                       $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(HOST_TEST_MODULES)

test: $(HOST_TESTS)
	@fail=0; for test in $(HOST_TESTS); do \
	  if $$test; then :; else fail=1; fi; \
	done; exit $$fail

# --- the modules, for sizes and symbols ----------------------------------
device: $(MODULE_DEVICE_OBJS)

# §13.10's number, re-measured rather than quoted.
measure: $(BOOT_BUILD)/modules/den_ed25519.o
	@echo "text+rodata for one ed25519 verification, from a pinned-toolchain object:"
	@$(BOOT_SIZE) -A $(BOOT_BUILD)/modules/den_ed25519.o | grep -E '^\.(text|rodata)'
	@$(BOOT_SIZE) $(BOOT_BUILD)/modules/den_ed25519.o

clean:
	rm -rf $(BOOT_BUILD)

-include $(shell find $(BOOT_BUILD)/obj $(BOOT_BUILD)/modules $(BOOT_BUILD)/host \
                    -name '*.d' 2>/dev/null)
