# mk/boot.mk — the boot lane's fragment of the root build (AGENTS.md §3.1.1).
#
# The root Makefile includes mk/*.mk and the tools lane owns that file; this one is
# the boot lane's, and nothing else in mk/ may be edited from here. Until the root
# Makefile exists, invoke it directly:
#
#     make -f mk/boot.mk boot
#
# The program's own build stays in bootloader/Makefile (§13.12: one hand-written
# Makefile per program). This fragment only names the lane's entry points, so the
# root build has one line per lane instead of an opinion about each program.

BOOT_DIR := bootloader

.PHONY: boot boot-host boot-device boot-check boot-clean

# What the lane offers the root build: the suites, then the pinned-toolchain build
# and the checks.
boot: boot-check boot-host

# `tested` in §14.5's sense: the host suites against the fake disk.
boot-host:
	$(MAKE) -C $(BOOT_DIR) host

# The same sources with arm-elf-eabi-gcc 9.5.0, for every size quoted (§13.11).
boot-device:
	$(MAKE) -C $(BOOT_DIR) device

# §13.9's five checks, plus proof that two of them can fail (§13.15).
boot-check:
	$(MAKE) -C $(BOOT_DIR) check

boot-clean:
	$(MAKE) -C $(BOOT_DIR) clean
