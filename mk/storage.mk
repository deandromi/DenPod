# SPDX-License-Identifier: GPL-2.0-or-later
#
# The storage lane's host build, and the pinned compiler's set for its device
# sources.
#
# This file is `mk/storage.mk` for the reason AGENTS.md §3.1.1 gives: a lane that
# needs a host build must not have to edit the root Makefile, which is the tools
# lane's. It is complete on its own — `make -f mk/storage.mk storage-test` — and
# it is written to be included by the root Makefile unchanged.
#
# The flags are §13.8's set, read from the build's constitution rather than
# restated here. Building the same sources on the host is only worth anything if
# the warnings that guard the device also guard the tests, so there is no
# -Wno-conversion in this file (§13.8 names that as the trap: one exemption is a
# smell).

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The warning set, the codegen set, the architecture, the pin and the compiler
# path are the build's, not this lane's: they are defined once in the root
# Makefile, and this fragment composes its command lines from them. The block
# below reads the root in constitution-only mode — variables and the pin macro,
# no aggregate targets and no second copy — so `make -f mk/storage.mk
# storage-device-check` still works alone, which §3.1.1 requires while a root
# target is being repaired.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard, and .DEFAULT_GOAL is set after it,
# because the root's stamp rule would otherwise be the goal. DEN_ROOT is the
# root's marker: testing it and not DEN_PIN keeps a command-line DEN_PIN= from
# looking like the root's presence.
ST_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(ST_ROOT)/Makefile
.DEFAULT_GOAL := storage-test
endif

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

# §13.8's warning set is the root's $(DEN_WARN), not a second copy of the list:
# the suite and the device build disagreeing about which warning stops a build is
# how a suite stays green over a module the pinned compiler refuses. -fwrapv and
# -fno-strict-aliasing are §13.8's two additions, and a host build that drops them
# is not testing the arithmetic the device build makes defined.
STORAGE_CFLAGS = -std=c99 -O2 -g $(DEN_WARN) -fwrapv -fno-strict-aliasing
STORAGE_CPPFLAGS = -I$(STORAGE_TESTS) -I$(STORAGE_DIR) -I$(STATE_DIR) \
                   -I$(INDEX_DIR) -Ishared/core

# The headers are prerequisites so a change to a contract rebuilds what uses it.
# They are filtered out of $^ in every rule below: only .c files are compiled.
STORAGE_HEADERS = $(STORAGE_TESTS)/storage_test.h

STORAGE_BINARIES = $(STORAGE_OUT)/test_block_arith \
                   $(STORAGE_OUT)/test_state_log \
                   $(STORAGE_OUT)/test_ata \
                   $(STORAGE_OUT)/test_index \
                   $(STORAGE_OUT)/test_disk \
                   $(STORAGE_OUT)/test_msc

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
CHECK_TARGETS += storage-device-check

.PHONY: storage-test storage-hfs-test storage-images storage-measure \
        storage-clean storage-device-check storage-checks storage-selftest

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
# -Wstrict-prototypes — and since $(STORAGE_CFLAGS) now composes $(DEN_WARN), the
# sub-make receives the constitution's list rather than this fragment's copy of
# it.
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

$(STORAGE_OUT)/test_msc: $(STORAGE_TESTS)/test_msc.c \
                         $(STORAGE_DIR)/den_msc.c $(STORAGE_DIR)/den_msc.h \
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
#
# Nothing here restates the pin. $(DEN_CC) is the root's compiler, $(DEN_PIN) its
# version, $(DEN_CODEGEN)/$(DEN_WARN)/$(DEN_ARCH) the fixed sets §13.8 and §13.11
# define, and $(DEN_PIN_STAMP) the identity the root records once. STORAGE_CC,
# STORAGE_NM and STORAGE_SIZE stay named for this file's recipes; they are
# mappings onto the root's values, not copies of them. The lane's own
# STORAGE_TOOLCHAIN and STORAGE_PINNED are gone, and the version test that
# compared them is gone with them: the stamp is its replacement, it refuses
# before the first object instead of inside the same recipe as the last, and it
# cannot drift from the compiler the image build uses.
STORAGE_CC   := $(DEN_CC)
STORAGE_NM   := $(DEN_TOOLCHAIN)/arm-elf-eabi-nm
STORAGE_SIZE := $(DEN_TOOLCHAIN)/arm-elf-eabi-size

STORAGE_ARM_OUT := build/host/storage/arm
STORAGE_SELFTEST := build/host/storage/selftest
STORAGE_HFS := shared/formats/hfsplus

STORAGE_GCC_INCLUDE := $(shell $(STORAGE_CC) -print-file-name=include 2>/dev/null)

# Explicit lists, not a wildcard: a build that silently picks up a new file is a
# build that changes when somebody saves a draft (§13.12).
STORAGE_DEVICE_C = $(STORAGE_DIR)/den_block.c \
                   $(STORAGE_DIR)/den_disk.c \
                   $(STORAGE_DIR)/den_ata.c \
                   $(STORAGE_DIR)/den_msc.c \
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

# The device set is the constitution's three pieces in the order §13.8 writes
# them, plus this lane's include paths. -isystem follows -nostdinc because
# DEN_CODEGEN carries it, and -mno-thumb-interwork is in DEN_ARCH because §13.11
# says so. Composed this way the command line is the same set of flags the lane
# hand-wrote before the adoption, and the objects are the same bytes: flag order
# does not change code generation, and the include paths keep -isystem ahead of
# every -I.
STORAGE_ARM_CFLAGS = $(DEN_CODEGEN) -isystem $(STORAGE_GCC_INCLUDE) \
                     $(DEN_WARN) $(DEN_ARCH) \
                     -I$(STORAGE_DIR) -I$(STATE_DIR) -I$(INDEX_DIR) \
                     -I$(STORAGE_HFS) -Ishared/core

STORAGE_ARM_OBJS = $(addprefix $(STORAGE_ARM_OUT)/,$(notdir $(STORAGE_DEVICE_C:.c=.o)))

# The two objects that divide by design, named rather than skipped, so the divide
# gate reaches the other twelve. A gate that exempts whatever it cannot pass has
# stopped being a gate; a gate that names its exemptions, and reads them at the
# end of the target with the reason beside them, is a list somebody has to edit
# on purpose. §11.4 prices a divide at tens of cycles and permits it; §13.9
# refuses one inside a decoder. Storage is neither, so the reason for each of
# these two is written at the target, not assumed here.
STORAGE_DIVIDING_OBJS = $(addprefix $(STORAGE_ARM_OUT)/, \
                          den_index.o den_index_cache.o)
STORAGE_CLEAN_OBJS = $(filter-out $(STORAGE_DIVIDING_OBJS),$(STORAGE_ARM_OBJS))

# The lane's device sources live in four directories and no two share a basename,
# so one pattern rule covers them and vpath finds the source the object rule asks
# for. Every other prerequisite in this file is written with its directory, and
# make does not search a name that carries one, so this cannot redirect a host
# rule. A basename appearing twice would make the first directory win silently,
# which is the state §3.1.2 calls two implementations of one module.
vpath %.c $(STORAGE_DIR) $(STATE_DIR) $(INDEX_DIR) $(STORAGE_HFS)

# Every object depends on the stamp, so a developer's local compiler cannot
# quietly produce objects nobody else can reproduce (§13.11).
$(STORAGE_ARM_OUT)/%.o: %.c $(DEN_PIN_STAMP)
	@mkdir -p $(STORAGE_ARM_OUT)
	$(STORAGE_CC) $(STORAGE_ARM_CFLAGS) -MMD -MP -c $< -o $@

storage-device-check: $(STORAGE_ARM_OBJS) storage-selftest
	@echo "storage: the objects were compiled by"
	@echo "  $$(cat $(DEN_PIN_STAMP))"
	@echo "storage: all $(words $(STORAGE_ARM_OBJS)) device sources compile with arm-elf-eabi-gcc $(DEN_PIN)"

# The lane-shaped name the other lanes use, kept as an alias rather than a
# rename: the root aggregate already names storage-device-check, and a second
# target that ran the same recipe would be the copy that drifts.
storage-checks: storage-device-check

# §13.9's two symbol rules do not have the same scope, and this lane is where
# that becomes visible. Its table refuses floating point "in any image" and
# refuses a divide "inside a decoder" — storage is neither an image nor a
# decoder, so the two arms are applied differently here, and the difference is
# this lane's whole argument with that row:
#
#   - DEN_FORBIDDEN_FLOAT gates every object. None of these sources has any
#     business with a soft-float helper: the arithmetic in the lane is block
#     counts, offsets and checksums, so a conversion appearing in it would be a
#     bug and not a price (§1.2 has no FPU to pay it with).
#   - DEN_FORBIDDEN_DIVIDE gates twelve of the fourteen. The two it does not are
#     named in STORAGE_DIVIDING_OBJS, and naming them is what keeps the gate
#     honest: a new divide in any other file, or in these two after a rewrite
#     that was meant to remove it, is refused here instead of printed.
#
# The two exceptions, with the reason each one is an exception and not work left
# undone:
#
#   - den_index.o divides because DEN_INDEX_SEEK_TABLE_BYTES is twelve anchors of
#     eight bytes: 96, which is 2^5 * 3. A mask cannot express a divisor with a
#     factor of three, and the only divide-free form of that check —
#     `seek_data_bytes != (uint64_t)seek_entries * DEN_INDEX_SEEK_TABLE_BYTES` —
#     rewrites a validation expression in a format header. That is the owner's
#     call, not a lane's, and the two helpers are what the old modulo costs.
#   - den_index_cache.o divides by a slot count its caller chooses and by a hit
#     total. Neither is a constant of the format, so neither has a shift.
#
# den_hfs_volume.o is the one that stopped dividing, and its shape is the one to
# copy: the journal's transaction offsets are checked against a header size read
# at run time, every size that can reach the check is a power of two between 512
# and DEN_HFS_MAX_NODE_SIZE, and a power of two divides by a mask at its shift.
# It was the *long* helper (__aeabi_uldivmod, a 64-bit dividend by a 32-bit
# divisor) because of the widths and not because of the divide — §9.8's point,
# visible in a symbol.
#
# Neither arm is restated here. DEN_FORBIDDEN is the union and
# DEN_FORBIDDEN_FLOAT / DEN_FORBIDDEN_DIVIDE are its two halves, all three
# defined once in the root Makefile (§3.1.2); a fragment that wrote its own
# pattern would be the copy that drifts. The gates below read the arms, so this
# fragment needs a root that has the split — with only the union there is nothing
# to gate a permitted divide against, and the target says which value is missing
# instead of guessing.
storage-selftest: $(STORAGE_ARM_OBJS)
	@test -n '$(DEN_WARN)' && test -n '$(DEN_CODEGEN)' && \
	 test -n '$(DEN_ARCH)' && test -n '$(DEN_PIN)' && \
	 test -n '$(DEN_FORBIDDEN_FLOAT)' && test -n '$(DEN_FORBIDDEN_DIVIDE)' || \
	 { echo "selftest: a value of the constitution is missing (§13.8, §13.11):"; \
	   echo "  DEN_WARN, DEN_CODEGEN, DEN_ARCH, DEN_PIN, and the two arms"; \
	   echo "  DEN_FORBIDDEN_FLOAT and DEN_FORBIDDEN_DIVIDE, which the gates"; \
	   echo "  below apply separately — a root that defines only the union"; \
	   echo "  cannot tell this lane's permitted divide from one it must not have"; \
	   exit 1; }
	@mkdir -p $(STORAGE_SELFTEST)
	@printf '\t.text\n\t.globl\tden_probe\nden_probe:\n\tbl\t__aeabi_i2d\n\tbx\tlr\n' \
	  > $(STORAGE_SELFTEST)/float.s
	@$(STORAGE_CC) $(DEN_ARCH) -c $(STORAGE_SELFTEST)/float.s \
	  -o $(STORAGE_SELFTEST)/float.o
	@$(STORAGE_NM) -u $(STORAGE_SELFTEST)/float.o | grep -Eq '$(DEN_FORBIDDEN_FLOAT)' || \
	  { echo "selftest: the float arm did not refuse __aeabi_i2d"; exit 1; }
	@echo "  ok  the float arm refuses __aeabi_i2d, a conversion no storage"
	@echo "      object had been checked for before the adoption"
	@printf '\t.text\n\t.globl\tden_probe\nden_probe:\n\tbl\t__aeabi_uidivmod\n\tbx\tlr\n' \
	  > $(STORAGE_SELFTEST)/divide.s
	@$(STORAGE_CC) $(DEN_ARCH) -c $(STORAGE_SELFTEST)/divide.s \
	  -o $(STORAGE_SELFTEST)/divide.o
	@$(STORAGE_NM) -u $(STORAGE_SELFTEST)/divide.o | grep -Eq '$(DEN_FORBIDDEN_DIVIDE)' || \
	  { echo "selftest: the divide arm did not refuse __aeabi_uidivmod"; exit 1; }
	@echo "  ok  the divide arm refuses __aeabi_uidivmod — the gate has seen"
	@echo "      a divide, not merely reported that it found none"
	@printf '\t.text\n\t.globl\tden_probe\nden_probe:\n\tbl\t__aeabi_lmul\n\tbx\tlr\n' \
	  > $(STORAGE_SELFTEST)/neither.s
	@$(STORAGE_CC) $(DEN_ARCH) -c $(STORAGE_SELFTEST)/neither.s \
	  -o $(STORAGE_SELFTEST)/neither.o
	@if $(STORAGE_NM) -u $(STORAGE_SELFTEST)/neither.o | \
	  grep -Eq '$(DEN_FORBIDDEN_FLOAT)|$(DEN_FORBIDDEN_DIVIDE)'; then \
	  echo "selftest: an arm refused __aeabi_lmul, which neither family holds"; \
	  exit 1; \
	fi
	@echo "  ok  neither arm matches __aeabi_lmul — a 64-bit multiply is"
	@echo "      neither a float nor a divide"
	@rm -f $(STORAGE_SELFTEST)/float.s $(STORAGE_SELFTEST)/float.o \
	       $(STORAGE_SELFTEST)/divide.s $(STORAGE_SELFTEST)/divide.o \
	       $(STORAGE_SELFTEST)/neither.s $(STORAGE_SELFTEST)/neither.o
	@for object in $(STORAGE_ARM_OBJS); do \
	  if $(STORAGE_NM) -u "$$object" | grep -Eq '$(DEN_FORBIDDEN_FLOAT)'; then \
	    echo "selftest: $$object imports a soft-float helper (§11.4, §13.9)"; \
	    $(STORAGE_NM) -u "$$object" | grep -E '$(DEN_FORBIDDEN_FLOAT)'; \
	    exit 1; \
	  fi; \
	done
	@echo "  ok  all $(words $(STORAGE_ARM_OBJS)) objects are free of the float family"
	@for object in $(STORAGE_CLEAN_OBJS); do \
	  found=$$($(STORAGE_NM) -u "$$object" | grep -Eo '$(DEN_FORBIDDEN_DIVIDE)' | sort -u | tr '\n' ' ' || true); \
	  if [ -n "$$found" ]; then \
	    echo "selftest: $$(basename $$object) imports a divide helper: $$found"; \
	    echo "  a divide is permitted here (§11.4), which is why this lane"; \
	    echo "  gates the arm at all — but it is permitted in the objects named"; \
	    echo "  in STORAGE_DIVIDING_OBJS and nowhere else. Give this one a shift"; \
	    echo "  or a mask, or name it there with its reason beside it."; \
	    exit 1; \
	  fi; \
	done
	@echo "  ok  $(words $(STORAGE_CLEAN_OBJS)) of $(words $(STORAGE_ARM_OBJS)) objects are free of the divide family"
	@for object in $(STORAGE_DIVIDING_OBJS); do \
	  found=$$($(STORAGE_NM) -u "$$object" | grep -Eo '$(DEN_FORBIDDEN_DIVIDE)' | sort -u | tr '\n' ' ' || true); \
	  echo "  dividing by design: $$(basename $$object):$$found"; \
	done
	@echo "  den_index.o: 96 is 2^5 * 3, so the seek-table check is not a mask"
	@echo "  den_index_cache.o: a slot count and a hit total are not constants"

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

-include $(shell find $(STORAGE_ARM_OUT) -name '*.d' 2>/dev/null)
