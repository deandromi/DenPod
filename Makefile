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
#
# `checks` and `test` run every lane's target **before** they report a failure. The
# first version listed them as prerequisites, so make stopped at the first red lane
# and the lanes after it never ran — which meant `make checks` could not show the
# verdict of the last one, and §3.1.4 step 4 could not be answered from its output.
# A run that stops early is a run that answers "the first lane that broke" when the
# question was "is the tree what we agreed it is".

ALL_TARGETS    :=
CHECK_TARGETS  :=
TEST_TARGETS   :=

-include $(sort $(wildcard mk/*.mk))

.DEFAULT_GOAL := all

.PHONY: all checks test clean help

all: $(ALL_TARGETS)

.PHONY: checks-run test-run

checks:
	@$(MAKE) --no-print-directory -k checks-run; \
	  status=$$?; \
	  if [ $$status -ne 0 ]; then \
	    echo ""; \
	    echo "checks: a lane's checks refused — the gates verdict above says whether it is new"; \
	  fi; \
	  exit $$status

checks-run: $(CHECK_TARGETS)

test:
	@$(MAKE) --no-print-directory -k test-run; \
	  status=$$?; \
	  if [ $$status -ne 0 ]; then \
	    echo ""; \
	    echo "test: a lane's suite failed — the lines above name it"; \
	  fi; \
	  exit $$status

test-run: $(TEST_TARGETS)

clean:
	rm -rf build

help:
	@echo "targets: all checks test clean"
	@echo "fragments: $(notdir $(wildcard mk/*.mk))"
