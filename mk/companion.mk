# The companion lane's fragment (AGENTS.md §3.1.1).
#
# The companion is Swift and its tests are SwiftPM's, so this fragment does not
# compile anything itself: it puts `swift test` into the root aggregate, which is
# the part §3.1.1 asks for and the part that would otherwise be missing — a lane
# whose suite `make test` never runs is worse than a lane with no fragment.
#
#   make -f mk/companion.mk companion-test     from a clean .build
#   make -f mk/companion.mk companion-app      a clickable DenPod.app
#   make test                                  from the root, with every lane
#
# `companion-app` is the products assembled the way LaunchServices expects:
# `Contents/MacOS/DenPodApp`, `Contents/Helpers/DenPodHelper`,
# `Contents/Helpers/mks5lboot` and the bundle's
# `Info.plist`, with the helpers signed before the bundle that seals it. The
# signature is ad-hoc (`--sign -`), because this is a development build and not
# a distributed one; §7.9's real signing identity arrives with publication and
# is not invented here.
#
# Swift is not the device's compiler (§13.11), so nothing here contributes to
# §13.9's checks: no byte of this lane ends up in an image.

# Read the root Makefile in constitution-only mode when invoked standalone
# (`make -f mk/companion.mk …`), so $(DEN_CC) and $(DEN_TOOLCHAIN) resolve
# exactly as the root build defines them — one copy of the pin (§13.11).
COMPANION_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))..)
ifndef DEN_ROOT
DEN_CONSTITUTION_ONLY := 1
include $(COMPANION_ROOT)/Makefile
.DEFAULT_GOAL := companion-app
endif

COMPANION_DIR       = companion
COMPANION_SWIFT    ?= swift
COMPANION_CONFIG   ?= debug
COMPANION_LOG       = build/companion-test.log
COMPANION_APP       = build/companion/DenPod.app
COMPANION_DMG       = build/companion/DenPod.dmg
COMPANION_PLIST     = $(COMPANION_DIR)/Packaging/Info.plist
COMPANION_DMG_SH    = $(COMPANION_DIR)/Packaging/make_dmg.sh
COMPANION_SIM_DYLIB = build/firmware/libdenpod_sim.dylib

# Where the device images bundled into every local DenPod.app come from, and
# whether building them is the companion's job at all. A release runner has no
# ARM toolchain, so it stages prebuilt assets into COMPANION_BUNDLE_RELEASE_DIR
# and passes COMPANION_SKIP_DEVICE_BUILD=1 (see .github/workflows/release.yml);
# a local build rebuilds them when the pinned compiler is present, so the app
# always embeds the freshest firmware and bootloader.
COMPANION_BUNDLE_RELEASE_DIR ?= build/release
COMPANION_SKIP_DEVICE_BUILD ?= 0
COMPANION_REQUIRE_BUNDLED_IMAGES ?= 1
# A staged release may intentionally omit the public bootloader (§14.6); a
# local build must contain it. The other four artifacts are always required.
COMPANION_REQUIRED_BUNDLED_IMAGES ?= denpod-firmware-update.denpod \
	firmware-ipod6g-dev.part firmware.bin DenPodUpdate.bin \
	$(if $(filter 1,$(COMPANION_SKIP_DEVICE_BUILD)),,bootloader-ipod6g.ipod)

TEST_TARGETS  += companion-test
ALL_TARGETS   += companion-app

.PHONY: companion-build companion-test companion-app companion-dmg companion-clean

companion-build:
	@command -v $(COMPANION_SWIFT) >/dev/null || { \
	  echo "no $(COMPANION_SWIFT) on PATH; the companion needs a Swift toolchain"; \
	  exit 1; }
	@$(COMPANION_SWIFT) build --package-path $(COMPANION_DIR)

companion-test:
	@command -v $(COMPANION_SWIFT) >/dev/null || { \
	  echo "no $(COMPANION_SWIFT) on PATH; the companion needs a Swift toolchain"; \
	  exit 1; }
	@$(MAKE) --no-print-directory -f mk/firmware.mk firmware-sim
	@mkdir -p $(dir $(COMPANION_LOG))
	@DENPOD_SIM_DYLIB="$(abspath $(COMPANION_SIM_DYLIB))" \
	  $(COMPANION_SWIFT) test --package-path $(COMPANION_DIR) \
	  > $(COMPANION_LOG) 2>&1 \
	  || { grep -a -E 'error:|failed|XCTAssert' $(COMPANION_LOG) | head -40; \
	       echo "companion: FAILED — $(COMPANION_LOG)"; exit 1; }
	@grep -a -E 'Executed [0-9]+ tests?, with [0-9]+ failures?' $(COMPANION_LOG) \
	  | tail -1 \
	  || { echo "companion: the suite produced no summary — $(COMPANION_LOG)"; \
	       exit 1; }

# The bundle §7.2's window is launched from. The two products are built by name
# so a lane that removes one is told which name it broke, and `--show-bin-path`
# is asked rather than guessed at: SwiftPM's output layout is its own.
companion-app:
	@command -v $(COMPANION_SWIFT) >/dev/null || { \
	  echo "no $(COMPANION_SWIFT) on PATH; the companion needs a Swift toolchain"; \
	  exit 1; }
	@$(MAKE) --no-print-directory -f mk/firmware.mk firmware-sim
	@$(COMPANION_SWIFT) build --package-path $(COMPANION_DIR) \
	  --configuration $(COMPANION_CONFIG) --product DenPodApp
	@$(COMPANION_SWIFT) build --package-path $(COMPANION_DIR) \
	  --configuration $(COMPANION_CONFIG) --product DenPodHelper
	@set -e; \
	bin="$$($(COMPANION_SWIFT) build --package-path $(COMPANION_DIR) \
	  --configuration $(COMPANION_CONFIG) --show-bin-path)"; \
	rm -rf $(COMPANION_APP); \
	mkdir -p $(COMPANION_APP)/Contents/MacOS \
	         $(COMPANION_APP)/Contents/Helpers \
	         $(COMPANION_APP)/Contents/Frameworks \
	         $(COMPANION_APP)/Contents/Resources/Fonts; \
	cp "$$bin/DenPodApp" $(COMPANION_APP)/Contents/MacOS/DenPodApp; \
	cp "$$bin/DenPodHelper" $(COMPANION_APP)/Contents/Helpers/DenPodHelper; \
	cp $(COMPANION_SIM_DYLIB) $(COMPANION_APP)/Contents/Frameworks/libdenpod_sim.dylib; \
	$(MAKE) --no-print-directory -f mk/tools.mk tools-mks5lboot; \
	cp build/tools/mks5lboot $(COMPANION_APP)/Contents/Helpers/mks5lboot; \
	chmod 755 $(COMPANION_APP)/Contents/Helpers/mks5lboot; \
	if [ ! -x "$(COMPANION_APP)/Contents/Helpers/mks5lboot" ]; then \
	  echo "companion-app: REFUSED — bundled mks5lboot is missing or not executable: $(COMPANION_APP)/Contents/Helpers/mks5lboot"; \
	  exit 1; \
	fi; \
	cp $(COMPANION_PLIST) $(COMPANION_APP)/Contents/Info.plist; \
	if command -v python3 >/dev/null && [ -f $(COMPANION_DIR)/Packaging/make_icon.py ]; then \
	  python3 $(COMPANION_DIR)/Packaging/make_icon.py $(COMPANION_APP)/Contents/Resources/AppIcon.icns; \
	fi; \
	for font in "build/ui/gen/fonts/Playfair[opsz,wdth,wght].ttf" \
	            "build/ui/gen/fonts/IBMPlexSans[wdth,wght].ttf"; do \
	  if [ -f "$$font" ]; then \
	    cp "$$font" $(COMPANION_APP)/Contents/Resources/Fonts/; \
	  fi; \
	done; \
	chmod 755 $(COMPANION_APP)/Contents/MacOS/DenPodApp \
	          $(COMPANION_APP)/Contents/Helpers/DenPodHelper \
	          $(COMPANION_APP)/Contents/Frameworks/libdenpod_sim.dylib; \
	plutil -lint $(COMPANION_APP)/Contents/Info.plist; \
	if [ "$(COMPANION_SKIP_DEVICE_BUILD)" != "1" ] && [ -x "$(DEN_CC)" ]; then \
	  $(MAKE) --no-print-directory -f mk/tools.mk tools-release-local TOOLS_RELEASE_DIR=$(COMPANION_BUNDLE_RELEASE_DIR) $(if $(DEN_RELEASE_KEY_DIR),DEN_RELEASE_KEY_DIR=$(abspath $(DEN_RELEASE_KEY_DIR))) $(if $(TOOLS_RELEASE_BOOT_VERSION),TOOLS_RELEASE_BOOT_VERSION=$(TOOLS_RELEASE_BOOT_VERSION)) $(if $(TOOLS_RELEASE_FW_VERSION),TOOLS_RELEASE_FW_VERSION=$(TOOLS_RELEASE_FW_VERSION)); \
	fi; \
	mkdir -p $(COMPANION_APP)/Contents/Resources/Firmware; \
	for f in denpod-firmware-update.denpod firmware-ipod6g-dev.part firmware.bin bootloader-ipod6g.ipod; do \
	  if [ -f "$(COMPANION_BUNDLE_RELEASE_DIR)/$$f" ]; then \
	    cp "$(COMPANION_BUNDLE_RELEASE_DIR)/$$f" $(COMPANION_APP)/Contents/Resources/Firmware/$$f; \
	  elif [ "$(COMPANION_SKIP_DEVICE_BUILD)" != "1" ] && [ "$$f" = "bootloader-ipod6g.ipod" ] && [ -f "build/bootloader/bootloader-ipod6g.ipod" ]; then \
	    cp build/bootloader/bootloader-ipod6g.ipod $(COMPANION_APP)/Contents/Resources/Firmware/$$f; \
	  fi; \
	done; \
	if [ -f "$(COMPANION_BUNDLE_RELEASE_DIR)/denpod-update-manifest" ]; then \
	  cp "$(COMPANION_BUNDLE_RELEASE_DIR)/denpod-update-manifest" $(COMPANION_APP)/Contents/Resources/Firmware/DenPodUpdate.bin; \
	  cp "$(COMPANION_BUNDLE_RELEASE_DIR)/denpod-update-manifest" $(COMPANION_APP)/Contents/Resources/DenPodUpdate.bin; \
	fi; \
	if [ "$(COMPANION_REQUIRE_BUNDLED_IMAGES)" = "1" ]; then \
	  missing=0; \
	  for f in $(COMPANION_REQUIRED_BUNDLED_IMAGES); do \
	    if [ ! -f "$(COMPANION_APP)/Contents/Resources/Firmware/$$f" ]; then \
	      echo "companion-app: REFUSED — required bundled image is missing: $$f"; \
	      missing=1; \
	    fi; \
	  done; \
	  if [ $$missing -ne 0 ]; then exit 1; fi; \
	fi; \
	printf '%s\n' \
	  'import hashlib, json, os, subprocess, sys' \
	  'from datetime import datetime, timezone' \
	  'd = sys.argv[1]' \
	  'names = ["denpod-firmware-update.denpod", "firmware-ipod6g-dev.part", "firmware.bin", "bootloader-ipod6g.ipod", "DenPodUpdate.bin"]' \
	  'arts = {}' \
	  'for n in names:' \
	  '    p = os.path.join(d, n)' \
	  '    if os.path.isfile(p):' \
	  '        h = hashlib.sha256()' \
	  '        with open(p, "rb") as fh:' \
	  '            for chunk in iter(lambda: fh.read(65536), b""):' \
	  '                h.update(chunk)' \
	  '        arts[n] = {"sha256": h.hexdigest(), "bytes": os.path.getsize(p)}' \
	  'try:' \
	  '    commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()' \
	  'except Exception:' \
	  '    commit = ""' \
	  'info = {"gitCommit": commit, "builtAtUTC": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"), "artifacts": arts}' \
	  'with open(os.path.join(d, "bundle-info.json"), "w") as fh:' \
	  '    json.dump(info, fh, indent=2, sort_keys=True)' \
	  '    fh.write("\n")' \
	  'print("companion-app: bundle-info.json gitCommit=%s artifacts=%d" % (commit[:12], len(arts)))' \
	  | python3 - $(COMPANION_APP)/Contents/Resources/Firmware; \
	if [ ! -x "$(COMPANION_APP)/Contents/Helpers/mks5lboot" ]; then \
	  echo "companion-app: REFUSED — bundled mks5lboot is missing or not executable: $(COMPANION_APP)/Contents/Helpers/mks5lboot"; \
	  exit 1; \
	fi; \
	codesign --force --sign - $(COMPANION_APP)/Contents/Frameworks/libdenpod_sim.dylib; \
	codesign --force --sign - $(COMPANION_APP)/Contents/Helpers/DenPodHelper; \
	codesign --force --sign - $(COMPANION_APP)/Contents/Helpers/mks5lboot; \
	codesign --force --sign - $(COMPANION_APP); \
	codesign --verify --deep --strict $(COMPANION_APP); \
	echo "companion-app: $(COMPANION_APP)"

companion-dmg: companion-app
	@sh $(COMPANION_DMG_SH) $(COMPANION_APP) $(COMPANION_DMG)

companion-clean:
	rm -rf $(COMPANION_DIR)/.build build/companion $(COMPANION_LOG)

