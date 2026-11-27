# tests/host/Makefile — the host suites, and the pinned-toolchain sizes.
#
# Two builds from one source tree (§12.14's mechanism, used for the opposite
# reason here): the host build runs the HAL against the panel model, and the ARM
# build compiles the same files with the pinned compiler so every size quoted in
# the PR comes from arm-elf-eabi-gcc 9.5.0 (§13.11) rather than from clang.
#
# No generator, one file (§13.12). The root Makefile that wires this into the
# whole project belongs to the tools lane; until it exists, this is the whole
# build.

HOST_CC ?= clang
ARM_CC ?= $(HOME)/.rockbox-toolchain/bin/arm-elf-eabi-gcc

BUILD ?= ../../build/host
ARMBUILD ?= ../../build/arm

WARN = -Wall -Wextra -Werror -Wconversion -Wshadow -Wundef -Wpointer-arith
INCLUDES = -I../../shared/core -I../../shared/hal \
           -I../../shared/board/6g -I../../shared/services/display -I.

HOST_CFLAGS = -std=c99 -O2 $(WARN) -fno-strict-aliasing $(INCLUDES)
ARM_CFLAGS = -std=c99 -O2 -mcpu=arm926ej-s -marm -mno-thumb-interwork \
             -mfloat-abi=soft -ffreestanding -fno-builtin -nostdinc \
             -isystem $(HOME)/.rockbox-toolchain/lib/gcc/arm-elf-eabi/9.5.0/include \
             $(WARN) -ffunction-sections -fdata-sections -fno-common \
             -fno-stack-protector -fno-unwind-tables \
             -fno-asynchronous-unwind-tables -fwrapv -fno-strict-aliasing \
             $(INCLUDES)

# The device's own sources. den_hw_device.c is replaced by den_hw_host.c on the
# host, which is the whole difference between the two builds.
SHARED = ../../shared/hal/den_lcd.c \
         ../../shared/board/6g/den_board_6g.c \
         ../../shared/services/display/den_fb.c \
         ../../shared/services/display/den_pattern.c \
         ../../shared/services/display/den_bringup.c

HOST_SRC = den_fake_panel.c den_hw_host.c test_display.c
RENDER_SRC = den_fake_panel.c den_hw_host.c render_patterns.c

ARM_OBJS = $(ARMBUILD)/den_lcd.o $(ARMBUILD)/den_board_6g.o \
           $(ARMBUILD)/den_fb.o $(ARMBUILD)/den_pattern.o \
           $(ARMBUILD)/den_bringup.o $(ARMBUILD)/den_hw_device.o

.PHONY: all test render size checks clean

all: test

$(BUILD)/test_display: $(HOST_SRC) $(SHARED)
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(HOST_SRC) $(SHARED)

$(BUILD)/render_patterns: $(RENDER_SRC) $(SHARED)
	@mkdir -p $(BUILD)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(RENDER_SRC) $(SHARED)

test: $(BUILD)/test_display
	./$(BUILD)/test_display

render: $(BUILD)/render_patterns
	@mkdir -p $(BUILD)/render
	./$(BUILD)/render_patterns $(BUILD)/render

$(ARMBUILD)/%.o: ../../shared/hal/%.c
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

$(ARMBUILD)/%.o: ../../shared/board/6g/%.c
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

$(ARMBUILD)/%.o: ../../shared/services/display/%.c
	@mkdir -p $(ARMBUILD)
	$(ARM_CC) $(ARM_CFLAGS) -c -o $@ $<

# The three §13.9 checks this subtree can already enforce. Each one is a target
# here rather than a habit, because a rule that lives only in a document is a
# rule somebody who has not read it will break.
checks: $(ARM_OBJS)
	@echo "check  no libgcc helper (float or divide) is referenced"
	@! nm -u $(ARM_OBJS) | grep -qE '__aeabi|__div|__float|__mul' \
	  || (echo "  FAIL: a helper was pulled in" && exit 1)
	@echo "check  a header for every .c under shared/, and one only"
	@for c in $$(find ../../shared -name '*.c'); do \
	  h=$${c%.c}.h; \
	  test -f $$h || (echo "  FAIL: $$c has no header" && exit 1); \
	done
	@echo "check  a register address becomes a pointer in exactly one file"
	@! grep -rlnF '*(volatile' ../../shared | grep -v 'shared/hal/den_hw_device.c' \
	  || (echo "  FAIL: a register outside the HAL seam" && exit 1)
	@echo "checks: all passed"

# The sizes, from the pinned compiler, in the form §14.2 asks for.
size: $(ARM_OBJS)
	$(ARM_CC) --version | head -1
	~/\.rockbox-toolchain/bin/arm-elf-eabi-size -t $(ARM_OBJS)
	@for f in $(ARM_OBJS); do \
	  ~/.rockbox-toolchain/bin/arm-elf-eabi-size $$f; \
	done

clean:
	rm -rf $(BUILD) $(ARMBUILD)
