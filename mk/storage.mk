# SPDX-License-Identifier: GPL-2.0-or-later
#
# The storage lane's host build.
#
# This file is `mk/storage.mk` for the reason AGENTS.md §3.1.1 gives: a lane that
# needs a host build must not have to edit the root Makefile, which is the tools
# lane's. It is complete on its own — `make -f mk/storage.mk storage-test` — and
# it is written to be included by the root Makefile unchanged.
#
# The flags are §13.8's device set without the freestanding ones. Building the
# same sources here is only worth anything if the warnings that guard the device
# also guard the tests, so there is no -Wno-conversion in this file (§13.8 names
# that as the trap: one exemption is a smell).

# The lane owns two directories (AGENTS.md §3.1): storage/, and state/, which
# holds §9.5's log and its CRC — one module, one implementation, homed there by
# the merge of 2026-11-27. The log states its own 64-bit offsets and includes no
# other module's header, so the state suite no longer drags storage/ in; the
# other suites still need it.
STORAGE_DIR = shared/services/storage
STATE_DIR = shared/services/state
INDEX_DIR = shared/formats/index
STORAGE_TESTS = tests/host/storage
STORAGE_OUT = build/host/storage

STORAGE_CFLAGS = -std=c99 -O2 -g -Wall -Wextra -Werror -Wconversion -Wshadow \
                 -Wundef -Wpointer-arith -fwrapv -fno-strict-aliasing
STORAGE_CPPFLAGS = -I$(STORAGE_TESTS) -I$(STORAGE_DIR) -I$(STATE_DIR) \
                   -I$(INDEX_DIR)

# The headers are prerequisites so a change to a contract rebuilds what uses it.
# They are filtered out of $^ in every rule below: only .c files are compiled.
STORAGE_HEADERS = $(STORAGE_TESTS)/storage_test.h

STORAGE_BINARIES = $(STORAGE_OUT)/test_block_arith \
                   $(STORAGE_OUT)/test_state_log \
                   $(STORAGE_OUT)/test_ata \
                   $(STORAGE_OUT)/test_index \
                   $(STORAGE_OUT)/test_disk

# The HFS+ suite reads volumes macOS made (§14.9), so it needs fixtures before it
# needs a compiler. They are generated once and stamped; a missing fixture is a
# failure, never a skip, because a disk suite with no disk would report the
# reader correct without reading anything.
STORAGE_IMAGES = build/host-images
STORAGE_IMAGE_STAMP = $(STORAGE_IMAGES)/.images
# One checkout is shared by every lane, so one fixture directory is shared too:
# four lanes run `make test` here. The lock makes a run either wait or read a
# whole generation (with-lock.sh), because two generators sharing one mount point
# unmounted each other's volume mid-write and reported a reader as broken.
STORAGE_LOCK = $(STORAGE_IMAGES).lock
STORAGE_LOCKED = $(STORAGE_TESTS)/with-lock.sh $(STORAGE_LOCK) --
# The 250,000-object measurement behind §10.9's second. It reports numbers
# instead of passing or failing, so it is its own target rather than a suite
# (§14.10 wants the command, and the number, quoted with it).
STORAGE_MEASURES = $(STORAGE_OUT)/measure_index

# AGENTS.md §3.1.1: a fragment contributes to the root aggregate, or the root
# build never runs this lane's suites and the fragment is worse than none.
TEST_TARGETS += storage-test

.PHONY: storage-test storage-hfs-test storage-images storage-measure storage-clean

storage-test: $(STORAGE_BINARIES) storage-hfs-test
	@set -e; for binary in $(STORAGE_BINARIES); do ./$$binary; done

$(STORAGE_IMAGE_STAMP): $(STORAGE_TESTS)/make-images.sh \
                        $(STORAGE_TESTS)/with-lock.sh
	$(STORAGE_LOCKED) $(STORAGE_TESTS)/make-images.sh $(abspath $(STORAGE_IMAGES))
	@touch $@

storage-images: $(STORAGE_IMAGE_STAMP)

# The HFS+ suite keeps its own Makefile: it owns its sources, its fixture
# argument and its read-only proof. This fragment only puts it in the aggregate,
# which is what §3.1.1 asks for and what the root build was missing.
#
# The lane's warning set is passed explicitly. When this target was written the
# sub-make built the same sources without -Wundef, -Wpointer-arith and -fwrapv,
# so a tree that was green here could be red in the device build (§13.8's flags
# are the lane's, not the file's). CFLAGS on the command line replaces the
# sub-make's own list, so the value below carries the whole set including its
# -Wstrict-prototypes.
storage-hfs-test: $(STORAGE_IMAGE_STAMP)
	$(STORAGE_LOCKED) $(MAKE) -C $(STORAGE_TESTS) \
	  IMAGES=$(abspath $(STORAGE_IMAGES)) \
	  CFLAGS="$(STORAGE_CFLAGS) -Wstrict-prototypes" test

storage-measure: $(STORAGE_MEASURES)
	@set -e; for binary in $(STORAGE_MEASURES); do ./$$binary; done

storage-clean:
	rm -rf $(STORAGE_OUT) $(STORAGE_IMAGES) $(STORAGE_LOCK)
	$(MAKE) -C $(STORAGE_TESTS) clean

$(STORAGE_OUT):
	@mkdir -p $(STORAGE_OUT)

$(STORAGE_OUT)/test_block_arith: $(STORAGE_TESTS)/test_block_arith.c \
                                 $(STORAGE_DIR)/den_block.c \
                                 $(STORAGE_HEADERS) $(STORAGE_DIR)/den_block.h \
                                 | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@

$(STORAGE_OUT)/test_state_log: $(STORAGE_TESTS)/test_state_log.c \
                               $(STATE_DIR)/den_state_log.c \
                               $(STATE_DIR)/den_crc32c.c $(STORAGE_HEADERS) \
                               $(STATE_DIR)/den_state_log.h \
                               $(STATE_DIR)/den_crc32c.h | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@

$(STORAGE_OUT)/test_ata: $(STORAGE_TESTS)/test_ata.c \
                         $(STORAGE_TESTS)/den_fake_ata.c \
                         $(STORAGE_DIR)/den_ata.c $(STORAGE_DIR)/den_block.c \
                         $(STORAGE_HEADERS) $(STORAGE_TESTS)/den_fake_ata.h \
                         $(STORAGE_DIR)/den_ata.h $(STORAGE_DIR)/den_block.h \
                         | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@

$(STORAGE_OUT)/test_index: $(STORAGE_TESTS)/test_index.c \
                           $(STORAGE_TESTS)/index_fixture.c \
                           $(STORAGE_TESTS)/index_fixture.h \
                           $(INDEX_DIR)/den_index.c $(INDEX_DIR)/den_index.h \
                           $(INDEX_DIR)/den_index_cache.c \
                           $(INDEX_DIR)/den_index_cache.h \
                           $(STORAGE_HEADERS) | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@

$(STORAGE_OUT)/measure_index: $(STORAGE_TESTS)/measure_index.c \
                              $(STORAGE_TESTS)/index_fixture.c \
                              $(STORAGE_TESTS)/index_fixture.h \
                              $(INDEX_DIR)/den_index.c $(INDEX_DIR)/den_index.h \
                              $(INDEX_DIR)/den_index_cache.c \
                              $(INDEX_DIR)/den_index_cache.h | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@

# --- the pinned compiler, for the lane's device sources (§5, §13.11) ------
# A clang pass is not a compile, and this lane proved it twice in one sitting:
# six files carried <string.h> into a build with -nostdinc, and the B-tree's
# binary search divided an int by an unsigned. clang accepted both; the pinned
# compiler refused both. This target exists so the second refusal arrives here
# rather than at somebody else's merge (§3.1.4's step 3).
STORAGE_TOOLCHAIN ?= $(HOME)/.rockbox-toolchain/bin
STORAGE_CC        := $(STORAGE_TOOLCHAIN)/arm-elf-eabi-gcc
STORAGE_PINNED    := 9.5.0
STORAGE_ARM_OUT   := build/host/storage/arm
STORAGE_HFS       := shared/formats/hfsplus

STORAGE_GCC_INCLUDE := $(shell $(STORAGE_CC) -print-file-name=include 2>/dev/null)

# Explicit lists, not a wildcard: a build that silently picks up a new file is a
# build that changes when somebody saves a draft (§13.12).
STORAGE_DEVICE_C = $(STORAGE_DIR)/den_block.c \
                   $(STORAGE_DIR)/den_disk.c \
                   $(STORAGE_DIR)/den_ata.c \
                   $(STATE_DIR)/den_crc32c.c \
                   $(STATE_DIR)/den_state_log.c \
                   $(INDEX_DIR)/den_index.c \
                   $(INDEX_DIR)/den_index_cache.c \
                   $(STORAGE_HFS)/den_hfs_volume.c \
                   $(STORAGE_HFS)/den_hfs_btree.c \
                   $(STORAGE_HFS)/den_hfs_extents.c \
                   $(STORAGE_HFS)/den_hfs_catalog.c \
                   $(STORAGE_HFS)/den_hfs_filesystem.c \
                   $(STORAGE_HFS)/den_hfs_unicode.c \
                   $(STORAGE_HFS)/den_hfs_unicode_data.c

STORAGE_ARM_CFLAGS = -std=c99 -O2 -ffreestanding -fno-builtin -nostdinc \
                     -isystem $(STORAGE_GCC_INCLUDE) \
                     -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef \
                     -Wpointer-arith -ffunction-sections -fdata-sections \
                     -fno-common -fno-stack-protector -fno-unwind-tables \
                     -fno-asynchronous-unwind-tables -fwrapv \
                     -fno-strict-aliasing -mcpu=arm926ej-s -marm \
                     -mno-thumb-interwork -mfloat-abi=soft \
                     -I$(STORAGE_DIR) -I$(STATE_DIR) -I$(INDEX_DIR) \
                     -I$(STORAGE_HFS) -Ishared/core

CHECK_TARGETS += storage-device-check

.PHONY: storage-device-check

storage-device-check:
	@test -x $(STORAGE_CC) || { \
	  echo "no compiler at $(STORAGE_CC)"; \
	  echo "set STORAGE_TOOLCHAIN= to the pinned arm-elf-eabi 9.5.0 toolchain"; \
	  exit 1; }
	@version="$$($(STORAGE_CC) -dumpversion)"; \
	 identity="$$($(STORAGE_CC) --version | head -1)"; \
	 if [ "$$version" != "$(STORAGE_PINNED)" ]; then \
	   echo "REFUSED: compiler is $$version, the pin is $(STORAGE_PINNED) (§13.11)"; \
	   echo "         $$identity"; \
	   exit 1; \
	 fi
	@mkdir -p $(STORAGE_ARM_OUT)
	@for source in $(STORAGE_DEVICE_C); do \
	  $(STORAGE_CC) $(STORAGE_ARM_CFLAGS) -c $$source \
	    -o $(STORAGE_ARM_OUT)/`basename $$source .c`.o || exit 1; \
	done
	@echo "storage: all device sources compile with arm-elf-eabi-gcc $(STORAGE_PINNED)"

# The chain, not the parts: ATA's state machine under den_disk, den_disk under
# the HFS+ reader, and the state log's media under den_disk's write window
# (§9.5's sink). It reads the fixtures from build/host-images when given no
# argument, so the aggregate can run it with none.
$(STORAGE_OUT)/test_disk: $(STORAGE_TESTS)/test_disk.c \
                          $(STORAGE_TESTS)/den_fake_ata.c \
                          $(STORAGE_TESTS)/test_support.c \
                          $(STORAGE_DIR)/den_disk.c $(STORAGE_DIR)/den_ata.c \
                          $(STORAGE_DIR)/den_block.c \
                          $(STATE_DIR)/den_state_log.c \
                          $(STATE_DIR)/den_crc32c.c \
                          $(STORAGE_HFS)/den_hfs_filesystem.c \
                          $(STORAGE_HFS)/den_hfs_volume.c \
                          $(STORAGE_HFS)/den_hfs_btree.c \
                          $(STORAGE_HFS)/den_hfs_extents.c \
                          $(STORAGE_HFS)/den_hfs_catalog.c \
                          $(STORAGE_HFS)/den_hfs_unicode.c \
                          $(STORAGE_HFS)/den_hfs_unicode_data.c \
                          $(STORAGE_HEADERS) $(STORAGE_TESTS)/den_fake_ata.h \
                          $(STORAGE_TESTS)/test_support.h \
                          $(STORAGE_DIR)/den_disk.h $(STORAGE_DIR)/den_ata.h \
                          $(STATE_DIR)/den_state_log.h \
                          | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) -I$(STORAGE_HFS) $(STORAGE_CFLAGS) \
	  $(filter %.c,$^) -o $@
