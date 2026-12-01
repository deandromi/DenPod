# SPDX-License-Identifier: GPL-2.0-or-later
# mk/hal.mk — the hal lane's fragment for the root Makefile.
#
# AGENTS.md §3.1.1: the root Makefile includes mk/*.mk and each lane owns its own
# fragment. Two branches of this lane each wrote one — the panel's and the
# wheel's — and they are one file here, because "one file per lane" is the rule
# that made them collide in the first place.
#
# The build itself stays in tests/host/hal/Makefile, which is also the file a
# person runs when they want to know whether the panel or the wheel is still
# honest. This fragment only names the lane's entry points for the root build,
# so the root has one line per lane instead of an opinion about each binary.
#
# It is complete on its own, which is how a lane works before the root build is
# ready for it:
#
#     make -f mk/hal.mk hal-test
#
# Two wheels turn in the sub-build because they catch different mistakes, exactly
# as in mk/firmware.mk:
#
#   clang, host          the panel, the bus, the wheel, the core, the input
#                        service, the clock, the USB device, the ATA block, the
#                        codec, the I2S path and the battery. Thirteen suites, and
#                        what they prove is `tested` (§14.5).
#   the pinned compiler  §13.11. A host build with clang has not compiled the
#                        code until the pinned one has: the sub-build compiles
#                        18 units for arm926ej-s and refuses an object that
#                        carries a floating-point or divide helper.

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The device flags, the pin and the forbidden-helper pattern are the build's,
# not this lane's: they are defined once in the root Makefile, and the sub-build
# in tests/host/hal composes its command lines from them. The block below reads
# the root in constitution-only mode — variables and the pin macro, no aggregate
# targets and no second copy — so `make -f mk/hal.mk hal-checks` still works
# alone, which §3.1.1 requires while a root target is being repaired.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard, and .DEFAULT_GOAL is set after it,
# because the root's stamp rule would otherwise be the goal. DEN_ROOT is the
# root's marker: testing it and not DEN_PIN keeps a command-line DEN_PIN= from
# looking like the root's presence.
HAL_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(HAL_ROOT)/Makefile
.DEFAULT_GOAL := hal
endif

HAL_DIR := tests/host/hal

# The pin is the root's, and so is the stamp that records it; this fragment does
# not restate either. The path is made absolute here because the sub-make runs in
# the lane's directory, where a relative build/toolchain.stamp would name
# tests/host/hal/build — a second stamp, written by a second compiler check, that
# the root would never read. The recipe is den-require-pinned in the root
# Makefile.
HAL_PIN_STAMP := $(abspath $(DEN_PIN_STAMP))
HAL_ARGS      := DEN_PIN_STAMP=$(HAL_PIN_STAMP)

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += hal-all
CHECK_TARGETS += hal-checks
TEST_TARGETS  += hal-test

.PHONY: hal-all hal hal-test hal-checks hal-size hal-render hal-measure hal-clean

hal-all: hal-checks hal-test

hal: hal-all

hal-test:
	$(MAKE) -C $(HAL_DIR) $(HAL_ARGS) test

# $(DEN_PIN_STAMP) is a prerequisite here as well as on the sub-build's object
# rules, so a compiler that is not the pin is refused before the first object
# rather than at link time (§13.11).
hal-checks: $(DEN_PIN_STAMP)
	$(MAKE) -C $(HAL_DIR) $(HAL_ARGS) checks

hal-size: $(DEN_PIN_STAMP)
	$(MAKE) -C $(HAL_DIR) $(HAL_ARGS) size

hal-render:
	$(MAKE) -C $(HAL_DIR) $(HAL_ARGS) render

hal-measure:
	$(MAKE) -C $(HAL_DIR) $(HAL_ARGS) measure

hal-clean:
	$(MAKE) -C $(HAL_DIR) clean
