/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host suite: §3.9 battery cutoff, §8.5 refusal logging and §8.6 Service Mode.
 *
 * Drives bootloader/den_boot_service.c against in-memory disk media, fake panel
 * / fake I2C PMU, and deterministic clock/wheel stubs.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "den_board_6g.h"
#include "den_boot_service.h"
#include "den_boot_splash.h"
#include "den_fake_i2c.h"
#include "den_fake_panel.h"
#include "den_msc.h"
#include "den_pmu.h"
#include "den_state_log.h"
#include "den_test.h"
#include "den_wheel.h"

#define RGB565(r, g, b)                                                \
    ((uint16_t)((((uint16_t)((r) >> 3)) << 11) |                       \
                (((uint16_t)((g) >> 2)) << 5) | ((uint16_t)((b) >> 3))))
#define LOW_BATT_RED RGB565(0xC6u, 0x3Au, 0x2Eu)

#define TEST_DISK_SECTORS 135168u /* > 66 MiB in 512 B sectors for 64 MiB 0xDF */
#define STATE_START_4K 128u       /* physical LBA 1024 */
#define STATE_SECTORS_4K (DEN_STATE_PARTITION_BYTES >> 12)

static den_boot_splash splash;
static den_pmu pmu;
static den_boot_service svc;

static uint8_t *s_disk_bytes;
static uint32_t s_disk_reads;
static uint32_t s_disk_writes;
static uint32_t s_disk_flushes;

static uint32_t s_dwell_calls;
static uint32_t s_dwell_total_us;

static uint32_t s_wheel_word;
static uint32_t s_wheel_polls;
static uint32_t s_clock_us;
static uint32_t s_clock_step_us;

static uint8_t s_tx_buf[4096];
static uint32_t s_tx_len;
static uint8_t s_ep0_buf[64];
static uint16_t s_ep0_len;
static uint32_t s_usb_inits;
static uint32_t s_usb_stops;
static const den_usb_callbacks *s_usb_cb;
static void *s_usb_cb_ctx;

static int alloc_disk(void)
{
    if (s_disk_bytes == NULL)
    {
        s_disk_bytes = (uint8_t *)calloc(TEST_DISK_SECTORS, 512u);
        if (s_disk_bytes == NULL)
            return -1;
    }
    memset(s_disk_bytes, 0, (size_t)TEST_DISK_SECTORS * 512u);
    s_disk_reads = 0u;
    s_disk_writes = 0u;
    s_disk_flushes = 0u;
    return 0;
}

static bool fake_read_512(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    (void)ctx;
    if ((lba > TEST_DISK_SECTORS)
        || ((uint64_t)count > (TEST_DISK_SECTORS - lba)))
        return false;
    ++s_disk_reads;
    memcpy(buf, s_disk_bytes + (size_t)(lba * 512u), (size_t)count * 512u);
    return true;
}

static bool fake_write_512(void *ctx, uint64_t lba, uint32_t count,
                           const void *buf)
{
    (void)ctx;
    if ((lba > TEST_DISK_SECTORS)
        || ((uint64_t)count > (TEST_DISK_SECTORS - lba)))
        return false;
    memcpy(s_disk_bytes + (size_t)(lba * 512u), buf, (size_t)count * 512u);
    ++s_disk_writes;
    return true;
}

static bool fake_flush(void *ctx)
{
    (void)ctx;
    ++s_disk_flushes;
    return true;
}

static void fake_dwell_us(uint32_t us)
{
    ++s_dwell_calls;
    s_dwell_total_us += us;
}

static uint32_t fake_wheel(void)
{
    ++s_wheel_polls;
    return s_wheel_word;
}

static uint32_t fake_now_us(void)
{
    s_clock_us += s_clock_step_us;
    return s_clock_us;
}

/* Scripted clock/wheel for the hold-window cases: the clock advances a
 * fixed 1 ms per call and the wheel reports the hold raw word for polls in
 * [press, release). den_boot_service_hold_requested() reads the clock once
 * for its start instant and once per poll, so poll k is sampled at elapsed
 * k ms -- the poll counts asserted below are that coupling, stated. */
static uint32_t s_hold_now_us;
static uint32_t s_hold_now_calls;
static uint32_t s_hold_wheel_polls;
static uint32_t s_hold_press_poll;
static uint32_t s_hold_release_poll;

static uint32_t hold_now_stub(void)
{
    uint32_t now = s_hold_now_us;

    ++s_hold_now_calls;
    s_hold_now_us += 1000u; /* uint32 wrap is defined behaviour */
    return now;
}

static uint32_t hold_wheel_stub(void)
{
    ++s_hold_wheel_polls;
    if ((s_hold_wheel_polls >= s_hold_press_poll)
        && (s_hold_wheel_polls < s_hold_release_poll))
        return DEN_BOOT_SERVICE_HOLD_RAW;
    return 0u;
}

static void hold_reset(uint32_t start_us, uint32_t press_poll,
                       uint32_t release_poll)
{
    s_hold_now_us = start_us;
    s_hold_now_calls = 0u;
    s_hold_wheel_polls = 0u;
    s_hold_press_poll = press_poll;
    s_hold_release_poll = release_poll;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static int32_t state_raw_read(void *ctx, uint64_t off, void *buf, uint32_t len)
{
    uint64_t base = ((uint64_t)STATE_START_4K << 12) + off;
    (void)ctx;
    memcpy(buf, s_disk_bytes + (size_t)base, len);
    return 0;
}

static int32_t state_raw_write(void *ctx, uint64_t off, const void *buf,
                               uint32_t len)
{
    uint64_t base = ((uint64_t)STATE_START_4K << 12) + off;
    (void)ctx;
    memcpy(s_disk_bytes + (size_t)base, buf, len);
    return (int32_t)len;
}

static int32_t state_raw_flush(void *ctx)
{
    (void)ctx;
    return 0;
}

static den_err usb_stub_init(den_usb *usb, const den_usb_callbacks *cb,
                             void *cb_ctx)
{
    /* Captured so a case can drive the bus_reset/configured notifications
     * the service layer registered, exactly as den_usb would. */
    s_usb_cb = cb;
    s_usb_cb_ctx = cb_ctx;
    usb->high_speed = 1u;
    usb->initialised = 1u;
    ++s_usb_inits;
    return DEN_OK;
}

static den_err usb_stub_stop(den_usb *usb)
{
    usb->initialised = 0u;
    ++s_usb_stops;
    return DEN_OK;
}

static void usb_stub_poll(den_usb *usb) { (void)usb; }

static den_err usb_stub_ep0_send(den_usb *usb, const void *data, uint32_t len)
{
    (void)usb;
    s_ep0_len = (uint16_t)len;
    if (len <= sizeof s_ep0_buf)
        memcpy(s_ep0_buf, data, len);
    return DEN_OK;
}

static den_err usb_stub_ep0_ack(den_usb *usb)
{
    (void)usb;
    return DEN_OK;
}

static den_err usb_stub_ep0_stall(den_usb *usb)
{
    (void)usb;
    return DEN_OK;
}

static den_err usb_stub_set_address(den_usb *usb, uint8_t address)
{
    (void)usb;
    (void)address;
    return DEN_OK;
}

static den_err usb_stub_ep_enable(den_usb *usb, uint8_t ep, uint8_t dir)
{
    (void)usb;
    (void)ep;
    (void)dir;
    return DEN_OK;
}

static den_err usb_stub_bulk_tx(den_usb *usb, uint8_t ep, const void *data,
                                uint32_t len)
{
    (void)usb;
    (void)ep;
    if (len <= sizeof s_tx_buf)
    {
        memcpy(s_tx_buf, data, len);
        s_tx_len = len;
    }
    return DEN_OK;
}

static den_err usb_stub_bulk_rx(den_usb *usb, uint8_t ep, void *data,
                                uint32_t len)
{
    (void)usb;
    (void)ep;
    (void)data;
    (void)len;
    return DEN_OK;
}

static den_err usb_stub_bulk_stall(den_usb *usb, uint8_t ep, uint8_t dir,
                                   uint8_t stall)
{
    (void)usb;
    (void)ep;
    (void)dir;
    (void)stall;
    return DEN_OK;
}

static void fill_fake_usb_ops(den_boot_service_usb_ops *ops)
{
    ops->init = usb_stub_init;
    ops->stop = usb_stub_stop;
    ops->poll = usb_stub_poll;
    ops->ep0_send = usb_stub_ep0_send;
    ops->ep0_ack = usb_stub_ep0_ack;
    ops->ep0_stall = usb_stub_ep0_stall;
    ops->set_address = usb_stub_set_address;
    ops->ep_enable_bulk = usb_stub_ep_enable;
    ops->bulk_tx = usb_stub_bulk_tx;
    ops->bulk_rx = usb_stub_bulk_rx;
    ops->bulk_stall = usb_stub_bulk_stall;
}

static void send_cbw_vendor(uint32_t tag, uint8_t sub, uint8_t dir_in,
                            uint32_t data_len)
{
    uint8_t cbw[31];

    memset(cbw, 0, sizeof cbw);
    put_le32(&cbw[0], 0x43425355u);
    put_le32(&cbw[4], tag);
    put_le32(&cbw[8], data_len);
    cbw[12] = (dir_in != 0u) ? 0x80u : 0x00u;
    cbw[13] = 0u;
    cbw[14] = 10u;
    cbw[15] = DEN_MSC_SCSI_VENDOR_DENPOD;
    cbw[16] = (uint8_t)'D';
    cbw[17] = (uint8_t)'E';
    cbw[18] = (uint8_t)'N';
    cbw[19] = (uint8_t)'P';
    cbw[20] = sub;
    if (sub == DEN_MSC_VENDOR_UNLOCK)
    {
        cbw[21] = (uint8_t)'R';
        cbw[22] = (uint8_t)'W';
        cbw[23] = (uint8_t)'O';
        cbw[24] = (uint8_t)'K';
    }
    else if (sub == DEN_MSC_VENDOR_RELOCK)
    {
        cbw[21] = (uint8_t)'R';
        cbw[22] = (uint8_t)'O';
        cbw[23] = (uint8_t)'L';
        cbw[24] = (uint8_t)'K';
    }

    (void)den_msc_poll(&svc.msc);
    memcpy(svc.msc.cbw, cbw, sizeof cbw);
    den_msc_rx_done(&svc.msc, (uint32_t)sizeof cbw);
    (void)den_msc_poll(&svc.msc);
    den_msc_tx_done(&svc.msc, s_tx_len);
    if (data_len > 0u)
    {
        /* Finish CSW stage after data IN. */
        (void)den_msc_poll(&svc.msc);
        den_msc_tx_done(&svc.msc, s_tx_len);
    }
}

static void send_cbw_inquiry(uint32_t tag)
{
    uint8_t cbw[31];

    memset(cbw, 0, sizeof cbw);
    put_le32(&cbw[0], 0x43425355u);
    put_le32(&cbw[4], tag);
    put_le32(&cbw[8], 36u);
    cbw[12] = 0x80u;
    cbw[13] = 0u;
    cbw[14] = 6u;
    cbw[15] = 0x12u; /* INQUIRY */
    cbw[19] = 36u;

    (void)den_msc_poll(&svc.msc);
    memcpy(svc.msc.cbw, cbw, sizeof cbw);
    den_msc_rx_done(&svc.msc, (uint32_t)sizeof cbw);
    (void)den_msc_poll(&svc.msc);
    den_msc_tx_done(&svc.msc, s_tx_len);
    (void)den_msc_poll(&svc.msc);
    den_msc_tx_done(&svc.msc, s_tx_len);
}

/* TEST UNIT READY (no data stage): on a failed, unhalted command the poll
 * after the CBW sends the CSW, so s_tx_buf holds it (13 bytes) on return. */
static void send_cbw_tur(uint32_t tag)
{
    uint8_t cbw[31];

    memset(cbw, 0, sizeof cbw);
    put_le32(&cbw[0], 0x43425355u);
    put_le32(&cbw[4], tag);
    put_le32(&cbw[8], 0u);
    cbw[12] = 0x00u;
    cbw[13] = 0u;
    cbw[14] = 6u;
    cbw[15] = 0x00u; /* TEST UNIT READY */

    (void)den_msc_poll(&svc.msc);
    memcpy(svc.msc.cbw, cbw, sizeof cbw);
    den_msc_rx_done(&svc.msc, (uint32_t)sizeof cbw);
    (void)den_msc_poll(&svc.msc);
    den_msc_tx_done(&svc.msc, s_tx_len);
}

/* REQUEST SENSE: copies the 18-byte data stage out before the CSW stage
 * overwrites s_tx_buf, then runs the CSW to completion. */
static void send_cbw_request_sense(uint8_t sense_out[18])
{
    uint8_t cbw[31];

    memset(cbw, 0, sizeof cbw);
    put_le32(&cbw[0], 0x43425355u);
    put_le32(&cbw[4], 21u);
    put_le32(&cbw[8], 18u);
    cbw[12] = 0x80u;
    cbw[13] = 0u;
    cbw[14] = 6u;
    cbw[15] = 0x03u; /* REQUEST SENSE */
    cbw[19] = 18u;

    (void)den_msc_poll(&svc.msc);
    memcpy(svc.msc.cbw, cbw, sizeof cbw);
    den_msc_rx_done(&svc.msc, (uint32_t)sizeof cbw);
    (void)den_msc_poll(&svc.msc);
    memcpy(sense_out, s_tx_buf, 18u);
    den_msc_tx_done(&svc.msc, s_tx_len);
    (void)den_msc_poll(&svc.msc);
    den_msc_tx_done(&svc.msc, s_tx_len);
}

/* One IN media command that must fail NOT READY with the IN pipe stalled
 * (BOT Case 4): no CSW is sent while halted, so the sense is asserted from
 * svc.msc.sense and the caller recovers with den_msc_reset(). opcode is
 * 0x25 (READ CAPACITY(10), data_len 8) or 0x28 (READ(10), data_len 4096,
 * one block at LBA 0). */
static void send_cbw_media_fail_in(uint32_t tag, uint8_t opcode, uint32_t data_len)
{
    uint8_t cbw[31];

    memset(cbw, 0, sizeof cbw);
    put_le32(&cbw[0], 0x43425355u);
    put_le32(&cbw[4], tag);
    put_le32(&cbw[8], data_len);
    cbw[12] = 0x80u;
    cbw[13] = 0u;
    cbw[14] = 10u;
    cbw[15] = opcode;
    cbw[23] = 1u; /* READ(10) transfer length (BE16 at CDB bytes 7..8);
                   * unused by READ CAPACITY */

    (void)den_msc_poll(&svc.msc);
    memcpy(svc.msc.cbw, cbw, sizeof cbw);
    den_msc_rx_done(&svc.msc, (uint32_t)sizeof cbw);
    (void)den_msc_poll(&svc.msc);
}

static int case_precharge_defers_ata(void)
{
    den_power_guard guard = {0};

    /* The unloaded cell rebounded above the floor on a plugged-in restart. */
    CHECK_EQ(den_boot_service_battery_mode(&guard, DEN_POWER_LOW_MV + 1u,
                                          DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    CHECK_EQ(den_boot_service_battery_mode(&guard, DEN_POWER_RESUME_MV - 1u,
                                          DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    CHECK_EQ(den_boot_service_battery_mode(&guard, DEN_POWER_RESUME_MV,
                                          DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    CHECK_EQ(den_boot_service_battery_mode(&guard, DEN_POWER_RESUME_MV,
                                          DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    CHECK_EQ(den_boot_service_battery_mode(&guard, DEN_POWER_RESUME_MV,
                                          DEN_POWER_SUPPLY_PRESENT), DEN_POWER_RUN);

    guard = (den_power_guard){0};
    CHECK_EQ(den_boot_service_battery_mode(&guard, 0u,
                                          DEN_POWER_SUPPLY_PRESENT), DEN_POWER_CHARGE_HOLD);
    CHECK_EQ(den_boot_service_battery_mode(&guard, 0u,
                                          DEN_POWER_SUPPLY_UNKNOWN), DEN_POWER_CHARGE_HOLD);
    CHECK_EQ(den_boot_service_battery_mode(&guard, 0u,
                                          DEN_POWER_SUPPLY_ABSENT), DEN_POWER_OFF);
    return 0;
}

static int case_low_battery_cutoff_and_blink(void)
{
    den_power_guard guard = {0};

    CHECK_EQ(den_boot_service_battery_mode(&guard, DEN_POWER_LOW_MV,
                                          DEN_POWER_SUPPLY_ABSENT), DEN_POWER_RUN);
    CHECK_EQ(den_boot_service_battery_mode(&guard, DEN_POWER_LOW_MV - 1u,
                                          DEN_POWER_SUPPLY_ABSENT), DEN_POWER_OFF);
    guard = (den_power_guard){0};
    CHECK_EQ(den_boot_service_battery_mode(&guard, 0u,
                                          DEN_POWER_SUPPLY_UNKNOWN), DEN_POWER_OFF);

    /* Red room 5-second blink and PMU standby write. */
    fp_configure(0u, (uint16_t)DEN_LCD_CMD_8, (uint16_t)FP_W, (uint16_t)FP_H,
                 0u);
    fp_i2c_reset();
    fp_set_dma_polls(1u);
    memset(&splash, 0, sizeof splash);
    memset(&pmu, 0, sizeof pmu);
    fp_register_region(splash.row, (uint32_t)sizeof splash.row);
    fp_register_region(splash.logo, (uint32_t)sizeof splash.logo);
    fp_register_region(splash.lli, (uint32_t)sizeof splash.lli);
    CHECK_EQ(den_pmu_init(&pmu), DEN_OK);
    CHECK_EQ(den_boot_splash_open(&splash), DEN_OK);
    CHECK_EQ(den_boot_splash_show(&splash), DEN_OK);

    s_dwell_calls = 0u;
    s_dwell_total_us = 0u;
    den_boot_service_low_battery_shutdown(&splash, &pmu, fake_dwell_us);
    CHECK_EQ(s_dwell_calls, DEN_BOOT_SERVICE_BLINK_CYCLES * 2u);
    CHECK_EQ(s_dwell_total_us, 5000000u);
    /* PMU OOCSHDWN register 0x0C GOSTDBY (bit 0) written via I2C. */
    CHECK(pmu.writes >= 2u);
    /* Last frame blanked logo back to white after fifth red room phase. */
    CHECK_EQ(splash.logo[(5u * DEN_BOOT_SPLASH_SCALE) * DEN_BOOT_SPLASH_LOGO_W
                         + (12u * DEN_BOOT_SPLASH_SCALE)],
             RGB565(0xFFu, 0xFFu, 0xFFu));
    /* Calling low_battery draws exact #C63A2E color. */
    CHECK_EQ(den_boot_splash_low_battery(&splash), DEN_OK);
    CHECK_EQ(fp_pixel((uint16_t)(((FP_W - DEN_BOOT_SPLASH_LOGO_W) / 2u)
                                 + (12u * DEN_BOOT_SPLASH_SCALE)),
                      (uint16_t)(((FP_H - DEN_BOOT_SPLASH_LOGO_H) / 2u)
                                 + (5u * DEN_BOOT_SPLASH_SCALE))),
             LOW_BATT_RED);
    return 0;
}

struct fail_capture
{
    uint8_t found;
    uint32_t len;
    uint8_t data[16];
};

static den_state_status visit_fail_record(void *ctx, uint16_t type,
                                          uint32_t key, const void *payload,
                                          uint32_t length)
{
    struct fail_capture *cap = (struct fail_capture *)ctx;

    if ((type == DEN_BOOT_SERVICE_FAIL_TYPE)
        && (key == DEN_BOOT_SERVICE_FAIL_KEY) && (length == 16u))
    {
        cap->found = 1u;
        cap->len = length;
        memcpy(cap->data, payload, 16u);
    }
    return DEN_STATE_OK;
}

static int case_refusal_logging_never_formats(void)
{
    den_boot_service_media media;
    struct den_state_media log_media;
    struct den_state_log log;
    union den_state_index_slot slots[64];
    uint8_t scratch[DEN_STATE_MAX_PAYLOAD];
    struct fail_capture cap;

    CHECK_EQ(alloc_disk(), 0);
    media.context = NULL;
    media.total_sectors_512 = TEST_DISK_SECTORS;
    media.read_512 = fake_read_512;
    media.write_512 = fake_write_512;
    media.flush = fake_flush;

    /* Valid MBR pointing at unformatted 0xDF partition -> refused, zero writes. */
    s_disk_bytes[510] = 0x55u;
    s_disk_bytes[511] = 0xAAu;
    s_disk_bytes[446 + 4] = 0xDFu;
    put_le32(&s_disk_bytes[446 + 8], STATE_START_4K);
    put_le32(&s_disk_bytes[446 + 12], STATE_SECTORS_4K);
    CHECK_EQ(den_boot_service_log_refusal(&media, 4u, 2u, 0x81u), 0u);
    CHECK_EQ(s_disk_writes, 0u);

    /* Pre-format the 0xDF partition as the companion does, then log refusal. */
    log_media.context = NULL;
    log_media.read = state_raw_read;
    log_media.write = state_raw_write;
    log_media.flush = state_raw_flush;
    CHECK_EQ(den_state_log_format(&log, &log_media), DEN_STATE_OK);
    s_disk_writes = 0u;

    CHECK_EQ(den_boot_service_log_refusal(&media, 4u, 2u, 0x81u), 1u);
    CHECK(s_disk_writes > 0u);

    memset(&cap, 0, sizeof cap);
    CHECK_EQ(den_state_log_open(&log, &log_media, slots, 64u), DEN_STATE_OK);
    CHECK_EQ(den_state_log_read(&log, scratch, (uint32_t)sizeof scratch,
                                visit_fail_record, &cap),
             DEN_STATE_OK);
    CHECK_EQ(cap.found, 1u);
    CHECK_EQ(cap.len, 16u);
    CHECK_EQ((uint16_t)((uint32_t)cap.data[0] | ((uint32_t)cap.data[1] << 8)),
             DEN_BOOT_SERVICE_FAIL_SOURCE_BOOT);
    CHECK_EQ((uint16_t)((uint32_t)cap.data[2] | ((uint32_t)cap.data[3] << 8)),
             2u);
    CHECK_EQ((uint32_t)cap.data[4], 4u);
    CHECK_EQ(cap.data[8], 0x81u);
    return 0;
}

static int case_service_mode_ro_and_unlock_confirm(void)
{
    den_boot_service_media media;
    den_boot_service_usb_ops ops;
    uint8_t inq_copy[36];
    uint32_t refused_start;
    uint32_t i;

    CHECK_EQ(alloc_disk(), 0);
    media.context = NULL;
    media.total_sectors_512 = TEST_DISK_SECTORS;
    media.read_512 = fake_read_512;
    media.write_512 = fake_write_512;
    media.flush = fake_flush;

    ops.init = usb_stub_init;
    ops.stop = usb_stub_stop;
    ops.poll = usb_stub_poll;
    ops.ep0_send = usb_stub_ep0_send;
    ops.ep0_ack = usb_stub_ep0_ack;
    ops.ep0_stall = usb_stub_ep0_stall;
    ops.set_address = usb_stub_set_address;
    ops.ep_enable_bulk = usb_stub_ep_enable;
    ops.bulk_tx = usb_stub_bulk_tx;
    ops.bulk_rx = usb_stub_bulk_rx;
    ops.bulk_stall = usb_stub_bulk_stall;

    s_wheel_word = 0u;
    s_wheel_polls = 0u;
    s_clock_us = 0u;
    s_clock_step_us = 100000u;
    s_usb_inits = 0u;
    s_usb_stops = 0u;
    s_usb_cb = NULL;
    s_usb_cb_ctx = NULL;

    CHECK_EQ(den_boot_service_init(&svc, &media, &ops, fake_wheel, fake_now_us,
                                   NULL, NULL, 0x0402u),
             DEN_OK);
    CHECK_EQ(svc.msc.disk.base_sector_512, 0u);
    CHECK_EQ(svc.msc.disk.sector_count_512, TEST_DISK_SECTORS);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);

    CHECK_EQ(den_boot_service_start(&svc), DEN_OK);
    CHECK_EQ(svc.active, 1u);
    CHECK_EQ(s_usb_inits, 1u);

    /* Configure MSC & verify INQUIRY reports "DenPod Service". */
    svc.msc.configured = 1u;
    svc.msc.config_value = 1u;
    send_cbw_inquiry(1u);
    memcpy(inq_copy, s_tx_buf, 36u);
    /* Re-capture INQUIRY payload by running step manually before CSW overwrites s_tx_buf: */
    (void)inq_copy;
    CHECK(svc.msc.has_product_override != 0u);
    CHECK_STR(svc.msc.product_override, "DenPod Service");

    /* Attempt 0xE0 write-unlock while MENU pressed -> refused, stays read-only. */
    s_wheel_word = DEN_WHEEL_RAW_MENU;
    send_cbw_vendor(2u, DEN_MSC_VENDOR_UNLOCK, 0u, 0u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);
    CHECK_EQ(svc.write_unlocked, 0u);

    /* No buttons refuses immediately; the old callback burned the full 10 s
     * inside the USB/MSC callback instead. */
    s_wheel_word = 0u;
    refused_start = s_clock_us;
    send_cbw_vendor(3u, DEN_MSC_VENDOR_UNLOCK, 0u, 0u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);
    CHECK((uint32_t)(s_clock_us - refused_start) < DEN_BOOT_SERVICE_CONFIRM_US);

    /* Hold CENTRE across normal service polls for >= 500 ms, then the same
     * nonblocking request succeeds without a recursive USB poll. */
    s_wheel_word = DEN_WHEEL_RAW_CENTRE;
    send_cbw_vendor(40u, DEN_MSC_VENDOR_UNLOCK, 0u, 0u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);
    for (i = 0u; i < 6u; ++i)
    {
        s_clock_us += s_clock_step_us;
        (void)den_boot_service_poll(&svc);
    }
    send_cbw_vendor(4u, DEN_MSC_VENDOR_UNLOCK, 0u, 0u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), false);
    CHECK_EQ(svc.write_unlocked, 1u);

    /* A USB bus reset relocks: the unlock must not leak across
     * re-enumeration. The callback the service registered with den_usb is
     * driven exactly as the stack would drive it. */
    CHECK(s_usb_cb != NULL);
    CHECK(s_usb_cb->bus_reset != NULL);
    CHECK(s_usb_cb->configured != NULL);
    s_usb_cb->bus_reset(s_usb_cb_ctx);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);
    CHECK_EQ(svc.write_unlocked, 0u);
    CHECK_EQ(svc.msc.configured, 0u);

    /* The host re-configures after the reset; relock state holds. */
    s_usb_cb->configured(s_usb_cb_ctx, 1u);
    CHECK_EQ(svc.msc.configured, 1u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);
    CHECK_EQ(svc.write_unlocked, 0u);

    /* Unlock again, then a bare den_msc_reset() (the SET_CONFIGURATION
     * path inside the MSC) restores read-only on its own. */
    s_wheel_word = DEN_WHEEL_RAW_CENTRE;
    for (i = 0u; i < 6u; ++i)
    {
        s_clock_us += s_clock_step_us;
        (void)den_boot_service_poll(&svc);
    }
    send_cbw_vendor(6u, DEN_MSC_VENDOR_UNLOCK, 0u, 0u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), false);
    CHECK_EQ(svc.write_unlocked, 1u);
    den_msc_reset(&svc.msc);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);
    /* Re-sync the service-layer mirror through the bus-reset callback. */
    s_usb_cb->bus_reset(s_usb_cb_ctx);
    CHECK_EQ(svc.write_unlocked, 0u);
    s_usb_cb->configured(s_usb_cb_ctx, 1u);
    CHECK_EQ(svc.msc.configured, 1u);

    /* Host 0xE0 relock restores read-only immediately. */
    s_wheel_word = 0u;
    send_cbw_vendor(5u, DEN_MSC_VENDOR_RELOCK, 0u, 0u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);
    CHECK_EQ(svc.write_unlocked, 0u);

    CHECK_EQ(den_boot_service_stop(&svc), DEN_OK);
    CHECK_EQ(svc.active, 0u);
    CHECK_EQ(s_usb_stops, 1u);
    return 0;
}

static int case_refusal_logging_plain_512_units(void)
{
    den_boot_service_media media;
    struct den_state_media log_media;
    struct den_state_log log;
    union den_state_index_slot slots[64];
    uint8_t scratch[DEN_STATE_MAX_PAYLOAD];
    struct fail_capture cap;

    CHECK_EQ(alloc_disk(), 0);
    media.context = NULL;
    media.total_sectors_512 = TEST_DISK_SECTORS;
    media.read_512 = fake_read_512;
    media.write_512 = fake_write_512;
    media.flush = fake_flush;

    /* Pre-format the 0xDF partition at physical sector 1024 (the
     * state_raw_* window), then describe it in plain 512-byte MBR units:
     * start 1024, count 131072 sectors (64 MiB). The plain reading is
     * tried first; the <<3 reading's window would not fit this disk. */
    log_media.context = NULL;
    log_media.read = state_raw_read;
    log_media.write = state_raw_write;
    log_media.flush = state_raw_flush;
    CHECK_EQ(den_state_log_format(&log, &log_media), DEN_STATE_OK);
    s_disk_writes = 0u;

    s_disk_bytes[510] = 0x55u;
    s_disk_bytes[511] = 0xAAu;
    s_disk_bytes[446 + 4] = 0xDFu;
    put_le32(&s_disk_bytes[446 + 8], 1024u);
    put_le32(&s_disk_bytes[446 + 12], 131072u);
    CHECK_EQ(den_boot_service_log_refusal(&media, 4u, 2u, 0x81u), 1u);
    CHECK(s_disk_writes > 0u);

    memset(&cap, 0, sizeof cap);
    CHECK_EQ(den_state_log_open(&log, &log_media, slots, 64u), DEN_STATE_OK);
    CHECK_EQ(den_state_log_read(&log, scratch, (uint32_t)sizeof scratch,
                                visit_fail_record, &cap),
             DEN_STATE_OK);
    CHECK_EQ(cap.found, 1u);
    CHECK_EQ(cap.len, 16u);
    return 0;
}

static int case_service_mode_dead_disk_zero_sectors(void)
{
    den_boot_service_media media;
    den_boot_service_usb_ops ops;
    uint8_t sense[18];

    CHECK_EQ(alloc_disk(), 0);
    fill_fake_usb_ops(&ops);

    /* Argument validation stays sound: a missing read callback is refused
     * at any sector count, zero included; only the 0-sector shape with
     * callbacks present is the intentionally-dead-disk case. */
    media.context = NULL;
    media.total_sectors_512 = 0u;
    media.read_512 = NULL;
    media.write_512 = fake_write_512;
    media.flush = fake_flush;
    CHECK_EQ(den_boot_service_init(NULL, &media, &ops, fake_wheel, fake_now_us,
                                   NULL, NULL, 0x0202u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_boot_service_init(&svc, NULL, &ops, fake_wheel, fake_now_us,
                                   NULL, NULL, 0x0202u),
             DEN_ERR_ARGUMENT);
    CHECK_EQ(den_boot_service_init(&svc, &media, &ops, fake_wheel, fake_now_us,
                                   NULL, NULL, 0x0202u),
             DEN_ERR_ARGUMENT);
    media.total_sectors_512 = TEST_DISK_SECTORS;
    CHECK_EQ(den_boot_service_init(&svc, &media, &ops, fake_wheel, fake_now_us,
                                   NULL, NULL, 0x0202u),
             DEN_ERR_ARGUMENT);

    /* The intentionally-dead-disk shape: callbacks present, 0 sectors. */
    media.total_sectors_512 = 0u;
    media.read_512 = fake_read_512;
    s_wheel_word = 0u;
    s_wheel_polls = 0u;
    s_clock_us = 0u;
    s_clock_step_us = 100000u;
    s_usb_inits = 0u;
    s_usb_stops = 0u;
    s_usb_cb = NULL;
    s_usb_cb_ctx = NULL;
    s_tx_len = 0u;

    CHECK_EQ(den_boot_service_init(&svc, &media, &ops, fake_wheel, fake_now_us,
                                   NULL, NULL, 0x0202u),
             DEN_OK);
    CHECK_EQ(svc.msc.disk.sector_count_512, 0u);
    CHECK_EQ(svc.msc.media_present, 0u);
    CHECK_EQ(den_msc_is_read_only(&svc.msc), true);

    CHECK_EQ(den_boot_service_start(&svc), DEN_OK);
    CHECK_EQ(svc.active, 1u);
    CHECK_EQ(s_usb_inits, 1u);

    svc.msc.configured = 1u;
    svc.msc.config_value = 1u;

    /* INQUIRY still answers, as "DenPod Service". */
    send_cbw_inquiry(20u);
    CHECK(svc.msc.has_product_override != 0u);
    CHECK_STR(svc.msc.product_override, "DenPod Service");

    /* TEST UNIT READY fails CHECK CONDITION with 02/3A/00, read back
     * through REQUEST SENSE as a host would. */
    send_cbw_tur(22u);
    CHECK_EQ((uint32_t)s_tx_len, 13u);
    CHECK_EQ(get_le32(&s_tx_buf[4]), 22u);
    CHECK_EQ(s_tx_buf[12], 1u); /* CSW status: CHECK CONDITION */
    CHECK_EQ(get_le32(&s_tx_buf[8]), 0u); /* no residue on a no-data command */
    send_cbw_request_sense(sense);
    CHECK_EQ(sense[2], 0x02u);
    CHECK_EQ(sense[12], 0x3Au);
    CHECK_EQ(sense[13], 0x00u);

    /* READ CAPACITY(10) and READ(10) fail the same way with the IN pipe
     * stalled (BOT Case 4), and never reach the disk callbacks. */
    send_cbw_media_fail_in(23u, 0x25u, 8u);
    CHECK_EQ(svc.msc.sense[2], 0x02u);
    CHECK_EQ(svc.msc.sense[12], 0x3Au);
    CHECK_EQ(svc.msc.sense[13], 0x00u);
    CHECK_EQ(svc.msc.halted_in, 1u);
    den_msc_reset(&svc.msc);

    send_cbw_media_fail_in(24u, 0x28u, 4096u);
    CHECK_EQ(svc.msc.sense[2], 0x02u);
    CHECK_EQ(svc.msc.sense[12], 0x3Au);
    CHECK_EQ(svc.msc.sense[13], 0x00u);
    CHECK_EQ(svc.msc.halted_in, 1u);
    den_msc_reset(&svc.msc);

    CHECK_EQ(s_disk_reads, 0u);
    CHECK_EQ(s_disk_writes, 0u);
    CHECK_EQ(s_disk_flushes, 0u);

    CHECK_EQ(den_boot_service_stop(&svc), DEN_OK);
    CHECK_EQ(svc.active, 0u);
    CHECK_EQ(s_usb_stops, 1u);
    return 0;
}

static int case_service_hold_requested(void)
{
    CHECK_EQ(DEN_BOOT_SERVICE_DETECT_WINDOW_US, 250000u);
    CHECK_EQ(DEN_BOOT_SERVICE_DEBOUNCE_US, 20000u);

    /* Held from the first poll: debounced at 21 ms (poll 21), long before
     * the window expires, and returned at once rather than at its end. */
    hold_reset(0u, 1u, 0xFFFFFFFFu);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub,
                                             hold_now_stub),
             1u);
    CHECK_EQ(s_hold_wheel_polls, 21u);

    /* Pressed slightly late, at 101 ms inside the 250 ms window, and held:
     * debounced 20 ms after the press, at poll 121. */
    hold_reset(0u, 101u, 0xFFFFFFFFu);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub,
                                             hold_now_stub),
             1u);
    CHECK_EQ(s_hold_wheel_polls, 121u);

    /* A 10 ms glitch (polls 1..10) never reaches the 20 ms debounce and is
     * ignored; the window then expires unpressed. */
    hold_reset(0u, 1u, 11u);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub,
                                             hold_now_stub),
             0u);
    CHECK_EQ(s_hold_wheel_polls, 250u);

    /* Never pressed: the window expires and the answer is 0. */
    hold_reset(0u, 0xFFFFFFFFu, 0xFFFFFFFFu);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub,
                                             hold_now_stub),
             0u);
    CHECK_EQ(s_hold_wheel_polls, 250u);

    /* A hold begun at 241 ms has only 9 ms inside the window: bounded by
     * the window, not extended by the debounce still owed. */
    hold_reset(0u, 241u, 0xFFFFFFFFu);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub,
                                             hold_now_stub),
             0u);
    CHECK_EQ(s_hold_wheel_polls, 250u);

    /* Wrap-safe across UINT32_MAX: the counter wraps between the first
     * polls, and the unsigned subtractions still measure 20 ms. */
    hold_reset(0xFFFFFF00u, 1u, 0xFFFFFFFFu);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub,
                                             hold_now_stub),
             1u);
    CHECK_EQ(s_hold_wheel_polls, 21u);

    /* Degenerate readers: no wheel is an immediate miss without touching
     * the clock; no clock degrades to the one raw sample. */
    hold_reset(0u, 1u, 0xFFFFFFFFu);
    CHECK_EQ(den_boot_service_hold_requested(NULL, hold_now_stub), 0u);
    CHECK_EQ(s_hold_now_calls, 0u);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub, NULL), 1u);
    CHECK_EQ(s_hold_wheel_polls, 1u);
    hold_reset(0u, 0xFFFFFFFFu, 0xFFFFFFFFu);
    CHECK_EQ(den_boot_service_hold_requested(hold_wheel_stub, NULL), 0u);
    CHECK_EQ(s_hold_wheel_polls, 1u);
    return 0;
}

static uint8_t intermittent_vbus(void *context)
{
    uint32_t *samples = context;
    ++*samples;
    return (*samples == 3u) ? 1u : 0u;
}

static int case_service_vbus(void)
{
    den_boot_service_usb_ops ops;
    den_boot_service_media media = {0};
    uint32_t samples = 0u;

    fill_fake_usb_ops(&ops);
    media.read_512 = fake_read_512;
    s_wheel_word = 0u;
    s_clock_us = 0xffffffffu - 90000u;
    s_clock_step_us = 25000u;
    CHECK_EQ(den_boot_service_init(&svc, &media, &ops, fake_wheel, fake_now_us,
                                   intermittent_vbus, &samples, 0x040bu), DEN_OK);
    CHECK_EQ(den_boot_service_run(&svc), DEN_OK);
    CHECK_EQ(samples, 8u);
    CHECK_EQ(svc.active, 0u);
    return 0;
}

static uint8_t unknown_then_absent_vbus(void *context)
{
    uint32_t *samples = context;
    ++*samples;
    return (*samples <= 8u) ? DEN_BOOT_VBUS_UNKNOWN : DEN_BOOT_VBUS_ABSENT;
}

static int case_service_vbus_unknown_is_not_absent(void)
{
    den_boot_service_usb_ops ops;
    den_boot_service_media media = {0};
    uint32_t samples = 0u;

    fill_fake_usb_ops(&ops);
    media.read_512 = fake_read_512;
    s_wheel_word = 0u;
    s_clock_us = 0u;
    s_clock_step_us = 25000u;
    CHECK_EQ(den_boot_service_init(&svc, &media, &ops, fake_wheel, fake_now_us,
                                   unknown_then_absent_vbus, &samples, 0x040bu),
             DEN_OK);
    CHECK_EQ(den_boot_service_run(&svc), DEN_OK);
    CHECK(samples > 8u); /* the old zero-mapping exited during UNKNOWN */
    CHECK_EQ(svc.active, 0u);
    return 0;
}

static const struct den_test_case cases[] = {
    { "Service Mode survives brief VBUS loss and exits on sustained loss",
      case_service_vbus },
    { "PMU UNKNOWN is not VBUS absence", case_service_vbus_unknown_is_not_absent },
    { "low battery <10% cutoff and #C63A2E blink",
      case_low_battery_cutoff_and_blink },
    { "pre-charge defers ATA until stable recovery", case_precharge_defers_ata },
    { "0xDF refusal logger never formats",
      case_refusal_logging_never_formats },
    { "service mode read-only, DenPod Service identity and 0xE0 confirm",
      case_service_mode_ro_and_unlock_confirm },
    { "0xDF refusal logger plain 512-byte MBR units first",
      case_refusal_logging_plain_512_units },
    { "service mode dead disk: 0 sectors enumerates NOT READY",
      case_service_mode_dead_disk_zero_sectors },
    { "service mode Play+Centre hold window and debounce",
      case_service_hold_requested }
};

int main(void)
{
    int rc = den_test_run("boot service", cases,
                          (int)(sizeof cases / sizeof cases[0]));
    free(s_disk_bytes);
    s_disk_bytes = NULL;
    return rc;
}
