# SPDX-License-Identifier: GPL-2.0-or-later
# mk/audio.mk — the audio lane's fragment for the root Makefile.
#
# AGENTS.md §3.1.1: the root Makefile includes mk/*.mk, each lane owns
# mk/<lane>.mk, and a fragment contributes to the root aggregate or the root
# never runs this lane's work. This one contributes all three.
#
# It is complete on its own, which is how a lane works before the root build is
# ready for it:
#
#     make -f mk/audio.mk audio-test      the host suites
#     make -f mk/audio.mk audio-checks    the pinned compiler, and the symbols
#     make -f mk/audio.mk audio-size      what the objects cost
#     make -f mk/audio.mk audio-ubsan     the suites under ASan/UBSan
#
# audio-ubsan is a diagnostic, not a gate: it recompiles every module under a
# sanitizer and costs far more than a check should, so it is deliberately not
# in ALL_TARGETS, CHECK_TARGETS or TEST_TARGETS. The integrator decides
# whether `make checks` should grow it.
#
# Two wheels turn here because they catch different mistakes:
#
#   clang, host          the arithmetic and the rules: exhaustive over every
#                        int16 where a property is claimed for every sample.
#   the pinned compiler  §13.11. A host build with clang has not compiled the
#                        code until the pinned one has, and this lane's first
#                        duty is to not repeat den_wheel_bar.c, which built
#                        clean on clang and was refused by arm-elf-eabi-gcc on
#                        its first division. So `audio-checks` compiles the
#                        modules for arm926ej-s and then refuses the object if it
#                        carries a floating-point or divide helper.
#
# The flags are §13.8's set. The host build drops the ones that describe the
# target rather than the language (-ffreestanding, -nostdinc, the ARM
# selection); nothing is dropped from the warnings, and there is no
# -Wno-conversion anywhere (§13.8 names that exemption as the trap).

AUDIO_DIR    := shared/services/audio
AUDIO_DECODERS := shared/formats/decoders
AUDIO_TESTS  := tests/host/audio
AUDIO_BUILD  := build/audio

# Explicit lists, not wildcards: a build that silently picks up a new file is a
# build that changes when somebody saves a draft.
AUDIO_SRC    := $(AUDIO_DIR)/den_audio_fixed.c $(AUDIO_DIR)/den_audio_ring.c \
                $(AUDIO_DIR)/den_audio_eq.c \
                $(AUDIO_DECODERS)/den_flac.c $(AUDIO_DECODERS)/den_alac.c \
                $(AUDIO_DECODERS)/den_m4a.c \
                $(AUDIO_DECODERS)/den_wav.c $(AUDIO_DECODERS)/den_aiff.c \
                $(AUDIO_DECODERS)/den_mp3.c $(AUDIO_DECODERS)/den_aac.c
AUDIO_UNITS  := den_audio_fixed den_audio_ring den_audio_eq \
                den_flac den_alac den_m4a den_wav den_aiff den_mp3 den_aac
AUDIO_HEADS  := $(AUDIO_DIR)/den_audio_fixed.h $(AUDIO_DIR)/den_audio_ring.h \
                $(AUDIO_DIR)/den_audio_eq.h \
                $(AUDIO_DECODERS)/den_decode.h \
                $(AUDIO_DECODERS)/den_flac.h $(AUDIO_DECODERS)/den_alac.h \
                $(AUDIO_DECODERS)/den_m4a.h \
                $(AUDIO_DECODERS)/den_wav.h $(AUDIO_DECODERS)/den_aiff.h \
                $(AUDIO_DECODERS)/den_mp3.h $(AUDIO_DECODERS)/den_aac.h
AAC_INTERNAL_HEADS := $(AUDIO_DECODERS)/aac/den_aac_analysis.h \
                      $(AUDIO_DECODERS)/aac/den_aac_bits.h \
                      $(AUDIO_DECODERS)/aac/den_aac_codeclib_misc.h \
                      $(AUDIO_DECODERS)/aac/den_aac_common.h \
                      $(AUDIO_DECODERS)/aac/den_aac_decoder.h \
                      $(AUDIO_DECODERS)/aac/den_aac_drc.h \
                      $(AUDIO_DECODERS)/aac/den_aac_error.h \
                      $(AUDIO_DECODERS)/aac/den_aac_fft.h \
                      $(AUDIO_DECODERS)/aac/den_aac_filtbank.h \
                      $(AUDIO_DECODERS)/aac/den_aac_fixed.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_1.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_10.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_11.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_2.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_3.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_4.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_5.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_6.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_7.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_8.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_9.h \
                      $(AUDIO_DECODERS)/aac/den_aac_hcb_sf.h \
                      $(AUDIO_DECODERS)/aac/den_aac_huffman.h \
                      $(AUDIO_DECODERS)/aac/den_aac_iq_table.h \
                      $(AUDIO_DECODERS)/aac/den_aac_is.h \
                      $(AUDIO_DECODERS)/aac/den_aac_kbd_win.h \
                      $(AUDIO_DECODERS)/aac/den_aac_mdct.h \
                      $(AUDIO_DECODERS)/aac/den_aac_mdct_lookup.h \
                      $(AUDIO_DECODERS)/aac/den_aac_mp4.h \
                      $(AUDIO_DECODERS)/aac/den_aac_ms.h \
                      $(AUDIO_DECODERS)/aac/den_aac_pns.h \
                      $(AUDIO_DECODERS)/aac/den_aac_prefix.h \
                      $(AUDIO_DECODERS)/aac/den_aac_pulse.h \
                      $(AUDIO_DECODERS)/aac/den_aac_sine_win.h \
                      $(AUDIO_DECODERS)/aac/den_aac_specrec.h \
                      $(AUDIO_DECODERS)/aac/den_aac_structs.h \
                      $(AUDIO_DECODERS)/aac/den_aac_syntax.h \
                      $(AUDIO_DECODERS)/aac/den_aac_tns.h

AUDIO_TESTS_C := $(AUDIO_TESTS)/test_fixed.c \
                 $(AUDIO_TESTS)/test_ring.c \
                 $(AUDIO_TESTS)/test_eq.c $(AUDIO_TESTS)/test_chain.c \
                 $(AUDIO_TESTS)/test_flac.c $(AUDIO_TESTS)/test_alac.c \
                 $(AUDIO_TESTS)/test_wav.c $(AUDIO_TESTS)/test_aiff.c \
                 $(AUDIO_TESTS)/test_mp3.c $(AUDIO_TESTS)/test_aac.c
AUDIO_TESTS_BIN := $(patsubst $(AUDIO_TESTS)/%.c,$(AUDIO_BUILD)/%,$(AUDIO_TESTS_C))

# --- what this fragment contributes to the root build ---------------------
# audio-all is the pinned compile and nothing else. The host suites are in
# TEST_TARGETS, so `make test` still runs them; a bare `make` must not, because
# audio-test depends on the generated corpora and the first generation
# downloads pinned upstream sources. A bare make may compile the tree; it may
# not need the network.
ALL_TARGETS   += audio-all
CHECK_TARGETS += audio-checks
TEST_TARGETS  += audio-test

.PHONY: audio-all audio audio-test audio-checks audio-size audio-ubsan audio-clean

audio-all: audio-checks

audio: audio-all

# --- the host suite -------------------------------------------------------
# -Wno-unused-function is for tests/host/den_test.h, whose static string helper
# is unused by every suite that does not check a string. It is the same one
# exemption mk/boot.mk and tests/host/hal/Makefile carry, with the same reason;
# it applies to the suite's translation unit and not to the modules.
AUDIO_HOST_CFLAGS := -std=c99 -O2 -g -Wall -Wextra -Werror -Wconversion \
                     -Wshadow -Wundef -Wpointer-arith \
                     -Wno-unused-function \
                     -fwrapv -fno-strict-aliasing
AUDIO_HOST_INCLUDES := -Itests/host -I$(AUDIO_DIR) -I$(AUDIO_DECODERS)

# The bit-exactness corpus, generated with the local flac CLI and compared
# against that CLI's own decode. Without the CLI the suite cannot run, and a
# suite that silently skips its evidence is worse than a red build.
FLAC_CLI ?= $(shell command -v flac 2>/dev/null || echo /opt/homebrew/bin/flac)
AUDIO_CORPUS := $(AUDIO_BUILD)/flac_corpus
AUDIO_MANIFEST := $(AUDIO_CORPUS)/manifest.txt

$(AUDIO_MANIFEST): tests/host/audio/flac_corpus.py
	@mkdir -p $(AUDIO_CORPUS)
	python3 tests/host/audio/flac_corpus.py $(AUDIO_CORPUS) $(FLAC_CLI)

# The ALAC corpus is generated by macOS's own encoder and reference decoder,
# for the same reason: the comparison is CoreAudio's decode, not our belief.
AFCONVERT ?= $(shell command -v afconvert 2>/dev/null || echo /usr/bin/afconvert)
ALAC_CORPUS := $(AUDIO_BUILD)/alac_corpus
ALAC_MANIFEST := $(ALAC_CORPUS)/manifest.txt

$(ALAC_MANIFEST): tests/host/audio/alac_corpus.py tests/host/audio/flac_corpus.py
	@mkdir -p $(ALAC_CORPUS)
	python3 tests/host/audio/alac_corpus.py $(ALAC_CORPUS) $(AFCONVERT)

# WAV and AIFF are uncompressed, so the reference decode is the generator's
# own PCM: no external encoder or decoder is involved, and the corpus proves
# the container carries exactly the samples it wrote.
WAV_CORPUS := $(AUDIO_BUILD)/wav_corpus
WAV_MANIFEST := $(WAV_CORPUS)/manifest.txt

$(WAV_MANIFEST): tests/host/audio/wav_corpus.py tests/host/audio/flac_corpus.py
	@mkdir -p $(WAV_CORPUS)
	python3 tests/host/audio/wav_corpus.py $(WAV_CORPUS)

AIFF_CORPUS := $(AUDIO_BUILD)/aiff_corpus
AIFF_MANIFEST := $(AIFF_CORPUS)/manifest.txt

$(AIFF_MANIFEST): tests/host/audio/aiff_corpus.py tests/host/audio/flac_corpus.py
	@mkdir -p $(AIFF_CORPUS)
	python3 tests/host/audio/aiff_corpus.py $(AIFF_CORPUS)

# The MP3 corpus is also the oracle: mp3_corpus.py downloads Rockbox's libmad
# at the pinned commit (SHA-256 per file), builds it as a host decoder, and
# every reference PCM in the corpus is that binary's output. The first run
# needs network for the pinned upstream files; after that the tree in
# build/audio/mp3_corpus/ref/ is verified and reused.
MP3_LAME ?= $(shell command -v lame 2>/dev/null || echo /opt/homebrew/bin/lame)
MP3_FFMPEG ?= $(shell command -v ffmpeg 2>/dev/null || echo /opt/homebrew/bin/ffmpeg)
MP3_CORPUS := $(AUDIO_BUILD)/mp3_corpus
MP3_MANIFEST := $(MP3_CORPUS)/manifest.txt

$(MP3_MANIFEST): tests/host/audio/mp3_corpus.py tests/host/audio/mp3_ref.c \
                 tests/host/audio/flac_corpus.py
	@mkdir -p $(MP3_CORPUS)
	python3 tests/host/audio/mp3_corpus.py $(MP3_CORPUS) $(MP3_LAME) $(MP3_FFMPEG)

# The AAC corpus is also the oracle: aac_corpus.py downloads Rockbox's
# libfaad and lib/mdct at the pinned commit (SHA-256 per file), builds them as
# a host decoder, and every reference PCM is that binary's output. The first
# run needs network for the pinned upstream files; after that the tree in
# build/audio/aac_corpus/ref/ is verified and reused.
AAC_FFMPEG ?= $(MP3_FFMPEG)
AAC_CORPUS := $(AUDIO_BUILD)/aac_corpus
AAC_MANIFEST := $(AAC_CORPUS)/manifest.txt

$(AAC_MANIFEST): tests/host/audio/aac_corpus.py tests/host/audio/aac_ref.c \
                 tests/host/audio/flac_corpus.py
	@mkdir -p $(AAC_CORPUS)
	python3 tests/host/audio/aac_corpus.py $(AAC_CORPUS) $(AFCONVERT) $(AAC_FFMPEG)

audio-test: $(AUDIO_TESTS_BIN) $(AUDIO_MANIFEST) $(ALAC_MANIFEST) \
            $(WAV_MANIFEST) $(AIFF_MANIFEST) $(MP3_MANIFEST) $(AAC_MANIFEST)
	@set -e; for binary in $(AUDIO_TESTS_BIN); do ./$$binary; done

$(AUDIO_BUILD)/%: $(AUDIO_TESTS)/%.c $(AUDIO_SRC) $(AUDIO_HEADS) \
                   $(AAC_INTERNAL_HEADS) tests/host/den_test.h \
                   $(AUDIO_TESTS)/den_audio_drive.h
	@mkdir -p $(AUDIO_BUILD)
	$(CC) $(AUDIO_HOST_CFLAGS) $(AUDIO_HOST_INCLUDES) $(filter %.c,$^) -o $@

# --- the voluntary sanitizer build (not a gate) ---------------------------
# UndefinedBehaviourSanitizer names the line and AddressSanitizer catches the
# out-of-bounds access; together they cover the two classes the carried
# decoders are most exposed to. Two flags are deliberate and must not be
# copied into a shipping build:
#
#   no -fwrapv          clang disables the shift-base check under -fwrapv,
#                       which would hide exactly the signed left shifts this
#                       target exists to find. The shipped flags keep -fwrapv
#                       (§13.8): signed wrap is defined there, so it is not a
#                       finding here.
#   -fno-sanitize=signed-integer-overflow
#                       the same intent from the other side: intentional
#                       fixed-point wrap is not reported, while shifts, bounds
#                       and the rest of `undefined` stay live.
#
# -fno-sanitize-recover makes the first report fail the run instead of
# printing a report and carrying on with a poisoned value.
AUDIO_UBSAN_BUILD  := build/audio-ubsan
AUDIO_UBSAN_CFLAGS := -std=c99 -O1 -g -Wall -Wextra -Werror -Wconversion \
                      -Wshadow -Wundef -Wpointer-arith -Wno-unused-function \
                      -fno-strict-aliasing -fno-sanitize=signed-integer-overflow \
                      -fsanitize=undefined,address -fno-sanitize-recover=all \
                      -fno-omit-frame-pointer
AUDIO_UBSAN_BIN := $(patsubst $(AUDIO_TESTS)/%.c,$(AUDIO_UBSAN_BUILD)/%,$(AUDIO_TESTS_C))

audio-ubsan: $(AUDIO_UBSAN_BIN) $(AUDIO_MANIFEST) $(ALAC_MANIFEST) \
             $(WAV_MANIFEST) $(AIFF_MANIFEST) $(MP3_MANIFEST) $(AAC_MANIFEST)
	@set -e; for binary in $(AUDIO_UBSAN_BIN); do \
	  UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	  ASAN_OPTIONS=detect_leaks=0 ./$$binary; \
	done

$(AUDIO_UBSAN_BUILD)/%: $(AUDIO_TESTS)/%.c $(AUDIO_SRC) $(AUDIO_HEADS) \
                        $(AAC_INTERNAL_HEADS) tests/host/den_test.h \
                        $(AUDIO_TESTS)/den_audio_drive.h
	@mkdir -p $(AUDIO_UBSAN_BUILD)
	$(CC) $(AUDIO_UBSAN_CFLAGS) $(AUDIO_HOST_INCLUDES) $(filter %.c,$^) -o $@

# --- the pinned compiler (§13.11), and the helpers it must not carry ------
# -nostdinc is part of §13.8's fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h is the pinned compiler's and no
# libc of any kind is on the include path.
AUDIO_TOOLCHAIN ?= $(HOME)/.rockbox-toolchain/bin
AUDIO_CROSS     := $(AUDIO_TOOLCHAIN)/arm-elf-eabi-
AUDIO_CC        := $(AUDIO_CROSS)gcc
AUDIO_NM        := $(AUDIO_CROSS)nm
AUDIO_SIZE      := $(AUDIO_CROSS)size
AUDIO_OBJCOPY   := $(AUDIO_CROSS)objcopy
AUDIO_PINNED    := 9.5.0

AUDIO_GCC_INCLUDE := $(shell $(AUDIO_CC) -print-file-name=include)

AUDIO_ARCH := -mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft

AUDIO_DEVICE_CFLAGS := -std=c99 -O2 -ffreestanding -fno-builtin -nostdinc \
                       -isystem $(AUDIO_GCC_INCLUDE) \
                       -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef \
                       -Wpointer-arith \
                       -ffunction-sections -fdata-sections -fno-common \
                       -fno-stack-protector -fno-unwind-tables \
                       -fno-asynchronous-unwind-tables \
                       -fwrapv -fno-strict-aliasing \
                       $(AUDIO_ARCH) -I$(AUDIO_DIR) -I$(AUDIO_DECODERS)

AUDIO_OBJS := $(patsubst %,$(AUDIO_BUILD)/obj/%.o,$(AUDIO_UNITS))

# The helpers that must not appear in an audio object.
#
#   f*, d*, sf, df   floating point of any width, and its conversions. §11.4 and
#                    §13.9's "no soft-float helpers in the map" are the same
#                    rule seen from two directions.
#   idiv, ldiv, uidiv, uldiv, and the mod pairs
#                    a divide. §1.2: this core has no divide instruction, so
#                    each one is a library call inside the sample loop.
#
# __aeabi_lmul is allowed on purpose even though nothing needs it today. It is
# not a floating-point helper and not a divide: it is what a 64-bit multiply
# becomes if the compiler declines to inline it. What the pinned compiler does
# today, measured on this branch: den_audio_fixed.o is 812 bytes of .text,
# den_audio_ring.o 376 and den_audio_eq.o 3,490. fixed and ring carry no
# undefined symbol; the equaliser's only two are den_audio_round_shift32 and
# den_audio_round_shift64, both in fixed.o. The 64-bit products are SMULL,
# because ARMv5TE has a 32x32->64 multiply — so §11.4's "64-bit accumulation"
# is free on this core and it is the divide that is not.

# One line, because make passes it to grep -E verbatim and a backslash-newline
# inside a pattern is a pattern nobody can read.
AUDIO_FORBIDDEN := __aeabi_(f|d|sf|df|i2f|ui2f|l2f|l2d|f2iz|f2lz|f2d|d2f)|__aeabi_(idiv|uidiv|ldiv|uldiv|idivmod|uidivmod|ldivmod|uldivmod|imod|umod)|__float|__fix|__addsf3|__subsf3|__mulsf3|__divsf3|__adddf3|__subdf3|__muldf3|__divdf3

audio-checks: $(AUDIO_OBJS)
	@echo "audio: the MP3 object exports only its four verbs"
	@test "$$($(AUDIO_NM) -g --defined-only $(AUDIO_BUILD)/obj/den_mp3.o | \
	        awk '{print $$3}' | sort | tr '\n' ' ')" = \
	      "den_mp3_feed den_mp3_finish den_mp3_init den_mp3_pull " || \
	  { echo "audio: den_mp3.o exports something that is not its contract:"; \
	    $(AUDIO_NM) -g --defined-only $(AUDIO_BUILD)/obj/den_mp3.o; exit 1; }
	@echo "audio: the m4a walk exports only its four verbs"
	@test "$$($(AUDIO_NM) -g --defined-only $(AUDIO_BUILD)/obj/den_m4a.o | \
	        awk '{print $$3}' | sort | tr '\n' ' ')" = \
	      "den_m4a_feed den_m4a_finish den_m4a_init den_m4a_probe " || \
	  { echo "audio: den_m4a.o exports something that is not its contract:"; \
	    $(AUDIO_NM) -g --defined-only $(AUDIO_BUILD)/obj/den_m4a.o; exit 1; }
	@echo "audio: the AAC decoder exports only its four verbs"
	@test "$$($(AUDIO_NM) -g --defined-only $(AUDIO_BUILD)/obj/den_aac.o | \
	        awk '{print $$3}' | sort | tr '\n' ' ')" = \
	      "den_aac_feed den_aac_finish den_aac_init den_aac_pull " || \
	  { echo "audio: den_aac.o exports something that is not its contract:"; \
	    $(AUDIO_NM) -g --defined-only $(AUDIO_BUILD)/obj/den_aac.o; exit 1; }
	@echo "audio: pinned compiler identity"
	@$(AUDIO_CC) --version | sed -n 1p | grep -q '$(AUDIO_PINNED)' || \
	  { echo "audio: compiler is not pinned $(AUDIO_PINNED) (§13.11)"; exit 1; }
	@echo "audio: symbols that must not be in an audio object"
	@set -e; for object in $(AUDIO_OBJS); do \
	  if $(AUDIO_NM) -u "$$object" | grep -Eq '$(AUDIO_FORBIDDEN)'; then \
	    echo "audio: $$object carries a floating-point or divide helper:"; \
	    $(AUDIO_NM) -u "$$object" | grep -E '$(AUDIO_FORBIDDEN)'; \
	    exit 1; \
	  fi; \
	  echo "  ok $$(basename $$object)"; \
	done

$(AUDIO_BUILD)/obj/%.o: $(AUDIO_DIR)/%.c $(AUDIO_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@

# The decoder lives in the formats tree, not beside the services, so its
# object gets an explicit rule of its own; the flags are the same §13.8 set.
$(AUDIO_BUILD)/obj/den_flac.o: $(AUDIO_DECODERS)/den_flac.c $(AUDIO_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@

$(AUDIO_BUILD)/obj/den_alac.o: $(AUDIO_DECODERS)/den_alac.c $(AUDIO_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@

$(AUDIO_BUILD)/obj/den_m4a.o: $(AUDIO_DECODERS)/den_m4a.c $(AUDIO_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@

$(AUDIO_BUILD)/obj/den_wav.o: $(AUDIO_DECODERS)/den_wav.c $(AUDIO_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@

$(AUDIO_BUILD)/obj/den_aiff.o: $(AUDIO_DECODERS)/den_aiff.c $(AUDIO_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@

$(AUDIO_BUILD)/obj/den_mp3.o: $(AUDIO_DECODERS)/den_mp3.c $(AUDIO_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@

# The carried FAAD lives in one translation unit. objcopy makes every
# upstream symbol local, so the object exports the four verbs and nothing
# else; the host build still sees the same code, and the oracle proves it.
$(AUDIO_BUILD)/obj/den_aac.o: $(AUDIO_DECODERS)/den_aac.c $(AUDIO_HEADS) $(AAC_INTERNAL_HEADS)
	@mkdir -p $(AUDIO_BUILD)/obj
	$(AUDIO_CC) $(AUDIO_DEVICE_CFLAGS) -c $< -o $@
	$(AUDIO_OBJCOPY) --keep-global-symbol=den_aac_init \
	  --keep-global-symbol=den_aac_feed --keep-global-symbol=den_aac_finish \
	  --keep-global-symbol=den_aac_pull $@

audio-size: $(AUDIO_OBJS)
	$(AUDIO_SIZE) $(AUDIO_OBJS)

audio-clean:
	rm -rf $(AUDIO_BUILD)
