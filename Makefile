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

# Set before any fragment is read. A fragment that finds it already set is being
# included by this file and must not read the constitution back; one that does
# not is being invoked on its own and reads this file with
# DEN_CONSTITUTION_ONLY. A command-line DEN_PIN must not be mistaken for the
# root's presence, which is why this is a marker and not "is DEN_PIN set".
DEN_ROOT := 1

# --- the build's constitution, in one copy (§13.8, §13.11) ----------------
#
# These values belong to the build, not to a lane. A fragment composes its
# device flags from DEN_WARN, DEN_CODEGEN and DEN_ARCH, checks its objects
# against DEN_FORBIDDEN — or against one of its two arms, see below — and accepts
# DEN_PIN as the only compiler version. No fragment defines any of them: the
# copies that stood in mk/firmware.mk, mk/audio.mk and mk/model.mk are collapsed
# onto this block, and every makefile that needs them reads it in
# constitution-only mode instead. A second copy is drift — a lane whose flags
# stop agreeing with the checker's. The tools suite asserts the block against
# den_check.py's list, which is the one copy in this lane; it does not read
# another lane's fragment, because a tools-owned test that goes red on that
# lane's rename is the cross-lane check §5 refuses.
#
# DEN_WARN and DEN_CODEGEN are split where tools/checks/den_gates.py reads them,
# so the pinned gate and a lane cannot disagree about what §13.8 says. DEN_ARCH
# includes -mno-thumb-interwork because §13.11 does; the short form in a review
# note is not the flag set.
DEN_WARN := -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef \
            -Wpointer-arith

DEN_CODEGEN := -std=c99 -O2 -ffreestanding -fno-builtin -nostdinc \
               -ffunction-sections -fdata-sections -fno-common \
               -fno-stack-protector -fno-unwind-tables \
               -fno-asynchronous-unwind-tables \
               -fwrapv -fno-strict-aliasing

DEN_ARCH := -mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft

DEN_PIN := 9.5.0

# §13.9's table is two rows and they do not share a scope. "No soft-float
# helpers in the map" refuses floating point in any image. "Which objects call a
# divide helper" refuses a divide **inside a decoder**, and nowhere else: §11.4
# prices a divide at tens of cycles, not at a refusal, and a lane outside a
# decoder divides on purpose where its arithmetic needs one — tools/checks
# reports those callers and refuses only the decoder's. One pattern over both
# families is therefore right for a decoder and for an image, and too blunt for
# such a lane: gating it whole there would refuse arithmetic the document
# permits. Which objects those are is the lane's own list to keep, not this
# block's — the count in a comment is the first thing to go stale (§3.1).
#
# So there are two arms, one per curated set in den_check.py — the checker has
# always kept FLOAT_SYMBOLS and DIVIDE_SYMBOLS apart, and this is the same split
# written where a recipe can read it. A lane that may divide gates
# DEN_FORBIDDEN_FLOAT only; a decoder, an image, and anything that wants §13.9's
# two rows at once reads DEN_FORBIDDEN, their union. The tools suite proves the
# split rather than the text: every name in one set matches its arm, no name in
# the other set does, and the union is the two arms — so gating one arm can never
# refuse the other family.
#
# Each arm is one line, because make hands it to grep -E verbatim and a
# backslash-newline inside a pattern is a pattern nobody can read; a recipe
# single-quotes it, because the | is a pipe to the shell before it is a regex.
# The families are prefixes on purpose — __aeabi_d covers __aeabi_dcmpeq without
# naming every comparison — and they reach the names a lane's object really
# calls: __aeabi_i2d, the ui2d/ul2f/ul2d conversions, libgcc's __divsi3 family,
# the neg/cmp pair and the convert group. __aeabi_lmul is absent on purpose:
# a 64-bit multiply is neither a float nor a divide.
DEN_FORBIDDEN_FLOAT := __aeabi_(f|d|sf|df|i2f|ui2f|l2f|l2d|i2d|ui2d|ul2f|ul2d|f2iz|f2lz|f2d|d2f)|__float|__fix|__addsf3|__subsf3|__mulsf3|__divsf3|__adddf3|__subdf3|__muldf3|__divdf3|__negsf2|__negdf2|__extendsfdf2|__truncdfsf2|__cmpsf2|__cmpdf2|__eqsf2|__nesf2|__ltsf2|__lesf2|__gtsf2|__gesf2|__unordsf2|__eqdf2|__nedf2|__ltdf2|__ledf2|__gtdf2|__gedf2|__unorddf2

DEN_FORBIDDEN_DIVIDE := __aeabi_(idiv|uidiv|ldiv|uldiv|idivmod|uidivmod|ldivmod|uldivmod|imod|umod)|__divsi3|__udivsi3|__modsi3|__umodsi3|__divdi3|__udivdi3

# The both-arms pattern §13.9's two rows describe, for a decoder or an image.
DEN_FORBIDDEN := $(DEN_FORBIDDEN_FLOAT)|$(DEN_FORBIDDEN_DIVIDE)

# --- the pin, checked before the first object (§13.11) --------------------
#
# A lane makes its object rules depend on a stamp:
#
#     $(BUILD)/obj/%.o: %.c $(DEN_PIN_STAMP)
#
# or gives the macro its own path, which is what the boot lane's own Makefile
# does:
#
#     $(BUILD)/toolchain.stamp:
#             $(call den-require-pinned,$@)
#
# The recipe fails if the compiler is missing or its version is not DEN_PIN,
# prints the identity, and records it in the stamp with the constitution's
# flag lines (DEN_PIN, DEN_WARN, DEN_CODEGEN, DEN_ARCH). Because the stamp is
# a prerequisite of every object rule, the refusal happens before the first
# object, not at link time, and a changed flag set rewrites the stamp — so
# objects built under the old flags are rebuilt instead of going stale.
DEN_TOOLCHAIN ?= $(HOME)/.rockbox-toolchain/bin
DEN_CC        := $(DEN_TOOLCHAIN)/arm-elf-eabi-gcc
DEN_PIN_STAMP ?= build/toolchain.stamp
DEN_MAKEFILE  := $(abspath $(lastword $(MAKEFILE_LIST)))

define den-require-pinned
@mkdir -p $(dir $(1))
@test -x $(DEN_CC) || { \
  echo "no compiler at $(DEN_CC)"; \
  echo "set DEN_TOOLCHAIN= to the pinned arm-elf-eabi $(DEN_PIN) toolchain"; \
  exit 1; }
@version="$$($(DEN_CC) -dumpversion)"; \
 identity="$$($(DEN_CC) --version | head -1)"; \
 if [ "$$version" != "$(DEN_PIN)" ]; then \
   echo "REFUSED: compiler is $$version, the pin is $(DEN_PIN) (§13.11)"; \
   echo "         $$identity"; \
   exit 1; \
 fi; \
 echo "toolchain: $$identity"; \
 desired=$$(printf '%s\nDEN_PIN=%s\nDEN_WARN=%s\nDEN_CODEGEN=%s\nDEN_ARCH=%s' \
   "$$identity" "$(DEN_PIN)" "$(DEN_WARN)" "$(DEN_CODEGEN)" "$(DEN_ARCH)"); \
 if [ -f "$(1)" ] && [ "$$(cat "$(1)")" = "$$desired" ]; then \
   :; \
 else \
   printf '%s\n' "$$desired" > $(1); \
 fi
endef

# The Makefile is a prerequisite so that a changed pin rebuilds the stamp and
# is checked again. FORCE makes the check itself run on every invocation, so
# a compiler swapped without a pin change is caught too; the stamp file is
# rewritten only when the recorded identity or flag lines differ (see
# den-require-pinned above), so an unchanged compiler and flag set do not
# invalidate every object that depends on the stamp.
.PHONY: FORCE
FORCE:

$(DEN_PIN_STAMP): $(DEN_MAKEFILE) FORCE
	$(call den-require-pinned,$@)

# The aggregate targets stay out of constitution-only mode: a fragment invoked
# by itself reads this file for the variables above and must keep its own
# default goal and its own target list. `make -f mk/<lane>.mk <target>` sets
# DEN_CONSTITUTION_ONLY before including this file, and nothing else does. A
# fragment that does so sets .DEFAULT_GOAL after the include, as mk/tools.mk
# does, because the stamp rule above is the first target and would otherwise be
# the default goal.
ifndef DEN_CONSTITUTION_ONLY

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

# `make -j checks` must not run the check targets concurrently: several
# reach the same artifacts through recursive submakes this make cannot see
# (the boot lane's toolchain stamp tmp+mv; the tools targets building the
# same boot, firmware and atlas trees), and concurrent submakes race on
# them. `checks` always re-invokes `checks-run` in a separate make, so
# scoping .NOTPARALLEL to that invocation serializes only the checks
# aggregate; `all`/`test-run` and any nested make a check target starts
# are separate invocations and keep the caller's jobs.
ifneq ($(filter checks-run,$(MAKECMDGOALS)),)
.NOTPARALLEL:
endif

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

endif
