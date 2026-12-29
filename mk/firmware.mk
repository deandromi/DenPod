# SPDX-License-Identifier: GPL-2.0-or-later
# mk/firmware.mk — the firmware lane's fragment for the root Makefile.
#
# AGENTS.md §3.1.1: the root Makefile includes mk/*.mk, each lane owns
# mk/<lane>.mk, and a fragment contributes to the root aggregate or the root
# never runs this lane's work. This one contributes all three.
#
# It is complete on its own, which is how a lane works before the root build is
# ready for it:
#
#     make -f mk/firmware.mk firmware-test      the host suite
#     make -f mk/firmware.mk firmware-checks    the pinned compiler and the build rules
#     make -f mk/firmware.mk firmware-size      what the objects cost
#
# Two wheels turn here because they catch different mistakes, exactly as in
# mk/audio.mk:
#
#   clang, host          the order, the gaps and the loop, against the fake HAL.
#   the pinned compiler  §13.11. A host build with clang has not compiled the
#                        code until the pinned one has. `firmware-checks`
#                        compiles all four units for arm926ej-s and refuses an
#                        object that carries a floating-point or divide helper;
#                        `firmware-image` links the same modules with firmware.ld
#                        and refuses an ELF with any undefined symbol or any
#                        float/divide helper in its map.

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The device flags, the pin and the forbidden-helper pattern are the build's,
# not this lane's: they are defined once in the root Makefile, and this fragment
# composes its command line from them. The block below reads the root in
# constitution-only mode — variables and the pin macro, no aggregate targets and
# no second copy — so `make -f mk/firmware.mk firmware-checks` still works
# alone, which §3.1.1 requires while a root target is being repaired.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard, and .DEFAULT_GOAL is set after it,
# because the root's stamp rule would otherwise be the goal. DEN_ROOT is the
# root's marker: testing it and not DEN_PIN keeps a command-line DEN_PIN= from
# looking like the root's presence.
FW_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(FW_ROOT)/Makefile
.DEFAULT_GOAL := firmware
endif

FW_DIR   := firmware
FW_TESTS := tests/host/firmware
FW_BUILD := build/firmware

# The release key, mirroring bootloader/Makefile: DEN_KEY_DIR holds the
# den_boot_key.c/.h pair a device build compiles in (default the
# development key in shared/services/state/). A different directory's
# header is force-included in device objects only, so the id and the
# public bytes are that directory's; host objects never see it.
DEN_KEY_DIR ?= $(FW_ROOT)/shared/services/state
FW_KEY_INCLUDE := $(if $(filter-out $(FW_ROOT)/shared/services/state,$(DEN_KEY_DIR)),-I$(DEN_KEY_DIR))
FW_KEY_FORCE := $(if $(filter-out $(FW_ROOT)/shared/services/state,$(DEN_KEY_DIR)),-include $(DEN_KEY_DIR)/den_boot_key.h)

# Explicit lists, not wildcards: a build that silently picks up a new file is a
# build that changes when somebody saves a draft. The files under shared/ and
# tests/host/fake/ are named one by one for a second reason — this list is the
# firmware's dependency on other lanes, and it should be readable as one.
FW_SRC        := $(FW_DIR)/den_app.c \
                 $(FW_DIR)/den_app_input.c $(FW_DIR)/den_app_power.c \
                 $(FW_DIR)/den_app_settings.c $(FW_DIR)/den_app_import.c \
                 $(FW_DIR)/den_app_games_state.c $(FW_DIR)/den_app_memory_deck.c \
                 $(FW_DIR)/den_gaps.c \
                 $(FW_DIR)/den_prefs.c $(FW_DIR)/den_prefs_settings.c \
                 $(FW_DIR)/den_prefs_queue.c $(FW_DIR)/den_prefs_records.c \
                 $(FW_DIR)/den_prefs_import.c $(FW_DIR)/den_prefs_otg.c \
                 $(FW_DIR)/den_usb_bridge.c \
                 $(FW_DIR)/den_storage.c \
                 $(FW_DIR)/den_library_bridge.c \
                 $(FW_DIR)/den_library_sidecar.c $(FW_DIR)/den_library_lyrics.c \
                 $(FW_DIR)/den_library_spoken.c $(FW_DIR)/den_library_playlists.c \
                 $(FW_DIR)/den_library_windows.c $(FW_DIR)/den_library_duration.c \
                 $(FW_DIR)/den_library_service.c $(FW_DIR)/den_library_paths.c \
                 $(FW_DIR)/den_playback_bridge.c \
                 $(FW_DIR)/den_playback_util.c $(FW_DIR)/den_playback_queue.c \
                 $(FW_DIR)/den_playback_run.c $(FW_DIR)/den_playback_listening.c \
                 $(FW_DIR)/den_playback_quiz.c $(FW_DIR)/den_playback_audio.c \
                 $(FW_DIR)/den_playback_nowplaying.c $(FW_DIR)/den_playback_prefetch.c \
                 $(FW_DIR)/den_playback_stream.c $(FW_DIR)/den_playback_track.c \
                 $(FW_DIR)/den_promote.c \
                 $(FW_DIR)/den_update.c
FW_DEVICE_SRC := $(FW_DIR)/main.c $(FW_DIR)/den_runtime.c $(FW_SRC)
FW_HEADS      := $(wildcard $(FW_DIR)/*.h)
FW_UNITS      := main den_runtime \
                 den_app den_app_input den_app_power den_app_settings \
                 den_app_import den_app_games_state den_app_memory_deck \
                 den_gaps \
                 den_prefs den_prefs_settings den_prefs_queue \
                 den_prefs_records den_prefs_import den_prefs_otg \
                 den_usb_bridge den_storage \
                 den_library_bridge den_library_sidecar den_library_lyrics \
                 den_library_spoken den_library_playlists den_library_windows \
                 den_library_duration den_library_service den_library_paths \
                 den_playback_bridge den_playback_util den_playback_queue \
                 den_playback_run den_playback_listening den_playback_quiz \
                 den_playback_audio den_playback_nowplaying den_playback_prefetch \
                 den_playback_stream den_playback_track \
                 den_promote den_update

# The USB mass-storage bridge's dependencies, named as this lane's dependency
# list and readable as one (§3.1): the OTG controller and the 6G ATA block are
# the HAL's, the ATA protocol, block arithmetic and the Bulk-Only Transport are
# the storage service's. The bridge is the only firmware file that knows them
# all; nothing under shared/ includes it (§12.2's arrow).
FW_STORAGE_SRC := shared/hal/den_usb.c shared/hal/den_ata_6g.c \
                  shared/services/storage/den_ata.c \
                  shared/services/storage/den_block.c \
                  shared/services/storage/den_disk.c \
                  shared/services/storage/den_msc.c \
                  shared/services/state/den_crc32c.c \
                  shared/services/state/den_state_log.c \
                  shared/services/state/den_records.c \
                  shared/services/state/den_bootstate.c \
                  shared/services/state/den_boot_info.c \
                  shared/services/state/den_sha256.c \
                  shared/services/state/den_ed25519.c \
                  shared/services/state/den_boot_key.c

# The UI lane's modules, named here because this fragment must stand alone: the
# root Makefile includes mk/*.mk in sorted order, so mk/ui.mk is read *after*
# this file and $(UI_SRC) is not defined when these lists are built. The list is
# mk/ui.mk's, one entry per screen plus the surface, the type, the lists, the
# room and the router — the image wants all of them, because the router
# dispatches to every screen §4.3 names. A module added there is added here in
# the same merge (§3.1: this is this lane's dependency list, readable as one).
FW_UI_SRC := shared/ui/den_ui_frame.c shared/ui/den_ui_battery.c \
             shared/ui/den_ui_type.c \
             shared/ui/den_ui_list.c shared/ui/den_ui_room.c \
             shared/ui/den_ui_root.c shared/ui/den_ui_albums.c \
             shared/ui/den_ui_album_info.c shared/ui/den_ui_now_playing.c \
             shared/ui/den_ui_art.c shared/ui/den_ui_turntable.c \
             shared/ui/den_ui_listening.c \
             shared/ui/den_ui_artists.c shared/ui/den_ui_artist_detail.c \
             shared/ui/den_ui_playlists.c shared/ui/den_ui_playlist_detail.c \
             shared/ui/den_ui_podcasts.c shared/ui/den_ui_podcast_detail.c \
             shared/ui/den_ui_audiobooks.c shared/ui/den_ui_audiobook_detail.c \
             shared/ui/den_ui_settings.c \
             shared/ui/den_ui_equalizer.c shared/ui/den_ui_charging.c \
             shared/ui/den_ui_sync.c shared/ui/den_ui_error.c \
             shared/ui/den_ui_games.c shared/ui/den_ui_game2048.c \
             shared/ui/den_ui_sudoku.c shared/ui/den_ui_chess.c shared/ui/den_ui_music_game.c \
             shared/ui/den_ui_solitaire.c shared/ui/den_ui_minesweeper.c shared/ui/den_ui_othello.c \
             shared/ui/den_ui_snake.c shared/ui/den_ui_connect4.c \
             shared/ui/den_ui_tetris.c shared/ui/den_ui_memory.c \
             shared/ui/den_ui_router.c \
             shared/ui/den_ui_router_stack.c shared/ui/den_ui_router_settings.c \
             shared/ui/den_ui_router_library.c shared/ui/den_ui_extras.c \
             shared/ui/den_ui_game_rounds.c shared/ui/den_ui_game_extra.c \
             shared/ui/den_ui_motion.c \
             shared/ui/den_ui_transitions.c

# The input service and the wheel it owns. den_wheel.c is the HAL under it;
# den_input.c is §6.2's curve and §6.4's edges, and it is the only poller of the
# wheel (§1.2).
FW_INPUT_SRC := shared/services/input/den_input.c shared/hal/den_wheel.c

# The library's lower layers, named as this lane's dependency list and readable
# as one: §9.9's HFS+ reader (volume, catalog, extents, B-tree, Unicode), the
# index and its page cache, and layer 5's library. den_library_bridge.c composes
# them; nothing above the firmware sees the joins.
FW_LIBRARY_SRC := shared/formats/hfsplus/den_hfs_volume.c \
                  shared/formats/hfsplus/den_hfs_catalog.c \
                  shared/formats/hfsplus/den_hfs_btree.c \
                  shared/formats/hfsplus/den_hfs_extents.c \
                  shared/formats/hfsplus/den_hfs_filesystem.c \
                  shared/formats/hfsplus/den_hfs_unicode.c \
                  shared/formats/hfsplus/den_hfs_unicode_data.c \
                  shared/formats/index/den_index.c \
                  shared/formats/index/den_index_cache.c \
                  shared/model/den_model_library.c \
                  shared/model/den_model_queue.c \
                  shared/model/den_model_playback.c

# The audio path's modules: the ring and equaliser, the PCM stage and the six
# decoders. mk/audio.mk owns their own suites and the flag set they are compiled
# with there; this list is the firmware's dependency, one entry per module the
# playback bridge calls.
FW_AUDIO_SRC := shared/services/audio/den_audio_fixed.c \
                shared/services/audio/den_audio_ring.c \
                shared/services/audio/den_audio_eq.c \
                shared/services/audio/den_audio_rg.c \
                shared/services/audio/den_audio_speed.c \
                shared/formats/decoders/den_pcm.c \
                shared/formats/decoders/den_flac.c \
                shared/formats/decoders/den_alac.c \
                shared/formats/decoders/den_m4a.c \
                shared/formats/decoders/m4a/den_m4a_atom.c \
                shared/formats/decoders/den_wav.c \
                shared/formats/decoders/den_aiff.c \
                shared/formats/decoders/den_mp3.c \
                shared/formats/decoders/den_aac.c

# The atlas (§5.8, den_ui_type.h): a build artifact and never a committed file.
# It defines the five den_ui_font objects den_ui_type.c reads, so it is compiled
# into both the suite and the image — and it is generated by the ui lane's own
# tool, invoked through that lane's fragment rather than reimplemented here
# (§3.1.2: one generator).
#
# It is not named as a make prerequisite, and the reason is a build fact rather
# than a preference: mk/ui.mk already owns a rule for that path, so a second rule
# here is make's "overriding recipe" warning and a silent choice between two
# generators. Instead a guard target — one that creates nothing, so make remakes
# it on every run — asks the ui lane's fragment for the file when it is missing,
# and everything that compiles the atlas does so order-only after the guard: a
# missing atlas is generated, and an atlas that is already there costs one test.
FW_ATLAS := build/ui/gen/den_ui_atlas.c
FW_ATLAS_GUARD := $(FW_BUILD)/atlas.guard
FW_ATLAS_OBJ := $(FW_BUILD)/atlas/den_ui_atlas.o

$(FW_ATLAS_GUARD):
	@mkdir -p $(dir $(FW_ATLAS))
	@$(MAKE) --no-print-directory -f mk/ui.mk atlas



FW_TESTS_C   := $(FW_TESTS)/test_app.c $(FW_TESTS)/test_prefs.c \
                $(FW_TESTS)/test_usb_bridge.c \
                $(FW_TESTS)/test_library_bridge.c \
                $(FW_TESTS)/test_playback_bridge.c \
                $(FW_TESTS)/test_audio_output.c \
                $(FW_TESTS)/test_battery.c \
                $(FW_TESTS)/test_settings.c \
                $(FW_TESTS)/test_spoken.c \
                $(FW_TESTS)/test_promote.c \
                $(FW_TESTS)/test_storage_mbr.c \
                $(FW_TESTS)/test_player_interactions.c \
                $(FW_TESTS)/test_full_screen_pass.c \
                $(FW_TESTS)/test_update.c
FW_TESTS_BIN := $(patsubst $(FW_TESTS)/%.c,$(FW_BUILD)/%,$(FW_TESTS_C))

# The clock case runs in its own binary. It links den_timer.c and the timer's
# register model, while test_app links the panel model (den_hw_host.c); one
# binary may not carry two definitions of the den_hw.h seam (§12.17).
FW_CLOCK_TEST_C   := $(FW_TESTS)/test_clock.c
FW_CLOCK_TEST_BIN := $(FW_BUILD)/test_clock
FW_CLOCK_SRC      := shared/core/den_startup.c shared/core/den_time.c \
                     shared/hal/den_timer.c shared/hal/den_clock.c \
                     tests/host/hal/den_fake_timer.c \
                     tests/host/fake/den_fake_clock.c

# The host simulator library that DenPod.app dlopens to drive the real C
# firmware over the fake HAL. Host-only (clang), so macOS 26 companion builds
# can build it with zero dependency on the pinned ARM cross-compiler.
FW_SIM_SRC      := $(FW_TESTS)/den_host_sim.c
FW_SIM_HEAD     := $(FW_TESTS)/den_host_sim.h
FW_SIM_DYLIB    := $(FW_BUILD)/libdenpod_sim.dylib
FW_SIM_TEST_C   := $(FW_TESTS)/test_host_sim.c
FW_SIM_TEST_BIN := $(FW_BUILD)/test_host_sim

# What the suite links: the program's own sources, the modules it calls, and the
# models that answer the register seam. den_hw_device.c is deliberately absent —
# it is the device body of den_hw.h, and the host links den_hw_host.c instead
# (one header, two bodies, §12.17).
FW_CORE_SRC    := shared/core/den_sched.c shared/core/den_startup.c \
                  shared/core/den_watchdog.c shared/core/den_time.c
FW_HAL_SRC     := shared/hal/den_lcd.c shared/hal/den_i2c.c \
                  shared/hal/den_clock.c shared/hal/den_pmu.c \
                  shared/hal/den_backlight.c shared/hal/den_codec.c \
                  shared/hal/den_i2s.c
FW_BOARD_SRC   := shared/board/6g/den_board_6g.c
FW_DISPLAY_SRC := shared/services/display/den_fb.c \
                  shared/services/display/den_pattern.c \
                  shared/services/display/den_bringup.c
FW_FAKE_SRC    := tests/host/fake/den_fake_panel.c tests/host/fake/den_fake_clock.c \
                  tests/host/fake/den_fake_i2c.c tests/host/fake/den_hw_host.c \
                  tests/host/fake/den_fake_hw.c \
                  tests/host/fake/den_fake_time.c tests/host/fake/den_fake_wheel.c

# The suite links the UI lane's modules and the generated atlas for the same
# reason it links the display service's: the firmware's own draw goes through
# den_ui_router, so a suite that stubbed the screens would be proving a copy of
# the product (§3.1.2). It links the storage stack for the same reason: the USB
# bridge suite drives den_msc and den_ata through the firmware's own adapter.
FW_SUITE_SRC := $(FW_SRC) $(FW_CORE_SRC) $(FW_HAL_SRC) $(FW_BOARD_SRC) \
                $(FW_DISPLAY_SRC) $(FW_INPUT_SRC) $(FW_UI_SRC) $(FW_FAKE_SRC) \
                $(FW_STORAGE_SRC) $(FW_LIBRARY_SRC) $(FW_AUDIO_SRC) \
                tests/host/storage/index_fixture.c

# Header dependencies of the suite, by directory: a wildcard over another lane's
# headers is a rebuild when that lane saves, which is the safe direction; it is
# not a source and cannot add code to this build.
FW_SUITE_HEADS := $(wildcard shared/core/*.h shared/hal/*.h \
                             shared/board/6g/*.h shared/services/display/*.h \
                             shared/services/input/*.h \
                             shared/services/storage/*.h \
                             shared/services/state/*.h shared/ui/*.h \
                             shared/formats/hfsplus/*.h \
                             shared/formats/index/*.h shared/model/*.h \
                             shared/services/audio/*.h \
                             shared/formats/decoders/*.h \
                             shared/formats/decoders/m4a/*.h \
                             shared/formats/decoders/aac/*.h)

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += firmware-all
CHECK_TARGETS += firmware-checks
TEST_TARGETS  += firmware-test

.PHONY: firmware-all firmware firmware-test firmware-checks firmware-selftest \
        firmware-image firmware-sim firmware-size firmware-measure firmware-clean \
        firmware-check-key

firmware-all: firmware-checks firmware-test firmware-image

firmware: firmware-all

# --- the host suite -------------------------------------------------------
# The warning set is the root's $(DEN_WARN), not a second copy of §13.8's list:
# the suite and the device build disagreeing about which warning stops a build
# is how a suite stays green over a module the pinned compiler refuses.
# -Wno-unused-function is the one exemption, for tests/host/den_test.h, whose
# static string helper is unused by a suite that never compares a string. The
# same exemption mk/audio.mk and mk/boot.mk carry, with the same reason: it
# applies to the suite's translation unit and not to the modules.
FW_GIT_HASH := $(shell git rev-parse --short=7 HEAD 2>/dev/null || echo dev)

FW_HOST_CFLAGS := -std=c99 -O2 -g $(DEN_WARN) \
                  -Wno-unused-function \
                  -DDEN_BUILD_HASH=\"dev\" \
                  -fwrapv -fno-strict-aliasing
FW_HOST_INCLUDES := -Itests/host -Itests/host/fake -Itests/host/storage -I$(FW_DIR) \
                    -Ishared/core -Ishared/hal -Ishared/board/6g \
                    -Ishared/services/display -Ishared/services/input \
                    -Ishared/services/storage -Ishared/services/state \
                    -Ishared/ui -Ishared/formats/hfsplus \
                    -Ishared/formats/index -Ishared/model \
                    -Ishared/services/audio -Ishared/formats/decoders

firmware-test: $(FW_TESTS_BIN) $(FW_CLOCK_TEST_BIN) $(FW_SIM_TEST_BIN)
	@set -e; for binary in $(FW_TESTS_BIN) $(FW_CLOCK_TEST_BIN) $(FW_SIM_TEST_BIN); do ./$$binary; done

firmware-sim: $(FW_SIM_DYLIB)

# --- the scale measurement -------------------------------------------------
# §3.9 question 1: what 200,000 tracks cost. It is slow on purpose (a 200,000-
# record fixture is built and opened), so it is its own target and never part
# of firmware-test, which keeps the 5,000-track guard in test_library_bridge.c
# instead. The generic $(FW_BUILD)/% rule builds it from the suite's sources.
FW_MEASURE_BIN := $(FW_BUILD)/measure_library_scale

firmware-measure: $(FW_MEASURE_BIN)
	./$(FW_MEASURE_BIN)

$(FW_SIM_DYLIB): $(FW_SIM_SRC) $(FW_SIM_HEAD) $(FW_SUITE_SRC) $(FW_HEADS) \
                 $(FW_SUITE_HEADS) $(wildcard $(FW_ATLAS)) | $(FW_ATLAS_GUARD)
	@mkdir -p $(FW_BUILD)
	$(CC) $(FW_HOST_CFLAGS) $(FW_HOST_INCLUDES) -I$(FW_TESTS) -fPIC \
	  -dynamiclib -install_name @rpath/libdenpod_sim.dylib \
	  $(FW_SIM_SRC) $(FW_SUITE_SRC) $(FW_ATLAS) -lpthread -o $@

$(FW_SIM_TEST_BIN): $(FW_SIM_TEST_C) $(FW_SIM_SRC) $(FW_SIM_HEAD) \
                    $(FW_SUITE_SRC) $(FW_HEADS) $(FW_SUITE_HEADS) \
                    tests/host/den_test.h $(wildcard $(FW_ATLAS)) | $(FW_ATLAS_GUARD)
	@mkdir -p $(FW_BUILD)
	$(CC) $(FW_HOST_CFLAGS) $(FW_HOST_INCLUDES) -I$(FW_TESTS) \
	  $(FW_SIM_TEST_C) $(FW_SIM_SRC) $(FW_SUITE_SRC) $(FW_ATLAS) \
	  -lpthread -o $@

$(FW_BUILD)/%: $(FW_TESTS)/%.c $(FW_SUITE_SRC) $(FW_HEADS) $(FW_SUITE_HEADS) \
               tests/host/den_test.h $(wildcard $(FW_ATLAS)) | $(FW_ATLAS_GUARD)
	@mkdir -p $(FW_BUILD)
	$(CC) $(FW_HOST_CFLAGS) $(FW_HOST_INCLUDES) $< $(FW_SUITE_SRC) \
	  $(FW_ATLAS) -o $@

# -DDEN_TIMER_HOST is the module's host body (shared/hal/den_timer.c): its
# register access goes through den_hw.h instead of the device's direct
# volatile, because a Mac cannot dereference 0x3c7000b4. The device build keeps
# the direct access, so the boot image's dependencies do not change for a test.
$(FW_CLOCK_TEST_BIN): $(FW_CLOCK_TEST_C) $(FW_CLOCK_SRC) $(FW_SUITE_HEADS) \
                      tests/host/den_test.h tests/host/hal/den_fake_timer.h
	@mkdir -p $(FW_BUILD)
	$(CC) $(FW_HOST_CFLAGS) $(FW_HOST_INCLUDES) -DDEN_TIMER_HOST \
	  -Itests/host/hal $< $(FW_CLOCK_SRC) -o $@

# --- the pinned compiler (§13.11) -----------------------------------------
# Nothing here restates the pin. $(DEN_CC) is the root's compiler, $(DEN_PIN)
# its version, $(DEN_ARCH) its flags and $(DEN_WARN)/$(DEN_CODEGEN) its fixed
# sets, so this lane's objects and the image den_repro.py builds twice cannot be
# pinned to two different compilers. FW_CC and FW_NM stay named for this file's
# recipes; they are mappings onto the root's values, not copies of them.
#
# -nostdinc is part of §13.8's fixed set, so the compiler's own freestanding
# headers are added back explicitly: stdint.h and stddef.h are the pinned
# compiler's and no libc of any kind is on the include path.
FW_CC   := $(DEN_CC)
FW_NM   := $(DEN_TOOLCHAIN)/arm-elf-eabi-nm
FW_SIZE := $(DEN_TOOLCHAIN)/arm-elf-eabi-size

FW_GCC_INCLUDE = $(if $(wildcard $(FW_CC)),$(shell $(FW_CC) -print-file-name=include),)

FW_DEVICE_CFLAGS := $(DEN_CODEGEN) \
                    -fno-tree-loop-distribute-patterns \
                    -DDEN_BUILD_HASH=\"$(FW_GIT_HASH)\" \
                    -isystem $(FW_GCC_INCLUDE) \
                    $(DEN_WARN) \
                    $(DEN_ARCH) \
                    -I$(FW_DIR) -Ishared/core -Ishared/hal \
                    -Ishared/board/6g -Ishared/services/display \
                    -Ishared/services/input -Ishared/services/storage \
                    -Ishared/services/state -Ishared/ui \
                    -Ishared/formats/hfsplus -Ishared/formats/index \
                    -Ishared/model -Ishared/services/audio \
                    -Ishared/formats/decoders \
                    $(FW_KEY_INCLUDE) $(FW_KEY_FORCE)

FW_OBJS := $(patsubst %,$(FW_BUILD)/obj/%.o,$(FW_UNITS))

# The identity is recorded once, in the root's shared stamp, and every object
# depends on it: a developer's local compiler cannot quietly produce objects
# nobody else can reproduce, and it refuses before the first object rather than
# at link time (§13.11). The recipe is den-require-pinned in the root Makefile.
$(FW_BUILD)/obj/%.o: $(FW_DIR)/%.c $(DEN_PIN_STAMP)
	@mkdir -p $(FW_BUILD)/obj
	$(FW_CC) $(FW_DEVICE_CFLAGS) -MMD -MP -c $< -o $@

# The key pair is compiled as one unit from DEN_KEY_DIR (see the bootloader
# Makefile's reason): den_boot_key.o from that directory's .c and .h, and
# den_update.o held to the same header because it reads DEN_BOOT_KEY_ID
# and verifies against den_boot_key_public.
$(FW_BUILD)/device/shared/services/state/den_boot_key.o: $(DEN_KEY_DIR)/den_boot_key.c $(DEN_KEY_DIR)/den_boot_key.h $(DEN_PIN_STAMP)
	@mkdir -p $(dir $@)
	$(FW_CC) $(FW_DEVICE_CFLAGS) -MMD -MP -c $< -o $@

$(FW_BUILD)/obj/den_update.o: $(DEN_KEY_DIR)/den_boot_key.h

# --- the image (§12.6, §12.8, §13.4) --------------------------------------
# The firmware's own units above, plus the device bodies of the modules the
# program calls. They are compiled here rather than borrowed from another lane's
# build output: the object paths mirror their source paths under
# $(FW_BUILD)/device/, so this lane never shares a .o with a lane that compiled
# the same module with different flags — a build that did would be two answers
# to one question (§3.1.2).
#
# The list is the image's dependency on other lanes, readable as one: core's
# order, loop, clock and watchdog; the HAL the panel and power path need, and the
# wheel under the input service; the board; the display service's bring-up; the
# input service; and the whole UI lane including the generated atlas, because the
# router can dispatch to any of §4.3's screens and the image must be able to draw
# the one the person is looking at. den_hw_device.c is the device body of
# den_hw.h (§12.17) and is required here: den_lcd, den_i2c and the board ask for
# the seam, and a device link that answers with the host model would be the wrong
# one of the two bodies. The host suite links den_hw_host.c instead.
#
# The storage stack is here for the bridge: den_usb is the controller,
# den_ata_6g the 6G ATA port, and den_ata, den_block and den_msc the protocol
# and the Bulk-Only Transport above it. They are compiled in this lane's own
# object tree so no .o is shared with a lane that compiled the same module with
# different flags (§3.1.2).
FW_IMAGE_DEVICE_SRC := \
    shared/core/den_sched.c shared/core/den_startup.c \
    shared/core/den_watchdog.c shared/core/den_time.c \
    shared/hal/den_lcd.c shared/hal/den_i2c.c shared/hal/den_clock.c \
    shared/hal/den_pmu.c shared/hal/den_backlight.c shared/hal/den_timer.c \
    shared/hal/den_power.c shared/hal/den_hw_device.c \
    shared/hal/den_codec.c shared/hal/den_i2s.c \
    shared/hal/den_wheel.c \
    shared/board/6g/den_board_6g.c \
    shared/services/display/den_fb.c \
    shared/services/display/den_pattern.c \
    shared/services/display/den_bringup.c \
    shared/services/input/den_input.c \
    $(FW_UI_SRC) \
    $(FW_STORAGE_SRC) \
    $(FW_LIBRARY_SRC) \
    $(FW_AUDIO_SRC)

FW_IMAGE_DEVICE_OBJS := $(patsubst %.c,$(FW_BUILD)/device/%.o,$(FW_IMAGE_DEVICE_SRC)) \
                        $(FW_ATLAS_OBJ)

FW_OBJCOPY := $(DEN_TOOLCHAIN)/arm-elf-eabi-objcopy
FW_LD      := $(FW_DIR)/firmware.ld
FW_ELF     := $(FW_BUILD)/firmware.elf
FW_BIN     := $(FW_BUILD)/firmware.bin

$(FW_BUILD)/device/%.o: %.c $(DEN_PIN_STAMP)
	@mkdir -p $(dir $@)
	$(FW_CC) $(FW_DEVICE_CFLAGS) -MMD -MP -c $< -o $@

# The atlas has no source path of its own to be matched by the pattern above, and
# it is generated, so it gets its rule: one object, compiled from the artifact the
# guard has just ensured, with the same flags as every other device object.
$(FW_ATLAS_OBJ): $(wildcard $(FW_ATLAS)) $(DEN_PIN_STAMP) | $(FW_ATLAS_GUARD)
	@mkdir -p $(dir $@)
	$(FW_CC) $(FW_DEVICE_CFLAGS) -MMD -MP -c $(FW_ATLAS) -o $@

# -nostdlib is the promise, not a flag choice: nothing may be pulled from libc or
# from libgcc. A helper the compiler generated instead of inlining — a divide, a
# soft-float routine, an invented memset — therefore has to surface as an
# unresolved symbol, and the check after the link is what refuses it rather than
# letting it pass because a library happened to answer. --gc-sections keeps the
# one entry reachable from den_start; KEEP(*(.text.entry)) in the script keeps
# the entry itself from being collected.
firmware-image: $(FW_BIN)

$(FW_ELF): $(FW_OBJS) $(FW_IMAGE_DEVICE_OBJS) $(FW_LD) $(DEN_PIN_STAMP) | firmware-check-key
	@mkdir -p $(FW_BUILD)
	$(FW_CC) $(DEN_ARCH) -nostdlib -Wl,--gc-sections \
	  -Wl,-T,$(FW_LD) -Wl,-Map,$(FW_BUILD)/firmware.map \
	  $(FW_OBJS) $(FW_IMAGE_DEVICE_OBJS) -o $@
	@if $(FW_NM) -u $@ | grep -q .; then \
	  echo "firmware: the image has undefined symbols:"; \
	  $(FW_NM) -u $@; exit 1; \
	fi
	@if $(FW_NM) $@ | grep -Eq '$(DEN_FORBIDDEN)'; then \
	  echo "firmware: the image carries a floating-point or divide helper:"; \
	  $(FW_NM) $@ | grep -E '$(DEN_FORBIDDEN)'; exit 1; \
	fi
	@echo "firmware: no undefined symbols, no float or divide helper"

# The flat payload the companion puts in the slot. Its size is what §1.4's
# ceiling and DEN_IMAGE_MAX_BYTES are about, so it is printed with every build
# rather than measured by hand.
$(FW_BIN): $(FW_ELF)
	$(FW_OBJCOPY) -O binary $< $@
	@ls -l $@ | awk '{ print "firmware: " $$5 " bytes, " \
	   (8388608 - $$5) " spare under DEN_IMAGE_MAX_BYTES" }'

# The helpers that must not appear in a firmware object: floating point of any
# width and its conversions (§11.4), a divide and its modulo pairs (§1.2: this
# core has no divide instruction). The pattern is the root's $(DEN_FORBIDDEN),
# not a copy: it is the union of the family this lane used to carry and
# den_check.py's curated set, and the lane's own copy was missing thirty of
# those names — __aeabi_i2d, the ui2d/ul2f conversions, __divsi3's family and
# the neg/cmp helpers — so adopting the root's refuses objects the lane's check
# used to pass. It has to be single-quoted in the recipe: the | is a shell pipe
# before grep ever sees it. __aeabi_lmul is allowed on purpose — it is what a
# 64-bit multiply becomes if the compiler declines to inline it, and it is
# neither a float nor a divide.

# One pattern, written once: §12.10's allocator refusal. It carries no '#' on
# purpose — make would read it as the start of a comment — so the pattern names
# what follows the call. The layer rule of §12.2 is not checked here: it is
# repo-wide, tools/checks owns it, and a lane-local list of module names went
# stale the day every module on it landed.
FW_ALLOC_CALL := \b(malloc|calloc|realloc|free)[[:space:]]*\(

# §10.4's release gate, the bootloader's own check: a release build
# (DEN_RELEASE=1) refuses the development key by its bytes, and the
# selftest proves the gate refuses and accepts before it is trusted.
firmware-check-key:
	@python3 bootloader/check_key.py --root $(DEN_KEY_DIR) $(if $(filter 1,$(DEN_RELEASE)),--release,)
	@python3 bootloader/check_key.py --selftest

firmware-checks: $(FW_OBJS) firmware-selftest firmware-check-key
	@echo "firmware: pinned compiler identity"
	@$(FW_CC) --version | sed -n 1p | grep -q '$(DEN_PIN)' || \
	  { echo "firmware: compiler is not pinned $(DEN_PIN) (§13.11)"; exit 1; }
	@echo "firmware: symbols that must not be in a firmware object"
	@set -e; for object in $(FW_OBJS); do \
	  if $(FW_NM) -u "$$object" | grep -Eq '$(DEN_FORBIDDEN)'; then \
	    echo "firmware: $$object carries a floating-point or divide helper:"; \
	    $(FW_NM) -u "$$object" | grep -E '$(DEN_FORBIDDEN)'; \
	    exit 1; \
	  fi; \
	  echo "  ok $$(basename $$object)"; \
	done
	@echo "check  a header for every .c in this lane, and it includes it"
	@for c in $(FW_DEVICE_SRC); do \
	  h=$${c%.c}.h; \
	  test -f "$$h" || { echo "  FAIL: $$c has no header (§13.14)"; exit 1; }; \
	  grep -q "$$(basename $$h)" "$$c" || \
	    { echo "  FAIL: $$c does not include $$(basename $$h) (§13.14)"; exit 1; }; \
	done
	@echo "check  the clock is the bootloader's, not a second init"
	@if grep -n 'den_timer_init' $(FW_DEVICE_SRC); then \
	  echo "  FAIL: firmware initialises the timer the bootloader started"; \
	  exit 1; \
	fi
	@count=$$(grep -l 'den_timer\.h' $(FW_DEVICE_SRC) | wc -l | tr -d ' '); \
	 test "$$count" = "1" || \
	   { echo "  FAIL: den_timer.h is included by $$count firmware files; only main.c adopts the clock"; \
	     exit 1; }
	@echo "check  no allocator (§12.10)"
	@bad=$$(grep -nE '$(FW_ALLOC_CALL)' $(FW_DEVICE_SRC) $(FW_HEADS) \
	         || true); \
	 test -z "$$bad" || { echo "  FAIL: firmware carries an allocator call:"; \
	                       echo "$$bad"; exit 1; }
	@echo "checks: all passed"

# Each grep above has been shown refusing a fixture it must refuse, which is the
# same standard §13.9's repo-wide checker holds itself to: a check that has only
# ever passed is a comment with a shell around it. The object fixture is a link
# against a helper the lane's own pattern used to allow — __aeabi_i2d is one of
# the thirty names $(DEN_FORBIDDEN) adds, and it is assembled rather than written
# in C so the reference is in the object whether or not a compiler would have
# emitted it.
firmware-selftest: $(DEN_PIN_STAMP)
	@mkdir -p $(FW_BUILD)/selftest
	@printf 'void f(void) { (void)den_timer_init(); }\n' > $(FW_BUILD)/selftest/clock.c
	@grep -q 'den_timer_init' $(FW_BUILD)/selftest/clock.c || \
	  { echo "selftest: the clock check did not refuse a second init"; exit 1; }
	@printf 'void g(void) { void *p = malloc(4u); (void)p; }\n' > $(FW_BUILD)/selftest/heap.c
	@grep -qE '$(FW_ALLOC_CALL)' $(FW_BUILD)/selftest/heap.c || \
	  { echo "selftest: the allocator check did not refuse a malloc"; exit 1; }
	@printf '\t.text\n\t.globl\tden_probe\nden_probe:\n\tbl\t__aeabi_i2d\n\tbx\tlr\n' \
	  > $(FW_BUILD)/selftest/i2d.s
	@$(FW_CC) $(DEN_ARCH) -c $(FW_BUILD)/selftest/i2d.s -o $(FW_BUILD)/selftest/i2d.o
	@$(FW_NM) -u $(FW_BUILD)/selftest/i2d.o | grep -Eq '$(DEN_FORBIDDEN)' || \
	  { echo "selftest: the forbidden-helper check did not refuse __aeabi_i2d"; exit 1; }
	@echo "selftest: every grep check refused its fixture, as required"

firmware-size: $(FW_OBJS)
	$(FW_CC) --version | sed -n 1p
	$(FW_SIZE) $(FW_OBJS)
	@$(FW_SIZE) -t $(FW_OBJS) 2>/dev/null | tail -1

firmware-clean:
	rm -rf $(FW_BUILD)

-include $(shell find $(FW_BUILD)/obj $(FW_BUILD)/device -name '*.d' 2>/dev/null) $(wildcard $(FW_BUILD)/atlas/*.d)
