# mk/hal.mk — the hal lane's host build.
#
# AGENTS.md §3.1.1: mk/ is shared, one file per lane, and the root Makefile
# includes mk/*.mk. That root Makefile does not exist yet, so this fragment is
# written to be invoked directly and included later without changes:
#
#   make -f mk/hal.mk test
#   make -f mk/hal.mk measure
#
# What lives here is the host build and nothing else. The five checks of §13.9
# belong to the tools lane and apply to the image, not to this binary, so they
# are deliberately absent: a lane does not get to fake a guard it does not own.
#
# The flags are §13.8's set minus the ones that describe the target rather than
# the language (-ffreestanding, -nostdinc and the ARM selection are the image's
# business). Keeping -Wconversion -Werror here means the host build refuses the
# same narrowing the image build will, which is the whole reason to have it.

DEN_HAL_BUILD := build/host/hal

DEN_HOST_CFLAGS := -std=c99 -O2 -g \
	-Wall -Wextra -Werror -Wconversion -Wshadow -Wundef -Wpointer-arith \
	-fwrapv -fno-strict-aliasing

DEN_HOST_INCLUDES := -Ishared/core -Ishared/hal -Itests/host/fake -Itests/host/hal

DEN_HOST_CORE := $(wildcard shared/core/*.c)
DEN_HOST_HAL := shared/hal/den_wheel.c shared/hal/den_wheel_bar.c
DEN_HOST_FAKE := $(wildcard tests/host/fake/*.c)

DEN_HOST_SUITES := wheel bar sched watchdog startup

DEN_HOST_TESTS := $(addprefix $(DEN_HAL_BUILD)/den_test_,$(DEN_HOST_SUITES))
DEN_HOST_MEASURE := $(DEN_HAL_BUILD)/den_measure_loop

.PHONY: hal-host hal-test hal-measure hal-clean

hal-host: $(DEN_HOST_TESTS) $(DEN_HOST_MEASURE)

$(DEN_HAL_BUILD)/den_test_%: tests/host/hal/den_test_%.c $(DEN_HOST_CORE) $(DEN_HOST_HAL) $(DEN_HOST_FAKE)
	@mkdir -p $(DEN_HAL_BUILD)
	$(CC) $(DEN_HOST_CFLAGS) $(DEN_HOST_INCLUDES) -o $@ $^

$(DEN_HOST_MEASURE): tests/host/hal/den_measure_loop.c $(DEN_HOST_CORE) $(DEN_HOST_HAL) $(DEN_HOST_FAKE)
	@mkdir -p $(DEN_HAL_BUILD)
	$(CC) $(DEN_HOST_CFLAGS) $(DEN_HOST_INCLUDES) -o $@ $^

hal-test: $(DEN_HOST_TESTS)
	@set -e; for suite in $(DEN_HOST_TESTS); do echo "== $$suite"; ./$$suite; done

hal-measure: $(DEN_HOST_MEASURE)
	@./$(DEN_HOST_MEASURE)

hal-clean:
	rm -rf $(DEN_HAL_BUILD)
