# SPDX-License-Identifier: GPL-2.0-or-later
# mk/tools.mk — the tools lane's fragment for the root Makefile (§3.1.1).
#
# The lane owns tools/, the root Makefile and .gitignore. This fragment is what the
# root includes, and it exists because the two gates below are repo-wide: they read
# every lane's files, so no lane could own them and no lane could be asked to keep
# them green (§5).
#
#   make -f mk/tools.mk tools-gates    the gates and the verdict
#   make -f mk/tools.mk tools-test     the gate's own test
#
# Both go through the root as well: `tools-gates` is in CHECK_TARGETS and
# `tools-test` is in TEST_TARGETS, so `make checks` and `make test` run them without
# anyone remembering to.
#
# **What `make checks` still cannot do.** It will exit non-zero while any lane's
# `checks` target is red, and `boot-checks` runs den_check.py in repo-wide mode, so
# the five layer refusals of §8 fail it. That is the owner's open question and not
# a reason to weaken anything here. The verdict line is the part that answers §3.1.4
# step 4: when it says "0 new", the tree is the tree everyone agreed it was, and
# it is printed last because mk/tools.mk is included last ($(sort) on mk/*.mk).

TOOLS_PYTHON ?= python3
TOOLS_CHECKS := tools/checks
TOOLS_TESTS  := tests/host/tools

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += tools-gates
CHECK_TARGETS += tools-gates
TEST_TARGETS  += tools-test

.PHONY: tools tools-all tools-gates tools-test tools-fixed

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

# The gate's own test: that the verdict distinguishes known/new/changed/fixed, and
# that the pinned gate really refuses a source that has never been compiled for the
# device. A check nobody has seen refuse is a check in an unknown state (§5).
tools-test:
	@$(TOOLS_PYTHON) $(TOOLS_TESTS)/test_gates.py 2>&1 | tail -3

# For the lane that has just fixed one of its own findings: what to delete from
# expected.txt. Reads the same run, so the answer cannot drift from the verdict.
tools-fixed:
	@$(TOOLS_PYTHON) $(TOOLS_CHECKS)/den_gates.py --at $(TOOLS_AT) 2>&1 \
	  | grep '^  FIXED' || echo "no recorded finding is gone: expected.txt is current"
