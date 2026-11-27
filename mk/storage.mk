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

STORAGE_DIR = shared/services/storage
STORAGE_TESTS = tests/host/storage
STORAGE_OUT = build/host/storage

STORAGE_CFLAGS = -std=c99 -O2 -g -Wall -Wextra -Werror -Wconversion -Wshadow \
                 -Wundef -Wpointer-arith -fwrapv -fno-strict-aliasing
STORAGE_CPPFLAGS = -I$(STORAGE_TESTS) -I$(STORAGE_DIR)

# The headers are prerequisites so a change to a contract rebuilds what uses it.
# They are filtered out of $^ in every rule below: only .c files are compiled.
STORAGE_HEADERS = $(STORAGE_TESTS)/storage_test.h

STORAGE_BINARIES = $(STORAGE_OUT)/test_block_arith \
                   $(STORAGE_OUT)/test_state_log \
                   $(STORAGE_OUT)/test_ata

# The HFS+ suite reads volumes macOS made (§14.9), so it needs fixtures before it
# needs a compiler. They are generated once and stamped; a missing fixture is a
# failure, never a skip, because a disk suite with no disk would report the
# reader correct without reading anything.
STORAGE_IMAGES = build/host-images
STORAGE_IMAGE_STAMP = $(STORAGE_IMAGES)/.images

# AGENTS.md §3.1.1: a fragment contributes to the root aggregate, or the root
# build never runs this lane's suites and the fragment is worse than none.
TEST_TARGETS += storage-test

.PHONY: storage-test storage-hfs-test storage-images storage-clean

storage-test: $(STORAGE_BINARIES) storage-hfs-test
	@set -e; for binary in $(STORAGE_BINARIES); do ./$$binary; done

$(STORAGE_IMAGE_STAMP): $(STORAGE_TESTS)/make-images.sh
	$(STORAGE_TESTS)/make-images.sh $(STORAGE_IMAGES)
	@touch $@

storage-images: $(STORAGE_IMAGE_STAMP)

# The HFS+ suite keeps its own Makefile: it owns its sources, its fixture
# argument and its read-only proof. This fragment only puts it in the aggregate,
# which is what §3.1.1 asks for and what the root build was missing.
storage-hfs-test: $(STORAGE_IMAGE_STAMP)
	$(MAKE) -C $(STORAGE_TESTS) IMAGES=$(abspath $(STORAGE_IMAGES)) test

storage-clean:
	rm -rf $(STORAGE_OUT) $(STORAGE_IMAGES)
	$(MAKE) -C $(STORAGE_TESTS) clean

$(STORAGE_OUT):
	@mkdir -p $(STORAGE_OUT)

$(STORAGE_OUT)/test_block_arith: $(STORAGE_TESTS)/test_block_arith.c \
                                 $(STORAGE_DIR)/den_block.c \
                                 $(STORAGE_HEADERS) $(STORAGE_DIR)/den_block.h \
                                 | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@

$(STORAGE_OUT)/test_state_log: $(STORAGE_TESTS)/test_state_log.c \
                               $(STORAGE_DIR)/den_state_log.c \
                               $(STORAGE_DIR)/den_crc32c.c $(STORAGE_HEADERS) \
                               $(STORAGE_DIR)/den_state_log.h \
                               $(STORAGE_DIR)/den_crc32c.h \
                               $(STORAGE_DIR)/den_block.h | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@

$(STORAGE_OUT)/test_ata: $(STORAGE_TESTS)/test_ata.c \
                         $(STORAGE_TESTS)/den_fake_ata.c \
                         $(STORAGE_DIR)/den_ata.c $(STORAGE_DIR)/den_block.c \
                         $(STORAGE_HEADERS) $(STORAGE_TESTS)/den_fake_ata.h \
                         $(STORAGE_DIR)/den_ata.h $(STORAGE_DIR)/den_block.h \
                         | $(STORAGE_OUT)
	$(CC) $(STORAGE_CPPFLAGS) $(STORAGE_CFLAGS) $(filter %.c,$^) -o $@
