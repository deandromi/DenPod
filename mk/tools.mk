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
#   make -f mk/tools.mk tools-repro    §14.11: two builds, one image, compared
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

TOOLS_PYTHON ?= python3
TOOLS_CHECKS := tools/checks
TOOLS_TESTS  := tests/host/tools
TOOLS_REPRO  := tools/repro

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += tools-gates
CHECK_TARGETS += tools-gates tools-repro
TEST_TARGETS  += tools-test

.PHONY: tools tools-all tools-gates tools-test tools-fixed tools-repro

tools: tools-gates

tools-all: tools-gates

# The gates judge a commit, not the working tree: `--at auto` reads HEAD and exports
# it with git archive. The checkout is shared, and on three runs while den_gates.py
# was being written another lane's unsaved edits changed which findings appeared. A
# gate that answers "is this commit what we agreed" is reproducible; one that answers
# "what is in this folder" is a report about whoever saved last. Where there is no
# git history — a release tarball — it judges the directory and says so.
TOOLS_AT ?= auto

tools-gates:
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_gates.py --at $(TOOLS_AT)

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

tools-test:
	@mkdir -p $(dir $(TOOLS_TEST_LOG))
	@$(TOOLS_PYTHON) -m unittest discover -s $(TOOLS_TESTS) -p 'test_*.py' -v \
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
# directories that share no object, then compare the two images.
#
# Two builds in one directory would prove nothing — the second would find every
# object up to date and pass by doing no work — so the output directory is the
# variable, not the target. `BOOT_BUILD=` is mk/boot.mk's own override and the
# only seam this fragment needs into the boot lane: the image, its pinned
# compiler and its flags stay that lane's file (§3.1), and nothing here builds an
# image itself.
#
# This target builds the working tree, not HEAD, unlike the gates above. It is the
# one thing here that is not insulated from another lane's unsaved edits; the boot
# image links only bootloader/ and layers 1-3, so in practice it is the boot lane
# and the hal lane that can change its answer mid-session.
TOOLS_BOOT_MK     ?= mk/boot.mk
TOOLS_REPRO_BUILD ?= build/tools/repro
TOOLS_REPRO_IMAGE ?= bootloader-ipod6g.ipod

tools-repro:
	@rm -rf $(TOOLS_REPRO_BUILD)
	@for side in a b; do \
	  dir=$(TOOLS_REPRO_BUILD)/$$side; \
	  if ! $(MAKE) --no-print-directory -f $(TOOLS_BOOT_MK) boot-image \
	         BOOT_BUILD=$$dir >/dev/null; then \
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
	  --a $(TOOLS_REPRO_BUILD)/a/$(TOOLS_REPRO_IMAGE) \
	  --b $(TOOLS_REPRO_BUILD)/b/$(TOOLS_REPRO_IMAGE)

# For the lane that has just fixed one of its own findings: what to delete from
# expected.txt. Reads the same run, so the answer cannot drift from the verdict.
tools-fixed:
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_gates.py --at $(TOOLS_AT) 2>&1 \
	  | grep '^  FIXED' || echo "no recorded finding is gone: expected.txt is current"
