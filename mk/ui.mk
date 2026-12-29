# SPDX-License-Identifier: GPL-2.0-or-later
# mk/ui.mk — the ui lane's fragment for the root Makefile.
#
# AGENTS.md §3.1.1: the root Makefile includes mk/*.mk, each lane owns
# mk/<lane>.mk, and a fragment contributes to the root aggregate or the root
# never runs this lane's work. This one contributes all three.
#
# It is complete on its own, which is how a lane works before the root build is
# ready for it:
#
#     make -f mk/ui.mk ui-test      the host suite
#     make -f mk/ui.mk ui-checks    the pinned compiler, and the symbols
#     make -f mk/ui.mk ui-render    the two diagnostic sheets, as PNG
#
# Two wheels turn here because they catch different mistakes:
#
#   clang, host          the surface and its clip, over the real den_fb and the
#                        hal lane's fake panel: what a screen may draw, what the
#                        viewport removes, and which rows a fill marks (§12.16).
#   the pinned compiler  §13.11. A host build with clang has not compiled the
#                        code until the pinned one has — den_wheel_bar.c built
#                        clean on clang and was refused by arm-elf-eabi-gcc on
#                        its first division. ui-checks compiles the module for
#                        arm926ej-s and refuses an object that carries a
#                        floating-point or divide helper.
#
# The wrapped line in this fragment is one: a rectangle that leaves the viewport
# is the ordinary case at the edge of a list, and a fill that writes a row it
# clipped is the stale-edge bug §12.16's dirty rows exist to prevent.
#
# The flags are §13.8's set, read from the root rather than restated here.

# --- the build's constitution (§13.8, §13.11) ------------------------------
# The device flags, the pin and the forbidden-helper pattern are the build's,
# not this lane's: they are defined once in the root Makefile, and this fragment
# composes its command lines from them. The block below reads the root in
# constitution-only mode — variables and the pin macro, no aggregate targets and
# no second copy — so `make -f mk/ui.mk ui-checks` still works alone, which
# §3.1.1 requires while a root target is being repaired.
#
# DEN_CONSTITUTION_ONLY is set before the include, so the root cannot re-enter
# this file through its own mk/*.mk wildcard, and .DEFAULT_GOAL is set after it,
# because the root's stamp rule would otherwise be the goal. DEN_ROOT is the
# root's marker: testing it and not DEN_PIN keeps a command-line DEN_PIN= from
# looking like the root's presence.
UI_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(UI_ROOT)/Makefile
.DEFAULT_GOAL := ui
endif

UI_DIR    := shared/ui
UI_TESTS  := tests/host/ui
UI_BUILD  := build/ui

# Explicit lists, not wildcards: a build that silently picks up a new file is a
# build that changes when somebody saves a draft. §12.6 gives shared/ui four
# jobs — layout, text, the room, the screens — and this fragment names the one
# that exists.
UI_SRC   := $(UI_DIR)/den_ui_frame.c $(UI_DIR)/den_ui_battery.c \
            $(UI_DIR)/den_ui_type.c \
            $(UI_DIR)/den_ui_list.c $(UI_DIR)/den_ui_room.c \
            $(UI_DIR)/den_ui_root.c $(UI_DIR)/den_ui_albums.c \
            $(UI_DIR)/den_ui_album_info.c $(UI_DIR)/den_ui_now_playing.c \
             $(UI_DIR)/den_ui_art.c $(UI_DIR)/den_ui_turntable.c \
             $(UI_DIR)/den_ui_listening.c \
            $(UI_DIR)/den_ui_artists.c $(UI_DIR)/den_ui_artist_detail.c \
            $(UI_DIR)/den_ui_playlists.c $(UI_DIR)/den_ui_playlist_detail.c \
            $(UI_DIR)/den_ui_podcasts.c $(UI_DIR)/den_ui_podcast_detail.c \
            $(UI_DIR)/den_ui_audiobooks.c $(UI_DIR)/den_ui_audiobook_detail.c \
            $(UI_DIR)/den_ui_settings.c \
            $(UI_DIR)/den_ui_equalizer.c $(UI_DIR)/den_ui_charging.c \
            $(UI_DIR)/den_ui_sync.c $(UI_DIR)/den_ui_error.c \
            $(UI_DIR)/den_ui_games.c $(UI_DIR)/den_ui_game2048.c \
            $(UI_DIR)/den_ui_sudoku.c $(UI_DIR)/den_ui_chess.c $(UI_DIR)/den_ui_music_game.c \
            $(UI_DIR)/den_ui_solitaire.c $(UI_DIR)/den_ui_minesweeper.c $(UI_DIR)/den_ui_othello.c \
            $(UI_DIR)/den_ui_snake.c $(UI_DIR)/den_ui_connect4.c \
            $(UI_DIR)/den_ui_tetris.c $(UI_DIR)/den_ui_memory.c \
            $(UI_DIR)/den_ui_router_stack.c $(UI_DIR)/den_ui_router_settings.c \
            $(UI_DIR)/den_ui_router_library.c $(UI_DIR)/den_ui_extras.c \
            $(UI_DIR)/den_ui_game_rounds.c $(UI_DIR)/den_ui_game_extra.c \
            $(UI_DIR)/den_ui_motion.c \
            $(UI_DIR)/den_ui_transitions.c $(UI_DIR)/den_ui_router.c
UI_UNITS := den_ui_frame den_ui_battery den_ui_type den_ui_list den_ui_room \
            den_ui_root den_ui_albums den_ui_album_info den_ui_now_playing den_ui_art den_ui_turntable den_ui_listening \
            den_ui_artists den_ui_artist_detail \
            den_ui_playlists den_ui_playlist_detail \
            den_ui_podcasts den_ui_podcast_detail \
            den_ui_audiobooks den_ui_audiobook_detail \
            den_ui_settings den_ui_equalizer \
            den_ui_charging den_ui_sync den_ui_error den_ui_games \
            den_ui_game2048 den_ui_sudoku den_ui_chess den_ui_music_game \
            den_ui_solitaire den_ui_minesweeper den_ui_othello \
            den_ui_snake den_ui_connect4 den_ui_tetris den_ui_memory \
            den_ui_router_stack den_ui_router_settings den_ui_router_library \
            den_ui_extras den_ui_game_rounds den_ui_game_extra den_ui_motion den_ui_transitions den_ui_router
UI_HEADS := $(UI_DIR)/den_ui_frame.h $(UI_DIR)/den_ui_battery.h \
            $(UI_DIR)/den_ui_type.h \
            $(UI_DIR)/den_ui_list.h $(UI_DIR)/den_ui_room.h \
            $(UI_DIR)/den_ui_root.h $(UI_DIR)/den_ui_albums.h \
            $(UI_DIR)/den_ui_album_info.h $(UI_DIR)/den_ui_now_playing.h \
            $(UI_DIR)/den_ui_art.h $(UI_DIR)/den_ui_turntable.h $(UI_DIR)/den_ui_listening.h \
            $(UI_DIR)/den_ui_artists.h $(UI_DIR)/den_ui_artist_detail.h \
            $(UI_DIR)/den_ui_playlists.h $(UI_DIR)/den_ui_playlist_detail.h \
            $(UI_DIR)/den_ui_podcasts.h $(UI_DIR)/den_ui_podcast_detail.h \
            $(UI_DIR)/den_ui_audiobooks.h $(UI_DIR)/den_ui_audiobook_detail.h \
            $(UI_DIR)/den_ui_settings.h \
            $(UI_DIR)/den_ui_equalizer.h $(UI_DIR)/den_ui_charging.h \
            $(UI_DIR)/den_ui_sync.h $(UI_DIR)/den_ui_error.h \
            $(UI_DIR)/den_ui_games.h $(UI_DIR)/den_ui_game2048.h \
            $(UI_DIR)/den_ui_sudoku.h $(UI_DIR)/den_ui_chess.h $(UI_DIR)/den_ui_music_game.h \
            $(UI_DIR)/den_ui_solitaire.h $(UI_DIR)/den_ui_minesweeper.h $(UI_DIR)/den_ui_othello.h \
            $(UI_DIR)/den_ui_snake.h $(UI_DIR)/den_ui_connect4.h \
            $(UI_DIR)/den_ui_tetris.h $(UI_DIR)/den_ui_memory.h \
            $(UI_DIR)/den_ui_router_stack.h $(UI_DIR)/den_ui_router_settings.h \
            $(UI_DIR)/den_ui_router_library.h $(UI_DIR)/den_ui_extras.h \
            $(UI_DIR)/den_ui_game_rounds.h $(UI_DIR)/den_ui_game_extra.h \
            $(UI_DIR)/den_ui_motion.h \
            $(UI_DIR)/den_ui_transitions.h $(UI_DIR)/den_ui_router.h

# The framebuffer and the panel path it flushes through. The suite draws into
# the real den_fb and links the hal lane's fake panel rather than a second
# framebuffer written here: §3.1.2 is not a rule about device code only, and a
# host framebuffer that drifted from den_fb would prove the suite and nothing
# else. None of these files is edited by this lane (§3.1).
UI_DISPLAY_SRC := shared/services/display/den_fb.c \
                  shared/hal/den_lcd.c \
                  shared/hal/den_i2c.c \
                  shared/hal/den_clock.c \
                  shared/hal/den_pmu.c \
                  shared/hal/den_backlight.c \
                  shared/core/den_time.c \
                  shared/board/6g/den_board_6g.c

UI_DISPLAY_FAKES := tests/host/fake/den_fake_panel.c \
                    tests/host/fake/den_fake_i2c.c \
                    tests/host/fake/den_fake_clock.c \
                    tests/host/fake/den_fake_time.c \
                    tests/host/fake/den_hw_host.c \
                    tests/host/fake/den_fake_hw.c

UI_HOST_SRC := $(UI_DISPLAY_SRC) $(UI_DISPLAY_FAKES)

# den_fb.h includes den_lcd.h and den_fb.c calls the panel's window and push
# functions, so the include path is the panel's as well as this lane's. The
# board directory is the board's; nothing here asks which board it is on.
UI_INCLUDES := -I$(UI_DIR) -Ishared/core -Ishared/hal -Ishared/board/6g \
               -Ishared/services/display -Itests/host -Itests/host/fake

# The warning set is the root's $(DEN_WARN), not a second copy of §13.8's list.
# -Wno-unused-function is the one exemption, for tests/host/den_test.h, whose
# static string helper is unused by a suite that checks no string; it applies to
# the suite's translation unit and not to the module. -DDEN_TIMER_HOST is the
# HAL's one host/device switch (§12.17): den_clock.c and den_time.c reach the
# chip directly in an image and through den_hw.h on a Mac.
UI_HOST_CFLAGS := -std=c99 -O2 -g $(DEN_WARN) -Wno-unused-function \
                  -fwrapv -fno-strict-aliasing -DDEN_TIMER_HOST \
                  $(UI_INCLUDES)

UI_TESTS_C := $(UI_TESTS)/test_frame.c $(UI_TESTS)/test_battery.c \
              $(UI_TESTS)/test_type.c \
              $(UI_TESTS)/test_list.c $(UI_TESTS)/test_root.c \
              $(UI_TESTS)/test_albums.c $(UI_TESTS)/test_now_playing.c \
              $(UI_TESTS)/test_artists.c $(UI_TESTS)/test_art.c \
              $(UI_TESTS)/test_ui_stress.c \
              $(UI_TESTS)/render_frame.c $(UI_TESTS)/render_type.c \
              $(UI_TESTS)/render_list.c $(UI_TESTS)/render_album.c \
              $(UI_TESTS)/render_home.c $(UI_TESTS)/render_root.c
UI_TESTS_BIN := $(patsubst $(UI_TESTS)/%.c,$(UI_BUILD)/%,$(UI_TESTS_C))

# --- the atlas, which is generated and never committed (§5.8) --------------
# The generator reads the two licensed variable fonts and writes one C file: the
# glyph tables and the five den_ui_font objects den_ui_type.h declares. It is
# not a device source — the gate of §13.9 walks the tree, and this file is in
# build/ — which is also why den_ui_type.c can compile before it exists.
#
# The script is the tools lane's neighbour rule applied to a host tool: it lives
# in this lane's own tests directory (§3.1) and needs python3 and Pillow, both
# of which §13.13 allows for host work. Its two inputs are pinned by sha256; the
# first run fetches them, and a machine with no network names a local copy with
# DEN_PLAYFAIR_FONT / DEN_PLEX_FONT instead. A different file is refused rather
# than quietly becoming the typeface.
UI_ATLAS      := $(UI_BUILD)/gen/den_ui_atlas.c
UI_ATLAS_TOOL := $(UI_TESTS)/gen_atlas.py
UI_ATLAS_SRC  := $(UI_ATLAS_TOOL) $(UI_DIR)/den_ui_type.h

$(UI_ATLAS): $(UI_ATLAS_SRC)
	@mkdir -p $(UI_BUILD)/gen
	python3 $(UI_ATLAS_TOOL)

atlas: $(UI_ATLAS)

# --- what this fragment contributes to the root build ---------------------
ALL_TARGETS   += ui-all
CHECK_TARGETS += ui-checks
TEST_TARGETS  += ui-test

.PHONY: ui-all ui ui-test ui-checks ui-render atlas ui-size ui-clean

ui-all: ui-checks ui-test

ui: ui-all

# --- the host suites ------------------------------------------------------
# The frame suite links the framebuffer and the fake panel; the type suite adds
# the generated atlas, because a glyph table is exactly what it is checking.
# ppm.c is the renderers' writer and not a suite's.
ui-test: $(UI_BUILD)/test_frame $(UI_BUILD)/test_battery \
         $(UI_BUILD)/test_type $(UI_BUILD)/test_list \
         $(UI_BUILD)/test_root $(UI_BUILD)/test_albums \
         $(UI_BUILD)/test_now_playing $(UI_BUILD)/test_artists \
         $(UI_BUILD)/test_art \
         $(UI_BUILD)/test_playlists $(UI_BUILD)/test_spoken \
         $(UI_BUILD)/test_remaining $(UI_BUILD)/test_router \
         $(UI_BUILD)/test_ui_stress $(UI_BUILD)/test_games \
         $(UI_BUILD)/test_solitaire $(UI_BUILD)/test_minesweeper $(UI_BUILD)/test_othello \
         $(UI_BUILD)/test_snake $(UI_BUILD)/test_connect4 \
         $(UI_BUILD)/test_tetris $(UI_BUILD)/test_memory
	@set -e; for suite in $(UI_BUILD)/test_frame $(UI_BUILD)/test_battery \
	  $(UI_BUILD)/test_type \
	  $(UI_BUILD)/test_list $(UI_BUILD)/test_root \
	  $(UI_BUILD)/test_albums $(UI_BUILD)/test_now_playing \
	  $(UI_BUILD)/test_artists $(UI_BUILD)/test_art \
	  $(UI_BUILD)/test_playlists \
	  $(UI_BUILD)/test_spoken $(UI_BUILD)/test_remaining \
	  $(UI_BUILD)/test_router $(UI_BUILD)/test_ui_stress \
	  $(UI_BUILD)/test_games $(UI_BUILD)/test_solitaire \
	  $(UI_BUILD)/test_minesweeper $(UI_BUILD)/test_othello \
	  $(UI_BUILD)/test_snake $(UI_BUILD)/test_connect4 \
	  $(UI_BUILD)/test_tetris $(UI_BUILD)/test_memory; do ./$$suite; done

$(UI_BUILD)/test_frame: $(UI_TESTS)/test_frame.c $(UI_DIR)/den_ui_frame.c \
                        $(UI_HOST_SRC) $(UI_HEADS) tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_battery: $(UI_TESTS)/test_battery.c $(UI_SRC) \
                         $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                         tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_type: $(UI_TESTS)/test_type.c $(UI_SRC) $(UI_HOST_SRC) \
                       $(UI_ATLAS) $(UI_HEADS) tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_list: $(UI_TESTS)/test_list.c $(UI_SRC) $(UI_HOST_SRC) \
                       $(UI_ATLAS) $(UI_HEADS) tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_root: $(UI_TESTS)/test_root.c $(UI_SRC) $(UI_HOST_SRC) \
                       $(UI_ATLAS) $(UI_HEADS) tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_albums: $(UI_TESTS)/test_albums.c $(UI_SRC) $(UI_HOST_SRC) \
                         $(UI_ATLAS) $(UI_HEADS) tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_now_playing: $(UI_TESTS)/test_now_playing.c $(UI_SRC) \
                              $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                              tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_artists: $(UI_TESTS)/test_artists.c $(UI_SRC) \
                          $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                          tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_art: $(UI_TESTS)/test_art.c $(UI_SRC) \
                      $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                      tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_playlists: $(UI_TESTS)/test_playlists.c $(UI_SRC) \
                            $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                            tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_spoken: $(UI_TESTS)/test_spoken.c $(UI_SRC) \
                         $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                         tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_remaining: $(UI_TESTS)/test_remaining.c $(UI_SRC) \
                            $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                            tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_router: $(UI_TESTS)/test_router.c $(UI_SRC) \
                         $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                         tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_games: $(UI_TESTS)/test_games.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_ui_stress: $(UI_TESTS)/test_ui_stress.c $(UI_SRC) \
                            $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                            tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_solitaire: $(UI_TESTS)/test_solitaire.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_minesweeper: $(UI_TESTS)/test_minesweeper.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_othello: $(UI_TESTS)/test_othello.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_snake: $(UI_TESTS)/test_snake.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_connect4: $(UI_TESTS)/test_connect4.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_tetris: $(UI_TESTS)/test_tetris.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

$(UI_BUILD)/test_memory: $(UI_TESTS)/test_memory.c $(UI_SRC) \
                        $(UI_HOST_SRC) $(UI_ATLAS) $(UI_HEADS) \
                        tests/host/den_test.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) -o $@

# --- the sheets (§3.2: a test pattern or a specimen, never a screen) ------
# The renderers write P6 PPM because a PPM needs no library and no encoder bug;
# sips turns it into the PNG a person can look at, and the PNG is a build
# artifact, not something committed (§5.8, §14.13).
ui-render: $(UI_BUILD)/render_frame $(UI_BUILD)/render_type \
           $(UI_BUILD)/render_list $(UI_BUILD)/render_album \
           $(UI_BUILD)/render_home $(UI_BUILD)/render_root
	@mkdir -p $(UI_BUILD)/render
	@rm -f $(UI_BUILD)/render/*.ppm $(UI_BUILD)/render/*.png
	@./$(UI_BUILD)/render_frame $(UI_BUILD)/render
	@./$(UI_BUILD)/render_type $(UI_BUILD)/render
	@./$(UI_BUILD)/render_list $(UI_BUILD)/render
	@./$(UI_BUILD)/render_album $(UI_BUILD)/render
	@./$(UI_BUILD)/render_home $(UI_BUILD)/render
	@./$(UI_BUILD)/render_root $(UI_BUILD)/render
	@set -e; for ppm in $(UI_BUILD)/render/*.ppm; do \
	  sips -s format png "$$ppm" --out "$${ppm%.ppm}.png" >/dev/null; \
	  echo "  $${ppm%.ppm}.png"; \
	done

$(UI_BUILD)/render_frame: $(UI_TESTS)/render_frame.c $(UI_DIR)/den_ui_frame.c \
                          $(UI_HOST_SRC) $(UI_HEADS) $(UI_TESTS)/ppm.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) $(UI_TESTS)/ppm.c -o $@

$(UI_BUILD)/render_type: $(UI_TESTS)/render_type.c $(UI_SRC) $(UI_HOST_SRC) \
                         $(UI_ATLAS) $(UI_HEADS) $(UI_TESTS)/ppm.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) $(UI_TESTS)/ppm.c -o $@

$(UI_BUILD)/render_list: $(UI_TESTS)/render_list.c $(UI_SRC) $(UI_HOST_SRC) \
                         $(UI_ATLAS) $(UI_HEADS) $(UI_TESTS)/ppm.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) $(UI_TESTS)/ppm.c -o $@

$(UI_BUILD)/render_album: $(UI_TESTS)/render_album.c $(UI_SRC) $(UI_HOST_SRC) \
                          $(UI_ATLAS) $(UI_HEADS) $(UI_TESTS)/ppm.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) $(UI_TESTS)/ppm.c -o $@

$(UI_BUILD)/render_home: $(UI_TESTS)/render_home.c $(UI_SRC) $(UI_HOST_SRC) \
                         $(UI_ATLAS) $(UI_HEADS) $(UI_TESTS)/ppm.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) $(UI_TESTS)/ppm.c -o $@

$(UI_BUILD)/render_root: $(UI_TESTS)/render_root.c $(UI_SRC) $(UI_HOST_SRC) \
                         $(UI_ATLAS) $(UI_HEADS) $(UI_TESTS)/ppm.h
	@mkdir -p $(UI_BUILD)
	$(CC) $(UI_HOST_CFLAGS) $(filter %.c,$^) $(UI_TESTS)/ppm.c -o $@

# --- the pinned compiler (§13.11), and the helpers it must not carry ------
# Nothing here restates the pin. $(DEN_CC) is the root's compiler, $(DEN_PIN) its
# version, $(DEN_ARCH) its flags and $(DEN_WARN)/$(DEN_CODEGEN) its fixed sets,
# so this lane's object and the image it ends up in cannot be pinned to two
# different compilers.
UI_CC   := $(DEN_CC)
UI_NM   := $(DEN_TOOLCHAIN)/arm-elf-eabi-nm
UI_SIZE := $(DEN_TOOLCHAIN)/arm-elf-eabi-size

UI_GCC_INCLUDE := $(shell $(UI_CC) -print-file-name=include 2>/dev/null)

UI_DEVICE_CFLAGS := $(DEN_CODEGEN) \
                    -isystem $(UI_GCC_INCLUDE) \
                    $(DEN_WARN) \
                    $(DEN_ARCH) \
                    -I$(UI_DIR) -Ishared/core -Ishared/hal \
                    -Ishared/board/6g -Ishared/services/display

UI_OBJS := $(patsubst %,$(UI_BUILD)/obj/%.o,$(UI_UNITS))

ui-checks: $(UI_OBJS)
	@echo "ui: pinned compiler identity"
	@$(UI_CC) --version | sed -n 1p | grep -q '$(DEN_PIN)' || \
	  { echo "ui: compiler is not pinned $(DEN_PIN) (§13.11)"; exit 1; }
	@echo "ui: symbols that must not be in a ui object"
	@set -e; for object in $(UI_OBJS); do \
	  if $(UI_NM) -u "$$object" | grep -Eq '$(DEN_FORBIDDEN)'; then \
	    echo "ui: $$object carries a floating-point or divide helper:"; \
	    $(UI_NM) -u "$$object" | grep -E '$(DEN_FORBIDDEN)'; \
	    exit 1; \
	  fi; \
	  echo "  ok $$(basename $$object)"; \
	done
	@echo "ui: a header for every .c in this lane, and one only"
	@for c in $(UI_SRC); do \
	  test -f $${c%.c}.h || { echo "ui: $$c has no header"; exit 1; }; \
	done
	@echo "ui: checks passed"

# The root's stamp is the record of which compiler may make this object; it is a
# prerequisite so a compiler that is not the pin is refused before the object
# rather than after ui-checks looks (§13.11).
$(UI_BUILD)/obj/%.o: $(UI_DIR)/%.c $(UI_HEADS) $(DEN_PIN_STAMP)
	@mkdir -p $(UI_BUILD)/obj
	$(UI_CC) $(UI_DEVICE_CFLAGS) -c $< -o $@

ui-size: $(UI_OBJS)
	$(UI_SIZE) $(UI_OBJS)

ui-clean:
	rm -rf $(UI_BUILD)
