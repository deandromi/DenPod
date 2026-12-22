/* Host suite: the 6G ATA block's power sequence and its 16-bit PIO port.
 *
 * `den_ata_6g.c` is the HAL's ATA module: it owns the register map, the power
 * sequence the donor's `ata_power_up()` describes, and the byte-at-a-time view of
 * one 16-bit latch. The protocol above it is not here — that is
 * `shared/services/storage/den_ata.c`, and this suite stops at the port boundary
 * the storage adapter will name.
 *
 * The register file is a model, not a copy of the code: ARM (bit 1) says the
 * controller will accept an access, DATA (bit 0) says the word is in the latch,
 * a register read latches the word, and reading RDATA completes the transfer and
 * re-arms. That order is what `port_read_word` depends on, so a model that got
 * it wrong would hang instead of failing — which is why the timeout flag is
 * tested by stalling each half of the handshake separately.
 *
 * The power sequence writes the exact donor sequence, so the test asserts the
 * exact stores, their order, the delays between them, and that PCON10's upper
 * pins survive. What this cannot say is that a 6G drive answers the same way
 * (§14.5): the wire, the pin mux and the timings are the device's and wait for a
 * bench (§14.7).
 *
 * This binary is standalone: it links `den_ata_6g.c`, `den_clock.c` and the
 * lane's `den_fake_clock.c`. The two den_hw functions below are its whole fake
 * HAL; the clock gate reaches them in every case, and the last case uses them for
 * the ATA block too to prove that a cleared `den_ata_6g` is the device binding.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "den_ata_6g.h"
#include "den_check.h"
#include "den_clock.h"
#include "den_fake_clock.h"

/* --- the model's register map ---------------------------------------------
 *
 * The addresses are the controller's (`den_ata_6g.c` names the same block for
 * this SoC); they are repeated here because a model of hardware names hardware,
 * and a public header that exported them would put a register map in a contract
 * (§12.3 keeps addresses in the HAL and in its own file).
 */
#define FAKE_ATA_BASE 0x38700000u
#define FAKE_PIO_CONTROL (FAKE_ATA_BASE + 0x00u)
#define FAKE_PIO_COMMAND (FAKE_ATA_BASE + 0x08u)
#define FAKE_PIO_SWRST (FAKE_ATA_BASE + 0x0cu)
#define FAKE_PIO_CFG (FAKE_ATA_BASE + 0x18u)
#define FAKE_PIO_TIME (FAKE_ATA_BASE + 0x2cu)
#define FAKE_PIO_DTR (FAKE_ATA_BASE + 0x54u)
#define FAKE_PIO_FED (FAKE_ATA_BASE + 0x58u)
#define FAKE_PIO_SCR (FAKE_ATA_BASE + 0x5cu)
#define FAKE_PIO_LLR (FAKE_ATA_BASE + 0x60u)
#define FAKE_PIO_LMR (FAKE_ATA_BASE + 0x64u)
#define FAKE_PIO_LHR (FAKE_ATA_BASE + 0x68u)
#define FAKE_PIO_DVR (FAKE_ATA_BASE + 0x6cu)
#define FAKE_PIO_CSD (FAKE_ATA_BASE + 0x70u)
#define FAKE_PIO_DAD (FAKE_ATA_BASE + 0x74u)
#define FAKE_PIO_READY (FAKE_ATA_BASE + 0x78u)
#define FAKE_PIO_RDATA (FAKE_ATA_BASE + 0x7cu)

#define FAKE_PCON7 0x3cf000e0u
#define FAKE_PCON8 0x3cf00100u
#define FAKE_PCON9 0x3cf00120u
#define FAKE_PCON10 0x3cf00140u
#define FAKE_PWRCON0 0x3c500048u

#define FAKE_READY_ARM 0x00000002u
#define FAKE_READY_DATA 0x00000001u

#define FAKE_LOG_MAX 32u

typedef struct fake_log_entry
{
    uint32_t address;
    uint32_t value;
    uint32_t ms;
} fake_log_entry;

typedef struct fake_mmio
{
    uint32_t ready;         /* what READY answers, bit for bit */
    uint32_t rdata;         /* the word the latch holds */
    uint32_t pcon10;        /* the pins PCON10 already owned */

    uint32_t reads;         /* armed register accesses that latched a word */
    uint32_t last_read;
    uint32_t rdata_reads;   /* completed transfers */
    uint32_t writes;        /* ATA stores that were armed */
    uint32_t last_write;
    uint32_t last_value;
    uint32_t ready_reads;
    uint32_t command_writes;

    uint8_t data_stall;     /* the latch read never asserts DATA */
    uint8_t never_arm;      /* a store no longer asserts ARM */

    fake_log_entry write_log[FAKE_LOG_MAX];
    uint32_t write_log_count;
} fake_mmio;

/* The fake clock is shared by the two power cases; a write records the clock it
 * happened at, which is how the donor's delays are asserted as delays rather
 * than as a total the sequence could have spent anywhere. */
static uint32_t s_fake_ms;
static uint32_t s_slow_clock_countdown;

static uint32_t fake_clock(void *context)
{
    (void)context;
    s_fake_ms++;
    return s_fake_ms;
}

static uint32_t frozen_clock(void *context)
{
    (void)context;
    return 0u;
}

static uint32_t slow_clock(void *context)
{
    (void)context;
    if (s_slow_clock_countdown == 0u)
    {
        s_fake_ms++;
        s_slow_clock_countdown = 120000u;
    }
    s_slow_clock_countdown--;
    return s_fake_ms;
}

/* --- the two den_hw functions this binary needs --------------------------- */

static uint32_t s_hw_reads;
static uint32_t s_hw_writes;
static uint32_t s_hw_last_address;
static uint32_t s_hw_last_value;
static uint32_t s_hw_ready;

uint32_t den_hw_read32(uint32_t address)
{
    s_hw_reads++;
    if ((address >= FAKE_PWRCON0) && (address < (FAKE_PWRCON0 + 8u)))
    {
        /* The lane's shared gate model names the address it owns, so a driver
         * that invented a second PWRCON word would abort here rather than read
         * zero and pass. */
        return den_fake_clock_read(address);
    }
    if (address == FAKE_PIO_READY)
    {
        return s_hw_ready;
    }
    return 0u;
}

void den_hw_write32(uint32_t address, uint32_t value)
{
    s_hw_writes++;
    s_hw_last_address = address;
    s_hw_last_value = value;
    if ((address >= FAKE_PWRCON0) && (address < (FAKE_PWRCON0 + 8u)))
    {
        den_fake_clock_write(address, value);
    }
}

/* --- the model's behaviour ------------------------------------------------ */

static uint32_t fake_read(void *context, uint32_t address)
{
    fake_mmio *fake = (fake_mmio *)context;

    if (address == FAKE_PIO_READY)
    {
        fake->ready_reads++;
        return fake->ready;
    }
    if (address == FAKE_PIO_RDATA)
    {
        fake->rdata_reads++;
        /* The transfer is complete: the controller re-arms for the next one. */
        fake->ready = FAKE_READY_ARM;
        return fake->rdata;
    }
    if (address == FAKE_PCON10)
    {
        return fake->pcon10;
    }
    if ((address >= FAKE_ATA_BASE) && (address < (FAKE_ATA_BASE + 0x80u)))
    {
        /* An armed register access latches the word. The value the load returns
         * is not what the port reads — the port reads RDATA after DATA is
         * raised — which is exactly the donor's CBR read. */
        fake->reads++;
        fake->last_read = address;
        if (fake->data_stall == 0u)
        {
            fake->ready = FAKE_READY_DATA;
        }
        return 0u;
    }
    return 0u;
}

static void fake_write(void *context, uint32_t address, uint32_t value)
{
    fake_mmio *fake = (fake_mmio *)context;

    if (fake->write_log_count < FAKE_LOG_MAX)
    {
        fake_log_entry *entry = &fake->write_log[fake->write_log_count];

        entry->address = address;
        entry->value = value;
        entry->ms = s_fake_ms;
        fake->write_log_count++;
    }

    if (address == FAKE_PCON10)
    {
        fake->pcon10 = value;
        return;
    }
    if ((address < FAKE_ATA_BASE) || (address >= (FAKE_ATA_BASE + 0x80u)))
    {
        return;
    }

    fake->writes++;
    fake->last_write = address;
    fake->last_value = value;
    if (address == FAKE_PIO_COMMAND)
    {
        fake->command_writes++;
    }
    /* A store is an access the controller accepted: the port may arm again,
     * unless the case is modelling a block that stopped answering. */
    if (fake->never_arm == 0u)
    {
        fake->ready = FAKE_READY_ARM;
    }
}

static void fake_reset(fake_mmio *fake, uint32_t pcon10)
{
    memset(fake, 0, sizeof *fake);
    fake->ready = FAKE_READY_ARM;
    fake->pcon10 = pcon10;
    s_fake_ms = 0u;
    s_slow_clock_countdown = 0u;
}

static void fake_bind(den_ata_6g *dev, fake_mmio *fake)
{
    den_ata_6g_mmio mmio;

    mmio.context = fake;
    mmio.read32 = fake_read;
    mmio.write32 = fake_write;
    DEN_CHECK_EQ(den_ata_6g_bind(dev, mmio), DEN_OK);
}

static void hw_reset(void)
{
    s_hw_reads = 0u;
    s_hw_writes = 0u;
    s_hw_last_address = 0u;
    s_hw_last_value = 0u;
    s_hw_ready = FAKE_READY_ARM;
    den_fake_clock_reset();
}

/* --- the port -------------------------------------------------------------
 *
 * One word, two bytes: the split is the whole reason this module exists, because
 * the protocol above reads an ATA task file a byte at a time and the controller
 * latches 16 bits at a time.
 */
static int case_port_bridge(void)
{
    den_ata_6g dev;
    fake_mmio fake;

    memset(&dev, 0, sizeof dev);
    fake_reset(&fake, 0x12340000u);
    fake_bind(&dev, &fake);

    /* A task-file byte: one ARM, one armed read of the register, one DATA, and
     * the byte comes from RDATA — not from the register access's own value. */
    fake.ready = FAKE_READY_ARM;
    fake.rdata = 0xbeefu;
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, DEN_ATA_6G_REG_STATUS), 0xefu);
    DEN_CHECK_EQ(fake.last_read, FAKE_PIO_CSD);
    DEN_CHECK_EQ(fake.reads, 1u);
    DEN_CHECK_EQ(fake.rdata_reads, 1u);
    DEN_CHECK_EQ(dev.port_timeout, 0u);

    /* The data register is 16 bits and the protocol reads bytes: the low byte
     * first, then the high half out of the latch, and one bus access for the
     * word rather than one per byte. */
    fake.rdata = 0x1234u;
    fake.reads = 0u;
    dev.half = 0u;
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, DEN_ATA_6G_REG_DATA), 0x34u);
    DEN_CHECK_EQ(fake.last_read, FAKE_PIO_DTR);
    DEN_CHECK_EQ(fake.reads, 1u);
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, DEN_ATA_6G_REG_DATA), 0x12u);
    DEN_CHECK_EQ(fake.reads, 1u);
    DEN_CHECK_EQ(dev.half, 0u);

    /* The same latch in the other direction: two writes, one store, low byte in
     * the low half. */
    fake.writes = 0u;
    den_ata_6g_out8(&dev, DEN_ATA_6G_REG_DATA, 0x34u);
    DEN_CHECK_EQ(fake.writes, 0u);
    den_ata_6g_out8(&dev, DEN_ATA_6G_REG_DATA, 0x12u);
    DEN_CHECK_EQ(fake.writes, 1u);
    DEN_CHECK_EQ(fake.last_write, FAKE_PIO_DTR);
    DEN_CHECK_EQ(fake.last_value, 0x1234u);

    /* Every other register is one 16-bit access zero-extended: error/features,
     * count, the four LBA bytes, status/command and device control. */
    {
        static const struct
        {
            uint8_t reg;
            uint32_t address;
        } task_file[] = {
            { DEN_ATA_6G_REG_ERROR, FAKE_PIO_FED },
            { DEN_ATA_6G_REG_COUNT, FAKE_PIO_SCR },
            { DEN_ATA_6G_REG_LBA0, FAKE_PIO_LLR },
            { DEN_ATA_6G_REG_LBA1, FAKE_PIO_LMR },
            { DEN_ATA_6G_REG_LBA2, FAKE_PIO_LHR },
            { DEN_ATA_6G_REG_LBA3, FAKE_PIO_DVR },
            { DEN_ATA_6G_REG_STATUS, FAKE_PIO_CSD },
            { DEN_ATA_6G_REG_ALT_STATUS, FAKE_PIO_DAD }
        };
        uint32_t i;

        for (i = 0u; i < (uint32_t)(sizeof task_file / sizeof task_file[0]); i++)
        {
            uint8_t byte = (uint8_t)(0x10u + i);

            den_ata_6g_out8(&dev, task_file[i].reg, byte);
            DEN_CHECK_EQ(fake.last_write, task_file[i].address);
            DEN_CHECK_EQ(fake.last_value, byte);

            fake.rdata = (uint32_t)byte | 0xab00u;
            DEN_CHECK_EQ(den_ata_6g_in8(&dev, task_file[i].reg), byte);
            DEN_CHECK_EQ(fake.last_read, task_file[i].address);
            DEN_CHECK_EQ(dev.port_timeout, 0u);
        }
    }

    /* The settle is the donor's CBR read of the device-control register: an
     * armed access and a completed handshake, not a delay loop. */
    fake.reads = 0u;
    fake.rdata_reads = 0u;
    fake.rdata = 0x0000u;
    den_ata_6g_settle(&dev);
    DEN_CHECK_EQ(fake.last_read, FAKE_PIO_DAD);
    DEN_CHECK_EQ(fake.reads, 1u);
    DEN_CHECK_EQ(fake.rdata_reads, 1u);
    DEN_CHECK_EQ(dev.port_timeout, 0u);

    /* A register number outside the task file is not an access. */
    fake.reads = 0u;
    fake.writes = 0u;
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, (uint8_t)DEN_ATA_6G_REG_LAST), 0xffu);
    den_ata_6g_out8(&dev, (uint8_t)DEN_ATA_6G_REG_LAST, 0xecu);
    DEN_CHECK_EQ(fake.reads, 0u);
    DEN_CHECK_EQ(fake.writes, 0u);

    /* Nothing to drive: the port answers the way a floating bus would and does
     * not touch a seam that does not exist. */
    DEN_CHECK_EQ(den_ata_6g_in8(NULL, DEN_ATA_6G_REG_STATUS), 0xffu);
    den_ata_6g_out8(NULL, DEN_ATA_6G_REG_STATUS, 0xecu);
    den_ata_6g_settle(NULL);

    /* The latch clear is what a new transfer calls: half a word from a failed
     * one must not become the low byte of the next. */
    dev.half = 1u;
    dev.word = 0xbeefu;
    dev.port_timeout = 1u;
    den_ata_6g_latch_clear(&dev);
    DEN_CHECK_EQ(dev.half, 0u);
    DEN_CHECK_EQ(dev.word, 0u);
    DEN_CHECK_EQ(dev.port_timeout, 0u);
    den_ata_6g_latch_clear(NULL);
    return 0;
}

/* The three ways a handshake can fail, each with the flag the protocol above
 * reads instead of trusting a word the controller never sent. */
static int case_port_timeouts(void)
{
    den_ata_6g dev;
    fake_mmio fake;

    memset(&dev, 0, sizeof dev);
    fake_reset(&fake, 0x12340000u);
    fake_bind(&dev, &fake);

    /* No ARM: nothing was armed, so nothing may be read, and the flag says so. */
    fake.ready = 0u;
    fake.reads = 0u;
    fake.rdata_reads = 0u;
    dev.port_timeout = 0u;
    dev.half = 0u;
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, DEN_ATA_6G_REG_COUNT), 0xffu);
    DEN_CHECK_EQ(dev.port_timeout, 1u);
    DEN_CHECK_EQ(fake.reads, 0u);
    DEN_CHECK_EQ(fake.rdata_reads, 0u);

    /* A DATA read that timed out leaves a half-word of 0xffff; the next call
     * completes it and returns to a word boundary rather than shifting the
     * bytes of the next transfer by one. */
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, DEN_ATA_6G_REG_DATA), 0xffu);
    DEN_CHECK_EQ(dev.half, 1u);
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, DEN_ATA_6G_REG_DATA), 0xffu);
    DEN_CHECK_EQ(dev.half, 0u);

    /* ARM but no DATA: the register access latched nothing, so RDATA is not
     * read. A stale RDATA would be the previous transfer's word. */
    den_ata_6g_latch_clear(&dev);
    fake.ready = FAKE_READY_ARM;
    fake.data_stall = 1u;
    fake.reads = 0u;
    fake.rdata_reads = 0u;
    DEN_CHECK_EQ(den_ata_6g_in8(&dev, DEN_ATA_6G_REG_COUNT), 0xffu);
    DEN_CHECK_EQ(dev.port_timeout, 1u);
    DEN_CHECK_EQ(fake.reads, 1u);
    DEN_CHECK_EQ(fake.rdata_reads, 0u);

    /* The settle path reports the same failure, which is how a dead port is
     * caught before the first IDENTIFY byte. */
    den_ata_6g_latch_clear(&dev);
    fake.reads = 0u;
    den_ata_6g_settle(&dev);
    DEN_CHECK_EQ(dev.port_timeout, 1u);
    DEN_CHECK_EQ(fake.rdata_reads, 0u);

    /* An un-armed write is dropped by the controller, so the port must not let
     * the protocol believe a task-file byte landed. */
    den_ata_6g_latch_clear(&dev);
    fake.ready = 0u;
    fake.writes = 0u;
    den_ata_6g_out8(&dev, DEN_ATA_6G_REG_STATUS, 0xecu);
    DEN_CHECK_EQ(dev.port_timeout, 1u);
    DEN_CHECK_EQ(fake.writes, 0u);

    /* The high half of a DATA write needs its own ARM; a stall there drops the
     * whole word and never stores half of it. */
    den_ata_6g_latch_clear(&dev);
    fake.data_stall = 0u;
    fake.ready = FAKE_READY_ARM;
    den_ata_6g_out8(&dev, DEN_ATA_6G_REG_DATA, 0x34u);
    fake.ready = 0u;
    fake.writes = 0u;
    den_ata_6g_out8(&dev, DEN_ATA_6G_REG_DATA, 0x12u);
    DEN_CHECK_EQ(dev.port_timeout, 1u);
    DEN_CHECK_EQ(dev.half, 0u);
    DEN_CHECK_EQ(fake.writes, 0u);

    /* The bind refuses a seam it could not call, before a register is touched. */
    {
        den_ata_6g_mmio missing;

        missing.context = NULL;
        missing.read32 = NULL;
        missing.write32 = NULL;
        DEN_CHECK_EQ(den_ata_6g_bind(&dev, missing), DEN_ERR_ARGUMENT);
        DEN_CHECK_EQ(den_ata_6g_bind(NULL, missing), DEN_ERR_ARGUMENT);
    }
    return 0;
}

/* The donor's power sequence: the exact stores, in order, with the delays between
 * them, PCON10's upper pins kept, gate 5 cleared, and DMA stopped only once the
 * controller is armed. */
static int case_power_up(void)
{
    static const fake_log_entry expected[] = {
        { FAKE_PCON7, 0x44444444u, 0u },
        { FAKE_PCON8, 0x44444444u, 0u },
        { FAKE_PCON9, 0x44444444u, 0u },
        { FAKE_PCON10, 0x12344444u, 0u },
        { FAKE_PIO_CFG, 0x00000001u, 0u },
        { FAKE_PIO_CFG, 0x00000000u, 0u },
        { FAKE_PIO_SWRST, 0x00000001u, 0u },
        { FAKE_PIO_SWRST, 0x00000000u, 0u },
        { FAKE_PIO_CONTROL, 0x00000001u, 0u },
        { FAKE_PIO_TIME, 0x000191f7u, 0u },
        { FAKE_PIO_LHR, 0x00000000u, 0u },
        { FAKE_PIO_CFG, 0x00000040u, 0u },
        { FAKE_PIO_COMMAND, 0x00000002u, 0u }
    };
    den_ata_6g dev;
    fake_mmio fake;
    uint32_t i;

    memset(&dev, 0, sizeof dev);
    fake_reset(&fake, 0x12340000u);
    fake_bind(&dev, &fake);
    hw_reset();

    DEN_CHECK_EQ(den_ata_6g_power_up(&dev, fake_clock, NULL), DEN_OK);

    DEN_CHECK_EQ(fake.write_log_count,
             (uint32_t)(sizeof expected / sizeof expected[0]));
    for (i = 0u; (i < fake.write_log_count)
                 && (i < (uint32_t)(sizeof expected / sizeof expected[0]));
         i++)
    {
        DEN_CHECK_EQ(fake.write_log[i].address, expected[i].address);
        DEN_CHECK_EQ(fake.write_log[i].value, expected[i].value);
    }

    /* The five donor delays are between the stores they separate, not merely
     * somewhere in a total: 10 ms after each reset write, 100 ms after the
     * de-assert, 200 ms after the enable. */
    DEN_CHECK(fake.write_log[5].ms - fake.write_log[4].ms >= 10u);
    DEN_CHECK(fake.write_log[7].ms - fake.write_log[6].ms >= 10u);
    DEN_CHECK(fake.write_log[8].ms - fake.write_log[7].ms >= 100u);
    DEN_CHECK(fake.write_log[9].ms - fake.write_log[8].ms >= 200u);
    DEN_CHECK(fake.write_log[9].ms >= 330u);

    /* Gate 5 is enabled through den_clock: the write is one PWRCON word and the
     * bit is cleared, because a set bit masks a gate off. */
    DEN_CHECK_EQ(s_hw_writes, 1u);
    DEN_CHECK_EQ(s_hw_last_address, FAKE_PWRCON0);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 1);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE + 1u), 0);

    /* The sequence ends with the DMA stop, and only after READY armed. */
    DEN_CHECK_EQ(fake.last_write, FAKE_PIO_COMMAND);
    DEN_CHECK_EQ(fake.last_value, 0x00000002u);
    DEN_CHECK_EQ(fake.command_writes, 1u);
    DEN_CHECK(fake.ready_reads > 0u);
    DEN_CHECK_EQ(dev.port_timeout, 0u);
    DEN_CHECK_EQ(dev.half, 0u);
    DEN_CHECK_EQ(dev.word, 0u);
    return 0;
}

/* A controller that never arms is a refusal (§10.9), and it is refused before
 * the DMA stop — the sequence does not write a command to a block that is not
 * answering. */
static int case_power_refusal(void)
{
    den_ata_6g dev;
    fake_mmio fake;

    memset(&dev, 0, sizeof dev);
    fake_reset(&fake, 0x12340000u);
    fake_bind(&dev, &fake);
    fake.never_arm = 1u;
    fake.ready = 0u;

    DEN_CHECK_EQ(den_ata_6g_power_up(&dev, fake_clock, NULL), DEN_ERR_TIMEOUT);
    DEN_CHECK_EQ(fake.command_writes, 0u);
    DEN_CHECK_EQ(fake.last_write, FAKE_PIO_SWRST);
    DEN_CHECK_EQ(fake.last_value, 0u);
    DEN_CHECK_EQ(fake.write_log_count, 14u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 0);

    /* Nothing to power, and nothing to tell the time with: an argument, before
     * a register is touched. */
    fake_reset(&fake, 0x12340000u);
    fake_bind(&dev, &fake);
    DEN_CHECK_EQ(den_ata_6g_power_up(NULL, fake_clock, NULL), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(den_ata_6g_power_up(&dev, NULL, NULL), DEN_ERR_ARGUMENT);
    DEN_CHECK_EQ(fake.write_log_count, 0u);
    return 0;
}

static int case_delay_bound_scales_with_milliseconds(void)
{
    den_ata_6g dev;
    fake_mmio fake;

    memset(&dev, 0, sizeof dev);
    fake_reset(&fake, 0x12340000u);
    fake_bind(&dev, &fake);
    hw_reset();

    /* One ms takes 120,000 clock reads: the first 10 ms needs 1.2 million,
     * beyond the old fixed million-poll cap. The per-ms bound lets the healthy
     * sequence finish instead of reporting a spurious timeout. */
    DEN_CHECK_EQ(den_ata_6g_power_up(&dev, slow_clock, NULL), DEN_OK);
    DEN_CHECK(s_fake_ms >= 330u);
    DEN_CHECK_EQ(fake.command_writes, 1u);
    return 0;
}

static int case_frozen_clock_refusal(void)
{
    den_ata_6g dev;
    fake_mmio fake;

    memset(&dev, 0, sizeof dev);
    fake_reset(&fake, 0x12340000u);
    fake_bind(&dev, &fake);
    hw_reset();

    DEN_CHECK_EQ(den_ata_6g_power_up(&dev, frozen_clock, NULL),
                 DEN_ERR_TIMEOUT);
    /* A clock that never advances refuses the first delay. The failure path
     * releases both resets and closes the gate before returning. */
    DEN_CHECK_EQ(fake.write_log_count, 7u);
    DEN_CHECK_EQ(fake.last_write, FAKE_PIO_SWRST);
    DEN_CHECK_EQ(fake.last_value, 0u);
    DEN_CHECK_EQ(fake.command_writes, 0u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 0);
    return 0;
}

/* A cleared `den_ata_6g` is the device binding: no mmio means the den_hw seam,
 * so the image does not have to name the two functions to use the module. This
 * is the one case the standalone binary can run for that promise; the addresses
 * still have to be proven on a device. */
static int case_den_hw_fallback(void)
{
    den_ata_6g dev;

    memset(&dev, 0, sizeof dev);
    hw_reset();

    DEN_CHECK_EQ(den_ata_6g_power_up(&dev, fake_clock, NULL), DEN_OK);
    /* Four PCON stores, one gate store and nine ATA stores; the last is the DMA
     * stop, which is the only one this case can name without a model. */
    DEN_CHECK_EQ(s_hw_writes, 14u);
    DEN_CHECK_EQ(s_hw_last_address, FAKE_PIO_COMMAND);
    DEN_CHECK_EQ(s_hw_last_value, 0x00000002u);
    DEN_CHECK(s_hw_reads > 0u);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 1);
    return 0;
}

/* The shutdown is only the clock gate: on, then gated off through the same
 * den_clock model the power sequence enables it through, and idempotent. */
static int case_shutdown(void)
{
    hw_reset();
    DEN_CHECK_EQ(den_clock_enable(DEN_ATA_6G_CLOCK_GATE), DEN_OK);
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 1);
    den_ata_6g_shutdown();
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 0);
    den_ata_6g_shutdown();
    DEN_CHECK_EQ(den_fake_clock_enabled(DEN_ATA_6G_CLOCK_GATE), 0);
    return 0;
}

int main(void)
{
    (void)case_shutdown();
    (void)case_port_bridge();
    (void)case_port_timeouts();
    (void)case_power_up();
    (void)case_power_refusal();
    (void)case_delay_bound_scales_with_milliseconds();
    (void)case_frozen_clock_refusal();
    (void)case_den_hw_fallback();
    return den_check_report("test_ata_6g");
}
