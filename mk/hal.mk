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
# Until the root Makefile includes it, invoke it directly:
#
#     make -f mk/hal.mk hal-test

HAL_DIR := tests/host/hal

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += hal-all
CHECK_TARGETS += hal-checks
TEST_TARGETS  += hal-test

.PHONY: hal-all hal hal-test hal-checks hal-size hal-render hal-measure hal-clean

hal-all: hal-checks hal-test

hal: hal-all

hal-test:
	$(MAKE) -C $(HAL_DIR) test

hal-checks:
	$(MAKE) -C $(HAL_DIR) checks

hal-size:
	$(MAKE) -C $(HAL_DIR) size

hal-render:
	$(MAKE) -C $(HAL_DIR) render

hal-measure:
	$(MAKE) -C $(HAL_DIR) measure

hal-clean:
	$(MAKE) -C $(HAL_DIR) clean
