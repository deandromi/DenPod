# SPDX-License-Identifier: GPL-2.0-or-later
# mk/hal.mk — the hal lane's fragment for the root Makefile.
#
# AGENTS.md §3.1.1: the root Makefile includes mk/*.mk and each lane owns its own
# fragment. This file is therefore the only file in mk/ this lane touches, and it
# is written so that it works before the root Makefile exists:
#
#     make -f mk/hal.mk hal-test
#
# The work itself lives in tests/host/hal/Makefile, which is also the file a
# person runs when they want to know whether the panel code is still honest.
# This fragment exists so the tools lane can wire it in without asking the hal
# lane for a change.

HAL_DIR := tests/host/hal

.PHONY: hal hal-test hal-checks hal-size hal-render

hal: hal-checks hal-test

hal-test:
	$(MAKE) -C $(HAL_DIR) test

hal-checks:
	$(MAKE) -C $(HAL_DIR) checks

hal-size:
	$(MAKE) -C $(HAL_DIR) size

hal-render:
	$(MAKE) -C $(HAL_DIR) render
