/* den_ata_6g.c — see den_ata_6g.h.
 *
 * The sequence and the register map are the donor's (`firmware/target/arm/
 * s5l8702/ipod6g/storage_ata-6g.c`, emCORE's `s5l8702.h` for the block), carried
 * as knowledge of a chip rather than a design (§12.5, §16.6). What is ours is the
 * bound: every READY handshake is counted and a limit reached is a refusal
 * (§10.9), never a longer wait.
 *
 * §12.17: the register file is behind `den_ata_6g_mmio` so this same source is
 * compiled twice — once with the seam pointed at `den_hw_read32`/`write32` for
 * the device, once against a model in `tests/host/hal/test_ata_6g.c`. A zeroed
 * seam is the device binding, which is why `power_up` works on a struct that was
 * only cleared: every access falls back to the den_hw functions.
 */
#include "den_ata_6g.h"

#include <stddef.h>

#include "den_clock.h"
#include "den_hw.h"

/* The S5L8702 ATA controller block. Source: `s5l87xx.h` ATA_BASE 0x38700000 and
 * the donor's `ATA_PIO_*` offsets. */
#define DEN_ATA_6G_BASE 0x38700000u
#define DEN_ATA_6G_CONTROL (DEN_ATA_6G_BASE + 0x00u)
#define DEN_ATA_6G_COMMAND (DEN_ATA_6G_BASE + 0x08u)
#define DEN_ATA_6G_SWRST (DEN_ATA_6G_BASE + 0x0cu)
#define DEN_ATA_6G_CFG (DEN_ATA_6G_BASE + 0x18u)
#define DEN_ATA_6G_PIO_TIME (DEN_ATA_6G_BASE + 0x2cu)
#define DEN_ATA_6G_PIO_DTR (DEN_ATA_6G_BASE + 0x54u) /* data, 16 bits at a time */
#define DEN_ATA_6G_PIO_FED (DEN_ATA_6G_BASE + 0x58u) /* features / error */
#define DEN_ATA_6G_PIO_SCR (DEN_ATA_6G_BASE + 0x5cu) /* sector count */
#define DEN_ATA_6G_PIO_LLR (DEN_ATA_6G_BASE + 0x60u) /* LBA low */
#define DEN_ATA_6G_PIO_LMR (DEN_ATA_6G_BASE + 0x64u) /* LBA mid */
#define DEN_ATA_6G_PIO_LHR (DEN_ATA_6G_BASE + 0x68u) /* LBA high */
#define DEN_ATA_6G_PIO_DVR (DEN_ATA_6G_BASE + 0x6cu) /* device / head */
#define DEN_ATA_6G_PIO_CSD (DEN_ATA_6G_BASE + 0x70u) /* command, status read */
#define DEN_ATA_6G_PIO_DAD (DEN_ATA_6G_BASE + 0x74u) /* device control */
#define DEN_ATA_6G_PIO_READY (DEN_ATA_6G_BASE + 0x78u)
#define DEN_ATA_6G_PIO_RDATA (DEN_ATA_6G_BASE + 0x7cu)

/* GPIO port configuration. PCON7..10 select the ATA function on each pin; the
 * donor writes the same 0x4444 per nibble and keeps the upper pins of PCON10
 * because that register also carries pins this block does not own. */
#define DEN_ATA_6G_PCON7 0x3cf000e0u
#define DEN_ATA_6G_PCON8 0x3cf00100u
#define DEN_ATA_6G_PCON9 0x3cf00120u
#define DEN_ATA_6G_PCON10 0x3cf00140u
#define DEN_ATA_6G_PCON_ATA 0x44444444u
#define DEN_ATA_6G_PCON10_KEEP 0xffff0000u
#define DEN_ATA_6G_PCON10_ATA 0x00004444u

/* The controller's control register: BIT(0) enables it, which is the write the
 * donor makes (`ATA_CONTROL = BIT(0)`). BIT(1) is the clock-down status, read
 * back rather than written. nIEN belongs to the task file's device control
 * (`PIO_DAD`), not here. */
#define DEN_ATA_6G_CONTROL_ENABLE 0x00000001u
#define DEN_ATA_6G_CFG_RESET 0x00000001u
#define DEN_ATA_6G_CFG_PIO16 0x00000040u
#define DEN_ATA_6G_SWRST_RESET 0x00000001u

/* Stop any DMA the previous stage left armed before the first PIO access
 * (`ATA_COMMAND = BIT(1)`, `storage_ata-6g.c:945-946`). */
#define DEN_ATA_6G_COMMAND_STOP_DMA 0x00000002u

/* The donor's conservative PIO timing. UDMA/MDMA negotiation is skipped on
 * purpose: the boot's whole budget is 300 ms and sectors at the slow timing cost
 * microseconds, while a mistimed fast mode costs a retry. */
#define DEN_ATA_6G_PIO_TIME_VALUE 0x000191f7u

/* The PIO handshake's two bits. ARM says the controller will accept the next
 * access; DATA says the word is in the latch. */
#define DEN_ATA_6G_READY_ARM 0x00000002u
#define DEN_ATA_6G_READY_DATA 0x00000001u

/* One spin budget per handshake half, and per requested millisecond of a
 * caller-clock wait. The donor yields inside unbounded loops; a single-threaded
 * boot has nothing to yield to, so each loop is counted and reaching the count
 * is a refusal (§10.9). This is a chosen poll bound, not a hardware timing
 * measurement. Scaling the wait bound with `ms` keeps a healthy long delay from
 * timing out merely because it was asked to wait longer. */
#define DEN_ATA_6G_SPIN_LIMIT 1000000u

/* The register file in task-file order. The DATA entry is the 16-bit latch the
 * two byte functions split; every other entry is a 16-bit register read and
 * written zero-extended. */
static const uint32_t den_ata_6g_pio_address[DEN_ATA_6G_REG_LAST] = {
    DEN_ATA_6G_PIO_DTR, DEN_ATA_6G_PIO_FED, DEN_ATA_6G_PIO_SCR,
    DEN_ATA_6G_PIO_LLR, DEN_ATA_6G_PIO_LMR, DEN_ATA_6G_PIO_LHR,
    DEN_ATA_6G_PIO_DVR, DEN_ATA_6G_PIO_CSD, DEN_ATA_6G_PIO_DAD
};

static uint32_t ata_read32(den_ata_6g *dev, uint32_t address)
{
    if (dev->mmio.read32 != NULL)
    {
        return dev->mmio.read32(dev->mmio.context, address);
    }
    return den_hw_read32(address);
}

static void ata_write32(den_ata_6g *dev, uint32_t address, uint32_t value)
{
    if (dev->mmio.write32 != NULL)
    {
        dev->mmio.write32(dev->mmio.context, address, value);
        return;
    }
    den_hw_write32(address, value);
}

/* Milliseconds of the caller's clock, waited out here. The clock wraps (§1.2),
 * so the difference is unsigned and a wrap costs nothing. A frozen clock is a
 * timeout after the chosen per-millisecond poll bound, never an unbounded spin.
 * The HAL does not own time; the caller supplies the clock. */
static den_err wait_ms(uint32_t (*clock_ms)(void *), void *context, uint32_t ms)
{
    uint64_t scaled;
    uint32_t limit;
    uint32_t start;
    uint32_t spin;

    if (ms == 0u)
    {
        return DEN_OK;
    }
    scaled = (uint64_t)ms * (uint64_t)DEN_ATA_6G_SPIN_LIMIT;
    limit = (scaled > (uint64_t)0xFFFFFFFFu)
            ? 0xFFFFFFFFu : (uint32_t)scaled;
    start = clock_ms(context);
    for (spin = 0u; spin < limit; spin++)
    {
        if ((uint32_t)(clock_ms(context) - start) >= ms)
        {
            return DEN_OK;
        }
    }
    return DEN_ERR_TIMEOUT;
}

den_err den_ata_6g_bind(den_ata_6g *dev, den_ata_6g_mmio mmio)
{
    if ((dev == NULL) || (mmio.read32 == NULL) || (mmio.write32 == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }
    dev->mmio = mmio;
    den_ata_6g_latch_clear(dev);
    return DEN_OK;
}

void den_ata_6g_latch_clear(den_ata_6g *dev)
{
    if (dev == NULL)
    {
        return;
    }
    dev->word = 0u;
    dev->half = 0u;
    dev->port_timeout = 0u;
}

static den_err ata_power_up_refused(den_ata_6g *dev, den_err error)
{
    /* A failed power-up must not leave the block reset or its gate running.
     * Cleanup is best-effort and preserves the original refusal. */
    ata_write32(dev, DEN_ATA_6G_CFG, 0u);
    ata_write32(dev, DEN_ATA_6G_SWRST, 0u);
    (void)den_clock_disable(DEN_ATA_6G_CLOCK_GATE);
    return error;
}

den_err den_ata_6g_power_up(den_ata_6g *dev, uint32_t (*clock_ms)(void *),
                            void *clock_ctx)
{
    uint32_t pcon10;
    uint32_t spin;
    den_err err;

    if ((dev == NULL) || (clock_ms == NULL))
    {
        return DEN_ERR_ARGUMENT;
    }

    /* A power-up is a new port; a half-word left by whatever ran before this
     * image is not the first byte of the next IDENTIFY. */
    den_ata_6g_latch_clear(dev);

    ata_write32(dev, DEN_ATA_6G_PCON7, DEN_ATA_6G_PCON_ATA);
    ata_write32(dev, DEN_ATA_6G_PCON8, DEN_ATA_6G_PCON_ATA);
    ata_write32(dev, DEN_ATA_6G_PCON9, DEN_ATA_6G_PCON_ATA);
    pcon10 = ata_read32(dev, DEN_ATA_6G_PCON10);
    ata_write32(dev, DEN_ATA_6G_PCON10,
                (pcon10 & DEN_ATA_6G_PCON10_KEEP) | DEN_ATA_6G_PCON10_ATA);

    /* Ungate the controller: a set bit masks the gate off (den_clock.h). */
    if (den_clock_enable(DEN_ATA_6G_CLOCK_GATE) != DEN_OK)
    {
        return DEN_ERR_STATE;
    }

    /* Both resets, with the donor's delays. The writes to zero are as much part
     * of the sequence as the writes to one: a reset left asserted is a block
     * that never answers. */
    ata_write32(dev, DEN_ATA_6G_CFG, DEN_ATA_6G_CFG_RESET);
    err = wait_ms(clock_ms, clock_ctx, 10u);
    if (err != DEN_OK)
    {
        return ata_power_up_refused(dev, err);
    }
    ata_write32(dev, DEN_ATA_6G_CFG, 0u);
    err = wait_ms(clock_ms, clock_ctx, 10u);
    if (err != DEN_OK)
    {
        return ata_power_up_refused(dev, err);
    }

    ata_write32(dev, DEN_ATA_6G_SWRST, DEN_ATA_6G_SWRST_RESET);
    err = wait_ms(clock_ms, clock_ctx, 10u);
    if (err != DEN_OK)
    {
        return ata_power_up_refused(dev, err);
    }
    ata_write32(dev, DEN_ATA_6G_SWRST, 0u);
    err = wait_ms(clock_ms, clock_ctx, 100u);
    if (err != DEN_OK)
    {
        return ata_power_up_refused(dev, err);
    }

    ata_write32(dev, DEN_ATA_6G_CONTROL, DEN_ATA_6G_CONTROL_ENABLE);
    err = wait_ms(clock_ms, clock_ctx, 200u);
    if (err != DEN_OK)
    {
        return ata_power_up_refused(dev, err);
    }

    ata_write32(dev, DEN_ATA_6G_PIO_TIME, DEN_ATA_6G_PIO_TIME_VALUE);
    ata_write32(dev, DEN_ATA_6G_PIO_LHR, 0u);
    ata_write32(dev, DEN_ATA_6G_CFG, DEN_ATA_6G_CFG_PIO16);

    /* Wait for the controller to arm before the first task-file access. The
     * boot chain then stops DMA; the PIO path is the only data path this tree
     * runs and must not race an engine the previous stage left running. */
    for (spin = 0u; spin < DEN_ATA_6G_SPIN_LIMIT; spin++)
    {
        if ((ata_read32(dev, DEN_ATA_6G_PIO_READY) & DEN_ATA_6G_READY_ARM) != 0u)
        {
            ata_write32(dev, DEN_ATA_6G_COMMAND,
                        DEN_ATA_6G_COMMAND_STOP_DMA);
            return DEN_OK;
        }
    }
    return ata_power_up_refused(dev, DEN_ERR_TIMEOUT);
}

void den_ata_6g_shutdown(void)
{
    (void)den_clock_disable(DEN_ATA_6G_CLOCK_GATE);
}

/* --- the controller's 16-bit port -----------------------------------------
 *
 * Every access is the same three steps: wait for ARM, touch the register (the
 * load latches the word), wait for DATA, read RDATA. The register access in the
 * middle is not a read whose value the port uses; the donor's CBR read depends
 * on its side effect, which is why the value is discarded.
 */

static uint16_t port_read_word(den_ata_6g *dev, uint32_t address)
{
    uint32_t spin;

    for (spin = 0u; spin < DEN_ATA_6G_SPIN_LIMIT; spin++)
    {
        if ((ata_read32(dev, DEN_ATA_6G_PIO_READY) & DEN_ATA_6G_READY_ARM) != 0u)
        {
            break;
        }
    }
    if (spin == DEN_ATA_6G_SPIN_LIMIT)
    {
        /* No arm means no access: reading the register anyway would latch
         * whatever the controller last held. Record it and read nothing. */
        dev->port_timeout = 1u;
        return 0xffffu;
    }

    (void)ata_read32(dev, address);

    for (spin = 0u; spin < DEN_ATA_6G_SPIN_LIMIT; spin++)
    {
        if ((ata_read32(dev, DEN_ATA_6G_PIO_READY) & DEN_ATA_6G_READY_DATA) != 0u)
        {
            break;
        }
    }
    if (spin == DEN_ATA_6G_SPIN_LIMIT)
    {
        /* The word was never asserted; RDATA is the previous transfer's. */
        dev->port_timeout = 1u;
        return 0xffffu;
    }
    return (uint16_t)ata_read32(dev, DEN_ATA_6G_PIO_RDATA);
}

static void port_write_word(den_ata_6g *dev, uint32_t address, uint16_t value)
{
    uint32_t spin;

    for (spin = 0u; spin < DEN_ATA_6G_SPIN_LIMIT; spin++)
    {
        if ((ata_read32(dev, DEN_ATA_6G_PIO_READY) & DEN_ATA_6G_READY_ARM) != 0u)
        {
            break;
        }
    }
    if (spin == DEN_ATA_6G_SPIN_LIMIT)
    {
        /* An un-armed write is dropped by the controller, so the protocol
         * above must not believe a task-file byte landed. */
        dev->port_timeout = 1u;
        return;
    }
    ata_write32(dev, address, (uint32_t)value);
}

uint8_t den_ata_6g_in8(void *context, uint8_t reg)
{
    den_ata_6g *dev = (den_ata_6g *)context;

    if ((dev == NULL) || (reg >= (uint8_t)DEN_ATA_6G_REG_LAST))
    {
        return 0xffu;
    }

    if (reg == (uint8_t)DEN_ATA_6G_REG_DATA)
    {
        if (dev->half == 0u)
        {
            dev->word = port_read_word(dev, DEN_ATA_6G_PIO_DTR);
            dev->half = 1u;
            return (uint8_t)(dev->word & 0xffu);
        }
        dev->half = 0u;
        return (uint8_t)(dev->word >> 8);
    }

    /* A task file or status register: one 16-bit access, its low byte is the
     * byte the protocol asked for. */
    return (uint8_t)(port_read_word(dev, den_ata_6g_pio_address[reg]) & 0xffu);
}

void den_ata_6g_out8(void *context, uint8_t reg, uint8_t value)
{
    den_ata_6g *dev = (den_ata_6g *)context;

    if ((dev == NULL) || (reg >= (uint8_t)DEN_ATA_6G_REG_LAST))
    {
        return;
    }

    if (reg == (uint8_t)DEN_ATA_6G_REG_DATA)
    {
        if (dev->half == 0u)
        {
            dev->word = value;
            dev->half = 1u;
            return;
        }
        dev->half = 0u;
        port_write_word(dev, DEN_ATA_6G_PIO_DTR,
                        (uint16_t)((uint32_t)dev->word
                                   | ((uint32_t)value << 8)));
        return;
    }

    port_write_word(dev, den_ata_6g_pio_address[reg], (uint16_t)value);
}

void den_ata_6g_settle(void *context)
{
    den_ata_6g *dev = (den_ata_6g *)context;

    if (dev == NULL)
    {
        return;
    }
    /* The donor reads the task file between accesses rather than sleeping; on
     * this controller that read must itself be armed (`ata_read_cbr`). */
    (void)port_read_word(dev, DEN_ATA_6G_PIO_DAD);
}
