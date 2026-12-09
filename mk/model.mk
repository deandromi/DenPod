# SPDX-License-Identifier: GPL-2.0-or-later
# mk/model.mk — the model lane's fragment for the root Makefile.
#
# AGENTS.md §3.1.1: the root Makefile includes mk/*.mk, each lane owns
# mk/<lane>.mk, and a fragment contributes to the root aggregate or the root
# never runs this lane's work. This one contributes all three.
#
# It is complete on its own, which is how a lane works before the root build
# is ready for it:
#
#     make -f mk/model.mk model-test     the host suites
#     make -f mk/model.mk model-checks   the pinned compiler, and the symbols
#     make -f mk/model.mk model-size    what the objects cost
#
# Two wheels turn here because they catch different mistakes:
#
#   clang, host          the state and its rules: §4.4's position facts, §4.5's
#                        queue, and the library over §9.9's index — counts,
#                        grouped lists, the reference mapping and the refusals,
#                        proved against the storage lane's fixture.
#   the pinned compiler  §13.11. A host build with clang has not compiled the
#                        code until the pinned one has — den_wheel_bar.c
#                        built clean on clang and was refused by
#                        arm-elf-eabi-gcc on its first division. So
#                        `model-checks` compiles the modules for arm926ej-s
#                        and then refuses the object if it carries a
#                        floating-point or divide helper.
#
# The flags are §13.8's set, read from the root rather than restated here, and
# the host build drops the ones that describe the target rather than the
# language (-ffreestanding, -nostdinc, the ARM selection); nothing is dropped
# from the warnings, and there is no -Wno-conversion anywhere (§13.8 names that
# exemption as the trap).

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The device flags, the pin and the forbidden-helper pattern are the build's,
# not this lane's: they are defined once in the root Makefile, and this fragment
# composes its command line from them. The block below reads the root in
# constitution-only mode — variables and the pin macro, no aggregate targets and
# no second copy — so `make -f mk/model.mk model-checks` still works alone, which
# §3.1.1 requires while a root target is being repaired.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard, and .DEFAULT_GOAL is set after it,
# because the root's stamp rule would otherwise be the goal. DEN_ROOT is the
# root's marker: testing it and not DEN_PIN keeps a command-line DEN_PIN= from
# looking like the root's presence.
MODEL_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(MODEL_ROOT)/Makefile
.DEFAULT_GOAL := model
endif

MODEL_DIR    := shared/model
MODEL_TESTS  := tests/host/model
MODEL_BUILD  := build/model

# The index reader is layer 4 and the library is the model's one downward
# include (§12.2). The fixture is the storage lane's, compiled rather than
# copied: one generator for one format (§3.1.2 applies to test scaffolding too).
MODEL_INDEX_DIR   := shared/formats/index
MODEL_FIXTURE_DIR := tests/host/storage

# Explicit lists, not wildcards: a build that silently picks up a new file is a
# build that changes when somebody saves a draft. den_model_track.h is a
# contract without a body (the shape shared/core/den_err.h has), so it is a
# dependency of both modules and a unit of neither.
MODEL_SRC    := $(MODEL_DIR)/den_model_queue.c \
                $(MODEL_DIR)/den_model_playback.c \
                $(MODEL_DIR)/den_model_library.c
MODEL_UNITS  := den_model_queue den_model_playback den_model_library
MODEL_HEADS  := $(MODEL_DIR)/den_model_queue.h \
                $(MODEL_DIR)/den_model_playback.h \
                $(MODEL_DIR)/den_model_library.h \
                $(MODEL_DIR)/den_model_track.h

MODEL_INDEX_SRC    := $(MODEL_INDEX_DIR)/den_index.c $(MODEL_INDEX_DIR)/den_index_cache.c
MODEL_INDEX_HEADS  := $(MODEL_INDEX_DIR)/den_index.h $(MODEL_INDEX_DIR)/den_index_cache.h

# The queue and playback suites are pure state and link nothing below layer 5;
# the library suite opens an index and takes the reader and the fixture too.
MODEL_HOST_SRC := $(MODEL_DIR)/den_model_queue.c \
                  $(MODEL_DIR)/den_model_playback.c

MODEL_TESTS_C := $(MODEL_TESTS)/test_queue.c $(MODEL_TESTS)/test_playback.c \
                 $(MODEL_TESTS)/test_library.c \
                 $(MODEL_TESTS)/test_library_lists.c
MODEL_TESTS_BIN := $(patsubst $(MODEL_TESTS)/%.c,$(MODEL_BUILD)/%,$(MODEL_TESTS_C))

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += model-all
CHECK_TARGETS += model-checks
TEST_TARGETS  += model-test

.PHONY: model-all model model-test model-checks model-size model-clean

model-all: model-checks model-test

model: model-all

# --- the host suite -------------------------------------------------------
# The warning set is the root's $(DEN_WARN), not a second copy of §13.8's list:
# the suite and the device build disagreeing about which warning stops a build
# is how a suite stays green over a module the pinned compiler refuses.
# -Wno-unused-function is the one exemption, for tests/host/den_test.h, whose
# static string helper is unused by every suite that does not check a string. It
# is the same one mk/audio.mk and mk/firmware.mk carry, with the same reason; it
# applies to the suite's translation unit and not to the modules.
MODEL_HOST_CFLAGS := -std=c99 -O2 -g $(DEN_WARN) \
                     -Wno-unused-function \
                     -fwrapv -fno-strict-aliasing
MODEL_HOST_INCLUDES := -Itests/host -I$(MODEL_DIR) -I$(MODEL_INDEX_DIR) \
                       -I$(MODEL_FIXTURE_DIR)

model-test: $(MODEL_TESTS_BIN)
	@set -e; for binary in $(MODEL_TESTS_BIN); do ./$$binary; done

$(MODEL_BUILD)/%: $(MODEL_TESTS)/%.c $(MODEL_HOST_SRC) $(MODEL_HEADS) \
                  tests/host/den_test.h
	@mkdir -p $(MODEL_BUILD)
	$(CC) $(MODEL_HOST_CFLAGS) $(MODEL_HOST_INCLUDES) $(filter %.c,$^) -o $@

# The library suites are the two that open an index, so they carry the reader,
# the storage lane's fixture and this lane's library_fixture.c — the one fixture
# both library TUs share, not a third test. The explicit rules win over the
# pattern above; the library tests do not link the queue or playback, which is
# the point. The two suites are the split of one 1,057-line file, same cases and
# same order: the plain walks in test_library, the ladder and the artist's album
# filter in test_library_lists.
MODEL_LIBRARY_DEPS := $(MODEL_TESTS)/library_fixture.c \
                      $(MODEL_TESTS)/library_fixture.h \
                      $(MODEL_FIXTURE_DIR)/index_fixture.c \
                      $(MODEL_FIXTURE_DIR)/index_fixture.h \
                      $(MODEL_DIR)/den_model_library.c \
                      $(MODEL_DIR)/den_model_library.h \
                      $(MODEL_DIR)/den_model_track.h \
                      $(MODEL_INDEX_SRC) $(MODEL_INDEX_HEADS) \
                      tests/host/den_test.h

$(MODEL_BUILD)/test_library: $(MODEL_TESTS)/test_library.c \
                             $(MODEL_LIBRARY_DEPS)
	@mkdir -p $(MODEL_BUILD)
	$(CC) $(MODEL_HOST_CFLAGS) $(MODEL_HOST_INCLUDES) $(filter %.c,$^) -o $@

$(MODEL_BUILD)/test_library_lists: $(MODEL_TESTS)/test_library_lists.c \
                                   $(MODEL_LIBRARY_DEPS)
	@mkdir -p $(MODEL_BUILD)
	$(CC) $(MODEL_HOST_CFLAGS) $(MODEL_HOST_INCLUDES) $(filter %.c,$^) -o $@

# --- the pinned compiler (§13.11), and the helpers it must not carry ------
# Nothing here restates the pin. $(DEN_CC) is the root's compiler, $(DEN_PIN)
# its version, $(DEN_ARCH) its flags and $(DEN_WARN)/$(DEN_CODEGEN) its fixed
# sets, so this lane's objects and the image those objects end up in cannot be
# pinned to two different compilers. MODEL_CC, MODEL_NM and MODEL_SIZE stay
# named for this file's recipes; they are mappings onto the root's values, not
# copies of them.
#
# -nostdinc is part of §13.8's fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h is the pinned compiler's and no
# libc of any kind is on the include path.
MODEL_CC   := $(DEN_CC)
MODEL_NM   := $(DEN_TOOLCHAIN)/arm-elf-eabi-nm
MODEL_SIZE := $(DEN_TOOLCHAIN)/arm-elf-eabi-size

MODEL_GCC_INCLUDE := $(shell $(MODEL_CC) -print-file-name=include 2>/dev/null)

MODEL_DEVICE_CFLAGS := $(DEN_CODEGEN) \
                       -isystem $(MODEL_GCC_INCLUDE) \
                       $(DEN_WARN) \
                       $(DEN_ARCH) \
                       -I$(MODEL_DIR) -I$(MODEL_INDEX_DIR)

MODEL_OBJS := $(patsubst %,$(MODEL_BUILD)/obj/%.o,$(MODEL_UNITS))

# The helpers that must not appear in a model object: floating point of any
# width and its conversions (§11.4), a divide and its modulo pairs (§1.2: this
# core has no divide instruction, so each one is a library call — in a row shift
# it would sit inside every reorder, which is exactly where mk/audio.mk's
# sample-loop refusal points). The pattern is the root's $(DEN_FORBIDDEN), not a
# copy: it is the union of the family this lane used to carry and
# den_check.py's curated set, and the lane's own copy was missing the
# i2d/ui2d/ul2f/ul2d conversions, __divsi3's family and the neg/cmp helpers — so
# adopting the root's refuses objects the lane's check used to pass; __aeabi_i2d
# is one of them, and a planted object that carries it is refused here and was
# not before. It has to be single-quoted in the recipe: the | is a shell pipe
# before grep ever sees it. __aeabi_lmul is allowed on purpose — it is what a
# 64-bit multiply becomes if the compiler declines to inline it, and it is
# neither a float nor a divide. The modules carry no `%` and no `/`, and this
# check is what keeps a future edit from adding one unnoticed.

model-checks: $(MODEL_OBJS)
	@echo "model: pinned compiler identity"
	@$(MODEL_CC) --version | sed -n 1p | grep -q '$(DEN_PIN)' || \
	  { echo "model: compiler is not pinned $(DEN_PIN) (§13.11)"; exit 1; }
	@echo "model: symbols that must not be in a model object"
	@set -e; for object in $(MODEL_OBJS); do \
	  if $(MODEL_NM) -u "$$object" | grep -Eq '$(DEN_FORBIDDEN)'; then \
	    echo "model: $$object carries a floating-point or divide helper:"; \
	    $(MODEL_NM) -u "$$object" | grep -E '$(DEN_FORBIDDEN)'; \
	    exit 1; \
	  fi; \
	  echo "  ok $$(basename $$object)"; \
	done

# The identity is recorded once, in the root's shared stamp, and every object
# depends on it: a local compiler cannot quietly produce objects nobody else can
# reproduce, and it refuses before the first object rather than when model-checks
# finally looks (§13.11). The recipe is den-require-pinned in the root Makefile.
# The identity echo in model-checks above is the backstop for a stamp that
# already exists — the stamp is rebuilt when the pin or the Makefile changes, and
# reported rather than hidden when it is not.
$(MODEL_BUILD)/obj/%.o: $(MODEL_DIR)/%.c $(MODEL_HEADS) $(MODEL_INDEX_HEADS) \
                        $(DEN_PIN_STAMP)
	@mkdir -p $(MODEL_BUILD)/obj
	$(MODEL_CC) $(MODEL_DEVICE_CFLAGS) -c $< -o $@

model-size: $(MODEL_OBJS)
	$(MODEL_SIZE) $(MODEL_OBJS)

model-clean:
	rm -rf $(MODEL_BUILD)
