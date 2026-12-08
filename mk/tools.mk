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
#   make -f mk/tools.mk tools-gallery  §5: 26-frame visual gallery & pixel baseline
#   make -f mk/tools.mk tools-qemu     §14.5: 14-subsystem bare-metal ARM926EJ-S QEMU check
#   make -f mk/tools.mk tools-fuzz     ASan/UBSan mutational fuzzing (12 parsers)
#   make -f mk/tools.mk tools-pin      §13.11: the compiler identity, recorded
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

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += tools-gates
CHECK_TARGETS += tools-gates tools-repro tools-stack tools-gallery tools-qemu
TEST_TARGETS  += tools-test

.PHONY: tools tools-all tools-gates tools-test tools-fixed tools-repro tools-pin tools-stack tools-gallery tools-qemu tools-fuzz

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

tools-gallery:
	@[ -f build/ui/gen/den_ui_atlas.c ] || $(MAKE) --no-print-directory -f $(TOOLS_UI_MK) atlas >/dev/null
	@$(TOOLS_PYTHON) $(TOOLS_RENDER)/den_screen_gallery.py --auto-build --check-baseline $(TOOLS_RENDER)/baseline_hashes.json

tools-qemu: $(DEN_PIN_STAMP)
	@[ -f build/bootloader/bootloader.elf ] || $(MAKE) --no-print-directory -f $(TOOLS_BOOT_MK) boot-image >/dev/null
	@[ -f build/firmware/firmware.elf ] || ( $(MAKE) --no-print-directory -f $(TOOLS_UI_MK) atlas >/dev/null && $(MAKE) --no-print-directory -f $(TOOLS_FW_MK) firmware-image >/dev/null )
	@$(TOOLS_PYTHON) $(TOOLS_QEMU)/den_qemu_run.py

tools-fuzz:
	@$(TOOLS_PYTHON) $(TOOLS_FUZZ)/run_fuzz.py --iters $(TOOLS_FUZZ_ITERS) --seed 42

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

tools-test:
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

# For the lane that has just fixed one of its own findings: what to delete from
# expected.txt. Reads the same run, so the answer cannot drift from the verdict.
tools-fixed:
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_gates.py --at $(TOOLS_AT) 2>&1 \
	  | grep '^  FIXED' || echo "no recorded finding is gone: expected.txt is current"
