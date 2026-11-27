# DenPod — the root build, one hand-written Makefile (§13.12).
#
# It does nothing itself: every lane's fragment in mk/ is included, and the
# three phony targets below collect what the fragments declare. That is
# §3.1.1's rule, and its reason is that a lane needing a build rule would
# otherwise have to edit one lane's file — the deadlock the rule prevents.
#
#   make            every lane's all
#   make checks     every lane's checks
#   make test       every lane's host suites
#   make clean

ALL_TARGETS    :=
CHECK_TARGETS  :=
TEST_TARGETS   :=

-include $(sort $(wildcard mk/*.mk))

.DEFAULT_GOAL := all

.PHONY: all checks test clean help

all: $(ALL_TARGETS)

checks: $(CHECK_TARGETS)

test: $(TEST_TARGETS)

clean:
	rm -rf build

help:
	@echo "targets: all checks test clean"
	@echo "fragments: $(notdir $(wildcard mk/*.mk))"
