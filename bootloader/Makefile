# bootloader/Makefile — the boot chain's program.
#
# §13.12: one hand-written Makefile per program, no generator, because a build you
# cannot read is a build you cannot audit. §13.9: the checks are targets here, not a
# checklist in a document — a rule that is only written down is a rule that will be
# broken by someone who has not read it.
#
# Three kinds of target:
#
#   host      the suites, on this Mac, against the fake disk. `make host` runs them.
#   device    the same sources with the pinned toolchain, for sizes and symbols.
#   check     the build checks of §13.9 that this lane can own.

# §13.11: one compiler, pinned. A different one invalidates every size in DenPod.md.
CC_ARM  ?= arm-elf-eabi-gcc
# The host compiler is not pinned: it produces test binaries, never images.
CC_HOST ?= clang

ARM_FLAGS = -mcpu=arm926ej-s -marm -mno-thumb-interwork -mfloat-abi=soft

# §13.8: the flag set, all but two inherited from the previous repository's build
# where they already compiled and ran on this core.
COMMON_WARN = -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef -Wpointer-arith
COMMON_CODEGEN = -fwrapv -fno-strict-aliasing -ffunction-sections -fdata-sections -fno-common

DEVICE_FLAGS = -std=c99 -O2 -ffreestanding -fno-builtin -nostdinc \
               -isystem $(shell $(CC_ARM) -print-file-name=include) \
               $(COMMON_WARN) $(COMMON_CODEGEN) \
               -fno-stack-protector -fno-unwind-tables -fno-asynchronous-unwind-tables

HOST_FLAGS = -std=c99 -O2 $(COMMON_WARN) $(COMMON_CODEGEN) -DHOST_TEST

BUILD = ../build/bootloader

# §9.5's CRC-32C is the storage lane's, homed in shared/services/state (the
# decision of AGENTS.md §8, landed in 16d809f). The boot records and the state
# log share that one module: this lane compiles it and keeps no copy of its own.
# Its objects go under build/ like every other output, and its header is found
# on the include path below.
STATE_DIR = ../shared/services/state
STATE_SRC = $(STATE_DIR)/den_crc32c.c
STATE_OBJ = $(BUILD)/shared/den_crc32c.o
STATE_HOST_OBJ = $(BUILD)/host/den_crc32c.o

SRC = den_records.c den_bootstate.c den_verify.c den_boot_info.c den_boot_flow.c \
      den_sha256.c den_ed25519.c den_boot_key.c
OBJ = $(addprefix $(BUILD)/,$(SRC:.c=.o)) $(STATE_OBJ)
HEADERS = $(SRC:.c=.h)

HOST_SRC = ../tests/host/boot/den_fake_disk.c ../tests/host/boot/den_engine.c
HOST_OBJ = $(addprefix $(BUILD)/host/,$(notdir $(HOST_SRC:.c=.o)))
SUITE_SRC = ../tests/host/boot/den_boot_suite.c
SUITE_OBJ = $(addprefix $(BUILD)/host/,$(notdir $(SUITE_SRC:.c=.o)))

CEILING = 129024

.PHONY: all host device check check-size check-headers check-float check-divide \
        check-checks check-key measure clean

all: device check

# ---------------------------------------------------------------------------
# host: the suites
# ---------------------------------------------------------------------------

host: $(BUILD)/host/den_engine $(BUILD)/host/den_boot_suite
	@$(BUILD)/host/den_boot_suite ../tests/host/boot/vectors.txt
	@python3 ../tests/host/boot/run_suites.py

$(BUILD)/host/den_engine: $(HOST_OBJ) $(addprefix $(BUILD)/host/,$(notdir $(SRC:.c=.o))) \
                         $(STATE_HOST_OBJ)
	@mkdir -p $(BUILD)/host
	$(CC_HOST) $(HOST_FLAGS) -I. -I$(STATE_DIR) -o $@ $^

$(BUILD)/host/den_boot_suite: $(SUITE_OBJ) $(addprefix $(BUILD)/host/,$(notdir $(SRC:.c=.o))) \
                              $(STATE_HOST_OBJ)
	@mkdir -p $(BUILD)/host
	$(CC_HOST) $(HOST_FLAGS) -I. -I$(STATE_DIR) -o $@ $^

$(BUILD)/host/%.o: ../tests/host/boot/%.c
	@mkdir -p $(BUILD)/host
	$(CC_HOST) $(HOST_FLAGS) -I. -I$(STATE_DIR) -c -o $@ $<

$(BUILD)/host/%.o: %.c
	@mkdir -p $(BUILD)/host
	$(CC_HOST) $(HOST_FLAGS) -I. -I$(STATE_DIR) -c -o $@ $<

$(STATE_HOST_OBJ): $(STATE_SRC)
	@mkdir -p $(BUILD)/host
	$(CC_HOST) $(HOST_FLAGS) -I$(STATE_DIR) -c -o $@ $<

# ---------------------------------------------------------------------------
# device: the same sources, pinned toolchain
# ---------------------------------------------------------------------------

device: $(OBJ)

$(BUILD)/%.o: %.c
	@mkdir -p $(BUILD)
	$(CC_ARM) $(ARM_FLAGS) $(DEVICE_FLAGS) -I. -I$(STATE_DIR) -c -o $@ $<

$(STATE_OBJ): $(STATE_SRC)
	@mkdir -p $(BUILD)/shared
	$(CC_ARM) $(ARM_FLAGS) $(DEVICE_FLAGS) -I$(STATE_DIR) -c -o $@ $<

# ---------------------------------------------------------------------------
# §13.9 — the checks this lane owns
# ---------------------------------------------------------------------------

check: $(OBJ) check-headers check-float check-divide check-checks check-size check-key

# "A header for every .c, and one only": a module without a public contract is a
# module nobody can check the layering of.
check-headers:
	@missing=0; for f in $(SRC); do h=$${f%.c}.h; \
	  if [ ! -f "$$h" ]; then echo "missing header: $$h"; missing=1; fi; done; \
	  for f in *.h; do c=$${f%.h}.c; \
	  if [ ! -f "$$c" ] && [ "$$f" != "den_boot_types.h" ] && [ "$$f" != "den_sector_io.h" ]; then \
	    echo "header without a module: $$f"; missing=1; fi; done; \
	  if [ $$missing -ne 0 ]; then exit 1; fi; \
	  echo "check-headers: ok ($(words $(SRC)) modules)"

# "No soft-float helpers in the map": floating point anywhere in an image is a
# refusal, not a preference (§11.4). The helpers are the tell, because a float
# operation on this core is a call.
check-float:
	@bad=$$($(CC_ARM) -print-file-name=libgcc.a >/dev/null 2>&1; \
	  for o in $(OBJ); do arm-elf-eabi-nm -u "$$o" 2>/dev/null | \
	    grep -E '__(aeabi_[df]|adddf|subdf|muldf|divdf|addsf|mulsf|divsf|fixdf|floatsi)' ; \
	  done); \
	  if [ -n "$$bad" ]; then echo "floating point in the image:"; echo "$$bad"; exit 1; fi; \
	  echo "check-float: ok"

# "Which objects call a divide helper": one named object is enough to find it (§11.4).
check-divide:
	@found=0; for o in $(OBJ); do \
	  if arm-elf-eabi-nm -u "$$o" 2>/dev/null | grep -qE '__aeabi_(i|u)div|__aeabi_uldivmod'; then \
	    echo "divide helper in $$o"; found=1; fi; done; \
	  if [ $$found -ne 0 ]; then exit 1; fi; \
	  echo "check-divide: ok"

# §13.15: a check that has never refused anything is a check in an unknown state, so
# each of these two is shown refusing a probe that really does contain what it looks
# for. If the probe stops being rejected, the check has stopped working.
check-checks: $(BUILD)/probe_float.o $(BUILD)/probe_divide.o
	@if arm-elf-eabi-nm -u $(BUILD)/probe_float.o | grep -qE '__(aeabi_[df]|adddf|subdf|muldf|divdf)'; then \
	  echo "check-checks: check-float rejects a float"; \
	else echo "check-checks: check-float would NOT reject floating point"; exit 1; fi
	@if arm-elf-eabi-nm -u $(BUILD)/probe_divide.o | grep -qE '__aeabi_(i|u)div|__aeabi_uldivmod'; then \
	  echo "check-checks: check-divide rejects a divide"; \
	else echo "check-checks: check-divide would NOT reject a divide"; exit 1; fi

$(BUILD)/probe_float.o: ../tests/host/boot/probe_float.c
	@mkdir -p $(BUILD)
	@$(CC_ARM) $(ARM_FLAGS) $(DEVICE_FLAGS) -I. -c -o $@ $<

$(BUILD)/probe_divide.o: ../tests/host/boot/probe_divide.c
	@mkdir -p $(BUILD)
	@$(CC_ARM) $(ARM_FLAGS) $(DEVICE_FLAGS) -I. -c -o $@ $<

# "The bootloader's size": §1.4's measured ceiling of 129,024 bytes. This lane has no
# link script yet (that is the HAL lane's, and §12.8's map is still open), so this is
# the sum of the sections the linker will place. It is a lower bound and it says so
# rather than pretending to be the linked image.
check-size:
	@total=$$(arm-elf-eabi-size -t $(OBJ) | tail -1 | awk '{print $$1+$$2}'); \
	  echo "check-size: $$total bytes of text+data against $(CEILING) (lower bound: no link script yet)"; \
	  if [ $$total -gt $(CEILING) ]; then echo "over the ceiling"; exit 1; fi

# §10.4 and the header comment in den_boot_key.c: the development key signs for
# anyone with this repository, so a release build must refuse to be made with it.
# The comparison is the 32 public bytes' SHA-256, not the key id: the id is a label
# (den_boot_key.h), and changing it must not turn a development build into a release.
# The selftest is the §13.15 half: a gate that has never refused anything is a gate
# in an unknown state, so it is shown refusing the development key (with its own id
# and with a changed one) and accepting a different key.
check-key:
	@python3 check_key.py $(if $(filter 1,$(DEN_RELEASE)),--release,)
	@python3 check_key.py --selftest

# §13.10's number, re-measured rather than quoted.
measure: $(BUILD)/den_ed25519.o
	@echo "text+rodata for one ed25519 verification, from a pinned-toolchain object:"
	@arm-elf-eabi-size -A $(BUILD)/den_ed25519.o | grep -E '^\.(text|rodata)'
	@arm-elf-eabi-size $(BUILD)/den_ed25519.o

clean:
	rm -rf $(BUILD)
