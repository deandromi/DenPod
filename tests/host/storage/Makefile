# SPDX-License-Identifier: GPL-2.0-or-later
#
# The disk suite of §14.9, host half. It builds against the reader in
# shared/formats/hfsplus and the images make-images.sh produced with macOS, and
# it is wired into the root build by mk/storage.mk, which is this lane's fragment
# (§3.1.1): the root Makefile belongs to the tools lane, and this file stays the
# owner of its own rules.
#
#   make images   create the fixtures (needs macOS, hdiutil)
#   make test     build and run every case
#   make clean

# --- the build's constitution (§13.8) -------------------------------------
# The warning set is the build's, defined once in the root Makefile as DEN_WARN,
# and this file used to carry a second copy of it that had already drifted: the
# copy had no -fno-strict-aliasing, so a standalone run of this suite built
# different arithmetic from the one mk/storage.mk passes. Reading the root in
# constitution-only mode keeps one copy and keeps `make -C tests/host/storage`
# working on its own. The aggregate never uses the fallback below: mk/storage.mk
# passes CFLAGS on the command line, which replaces every assignment here.
HFS_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../../..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(HFS_ROOT)/Makefile
.DEFAULT_GOAL := all
endif

CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=c99 $(DEN_WARN) -Wstrict-prototypes -fwrapv -fno-strict-aliasing
CPPFLAGS += -I../../../shared/formats/hfsplus -I../../../shared/formats/index \
            -I../../../shared/services/storage -I../../../shared/services/state \
            -I../../../shared/core

HFS = ../../../shared/formats/hfsplus
INDEX = ../../../shared/formats/index
INDEX_SOURCES = $(INDEX)/den_index.c $(INDEX)/den_index_cache.c
SOURCES = $(HFS)/den_hfs_volume.c $(HFS)/den_hfs_btree.c $(HFS)/den_hfs_extents.c \
          $(HFS)/den_hfs_catalog.c $(HFS)/den_hfs_filesystem.c \
          $(HFS)/den_hfs_unicode.c $(HFS)/den_hfs_unicode_data.c

TESTS = test_unicode test_volume test_btree test_catalog test_file test_disk
IMAGES ?= ../../../build/host-images

.PHONY: all test images clean

all: $(TESTS)

test_unicode: test_unicode.c test_support.c $(HFS)/den_hfs_unicode.c $(HFS)/den_hfs_unicode_data.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@

test_volume: test_volume.c test_support.c $(SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@

test_btree: test_btree.c test_support.c $(SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@

test_catalog: test_catalog.c test_support.c $(SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@

test_file: test_file.c test_support.c $(SOURCES) $(INDEX_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@

# The chain: the disk adapter over ATA under the reader. It needs the drive's
# side of the lane as well as the filesystem's.
DISK_SOURCES = ../../../shared/services/storage/den_disk.c \
               ../../../shared/services/storage/den_ata.c \
               ../../../shared/services/storage/den_block.c \
               ../../../shared/services/state/den_state_log.c \
               ../../../shared/services/state/den_crc32c.c

test_disk: test_disk.c test_support.c den_fake_ata.c $(SOURCES) $(DISK_SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -o $@

images:
	./make-images.sh $(IMAGES)

test: all
	@for fixture in good.hfs good.pristine; do \
	  if [ ! -f "$(IMAGES)/$$fixture" ]; then \
	    echo "FAIL: $(IMAGES)/$$fixture is missing; run 'make images'" >&2; \
	    exit 1; \
	  fi; \
	done; \
	before=$$(shasum -a 256 $(IMAGES)/good.hfs | cut -d' ' -f1); \
	status=0; \
	for t in $(TESTS); do \
	  if [ "$$t" = "test_unicode" ]; then ./$$t || status=1; \
	  else ./$$t $(IMAGES) || status=1; fi; \
	done; \
	after=$$(shasum -a 256 $(IMAGES)/good.hfs | cut -d' ' -f1); \
	pristine=$$(shasum -a 256 $(IMAGES)/good.pristine | cut -d' ' -f1); \
	if [ "$$before" = "$$after" ] && [ "$$after" = "$$pristine" ]; then \
	  echo "read-only: good.hfs is byte-identical before and after the suite"; \
	else \
	  echo "FAIL: good.hfs changed during the suite"; status=1; \
	fi; \
	exit $$status

clean:
	rm -f $(TESTS)
