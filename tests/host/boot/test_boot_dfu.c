/* Host suite: the Menu+Select DFU hold.
 *
 * Three claims, and each is about a decision the device's recovery path
 * depends on. A hold that is never seen returns to a normal boot; a hold that
 * is seen keeps the boot parked for as long as both contacts are closed; and
 * releasing either contact releases the boot immediately, because the repair
 * gesture is allowed to be abandoned.
 *
 * The wheel model is a function pointer, so the suite drives the exact raw
 * words the board would present — and proves the check reads the raw contact
 * bits rather than the decoded DEN_WHEEL_BTN_* set, which does not exist yet at
 * this point in the boot.
 */
#include <stdint.h>

#include "den_boot_dfu.h"
#include "den_test.h"

#define RAW_MENU DEN_WHEEL_RAW_MENU
#define RAW_CENTRE DEN_WHEEL_RAW_CENTRE
#define RAW_BOTH (RAW_MENU | RAW_CENTRE)

/* How many reads the fake wheel answers with the configured word before it
 * opens. Larger than any settle window, so the spin is unambiguously observed
 * rather than inferred. */
#define HELD_READS 1000u

static uint32_t s_reads;
static uint32_t s_held_reads;
static uint32_t s_word;
static uint32_t s_now_calls;

static uint32_t fake_wheel(void)
{
    s_reads++;
    return (s_reads <= s_held_reads) ? s_word : 0u;
}

static uint32_t fake_now(void)
{
    s_now_calls++;
    return s_now_calls * 1000u;
}

static void reset_fakes(void)
{
    s_reads = 0u;
    s_held_reads = 0u;
    s_word = RAW_BOTH;
    s_now_calls = 0u;
}

static int case_not_held(void)
{
    reset_fakes();

    /* One sample after the settle window, then straight back to boot. */
    den_boot_dfu_wait(fake_wheel, fake_now);
    CHECK_EQ(s_reads, 1u);
    CHECK(s_now_calls >= (DEN_BOOT_DFU_SETTLE_US / 1000u));
    return 0;
}

static int case_partial_hold(void)
{
    /* Neither contact alone is the gesture. */
    reset_fakes();
    s_held_reads = UINT32_MAX;
    s_word = RAW_MENU;
    den_boot_dfu_wait(fake_wheel, fake_now);
    CHECK_EQ(s_reads, 1u);

    reset_fakes();
    s_held_reads = UINT32_MAX;
    s_word = RAW_CENTRE;
    den_boot_dfu_wait(fake_wheel, fake_now);
    CHECK_EQ(s_reads, 1u);

    /* The decoded button bits are not the raw contacts; a check that used them
     * would treat this word as held and spin forever, and this one must not. */
    reset_fakes();
    s_held_reads = UINT32_MAX;
    s_word = DEN_WHEEL_BTN_MENU | DEN_WHEEL_BTN_CENTRE;
    den_boot_dfu_wait(fake_wheel, fake_now);
    CHECK_EQ(s_reads, 1u);
    return 0;
}

static int case_hold_releases(void)
{
    reset_fakes();
    s_held_reads = HELD_READS;

    den_boot_dfu_wait(fake_wheel, fake_now);

    /* One sample before the loop and one per spin until the release is read. */
    CHECK_EQ(s_reads, HELD_READS + 1u);
    CHECK(s_now_calls >= (DEN_BOOT_DFU_SETTLE_US / 1000u));
    return 0;
}

static int case_release_on_first_spin(void)
{
    reset_fakes();
    s_held_reads = 1u; /* the sample sees the hold; the loop sees the release */

    den_boot_dfu_wait(fake_wheel, fake_now);
    CHECK_EQ(s_reads, 2u);
    return 0;
}

static int case_without_clock(void)
{
    reset_fakes();

    /* No counter: no settle wait, one sample, and no spin when not held. */
    den_boot_dfu_wait(fake_wheel, NULL);
    CHECK_EQ(s_reads, 1u);
    CHECK_EQ(s_now_calls, 0u);

    /* A held wheel is still seen without a counter. */
    reset_fakes();
    s_held_reads = 50u;
    den_boot_dfu_wait(fake_wheel, NULL);
    CHECK_EQ(s_reads, 51u);
    CHECK_EQ(s_now_calls, 0u);
    return 0;
}

static int case_null_wheel(void)
{
    reset_fakes();

    /* A check that cannot read must not stop the boot. */
    den_boot_dfu_wait(NULL, fake_now);
    CHECK_EQ(s_reads, 0u);
    return 0;
}

static const struct den_test_case cases[] =
{
    { "not held", case_not_held },
    { "partial hold", case_partial_hold },
    { "hold releases", case_hold_releases },
    { "release on first spin", case_release_on_first_spin },
    { "without a clock", case_without_clock },
    { "null wheel", case_null_wheel }
};

int main(void)
{
    return den_test_run("boot dfu", cases,
                        (int)(sizeof cases / sizeof cases[0]));
}
