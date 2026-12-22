# SPDX-License-Identifier: GPL-2.0-or-later
# mk/tools.mk — the tools lane's fragment for the root Makefile (§3.1.1).
#
# The lane owns tools/, the root Makefile and .gitignore. This fragment is what the
# root includes, and it exists because the gates below are repo-wide: they read
# every lane's files, so no lane could own them and no lane could be asked to keep
# them green (§5). The reproducible build beside them judges the tree as a whole for
# the same reason — it is the image of every lane that links, built twice (§14.11).
#
#   make -f mk/tools.mk tools-gates    the gates and the verdict
#   make -f mk/tools.mk tools-test     the gates' and the comparison's own tests
#   make -f mk/tools.mk tools-repro    §14.11: two builds, two images, compared
#   make -f mk/tools.mk tools-stack    §13.5: static ARM926EJ-S stack depth check
#   make -f mk/tools.mk tools-image-float  §11.4: no float opcodes in either image
#   make -f mk/tools.mk tools-gallery  §5: visual gallery & pixel baseline
#   make -f mk/tools.mk tools-qemu     §14.5: 14-subsystem bare-metal ARM926EJ-S QEMU check
#   make -f mk/tools.mk tools-fuzz     ASan/UBSan mutational fuzzing (12 parsers)
#   make -f mk/tools.mk tools-pin      §13.11: the compiler identity, recorded
#   make -f mk/tools.mk tools-release-local  the local bundle in build/release/
#
# All three go through the root as well: `tools-gates` and `tools-repro` are in
# CHECK_TARGETS and `tools-test` is in TEST_TARGETS, so `make checks` and `make test`
# run them without anyone remembering to.
#
# **What `make checks` still cannot do.** It exits non-zero while any lane's
# `checks` target is red. The layer rule no longer contributes: AGENTS.md §8
# decided the layer is the unit (2026-11-27), the checker was loosened to match,
# and tools/checks/expected.txt now records no finding. The verdict line is the
# part that answers §3.1.4 step 4: when it says "0 new", the tree is the tree
# everyone agreed it was, and it is printed last because mk/tools.mk is included
# last ($(sort) on mk/*.mk).

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The one copy is the root Makefile, not this fragment. A fragment invoked on
# its own — as §3.1.1 requires while a root target is being repaired — would
# otherwise see none of DEN_WARN, DEN_CODEGEN, DEN_ARCH, DEN_PIN or
# DEN_FORBIDDEN. The block below reads the root in constitution-only mode:
# variables and the pin macro, no aggregate targets and no second copy.
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard. DEN_ROOT is the root's marker:
# testing it and not DEN_PIN keeps a command-line DEN_PIN= from looking like the
# root's presence.
TOOLS_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(TOOLS_ROOT)/Makefile
.DEFAULT_GOAL := tools
endif

TOOLS_PYTHON ?= python3
TOOLS_CHECKS := tools/checks
TOOLS_TESTS  := tests/host/tools
TOOLS_REPRO  := tools/repro
TOOLS_RENDER ?= tools/render
TOOLS_QEMU   ?= tools/qemu
TOOLS_FUZZ   ?= tools/fuzz
TOOLS_FUZZ_ITERS ?= 500
TOOLS_MKS5LBOOT := build/tools/mks5lboot

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += tools-gates
CHECK_TARGETS += tools-gates tools-repro tools-stack tools-image-float tools-gallery tools-qemu
TEST_TARGETS  += tools-test

.PHONY: tools tools-all tools-gates tools-test tools-fixed tools-repro tools-pin tools-stack tools-image-float tools-gallery tools-qemu tools-qemu-ipod tools-fuzz tools-release-local tools-mks5lboot

tools: tools-gates

tools-all: tools-gates

# The shared stamp the root's den-require-pinned rule writes. A lane's object
# rules take the same path as a prerequisite; this names it for a person.
tools-pin: $(DEN_PIN_STAMP)

# The gates judge a commit, not the working tree: `--at auto` reads HEAD and exports
# it with git archive. The checkout is shared, and on three runs while den_gates.py
# was being written another lane's unsaved edits changed which findings appeared. A
# gate that answers "is this commit what we agreed" is reproducible; one that answers
# "what is in this folder" is a report about whoever saved last. Where there is no
# git history — a release tarball — it judges the directory and says so.
TOOLS_AT ?= auto

tools-gates:
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_gates.py --at $(TOOLS_AT)

tools-stack: $(DEN_PIN_STAMP)
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_stack.py

# --- §11.4: no float opcodes in either linked image -------------------------
#   make -f mk/tools.mk tools-image-float
#
# The float gate judges both images, not only the bootloader: §11.4 binds the
# firmware too, and a firmware-only float offence was invisible while
# den_check.py scanned just --elf. Both images are built first so the gate
# never judges a stale ELF. nm/objdump default to the §13.11 pinned toolchain
# inside den_check.py, so nothing is passed here.
tools-image-float: $(DEN_PIN_STAMP)
	@$(MAKE) --no-print-directory -f $(TOOLS_BOOT_MK) boot-image >/dev/null
	@$(MAKE) --no-print-directory -f $(TOOLS_FW_MK) firmware-image >/dev/null
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_check.py --repo . \
	  --elf build/bootloader/bootloader.elf \
	  --firmware-elf build/firmware/firmware.elf float

tools-gallery:
	@$(MAKE) --no-print-directory -f $(TOOLS_UI_MK) atlas >/dev/null
	@$(TOOLS_PYTHON) $(TOOLS_RENDER)/den_screen_gallery.py --auto-build --check-baseline $(TOOLS_RENDER)/baseline_hashes.json

tools-qemu: $(DEN_PIN_STAMP)
	@$(MAKE) --no-print-directory -f $(TOOLS_BOOT_MK) boot-image >/dev/null
	@$(MAKE) --no-print-directory -f $(TOOLS_UI_MK) atlas >/dev/null
	@$(MAKE) --no-print-directory -f $(TOOLS_FW_MK) firmware-image >/dev/null
	@$(TOOLS_PYTHON) $(TOOLS_QEMU)/den_qemu_run.py

# --- the S5L8702 iPod-Classic machine ---------------------------------------
#   make -f mk/tools.mk tools-qemu-ipod
#   QEMU_IPOD_CLASSIC=/path/to/qemu-system-arm make -f mk/tools.mk tools-qemu-ipod
#
# Boots the real bootloader -> firmware chain on the qemu-ipod-classic fork's
# iPod-Classic machine. Deliberately absent from CHECK_TARGETS: that emulator
# is a separate checkout this repository does not build, so, like
# tools-release-local, this must never run as a side effect of `make checks`.
# QEMU_IPOD_CLASSIC (or --qemu through TOOLS_QEMU_IPOD_ARGS) names the binary;
# tools/qemu/QEMU-IPOD.md has the build and the disk layout.
TOOLS_QEMU_IPOD_ARGS ?=
tools-qemu-ipod:
	@$(TOOLS_PYTHON) $(TOOLS_QEMU)/den_ipod_qemu.py $(TOOLS_QEMU_IPOD_ARGS)

tools-fuzz:
	@$(TOOLS_PYTHON) $(TOOLS_FUZZ)/run_fuzz.py --iters $(TOOLS_FUZZ_ITERS) --seed 42

# --- mks5lboot: the vendored Rockbox DFU installer-builder ------------------
#   make -f mk/tools.mk tools-mks5lboot
#
# The C sources in tools/mks5lboot/ are based on Rockbox utils/mks5lboot/
# (GPL-2.0-or-later; see tools/mks5lboot/NOTICE), including the bin2c-generated
# dualboot.c/dualboot.h arrays and local DenPod safety fixes, so a macOS host
# build needs no ARM cross-compiler and no libusb. The IOKit backend is
# macOS-only, so this target exists only on Darwin and refuses elsewhere. It is deliberately
# absent from ALL_TARGETS/CHECK_TARGETS/TEST_TARGETS: the tools-test suite
# (tests/host/tools/test_mks5lboot.py, skipped off Darwin) builds it itself,
# and a root `make test` on a non-macOS host must not fail on a macOS-only
# framework. The -Wno-* flags suppress the remaining upstream warnings
# (unused parameters, sign compares, the intentionally unterminated
# fixed-size Im3Info string fields, and the deprecated kIOMasterPortDefault).
tools-mks5lboot: $(TOOLS_MKS5LBOOT)

$(TOOLS_MKS5LBOOT): tools/mks5lboot/main.c tools/mks5lboot/mkdfu.c tools/mks5lboot/ipoddfu.c tools/mks5lboot/dualboot.c tools/mks5lboot/dualboot.h tools/mks5lboot/mks5lboot.h
	@if [ "$$(uname -s)" = "Darwin" ]; then \
	  mkdir -p build/tools && \
	  cc -O2 -Wall -Wextra -Wno-sign-compare -Wno-unterminated-string-initialization -Wno-deprecated-declarations -Wno-unused-parameter -DVERSION='"denpod-1"' tools/mks5lboot/main.c tools/mks5lboot/mkdfu.c tools/mks5lboot/ipoddfu.c tools/mks5lboot/dualboot.c -framework IOKit -framework CoreFoundation -o $(TOOLS_MKS5LBOOT); \
	else \
	  echo "mks5lboot: Darwin IOKit build is macOS-only"; \
	  exit 1; \
	fi

# The gates' and the comparison's own tests: that the verdict distinguishes
# known/new/changed/fixed, that the checks' registry is the one list of checks and
# an include resolves by path, that the pinned gate really refuses a source that has
# never been compiled for the device, and — for §14.11 — that den_repro.py really
# refuses a differing image, names the first differing offset, and refuses a
# missing path with a message instead of a traceback. A check nobody has seen
# refuse is a check in an unknown state (§5).
#
# The status that `make test` reads is the *suite's*, not `tail`'s. Until the
# comparison's suite existed this line ended in `... | tail -3`, and a pipeline
# returns the status of its last command: a failing suite was printed as three
# lines and reported green. On success the last three lines are still all that is
# shown; on failure the whole log is, because the traceback is the useful part.
TOOLS_TEST_LOG ?= build/tools/tools-test.log

# The image tools' suite is named here as well as found by the discovery
# pattern below: if it is renamed or lost, make says so instead of quietly
# running one suite fewer.
TOOLS_IMAGE_TESTS := $(TOOLS_TESTS)/test_image_tools.py

# The suite receives the same constitution the root build runs with, so
# test_constitution.py checks the wiring rather than a copy of the text. The
# values are defined either way: when this fragment is invoked alone it read
# the root above, so there is no branch that quietly exports nothing.
#
# The two arms travel with the union, because a lane that may divide gates
# DEN_FORBIDDEN_FLOAT alone (§13.9 refuses a divide only inside a decoder) and
# the suite has to see the same three strings the root hands a fragment — an arm
# restated in this fragment is the copy the one-copy rule exists to prevent.
TOOLS_CONSTITUTION_ENV = DEN_WARN='$(DEN_WARN)' DEN_CODEGEN='$(DEN_CODEGEN)' \
                         DEN_ARCH='$(DEN_ARCH)' DEN_PIN='$(DEN_PIN)' \
                         DEN_FORBIDDEN='$(DEN_FORBIDDEN)' \
                         DEN_FORBIDDEN_FLOAT='$(DEN_FORBIDDEN_FLOAT)' \
                         DEN_FORBIDDEN_DIVIDE='$(DEN_FORBIDDEN_DIVIDE)' \
                         DEN_TOOLCHAIN='$(DEN_TOOLCHAIN)' DEN_CC='$(DEN_CC)'

tools-test: $(TOOLS_IMAGE_TESTS) tools-inspect-boot
	@mkdir -p $(dir $(TOOLS_TEST_LOG))
	@$(TOOLS_CONSTITUTION_ENV) \
	  $(TOOLS_PYTHON) -m unittest discover -s $(TOOLS_TESTS) -p 'test_*.py' -v \
	  > $(TOOLS_TEST_LOG) 2>&1; \
	  status=$$?; \
	  if [ $$status -eq 0 ]; then \
	    tail -3 $(TOOLS_TEST_LOG); \
	  else \
	    cat $(TOOLS_TEST_LOG); \
	    echo ""; \
	    echo "tools-test: the suite above refused (§5: a gate that cannot fail is a gate in an unknown state)"; \
	  fi; \
	  exit $$status

# §14.11: **the pinned toolchain produces a byte-identical image**, and that is a
# test rather than a habit. Build the same sources twice into two build
# directories that share no object, then compare the two images. It is done twice:
# the boot program's image and the firmware's, because either one can acquire a
# timestamp or an ordering that the other does not.
#
# Two builds in one directory would prove nothing — the second would find every
# object up to date and pass by doing no work — so the output directory is the
# variable, not the target. `BOOT_BUILD=` is mk/boot.mk's own override and
# `FW_BUILD=` is mk/firmware.mk's; they are the only seams this fragment needs
# into those lanes: the images, their pinned compilers and their flags stay those
# lanes' files (§3.1), and nothing here builds an image itself.
#
# The atlas is generated once, before either firmware build, and shared: it is an
# input, not an output of the comparison, so regenerating it per side would be a
# comparison of two generators rather than of one image.
#
# This target builds the working tree, not HEAD, unlike the gates above. It is the
# one thing here that is not insulated from another lane's unsaved edits; the boot
# image links only bootloader/ and layers 1-3, and the firmware image links most
# of the tree, so a lane's unsaved edit can change its answer mid-session.
TOOLS_BOOT_MK       ?= mk/boot.mk
TOOLS_FW_MK         ?= mk/firmware.mk
TOOLS_UI_MK         ?= mk/ui.mk
TOOLS_REPRO_BUILD   ?= build/tools/repro
TOOLS_REPRO_IMAGE   ?= bootloader-ipod6g.ipod
TOOLS_REPRO_FW_IMAGE ?= firmware.bin

# The repro starts with the shared pin: $(DEN_PIN_STAMP) is the stamp the root's
# den-require-pinned rule writes, and it is checked once before four builds are
# spent. Nothing else is handed down, because there is nothing to hand down —
# bootloader/Makefile reads this same root in constitution-only mode, so the
# compiler, the pin, the flags and the pattern it builds with are one copy, not a
# copy passed to it. The command-line names this recipe used to pass
# (BOOT_TOOLCHAIN=, BOOT_PINNED=) were never defined by that program: a make
# assignment nothing reads is ignored in silence, so they were decoration that
# read like wiring.
#
# Each program's own stamp stays inside its $(BOOT_BUILD)/$(FW_BUILD)
# deliberately, and this is the target that says why: those variables are §14.11's
# seam, and the point of the comparison is two build directories that share no
# object and no stamp. A stamp at one fixed path would be the single file the two
# sides shared, and a shared stamp is how two builds become one.
tools-repro: $(DEN_PIN_STAMP)
	@rm -rf $(TOOLS_REPRO_BUILD)
	@for side in a b; do \
	  dir=$(TOOLS_REPRO_BUILD)/boot-$$side; \
	  if ! $(MAKE) --no-print-directory -f $(TOOLS_BOOT_MK) boot-image \
	         BOOT_BUILD=$$dir \
	         >/dev/null; then \
	    echo "repro: REFUSED — the boot image did not build in $$side (§14.11), so"; \
	    echo "       there is nothing to compare. The compiler's own output is above:"; \
	    echo "       a pin mismatch there is §13.11, not a repro failure."; \
	    exit 1; \
	  fi; \
	  if [ ! -f "$$dir/$(TOOLS_REPRO_IMAGE)" ]; then \
	    echo "repro: REFUSED — $$dir holds no $(TOOLS_REPRO_IMAGE)."; \
	    echo "       $(TOOLS_BOOT_MK) named the image differently; TOOLS_REPRO_IMAGE"; \
	    echo "       in this fragment has to follow it."; \
	    exit 1; \
	  fi; \
	done
	@$(TOOLS_PYTHON) $(TOOLS_REPRO)/den_repro.py \
	  --a $(TOOLS_REPRO_BUILD)/boot-a/$(TOOLS_REPRO_IMAGE) \
	  --b $(TOOLS_REPRO_BUILD)/boot-b/$(TOOLS_REPRO_IMAGE)
	@if ! $(MAKE) --no-print-directory -f $(TOOLS_UI_MK) atlas >/dev/null; then \
	  echo "repro: REFUSED — the ui atlas did not generate (§5.8), so the firmware"; \
	  echo "       image cannot be built twice. The generator's own output is above."; \
	  exit 1; \
	fi
	@for side in a b; do \
	  dir=$(TOOLS_REPRO_BUILD)/fw-$$side; \
	  if ! $(MAKE) --no-print-directory -f $(TOOLS_FW_MK) firmware-image \
	         FW_BUILD=$$dir \
	         >/dev/null; then \
	    echo "repro: REFUSED — the firmware image did not build in $$side (§14.11), so"; \
	    echo "       there is nothing to compare. The compiler's own output is above:"; \
	    echo "       a pin mismatch there is §13.11, not a repro failure."; \
	    exit 1; \
	  fi; \
	  if [ ! -f "$$dir/$(TOOLS_REPRO_FW_IMAGE)" ]; then \
	    echo "repro: REFUSED — $$dir holds no $(TOOLS_REPRO_FW_IMAGE)."; \
	    echo "       $(TOOLS_FW_MK) named the image differently; TOOLS_REPRO_FW_IMAGE"; \
	    echo "       in this fragment has to follow it."; \
	    exit 1; \
	  fi; \
	done
	@$(TOOLS_PYTHON) $(TOOLS_REPRO)/den_repro.py \
	  --a $(TOOLS_REPRO_BUILD)/fw-a/$(TOOLS_REPRO_FW_IMAGE) \
	  --b $(TOOLS_REPRO_BUILD)/fw-b/$(TOOLS_REPRO_FW_IMAGE)

# --- the local release bundle ---------------------------------------------
# What one machine can assemble without a device, in one directory:
#
#   make -f mk/tools.mk tools-release-local
#   make -f mk/tools.mk tools-release-local DEN_RELEASE_KEY_DIR=~/denpod-release-key
#
# The first form signs with the development key (--dev). It is a preview, not a
# release: the bootloader it builds carries that same public key, so the pair is
# self-consistent and nothing about it is secret. The second signs with the
# owner's seed: it runs bootloader/check_key.py --root $(TOOLS_RELEASE_KEY_DIR)
# --release first, then checks release.seed.hex derives the public bytes in
# that directory's den_boot_key.c and the key id in its den_boot_key.h (the
# seed itself is never printed), because a bootloader compiled with the
# development key cannot verify a release-signed part. It then builds into
# isolated release output dirs (build/release-bootloader,
# build/release-firmware) with DEN_RELEASE=1 and
# DEN_KEY_DIR=$(TOOLS_RELEASE_KEY_DIR), so release objects never mix with
# dev objects and the bootloader carries that same public key.
#
# The .part keeps its -dev name in both forms: it is the same preview layout,
# and only the signature differs.
#
# The manifest's key id is the bootloader's own label: in the dev form it is
# read from shared/services/state/den_boot_key.h, in the release form from
# $(TOOLS_RELEASE_KEY_DIR)/den_boot_key.h, so --key-id matches the bootloader
# being built. The bootloader refuses a manifest that names another id
# before it verifies anything (§10.4), so a release signed with the right key
# and the wrong label would be refused by the very bootloader it installs.
# check_key.py stays the authority for the release gate; this only carries the
# number the manifest has to repeat. TOOLS_RELEASE_KEY_ID is a recursive
# (?=) variable, so its sed re-reads TOOLS_RELEASE_KEY_ID_SOURCE on each
# expansion; the recipe's empty check below is the runtime refusal.
#
# It is deliberately absent from ALL_TARGETS/CHECK_TARGETS/TEST_TARGETS. It
# writes a bundle and signs it, and `make` must never do that as a side effect.
# The versions default to 0.0.0 because §15.6's version has no single home in
# the tree yet; a real release passes the two variables.
TOOLS_RELEASE_DIR ?= build/release
TOOLS_RELEASE_BOOT_VERSION ?= 0.0.0
TOOLS_RELEASE_FW_VERSION ?= 0.0.0

ifeq ($(strip $(DEN_RELEASE_KEY_DIR)),)
TOOLS_RELEASE_BOOT_BUILD ?= build/bootloader
TOOLS_RELEASE_FW_BUILD ?= build/firmware
TOOLS_RELEASE_KEY_ID_SOURCE := shared/services/state/den_boot_key.h
TOOLS_RELEASE_SIGN := --dev
else
TOOLS_RELEASE_KEY_DIR := $(abspath $(DEN_RELEASE_KEY_DIR))
TOOLS_RELEASE_BOOT_BUILD ?= build/release-bootloader
TOOLS_RELEASE_FW_BUILD ?= build/release-firmware
TOOLS_RELEASE_KEY_ID_SOURCE := $(TOOLS_RELEASE_KEY_DIR)/den_boot_key.h
# The seed travels as a file path, not --privkey-hex "$(cat ...)": the hex used
# to sit in argv, where every local user can read it from ps. den_fw_pack.py
# reads the file itself (--privkey-file), and DEN_FW_PACK_SEED_HEX covers the
# call sites that cannot name a file.
TOOLS_RELEASE_SIGN := --privkey-file $(TOOLS_RELEASE_KEY_DIR)/release.seed.hex
endif

TOOLS_RELEASE_KEY_ID ?= $(shell sed -n \
  's/^.*DEN_BOOT_KEY_ID[[:space:]]*\(0x[0-9A-Fa-f]*\)u.*/\1/p' $(TOOLS_RELEASE_KEY_ID_SOURCE))
TOOLS_RELEASE_ARTIFACTS := bootloader-ipod6g.ipod firmware.bin \
  firmware-ipod6g-dev.part denpod-firmware-update.denpod \
  denpod-update-manifest

tools-release-local:
	@mkdir -p $(TOOLS_RELEASE_DIR)
	@if [ -n "$(strip $(DEN_RELEASE_KEY_DIR))" ]; then \
	  $(TOOLS_PYTHON) bootloader/check_key.py --root $(TOOLS_RELEASE_KEY_DIR) --release || exit 1; \
	  printf '%s\n' \
	    'import hashlib, os, sys' \
	    'sys.path.insert(0, "tools/image")' \
	    'sys.path.insert(0, "bootloader")' \
	    'import check_key, den_fw_pack' \
	    'root = sys.argv[1]' \
	    'try:' \
	    '    seed = bytes.fromhex(open(os.path.join(root, "release.seed.hex")).read().strip())' \
	    '    derived = den_fw_pack.public_key(seed)' \
	    '    committed = check_key.public_key(open(os.path.join(root, "den_boot_key.c")).read())' \
	    '    expected_id = int.from_bytes(hashlib.sha256(derived).digest()[:2], "big") or 1' \
	    '    committed_id = check_key.key_id(open(os.path.join(root, "den_boot_key.h")).read())' \
	    'except Exception as error:' \
	    '    print("release: REFUSED - cannot verify release.seed.hex against den_boot_key.c/.h: %s" % error)' \
	    '    sys.exit(1)' \
	    'if derived != committed or expected_id != committed_id:' \
	    '    print("release: REFUSED - release.seed.hex does not derive den_boot_key.c/.h in " + root)' \
	    '    sys.exit(1)' \
	    'print("release: seed derives the public key in den_boot_key.c/.h")' \
	    | $(TOOLS_PYTHON) - $(TOOLS_RELEASE_KEY_DIR) || exit 1; \
	fi
	$(MAKE) --no-print-directory -f $(TOOLS_BOOT_MK) boot-image \
	  BOOT_BUILD=$(TOOLS_RELEASE_BOOT_BUILD) \
	  $(if $(strip $(DEN_RELEASE_KEY_DIR)),DEN_RELEASE=1 DEN_KEY_DIR=$(TOOLS_RELEASE_KEY_DIR))
	$(MAKE) --no-print-directory -f $(TOOLS_FW_MK) firmware-image \
	  FW_BUILD=$(TOOLS_RELEASE_FW_BUILD) \
	  $(if $(strip $(DEN_RELEASE_KEY_DIR)),DEN_RELEASE=1 DEN_KEY_DIR=$(TOOLS_RELEASE_KEY_DIR))
	@cp $(TOOLS_RELEASE_BOOT_BUILD)/bootloader-ipod6g.ipod \
	  $(TOOLS_RELEASE_DIR)/bootloader-ipod6g.ipod
	@cp $(TOOLS_RELEASE_FW_BUILD)/firmware.bin $(TOOLS_RELEASE_DIR)/firmware.bin
	@if [ -z "$(TOOLS_RELEASE_KEY_ID)" ]; then \
	  echo "release: REFUSED — no DEN_BOOT_KEY_ID in $(TOOLS_RELEASE_KEY_ID_SOURCE)"; \
	  exit 1; \
	fi
	@$(TOOLS_PYTHON) tools/image/den_fw_pack.py \
	  --bin $(TOOLS_RELEASE_DIR)/firmware.bin \
	  --out-part $(TOOLS_RELEASE_DIR)/firmware-ipod6g-dev.part \
	  --out-update $(TOOLS_RELEASE_DIR)/denpod-firmware-update.denpod \
	  --key-id $(TOOLS_RELEASE_KEY_ID) \
	  $(TOOLS_RELEASE_SIGN) --quiet
	@$(TOOLS_PYTHON) tools/image/den_update_manifest.py \
	  --part $(TOOLS_RELEASE_DIR)/firmware-ipod6g-dev.part \
	  --bootloader $(TOOLS_RELEASE_DIR)/bootloader-ipod6g.ipod \
	  --firmware $(TOOLS_RELEASE_DIR)/firmware.bin \
	  --boot-version $(TOOLS_RELEASE_BOOT_VERSION) \
	  --fw-version $(TOOLS_RELEASE_FW_VERSION) \
	  --out $(TOOLS_RELEASE_DIR)/denpod-update-manifest
	@cd $(TOOLS_RELEASE_DIR) && shasum -a 256 $(TOOLS_RELEASE_ARTIFACTS) \
	  > SHA256SUMS.txt
	@cat $(TOOLS_RELEASE_DIR)/SHA256SUMS.txt

# For the lane that has just fixed one of its own findings: what to delete from
# expected.txt. Reads the same run, so the answer cannot drift from the verdict.
tools-fixed:
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_gates.py --at $(TOOLS_AT) 2>&1 \
	  | grep '^  FIXED' || echo "no recorded finding is gone: expected.txt is current"

# Read-only SD or backup inspection uses the bootloader's release verifier.
.PHONY: tools-inspect-boot
tools-inspect-boot: build/tools/den_inspect_boot

build/tools/den_inspect_boot: tools/image/den_inspect_boot.c bootloader/den_verify.c \
        keys/release/den_boot_key.c $(addprefix shared/services/state/,den_records.c den_state_log.c den_crc32c.c den_sha256.c den_ed25519.c) \
        bootloader/den_verify.h keys/release/den_boot_key.h $(wildcard shared/services/state/*.h)
	@mkdir -p $(@D)
	$(CC) -std=c99 -O2 -Wall -Wextra -Werror -Ikeys/release -Ishared/services/state -Ibootloader $(filter %.c,$^) -o $@
