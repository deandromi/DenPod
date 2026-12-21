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
# Its compiler, its pin, its flags and its forbidden-helper pattern are not its
# own: they are the build's, defined once in the root Makefile's constitution
# (§13.8, §13.11) and read here. This file owns the targets and the source
# lists; the values that decide what a byte becomes live in one file.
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

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The compiler, the pin, the warning set, the code-generation set, the core and
# the forbidden-helper pattern are the build's, not this program's. They are
# defined once, in the root Makefile, and this file composes its command line
# from them: DEN_CC, DEN_PIN, DEN_WARN, DEN_CODEGEN, DEN_ARCH, DEN_FORBIDDEN and
# the den-require-pinned recipe. The block below reads the root in
# constitution-only mode — variables and the pin macro, no aggregate targets and
# no second copy — so `make -C bootloader` works alone, which is what every
# command in the header above does.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# any lane's fragment through its own mk/*.mk wildcard. .DEFAULT_GOAL is set
# after it, because the root's stamp rule would otherwise be this file's goal.
# DEN_ROOT is the root's marker: testing it and not DEN_PIN keeps a command-line
# DEN_PIN= from looking like the root's presence.
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(ROOT)/Makefile
.DEFAULT_GOAL := all
endif

# --- the toolchain, pinned (§13.11) ---------------------------------------
# The identity is recorded once, in the stamp below, and every object depends on
# it, so a developer's local compiler cannot quietly produce an image nobody
# else can reproduce. The install and the version are the root's DEN_TOOLCHAIN
# and DEN_PIN; BOOT_CC and its neighbours are mappings onto them for this file's
# recipes, not copies of them, so `make -C bootloader DEN_TOOLCHAIN=…` is the
# one way to point this build at another install. There is no BOOT_TOOLCHAIN and
# no BOOT_PINNED: a second name for a pinned value is a second copy waiting to
# disagree, which is the fault §13.11 records.
BOOT_CROSS   := $(DEN_TOOLCHAIN)/arm-elf-eabi-
BOOT_CC      := $(DEN_CC)
BOOT_OBJCOPY := $(BOOT_CROSS)objcopy
BOOT_OBJDUMP := $(BOOT_CROSS)objdump
BOOT_NM      := $(BOOT_CROSS)nm
BOOT_SIZE    := $(BOOT_CROSS)size

BOOT_PYTHON  ?= python3
BOOT_HOST_CC ?= cc

# BOOT_BUILD is the single output-directory seam. mk/boot.mk passes it through
# for §14.11's two-directory comparison, and the default keeps the module host
# suite where run_suites.py has always looked for it.
BOOT_BUILD ?= $(abspath $(BOOT_DIR)/../build/bootloader)

# --- the key, and where a release build finds it (§10.4) ------------------
# DEN_KEY_DIR is the directory holding den_boot_key.c and den_boot_key.h that a
# build compiles in. It defaults to the development key in Layer 3
# (shared/services/state/, home of the one crypto implementation both programs
# share), so every default target is unchanged:
#
#   make -f mk/boot.mk boot-image DEN_RELEASE=1 DEN_KEY_DIR=/path/to/release/key
#
# A release key is a whole directory, not a header swap: den_verify.c includes
# den_boot_key.h for DEN_BOOT_KEY_ID, and den_boot_key.c defines the public
# bytes. Both must come from the same directory, or a release image would carry
# the release id over the development key -- the exact mix check-key exists to
# refuse. BOOT_KEY_INCLUDE therefore names the key directory, and only when it
# is another directory, so a default build's command line does not change.
#
# The host suites never see it: they always build the key from
# shared/services/state/, so the development key still signs every vector test
# whatever DEN_KEY_DIR says.
#
# DEN_KEY_DIR is part of the configuration, not a search path: the objects that
# include the header embed the id and the bytes. Their .d files name the key
# directory by absolute path, so a build that switches it in one BOOT_BUILD is
# a configuration change -- give it its own BOOT_BUILD, or clean first.
DEN_KEY_DIR ?= $(ROOT)/shared/services/state
BOOT_KEY_INCLUDE := $(if $(filter-out $(ROOT)/shared/services/state,$(DEN_KEY_DIR)),-I$(DEN_KEY_DIR))
# -I$(ROOT)/shared/services/state is in BOOT_CFLAGS ahead of BOOT_KEY_INCLUDE,
# so -I order alone cannot shadow the default key when DEN_KEY_DIR is another
# directory. The key directory's header is therefore force-included too: its
# guard makes the later #include "den_boot_key.h" a no-op, so the id and the
# public key declaration are DEN_KEY_DIR's in every device C object. It is not
# in BOOT_CFLAGS because entry.S is assembled with those flags and a C header
# is not assembly.
BOOT_KEY_FORCE := $(if $(filter-out $(ROOT)/shared/services/state,$(DEN_KEY_DIR)),-include $(DEN_KEY_DIR)/den_boot_key.h)

# --- the flags of §13.8, one set, and it is the build's -------------------
# The image and the modules are built from the same tree, in the same
# language and with the same compiler, so they are compiled with the same
# flags — and those flags are not this file's. $(DEN_CODEGEN) is §13.8's fixed
# set, $(DEN_WARN) its warnings, $(DEN_ARCH) §1.2's core; all three are defined
# once in the root Makefile, and this file adds only what a compiler needs told
# about this program: where its own freestanding headers are and where the
# sources are. A second device flag set is a second measurement of the same
# program, and a lane's copy of the warning set is how a lane builds objects the
# pinned gate would refuse (§13.11).
BOOT_GCC_INCLUDE := $(shell $(BOOT_CC) -print-file-name=include)

# -nostdinc is part of the fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h and stdbool.h are the pinned
# compiler's, and no libc of any kind is on the include path.
#
# -Ishared/services/storage is not this lane's directory, and nothing in it is
# compiled here: the state log's header includes den_block.h for den_offset_t,
# a same-layer include the §8 checker decision legalizes, and -nostdinc gives
# the compile nowhere else to find it.
BOOT_CFLAGS := $(DEN_CODEGEN) \
               -isystem $(BOOT_GCC_INCLUDE) \
               $(DEN_WARN) \
               $(DEN_ARCH) \
               -I$(ROOT)/shared/board/6g -I$(ROOT)/shared/core \
               -I$(ROOT)/shared/hal \
               -I$(ROOT)/shared/services/state \
               -I$(ROOT)/shared/services/storage \
               $(BOOT_KEY_INCLUDE) \
               -I$(BOOT_DIR)

# What a C compile of this program uses: BOOT_CFLAGS plus the forced key header,
# which is empty unless DEN_KEY_DIR is another directory. entry.S keeps
# BOOT_CFLAGS alone.
BOOT_C_CFLAGS := $(BOOT_CFLAGS) $(BOOT_KEY_FORCE)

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
           bootloader/den_boot_mem.c \
           bootloader/den_boot_splash.c \
           bootloader/den_boot_disk.c \
           bootloader/den_boot_diag.c \
           bootloader/den_boot_dfu.c \
           bootloader/den_boot_flow.c \
           bootloader/den_boot_refuse.c \
           bootloader/den_boot_service.c \
           shared/services/state/den_bootstate.c \
           shared/services/state/den_boot_info.c \
           bootloader/den_verify.c \
           shared/services/state/den_records.c \
           shared/services/state/den_state_log.c \
           shared/services/state/den_sha256.c \
           shared/services/state/den_ed25519.c \
           shared/services/state/den_boot_key.c \
           shared/core/den_time.c \
           shared/board/6g/den_board_6g.c \
           shared/hal/den_backlight.c \
           shared/hal/den_clock.c \
           shared/hal/den_hw_device.c \
           shared/hal/den_i2c.c \
           shared/hal/den_lcd.c \
           shared/hal/den_mmu.c \
           shared/hal/den_pmu.c \
           shared/hal/den_power.c \
           shared/hal/den_timer.c \
           shared/hal/den_usb.c \
           shared/services/state/den_crc32c.c \
           shared/services/storage/den_ata.c \
           shared/services/storage/den_block.c \
           shared/services/storage/den_msc.c

IMAGE_S := bootloader/entry.S

UNLINKED_C :=

MODULE_UNITS := den_verify den_boot_flow den_boot_diag den_boot_dfu den_boot_refuse
MODULE_STATE_UNITS := den_crc32c den_records den_bootstate den_boot_info \
                      den_sha256 den_ed25519 den_boot_key
MODULE_SRC := $(addprefix $(BOOT_DIR)/,$(addsuffix .c,$(MODULE_UNITS)))

IMAGE_OBJS := $(addprefix $(BOOT_BUILD)/obj/,$(IMAGE_C:.c=.o)) \
              $(patsubst %.S,$(BOOT_BUILD)/obj/%.o,$(IMAGE_S))
UNLINKED_OBJS := $(addprefix $(BOOT_BUILD)/obj/,$(UNLINKED_C:.c=.o))
MODULE_OBJS := $(addprefix $(BOOT_BUILD)/modules/,$(addsuffix .o,$(MODULE_UNITS)))
MODULE_STATE_OBJS := $(addprefix $(BOOT_BUILD)/modules/,$(addsuffix .o,$(MODULE_STATE_UNITS)))
MODULE_DEVICE_OBJS := $(MODULE_OBJS) $(MODULE_STATE_OBJS)

BOOT_ELF  := $(BOOT_BUILD)/bootloader.elf
BOOT_IPOD := $(BOOT_BUILD)/bootloader-ipod6g.ipod
STAMP     := $(BOOT_BUILD)/toolchain.stamp

# Modules that build on a Mac: no register access, no cp15. den_records is here
# because its wire layout is a contract with the companion (§9.1, §7.3) and the
# suite asserts the published table, not a copy of it.
HOST_SRC   := tests/host/boot/den_fake_disk.c tests/host/boot/den_engine.c
HOST_OBJS  := $(patsubst %.c,$(BOOT_BUILD)/host/%.o,$(notdir $(HOST_SRC)))
SUITE_OBJ  := $(BOOT_BUILD)/host/den_boot_suite.o

HOST_MODULE_OBJS := $(addprefix $(BOOT_BUILD)/host/,$(addsuffix .o,$(MODULE_UNITS) $(MODULE_STATE_UNITS)))

# The module suites compile their sources straight into each test binary, as
# mk/boot.mk used to: no object here is shared with `host`, so `test` and
# `host` can be built by two root targets without writing the same file.
HOST_TEST_MODULES := $(ROOT)/shared/services/state/den_records.c \
                     $(ROOT)/shared/hal/den_mmu.c \
                     $(ROOT)/shared/services/state/den_crc32c.c \
                     $(ROOT)/shared/services/state/den_state_log.c

HOST_TEST_SRC := $(filter-out $(ROOT)/tests/host/boot/test_boot_powercut.c, \
                    $(wildcard $(ROOT)/tests/host/boot/test_*.c))
HOST_TESTS := $(patsubst $(ROOT)/tests/host/boot/%.c,$(BOOT_BUILD)/host/%, \
                $(HOST_TEST_SRC)) \
              $(BOOT_BUILD)/host/test_boot_powercut

# Two suites bring their own bodies: the splash runs the real HAL against the
# panel model, and the disk runs the real ATA protocol against a model port.
# Neither belongs in HOST_TEST_MODULES, which every other suite links.
SPLASH_TEST_SRC := $(ROOT)/bootloader/den_boot_splash.c \
                   $(ROOT)/shared/core/den_time.c \
                   $(ROOT)/shared/board/6g/den_board_6g.c \
                   $(ROOT)/shared/hal/den_backlight.c \
                   $(ROOT)/shared/hal/den_clock.c \
                   $(ROOT)/shared/hal/den_i2c.c \
                   $(ROOT)/shared/hal/den_lcd.c \
                   $(ROOT)/shared/hal/den_pmu.c \
                   $(ROOT)/tests/host/fake/den_hw_host.c \
                   $(ROOT)/tests/host/fake/den_fake_panel.c \
                   $(ROOT)/tests/host/fake/den_fake_clock.c \
                   $(ROOT)/tests/host/fake/den_fake_i2c.c \
                   $(ROOT)/tests/host/fake/den_fake_hw.c

DISK_TEST_SRC := $(ROOT)/bootloader/den_boot_disk.c \
                 $(ROOT)/bootloader/den_verify.c \
                 $(ROOT)/shared/services/state/den_sha256.c \
                 $(ROOT)/shared/services/state/den_ed25519.c \
                 $(ROOT)/shared/services/state/den_boot_key.c \
                 $(ROOT)/shared/services/state/den_records.c \
                 $(ROOT)/shared/services/state/den_crc32c.c \
                 $(ROOT)/shared/services/storage/den_ata.c \
                 $(ROOT)/shared/services/storage/den_block.c

# The step-4 probe reads through the sector seam only, so its suite links the
# probe and a sector model and nothing else: no HAL, no panel.
DIAG_TEST_SRC := $(ROOT)/bootloader/den_boot_diag.c

# The DFU hold is a pure policy module over an injected wheel reader and clock,
# so its suite links that one body and no HAL.
DFU_TEST_SRC := $(ROOT)/bootloader/den_boot_dfu.c

# The power-cut sweep drives the boot state and the record layer under it, so its
# suite names those bodies: den_bootstate is not in HOST_TEST_MODULES, and linking
# it into every other suite would grow suites that never call it.
POWERCUT_TEST_SRC := $(ROOT)/shared/services/state/den_bootstate.c \
                     $(ROOT)/shared/services/state/den_records.c \
                     $(ROOT)/shared/services/state/den_crc32c.c

SERVICE_TEST_SRC := $(ROOT)/bootloader/den_boot_service.c \
                    $(ROOT)/bootloader/den_boot_disk.c \
                    $(SPLASH_TEST_SRC) \
                    $(ROOT)/shared/services/state/den_state_log.c \
                    $(ROOT)/shared/services/state/den_crc32c.c \
                    $(ROOT)/shared/services/state/den_records.c \
                    $(ROOT)/shared/services/storage/den_ata.c \
                    $(ROOT)/shared/services/storage/den_block.c \
                    $(ROOT)/shared/services/storage/den_msc.c \
                    $(ROOT)/shared/hal/den_usb.c \
                    $(ROOT)/tests/host/fake/den_fake_time.c

# The splash's own suite brings the panel model; the probe's brings a sector
# device. Both name their sources explicitly for the same reason.
# The warning set is the root's $(DEN_WARN), not a second copy of §13.8's list:
# a suite and the device build disagreeing about which warning stops a build is
# how a suite stays green over a module the pinned compiler refuses.
# -Wno-unused-function is for tests/host/den_test.h, whose static string
# helper is unused by a suite that never compares strings; the harness is the
# integrator's file and not this lane's to change. Reported instead.
HOST_CFLAGS := -std=c99 -O2 -g $(DEN_WARN) \
               -Wno-unused-function \
               -fwrapv -fno-strict-aliasing -DHOST_TEST -DDEN_BOOT_HOST \
               -I$(ROOT)/tests/host -I$(ROOT)/tests/host/fake -I$(BOOT_DIR) \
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
# The refusal is the root's recipe, not a copy of it: den-require-pinned prints
# the compiler's identity, refuses one whose -dumpversion is not DEN_PIN, and
# records the identity in the stamp that every object rule below depends on.
# This program keeps its stamp inside its own build directory, because BOOT_BUILD
# is the seam the tools lane builds an image through twice (§14.11) and two
# builds sharing one stamp would be one build.
#
# The constitution is the prerequisite: the pin, the refusal and the compiler's
# path all live in the root Makefile now, so a changed pin rebuilds the stamp and
# is checked again. FORCE makes the check run on every invocation, so a compiler
# swapped at the same path is caught at once; the stamp file itself is rewritten
# only when the recorded identity actually changes (cmp -s against a fresh
# temp), so an unchanged identity preserves the stamp's mtime and every object
# that depends on it stays up to date on an incremental build.
.PHONY: FORCE
FORCE:

$(STAMP): $(ROOT)/Makefile FORCE
	$(call den-require-pinned,$(STAMP).tmp)
	@if test -f $(STAMP) && cmp -s $(STAMP).tmp $(STAMP); then \
	      rm -f $(STAMP).tmp; \
	    else \
	      mv $(STAMP).tmp $(STAMP); \
	    fi

# --- device objects -------------------------------------------------------
$(BOOT_BUILD)/obj/%.o: $(ROOT)/%.c $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_C_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/obj/%.o: $(ROOT)/%.S $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/modules/%.o: $(BOOT_DIR)/%.c $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_C_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/modules/%.o: $(ROOT)/shared/services/state/%.c $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_C_CFLAGS) -MMD -MP -c -o $@ $<

# --- the key objects ------------------------------------------------------
# den_boot_key.o is the one source that may come from outside this lane, and it
# is compiled from DEN_KEY_DIR as a unit -- the .c and the .h from the same
# directory -- so a release build has the release body and the release id, never
# one of each. The .h is an explicit prerequisite because DEN_BOOT_KEY_ID lives
# in it and the .d file alone cannot invalidate an object when the directory
# itself changes. den_verify.o and den_boot_flow.o include the same header, so
# they are held to the same header.
#
# The host object is deliberately not here: $(BOOT_BUILD)/host/den_boot_key.o is
# built by the host rules from shared/services/state/, so host suites keep the
# development key under any DEN_KEY_DIR.
$(BOOT_BUILD)/obj/shared/services/state/den_boot_key.o: $(DEN_KEY_DIR)/den_boot_key.c \
                                            $(DEN_KEY_DIR)/den_boot_key.h $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_C_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/modules/den_boot_key.o: $(DEN_KEY_DIR)/den_boot_key.c \
                                     $(DEN_KEY_DIR)/den_boot_key.h $(STAMP)
	@mkdir -p $(dir $@)
	$(BOOT_CC) $(BOOT_C_CFLAGS) -MMD -MP -c $< -o $@

$(BOOT_BUILD)/obj/bootloader/den_verify.o: $(DEN_KEY_DIR)/den_boot_key.h
$(BOOT_BUILD)/obj/bootloader/den_boot_flow.o: $(DEN_KEY_DIR)/den_boot_key.h
$(BOOT_BUILD)/modules/den_verify.o: $(DEN_KEY_DIR)/den_boot_key.h
$(BOOT_BUILD)/modules/den_boot_flow.o: $(DEN_KEY_DIR)/den_boot_key.h

# --- the image ------------------------------------------------------------
image: $(BOOT_IPOD)

$(BOOT_ELF): $(IMAGE_OBJS) $(BOOT_DIR)/bootloader.ld $(STAMP) | check-key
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
	  if [ ! -f "$$c" ]; then \
	    echo "header without a module: $$f"; missing=1; fi; done; \
	  if [ $$missing -ne 0 ]; then exit 1; fi; \
	  echo "check-headers: ok ($(words $(MODULE_SRC)) modules)"

# "No helper in a boot object": floating point anywhere in an image is a
# refusal, not a preference (§11.4), and this core has no divide instruction
# (§1.2), so a float operation and a division are both a call. The helpers are
# the tell. The pattern is the root's $(DEN_FORBIDDEN), not a copy of the two
# subsets this file used to carry: it is the union of those families and names
# more of them — __aeabi_i2d, the ui2d/ul2f conversions, the __divsi3/modsi3
# family and the neg/cmp helpers — so adopting it refuses objects the lane's own
# greps passed. It is single-quoted because the | is a shell pipe before grep
# ever sees it. __aeabi_lmul is absent from the pattern on purpose: a 64-bit
# multiply is neither a float nor a divide.
#
# §13.9 lists its two rows — no soft-float helpers, which objects call a divide
# helper — separately, and they are one pattern here, so check-divide is that
# same refusal under the name the document uses for it rather than a second grep
# over a subset that could disagree with this one.
check-float: $(MODULE_DEVICE_OBJS)
	@bad=$$(for o in $(MODULE_DEVICE_OBJS); do \
	  $(BOOT_NM) -u "$$o" 2>/dev/null | grep -E '$(DEN_FORBIDDEN)' ; \
	  done); \
	  if [ -n "$$bad" ]; then echo "floating point or divide helper in a boot object:"; \
	    echo "$$bad"; exit 1; fi; \
	  echo "check-float: ok"

check-divide: check-float

# §13.15: a check that has never refused anything is a check in an unknown state,
# so the adopted pattern is shown refusing two probes that really do contain what
# it looks for — one float operation and one division, both compiled here with the
# program's own flags. The two fixtures were kept when the two patterns became
# one, because they are now the evidence for the wider claim: a single pattern
# refuses both families §13.9 names. If either probe stops being rejected, the
# check has stopped working.
check-checks: $(BOOT_BUILD)/probe_float.o $(BOOT_BUILD)/probe_divide.o
	@if $(BOOT_NM) -u $(BOOT_BUILD)/probe_float.o | grep -qE '$(DEN_FORBIDDEN)'; then \
	  echo "check-checks: the adopted pattern rejects a float"; \
	else echo "check-checks: the pattern would NOT reject floating point"; exit 1; fi
	@if $(BOOT_NM) -u $(BOOT_BUILD)/probe_divide.o | grep -qE '$(DEN_FORBIDDEN)'; then \
	  echo "check-checks: the adopted pattern rejects a divide"; \
	else echo "check-checks: the pattern would NOT reject a divide"; exit 1; fi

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
# The directory read is DEN_KEY_DIR's -- the same one the image compiles in -- so
# the gate judges the key that would actually be embedded, not a copy.
# The selftest is the §13.15 half: a gate that has never refused anything is a gate
# in an unknown state, so it is shown refusing the development key (with its own id
# and with a changed one) and accepting a different key.
check-key:
	@$(BOOT_PYTHON) $(BOOT_DIR)/check_key.py --root $(DEN_KEY_DIR) $(if $(filter 1,$(DEN_RELEASE)),--release,)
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

$(BOOT_BUILD)/host/%.o: $(ROOT)/shared/services/state/%.c
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -MMD -MP -c -o $@ $<

$(BOOT_BUILD)/host/%: $(ROOT)/tests/host/boot/%.c $(HOST_TEST_MODULES) \
                       $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(HOST_TEST_MODULES)

# The two suites whose subject is a HAL body rather than a boot module, so each
# names exactly the sources it runs against the models. An explicit rule wins
# over the pattern above, and neither shares an object with `host`.
$(BOOT_BUILD)/host/test_boot_splash: $(ROOT)/tests/host/boot/test_boot_splash.c \
                                     $(SPLASH_TEST_SRC) \
                                     $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(SPLASH_TEST_SRC)

$(BOOT_BUILD)/host/test_boot_disk: $(ROOT)/tests/host/boot/test_boot_disk.c \
                                   $(DISK_TEST_SRC) \
                                   $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(DISK_TEST_SRC)

$(BOOT_BUILD)/host/test_boot_diag: $(ROOT)/tests/host/boot/test_boot_diag.c \
                                   $(DIAG_TEST_SRC) \
                                   $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(DIAG_TEST_SRC)

$(BOOT_BUILD)/host/test_boot_dfu: $(ROOT)/tests/host/boot/test_boot_dfu.c \
                                  $(DFU_TEST_SRC) \
                                  $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(DFU_TEST_SRC)

# The refusal policy is a pure module over injected readers, so its suite
# links that one body and no HAL, exactly as the DFU suite does.
REFUSE_TEST_SRC := $(ROOT)/bootloader/den_boot_refuse.c

$(BOOT_BUILD)/host/test_boot_refuse: $(ROOT)/tests/host/boot/test_boot_refuse.c \
                                     $(REFUSE_TEST_SRC) \
                                     $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(REFUSE_TEST_SRC)

$(BOOT_BUILD)/host/test_boot_powercut: $(ROOT)/tests/host/boot/test_boot_powercut.c \
                                       $(POWERCUT_TEST_SRC) \
                                       $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(POWERCUT_TEST_SRC)

$(BOOT_BUILD)/host/test_boot_service: $(ROOT)/tests/host/boot/test_boot_service.c \
                                      $(SERVICE_TEST_SRC) \
                                      $(ROOT)/tests/host/den_test.h
	@mkdir -p $(BOOT_BUILD)/host
	$(BOOT_HOST_CC) $(HOST_CFLAGS) -o $@ $< $(SERVICE_TEST_SRC)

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
