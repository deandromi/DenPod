# The companion lane's fragment (AGENTS.md §3.1.1).
#
# The companion is Swift and its tests are SwiftPM's, so this fragment does not
# compile anything itself: it puts `swift test` into the root aggregate, which is
# the part §3.1.1 asks for and the part that would otherwise be missing — a lane
# whose suite `make test` never runs is worse than a lane with no fragment.
#
#   make -f mk/companion.mk companion-test     from a clean .build
#   make test                                  from the root, with every lane
#
# Swift is not the device's compiler (§13.11), so nothing here contributes to
# §13.9's checks: no byte of this lane ends up in an image.

COMPANION_DIR   = companion
COMPANION_SWIFT ?= swift
COMPANION_LOG   = build/companion-test.log

ALL_TARGETS   += companion-build
TEST_TARGETS  += companion-test

.PHONY: companion-build companion-test companion-clean

companion-build:
	@command -v $(COMPANION_SWIFT) >/dev/null || { \
	  echo "no $(COMPANION_SWIFT) on PATH; the companion needs a Swift toolchain"; \
	  exit 1; }
	@$(COMPANION_SWIFT) build --package-path $(COMPANION_DIR)

companion-test:
	@command -v $(COMPANION_SWIFT) >/dev/null || { \
	  echo "no $(COMPANION_SWIFT) on PATH; the companion needs a Swift toolchain"; \
	  exit 1; }
	@mkdir -p $(dir $(COMPANION_LOG))
	@$(COMPANION_SWIFT) test --package-path $(COMPANION_DIR) \
	  > $(COMPANION_LOG) 2>&1 \
	  || { grep -a -E 'error:|failed|XCTAssert' $(COMPANION_LOG) | head -40; \
	       echo "companion: FAILED — $(COMPANION_LOG)"; exit 1; }
	@grep -a -E 'Executed [0-9]+ tests?, with [0-9]+ failures?' $(COMPANION_LOG) \
	  | tail -1 \
	  || { echo "companion: the suite produced no summary — $(COMPANION_LOG)"; \
	       exit 1; }

companion-clean:
	rm -rf $(COMPANION_DIR)/.build $(COMPANION_LOG)
