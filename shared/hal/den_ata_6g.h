/* den_ata_6g.h — the S5L8702 ATA block: its power sequence, and its 16-bit PIO
 * port as bytes.
 *
 * §12.3 puts every register write in the HAL, and this is the ATA block's. The
 * protocol above it — IDENTIFY, READ/WRITE SECTORS, FLUSH CACHE — is the storage
 * service's (`shared/services/storage/den_ata.h`), and this file deliberately
 * does not know it: layer 2 may not include layer 3 (§12.2), so the task-file
 * register numbers are stated here for the port functions and a layer-3 adapter
 * names its own enum at the seam.
 *
 * The port is the 6G's, and it is not a memory-mapped task file: one 16-bit data
 * register and a READY register whose two bits are the handshake. Every access —
 * the data register as much as the task file — waits for ARM, touches the
 * register, and reads the word back from RDATA after DATA. That is the donor's
 * `ata_read_cbr` (`storage_ata-6g.c:117-146`), and a raw load of an `ATA_PIO_*`
 * address is a bus access the controller did not arm.
 *
 * The register file is behind `den_ata_6g_mmio`, two functions and a context,
 * exactly as the boot chain's port is behind `den_boot_mmio`: the image points
 * them at `den_hw_read32`/`den_hw_write32` (or leaves them NULL and this module
 * does), and a host suite points them at a model of the `ATA_PIO_*` file. The
 * power sequence is the half only a device can `run` (§14.5, §14.7); the latch,
 * the byte split, the handshake and the timeout flag are `tested` here.
 */
#ifndef DEN_ATA_6G_H
#define DEN_ATA_6G_H

#include <stdint.h>

#include "den_err.h"

/* Donor CLOCKGATE_ATA is gate 5 (`s5l87xx.h`). den_clock.h names the gates the
 * tree already uses and belongs to the HAL as a whole; this module names the one
 * gate it needs rather than editing a shared header from a lane. */
#define DEN_ATA_6G_CLOCK_GATE 5u

/* The ATA task file, as register numbers. They are the protocol's numbering
 * (DATA 0 through ALT_STATUS 8), stated here because `den_ata.h` is layer 3 and
 * this header cannot include it (§12.2). A layer-3 adapter casts its own enum to
 * `uint8_t` at the seam; the numbers are the contract, not the type. */
enum {
    DEN_ATA_6G_REG_DATA = 0,
    DEN_ATA_6G_REG_ERROR = 1,
    DEN_ATA_6G_REG_COUNT = 2,
    DEN_ATA_6G_REG_LBA0 = 3,
    DEN_ATA_6G_REG_LBA1 = 4,
    DEN_ATA_6G_REG_LBA2 = 5,
    DEN_ATA_6G_REG_LBA3 = 6,
    DEN_ATA_6G_REG_STATUS = 7,
    DEN_ATA_6G_REG_ALT_STATUS = 8,
    DEN_ATA_6G_REG_LAST = 9
};

/* The controller's register file as two functions and a context. `read32` is one
 * load, `write32` one store. Every `ATA_PIO_*` access in this module goes through
 * them — including the CBR "delay" reads, which on this controller are bus
 * accesses the handshake must arm.
 *
 * A zeroed struct is not an error: the module then uses `den_hw_read32` and
 * `den_hw_write32`, which is what the device build wants. A host suite fills
 * these three fields and drives the same port functions against its own model. */
typedef struct den_ata_6g_mmio
{
    uint32_t (*read32)(void *context, uint32_t address);
    void (*write32)(void *context, uint32_t address, uint32_t value);
    void *context;
} den_ata_6g_mmio;

typedef struct den_ata_6g
{
    /* Where the controller's registers are. Zeroed means the den_hw seam; see
     * above. Bound before the first access by the device, or by a suite. */
    den_ata_6g_mmio mmio;

    /* The controller's PIO port is 16 bits wide and the protocol above reads
     * bytes, so one word is held across two calls. */
    uint16_t word;
    uint8_t half;

    /* Set when either READY handshake reached the spin limit. The protocol above
     * cannot see the controller's READY register, so an adapter checks this
     * after a call and refuses with a timeout instead of handing up a word the
     * controller never armed. It stays set until `den_ata_6g_latch_clear` — the
     * flag is evidence, not a per-call convenience. */
    uint8_t port_timeout;
} den_ata_6g;

/* Bind a model of the register file. Returns DEN_ERR_ARGUMENT for a missing
 * device or a seam with a missing function, and clears the latch on success.
 * The image does not need this: a zeroed `mmio` is the den_hw seam. */
den_err den_ata_6g_bind(den_ata_6g *dev, den_ata_6g_mmio mmio);

/* Put the byte latch back at a word boundary and clear the timeout flag. A
 * failed transfer may leave the 16-bit latch mid-word; the next transfer's first
 * DATA byte must not inherit that half (the boot chain's `den_boot_disk` does
 * the same before every read and write). */
void den_ata_6g_latch_clear(den_ata_6g *dev);

/* The donor's `ata_power_up()` (`firmware/target/arm/s5l8702/ipod6g/
 * storage_ata-6g.c`), with its five waits (`:706-715`), written out:
 * PCON7..10 to the ATA function, gate 5 enabled, both controller resets, the
 * PIO timing the donor uses, the 16-bit configuration, and the WAIT for ARM
 * before the first access. `clock_ms` returns milliseconds and may wrap (§1.2);
 * it is the caller's, because the HAL does not own time.
 *
 * Returns DEN_OK once the controller is armed and any DMA left by a previous
 * stage is stopped, DEN_ERR_ARGUMENT for a missing device or clock, DEN_ERR_STATE
 * when the clock gate refused, and DEN_ERR_TIMEOUT when READY never asserted ARM
 * or the caller's clock failed to advance through a delay's chosen poll bound
 * — §10.9's rule: reaching a limit is a refusal, not a longer wait. The poll
 * bound scales with the requested milliseconds and is not a hardware timing
 * measurement. Every refusal after the gate opens releases both resets and
 * disables the gate on a best-effort basis, preserving the original error.
 *
 * This writes the registers through `dev->mmio` when it is bound; on the device
 * that seam is `den_hw_read32`/`den_hw_write32`. What it cannot prove here is
 * the wire: the delays and the pin mux are the donor's and wait for a device
 * (§14.7). */
den_err den_ata_6g_power_up(den_ata_6g *dev, uint32_t (*clock_ms)(void *),
                            void *clock_ctx);

/* Gate the ATA controller's clock (DEN_CLOCK_GATE_ATA) off, so the block
 * draws no clock while the disk's AUTOLDO rail is also cut by the board
 * (`den_board_6g_ata_power`). This is only the clock gate: flushing or
 * parking the device is the storage service's sequence and must complete
 * before this is called. Safe to call in any state; a gate write cannot
 * fail on a valid gate number. */
void den_ata_6g_shutdown(void);

/* The task file as bytes over the 16-bit PIO port. `context` is a
 * `den_ata_6g *`. A register number outside 0..8 reads 0xff and writes nothing.
 *
 * A DATA read returns the low byte, then the high byte, of one latched word; a
 * DATA write does the same in the other direction, so two calls make one bus
 * access. Every other register is one 16-bit access zero-extended. A handshake
 * that ran out of spins sets `port_timeout` and returns 0xff (or drops the
 * write); the controller was not armed, so the byte is not data. */
uint8_t den_ata_6g_in8(void *context, uint8_t reg);
void den_ata_6g_out8(void *context, uint8_t reg, uint8_t value);

/* The donor's 400 ns "settle": a CBR read of the device-control register, which
 * is a bus access on this controller rather than a delay loop. It is a port
 * callback, so its contract is the same as the two above. */
void den_ata_6g_settle(void *context);

#endif /* DEN_ATA_6G_H */
