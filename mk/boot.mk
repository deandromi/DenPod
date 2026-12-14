# DenPod — the boot lane's fragment (§3.1.1). Owned by the boot lane.
#
# The program's build lives in `bootloader/Makefile`, because §13.12 says one
# hand-written Makefile per program and the boot chain is one program. Two
# Makefiles that each knew how to compile the image produced two flag sets, two
# pin stories and two size checks for the same bytes. This fragment carries no
# build rule of its own: it names the program's targets for the root build and
# contributes them to the aggregates, exactly as mk/hal.mk does.
#
# It is written to be included by the root Makefile and to be invoked on its
# own:
#
#   make -f mk/boot.mk                    the image, the modules and every check
#   make -f mk/boot.mk boot-test          the module host suites
#   make -f mk/boot.mk boot-selftest      each check shown refusing a fixture
#
# `BOOT_BUILD=` is the one seam into the program build; §14.11's two-directory
# comparison and anyone measuring a single configuration use it. It is made
# absolute here because the sub-make runs in `bootloader/`, where a
# repository-relative path would point at the wrong tree.

# --- the build's constitution (§13.8, §13.11) ------------------------------
# This fragment delegates, so it holds no compiler, no flags, no pin and no
# forbidden-helper pattern of its own: the program Makefile it names reads the
# root's constitution itself, and a copy here would be the drift wave 2 removed.
# What it takes from the root is the preamble below and nothing else — the
# constitution read in constitution-only mode, so a lane entry point is parsed by
# the same file whether the root included it (`make checks`) or a person invoked
# it alone (`make -f mk/boot.mk`), and a broken constitution fails before a
# delegated build spends a compile.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard. .DEFAULT_GOAL is set after it,
# because the root's stamp rule would otherwise be the goal of a bare
# `make -f mk/boot.mk`. DEN_ROOT is the root's marker: testing it and not
# DEN_PIN keeps a command-line DEN_PIN= from looking like the root's presence.
BOOT_MK_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(BOOT_MK_ROOT)/Makefile
.DEFAULT_GOAL := boot-all
endif

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += boot-all
CHECK_TARGETS += boot-checks boot-modules-check boot-selftest
TEST_TARGETS  += boot-test boot-modules-host

BOOT_DIR  := bootloader
BOOT_MAKE := $(MAKE) -C $(BOOT_DIR)
BOOT_ARGS := $(if $(BOOT_BUILD),BOOT_BUILD=$(abspath $(BOOT_BUILD))) $(if $(DEN_KEY_DIR),DEN_KEY_DIR=$(abspath $(DEN_KEY_DIR))) $(if $(DEN_RELEASE),DEN_RELEASE=$(DEN_RELEASE))

.PHONY: boot-all boot-image boot-checks boot-selftest boot-test boot-clean \
        boot-modules-host boot-modules-device boot-modules-check boot-modules-clean

boot-all:
	$(BOOT_MAKE) all $(BOOT_ARGS)

boot-image:
	$(BOOT_MAKE) image $(BOOT_ARGS)

boot-checks:
	$(BOOT_MAKE) image-check $(BOOT_ARGS)

boot-selftest:
	$(BOOT_MAKE) selftest $(BOOT_ARGS)

boot-test:
	$(BOOT_MAKE) test $(BOOT_ARGS)

boot-modules-host:
	$(BOOT_MAKE) host $(BOOT_ARGS)

boot-modules-device:
	$(BOOT_MAKE) device $(BOOT_ARGS)

boot-modules-check:
	$(BOOT_MAKE) module-check $(BOOT_ARGS)

boot-modules-clean:
	$(BOOT_MAKE) clean $(BOOT_ARGS)

boot-clean:
	$(BOOT_MAKE) clean $(BOOT_ARGS)
