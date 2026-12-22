/* den_boot_service.c — see den_boot_service.h. */
#include "den_boot_service.h"

#include <stddef.h>

#include "den_block.h"

#define SERVICE_SECTOR_BYTES DEN_BLOCK_SECTOR_BYTES
#define SERVICE_MBR_SIG_OFF 510u
#define SERVICE_MBR_PART_OFF 446u
#define SERVICE_MBR_PART_BYTES 16u
#define SERVICE_MBR_PARTS 4u
#define SERVICE_STATE_SLOTS 64u

static void svc_zero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    size_t i;

    for (i = 0u; i < n; ++i)
        p[i] = 0u;
}

static void svc_copy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    size_t i;

    for (i = 0u; i < n; ++i)
        d[i] = s[i];
}

static uint32_t svc_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
           | ((uint32_t)p[3] << 24);
}

static void svc_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void svc_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void svc_put_le64(uint8_t *p, uint64_t v)
{
    svc_put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
    svc_put_le32(p + 4u, (uint32_t)(v >> 32));
}

/* --- §3.9 battery cutoff ------------------------------------------------- */

uint8_t den_boot_service_low_battery_check(const den_battery_status *batt)
{
    if (batt == NULL)
        return 0u;
    if ((batt->percent < DEN_BOOT_SERVICE_LOW_BATT_PCT)
        && (batt->usb_present == 0u) && (batt->charging == 0u))
        return 1u;
    return 0u;
}

uint8_t den_boot_service_battery_allows_ata(den_err battery_result,
                                            const den_battery_status *batt)
{
    if ((battery_result != DEN_OK) || (batt == NULL))
        return 0u;
    return (den_boot_service_low_battery_check(batt) == 0u) ? 1u : 0u;
}

void den_boot_service_low_battery_shutdown(den_boot_splash *splash,
                                           den_pmu *pmu,
                                           void (*dwell_us)(uint32_t))
{
    uint32_t i;

    for (i = 0u; i < DEN_BOOT_SERVICE_BLINK_CYCLES; ++i)
    {
        if (splash != NULL)
            (void)den_boot_splash_low_battery(splash);
        if (dwell_us != NULL)
            dwell_us(DEN_BOOT_SERVICE_BLINK_HALF_US);
        if (splash != NULL)
            (void)den_boot_splash_blank(splash);
        if (dwell_us != NULL)
            dwell_us(DEN_BOOT_SERVICE_BLINK_HALF_US);
    }
    if (pmu != NULL)
        (void)den_board_6g_power_off(pmu);
}

/* --- debounced Play+Centre Service Mode entry ---------------------------- */

uint8_t den_boot_service_hold_requested(uint32_t (*wheel_read)(void),
                                        uint32_t (*now_us)(void))
{
    uint32_t start;
    uint32_t hold_since = 0u;
    uint8_t holding = 0u;

    if (wheel_read == NULL)
        return 0u;
    if (now_us == NULL)
    {
        return ((wheel_read() & DEN_BOOT_SERVICE_HOLD_RAW)
                == DEN_BOOT_SERVICE_HOLD_RAW)
               ? 1u
               : 0u;
    }

    start = now_us();
    for (;;)
    {
        uint32_t now = now_us();
        uint32_t raw = wheel_read();

        if ((raw & DEN_BOOT_SERVICE_HOLD_RAW) == DEN_BOOT_SERVICE_HOLD_RAW)
        {
            if (holding == 0u)
            {
                holding = 1u;
                hold_since = now;
            }
            if ((uint32_t)(now - hold_since) >= DEN_BOOT_SERVICE_DEBOUNCE_US)
                return 1u;
        }
        else
        {
            holding = 0u;
        }

        if ((uint32_t)(now - start) >= DEN_BOOT_SERVICE_DETECT_WINDOW_US)
            return 0u;
    }
}

/* --- §8.5 refusal logging into valid 0xDF -------------------------------- */

struct svc_part_window
{
    const den_boot_service_media *media;
    uint64_t base_lba;
    uint64_t lba_count;
};

static int32_t svc_media_read(void *ctx, uint64_t offset, void *buffer,
                              uint32_t length)
{
    const struct svc_part_window *w = (const struct svc_part_window *)ctx;
    uint8_t *dst = (uint8_t *)buffer;
    uint32_t done = 0u;
    uint8_t sec[SERVICE_SECTOR_BYTES];

    if ((w == NULL) || (w->media == NULL) || (w->media->read_512 == NULL)
        || (buffer == NULL))
        return -1;
    if ((offset > ((uint64_t)w->lba_count << DEN_BLOCK_SECTOR_LOG2))
        || ((uint64_t)length
            > (((uint64_t)w->lba_count << DEN_BLOCK_SECTOR_LOG2) - offset)))
        return -1;

    while (done < length)
    {
        uint64_t cur = offset + done;
        uint64_t lba = w->base_lba + (cur >> DEN_BLOCK_SECTOR_LOG2);
        uint32_t in_sec = (uint32_t)(cur & (SERVICE_SECTOR_BYTES - 1u));
        uint32_t take = SERVICE_SECTOR_BYTES - in_sec;

        if (take > (length - done))
            take = length - done;
        if (!w->media->read_512(w->media->context, lba, 1u, sec))
            return -1;
        svc_copy(dst + done, sec + in_sec, take);
        done += take;
    }
    return 0;
}

static int32_t svc_media_write(void *ctx, uint64_t offset, const void *data,
                               uint32_t length)
{
    const struct svc_part_window *w = (const struct svc_part_window *)ctx;
    const uint8_t *src = (const uint8_t *)data;
    uint32_t done = 0u;
    uint8_t sec[SERVICE_SECTOR_BYTES];

    if ((w == NULL) || (w->media == NULL) || (w->media->read_512 == NULL)
        || (w->media->write_512 == NULL) || (data == NULL))
        return -1;
    if ((offset > ((uint64_t)w->lba_count << DEN_BLOCK_SECTOR_LOG2))
        || ((uint64_t)length
            > (((uint64_t)w->lba_count << DEN_BLOCK_SECTOR_LOG2) - offset)))
        return -1;

    while (done < length)
    {
        uint64_t cur = offset + done;
        uint64_t lba = w->base_lba + (cur >> DEN_BLOCK_SECTOR_LOG2);
        uint32_t in_sec = (uint32_t)(cur & (SERVICE_SECTOR_BYTES - 1u));
        uint32_t take = SERVICE_SECTOR_BYTES - in_sec;

        if (take > (length - done))
            take = length - done;
        if ((in_sec != 0u) || (take < SERVICE_SECTOR_BYTES))
        {
            if (!w->media->read_512(w->media->context, lba, 1u, sec))
                return -1;
        }
        svc_copy(sec + in_sec, src + done, take);
        if (!w->media->write_512(w->media->context, lba, 1u, sec))
            return -1;
        done += take;
    }
    return (int32_t)length;
}

static int32_t svc_media_flush(void *ctx)
{
    const struct svc_part_window *w = (const struct svc_part_window *)ctx;

    if ((w == NULL) || (w->media == NULL))
        return -1;
    if (w->media->flush == NULL)
        return 0;
    return w->media->flush(w->media->context) ? 0 : -1;
}

static uint8_t svc_try_log_at(const den_boot_service_media *media,
                              uint64_t base_lba, uint64_t lba_count,
                              const uint8_t payload[DEN_BOOT_SERVICE_FAIL_BYTES])
{
    struct svc_part_window win;
    struct den_state_media log_media;
    struct den_state_log log;
    union den_state_index_slot slots[SERVICE_STATE_SLOTS];
    den_state_status st;
    uint64_t state_lbas =
        (uint64_t)DEN_STATE_PARTITION_BYTES >> DEN_BLOCK_SECTOR_LOG2;

    if ((media->total_sectors_512 < state_lbas)
        || (base_lba >= media->total_sectors_512)
        || (lba_count < state_lbas)
        || (base_lba > (media->total_sectors_512 - state_lbas)))
        return 0u;

    win.media = media;
    win.base_lba = base_lba;
    win.lba_count = state_lbas;
    log_media.context = &win;
    log_media.read = svc_media_read;
    log_media.write = svc_media_write;
    log_media.flush = svc_media_flush;

    /* NEVER call den_state_log_format(): unformatted disks are strictly refused. */
    if (den_state_log_open(&log, &log_media, slots, SERVICE_STATE_SLOTS)
        != DEN_STATE_OK)
        return 0u;

    st = den_state_log_append(&log, DEN_BOOT_SERVICE_FAIL_TYPE,
                              DEN_BOOT_SERVICE_FAIL_KEY, payload,
                              DEN_BOOT_SERVICE_FAIL_BYTES);
    if (st == DEN_STATE_FULL)
    {
        uint8_t scratch[DEN_STATE_MAX_PAYLOAD];

        if (den_state_log_compact(&log, scratch, (uint32_t)sizeof scratch)
            != DEN_STATE_OK)
            return 0u;
        st = den_state_log_append(&log, DEN_BOOT_SERVICE_FAIL_TYPE,
                                  DEN_BOOT_SERVICE_FAIL_KEY, payload,
                                  DEN_BOOT_SERVICE_FAIL_BYTES);
    }
    return (st == DEN_STATE_OK) ? 1u : 0u;
}

uint8_t den_boot_service_log_refusal(const den_boot_service_media *media,
                                     uint32_t step, uint32_t detail,
                                     uint8_t diag)
{
    uint8_t mbr[SERVICE_SECTOR_BYTES];
    uint8_t payload[DEN_BOOT_SERVICE_FAIL_BYTES];
    uint32_t idx;

    if ((media == NULL) || (media->read_512 == NULL)
        || (media->write_512 == NULL) || (media->total_sectors_512 == 0u))
        return 0u;

    if (!media->read_512(media->context, 0u, 1u, mbr))
        return 0u;
    if ((mbr[SERVICE_MBR_SIG_OFF] != 0x55u)
        || (mbr[SERVICE_MBR_SIG_OFF + 1u] != 0xAAu))
        return 0u;

    svc_put_le16(&payload[0], DEN_BOOT_SERVICE_FAIL_SOURCE_BOOT);
    svc_put_le16(&payload[2], (uint16_t)(detail & 0xFFFFu));
    svc_put_le32(&payload[4], step);
    svc_put_le64(&payload[8], (uint64_t)diag);

    for (idx = 0u; idx < SERVICE_MBR_PARTS; ++idx)
    {
        const uint8_t *p = &mbr[SERVICE_MBR_PART_OFF
                                + (idx * SERVICE_MBR_PART_BYTES)];
        uint8_t ptype = p[4];
        uint32_t start = svc_get_le32(&p[8]);
        uint32_t count = svc_get_le32(&p[12]);

        if ((ptype != DEN_BOOT_SERVICE_STATE_TYPE) || (start == 0u)
            || (count == 0u))
            continue;

        /* 6G/7G MBR entries may be in 512 B sectors or in 4 KiB blocks
         * (<< 3). Plain 512-byte units first, matching
         * den_boot_disk_locate_records() and firmware/den_storage.c. */
        if (svc_try_log_at(media, (uint64_t)start, (uint64_t)count, payload)
            != 0u)
            return 1u;
        if (svc_try_log_at(media, (uint64_t)start << 3u,
                           (uint64_t)count << 3u, payload)
            != 0u)
            return 1u;
    }
    return 0u;
}

/* --- raw disk adapter ---------------------------------------------------- */

static bool disk_read_512_cb(void *context, uint64_t lba, uint32_t count,
                             void *buffer)
{
    den_boot_disk *disk = (den_boot_disk *)context;

    if ((disk == NULL) || (buffer == NULL) || (count == 0u))
        return false;
    return den_boot_disk_raw_read(disk, lba, count, (uint8_t *)buffer)
           == DEN_REFUSE_NONE;
}

static bool disk_write_512_cb(void *context, uint64_t lba, uint32_t count,
                              const void *buffer)
{
    den_boot_disk *disk = (den_boot_disk *)context;

    if ((disk == NULL) || (buffer == NULL) || (count == 0u))
        return false;
    return den_boot_disk_raw_write(disk, lba, count, (const uint8_t *)buffer)
           == DEN_REFUSE_NONE;
}

static bool disk_flush_cb(void *context)
{
    den_boot_disk *disk = (den_boot_disk *)context;

    if (disk == NULL)
        return false;
    return den_boot_disk_flush(disk) == DEN_REFUSE_NONE;
}

den_boot_service_media den_boot_service_disk_media(den_boot_disk *disk)
{
    den_boot_service_media m;

    svc_zero(&m, sizeof m);
    if (disk != NULL)
    {
        m.context = disk;
        m.total_sectors_512 = disk->ident.sectors;
        m.read_512 = disk_read_512_cb;
        m.write_512 = disk_write_512_cb;
        m.flush = disk_flush_cb;
    }
    return m;
}

den_boot_service_usb_ops den_boot_service_device_usb_ops(void)
{
    den_boot_service_usb_ops ops;

    ops.init = den_usb_init;
    ops.stop = den_usb_stop;
    ops.poll = den_usb_poll;
    ops.ep0_send = den_usb_ep0_send;
    ops.ep0_ack = den_usb_ep0_ack;
    ops.ep0_stall = den_usb_ep0_stall;
    ops.set_address = den_usb_set_address;
    ops.ep_enable_bulk = den_usb_ep_enable_bulk;
    ops.bulk_tx = den_usb_bulk_tx;
    ops.bulk_rx = den_usb_bulk_rx;
    ops.bulk_stall = den_usb_bulk_stall;
    return ops;
}

/* --- Service Mode MSC/USB + physical button unlock confirmation ---------- */

static void svc_sample_unlock_centre(den_boot_service *svc)
{
    uint32_t raw;

    if ((svc->wheel_read == NULL) || (svc->now_us == NULL))
        return;
    raw = svc->wheel_read();
    if ((raw & DEN_WHEEL_RAW_MENU) != 0u)
    {
        svc->unlock_centre_holding = 0u;
        return;
    }
    if ((raw & DEN_WHEEL_RAW_CENTRE) != 0u)
    {
        if (svc->unlock_centre_holding == 0u)
        {
            svc->unlock_centre_holding = 1u;
            svc->unlock_centre_since = svc->now_us();
        }
    }
    else
    {
        svc->unlock_centre_holding = 0u;
    }
}

static bool svc_write_unlock_confirm(void *context, bool unlock)
{
    den_boot_service *svc = (den_boot_service *)context;
    uint32_t now;

    if (svc == NULL)
        return false;
    if (!unlock)
    {
        svc->write_unlocked = 0u;
        svc->unlock_centre_holding = 0u;
        return true;
    }
    if ((svc->wheel_read == NULL) || (svc->now_us == NULL))
        return false;

    /* Never wait inside den_usb_poll or an MSC callback. The host retries
     * DATA_PROTECT while the person keeps Centre held; only a continuous
     * 500 ms hold observed by the normal service poll can succeed. */
    svc_sample_unlock_centre(svc);
    if ((svc->wheel_read() & DEN_WHEEL_RAW_MENU) != 0u)
        return false;
    if (svc->unlock_centre_holding == 0u)
        return false;
    now = svc->now_us();
    if ((uint32_t)(now - svc->unlock_centre_since)
        < DEN_BOOT_SERVICE_CONFIRM_HOLD_US)
        return false;
    svc->write_unlocked = 1u;
    return true;
}

static bool svc_disk_read(void *ctx, uint64_t sector, uint32_t count,
                          void *buffer)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc == NULL) || (svc->media.read_512 == NULL))
        return false;
    return svc->media.read_512(svc->media.context, sector, count, buffer);
}

static bool svc_disk_write(void *ctx, uint64_t sector, uint32_t count,
                           const void *buffer)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc == NULL) || (svc->media.write_512 == NULL))
        return false;
    return svc->media.write_512(svc->media.context, sector, count, buffer);
}

static bool svc_disk_flush(void *ctx)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if (svc == NULL)
        return false;
    if (svc->media.flush == NULL)
        return true;
    return svc->media.flush(svc->media.context);
}

static void svc_disk_eject(void *ctx)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if (svc != NULL)
        svc->ejected = 1u;
}

static uint8_t svc_ep_num(uint8_t ep)
{
    return (ep == DEN_MSC_EP_IN) ? 1u : 2u;
}

static uint8_t svc_ep_dir(uint8_t ep)
{
    return (ep == DEN_MSC_EP_IN) ? DEN_USB_DIR_IN : DEN_USB_DIR_OUT;
}

static bool svc_ep0_tx(void *ctx, const uint8_t *data, uint16_t len)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc == NULL) || (data == NULL) || (len > DEN_USB_EP0_MAX_PACKET)
        || (svc->ops.ep0_send == NULL))
        return false;
    svc_copy(svc->ep0_bounce, data, (size_t)len);
    return svc->ops.ep0_send(&svc->usb, svc->ep0_bounce, (uint32_t)len)
           == DEN_OK;
}

static void svc_ep0_ack(void *ctx)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc == NULL) || (svc->configuring != 0u) || (svc->ops.ep0_ack == NULL))
        return;
    (void)svc->ops.ep0_ack(&svc->usb);
}

static void svc_ep0_stall(void *ctx)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc != NULL) && (svc->ops.ep0_stall != NULL))
        (void)svc->ops.ep0_stall(&svc->usb);
}

static void svc_set_address(void *ctx, uint8_t addr)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc != NULL) && (svc->ops.set_address != NULL))
        (void)svc->ops.set_address(&svc->usb, addr);
}

static void svc_config_eps(void *ctx, bool configured)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc == NULL) || !configured || (svc->ops.ep_enable_bulk == NULL))
        return;
    (void)svc->ops.ep_enable_bulk(&svc->usb, 1u, DEN_USB_DIR_IN);
    (void)svc->ops.ep_enable_bulk(&svc->usb, 2u, DEN_USB_DIR_OUT);
}

static bool svc_bulk_tx(void *ctx, const uint8_t *data, uint32_t len)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc == NULL) || (data == NULL) || (len == 0u)
        || (len > DEN_MSC_BLOCK_BYTES) || (svc->ops.bulk_tx == NULL))
        return false;
    svc_copy(svc->bulk_tx_buf, data, (size_t)len);
    return svc->ops.bulk_tx(&svc->usb, 1u, svc->bulk_tx_buf, len) == DEN_OK;
}

static bool svc_bulk_rx(void *ctx, uint8_t *data, uint32_t len)
{
    den_boot_service *svc = (den_boot_service *)ctx;
    uint32_t mps;
    uint32_t dma_len;

    if ((svc == NULL) || (data == NULL) || (len == 0u)
        || (len > DEN_MSC_BLOCK_BYTES) || (svc->ops.bulk_rx == NULL))
        return false;
    mps = den_usb_bulk_max_packet(&svc->usb);
    if ((mps == 0u) || ((mps & (mps - 1u)) != 0u))
        return false;
    dma_len = (len + (mps - 1u)) & ~(mps - 1u);
    if (dma_len > DEN_MSC_BLOCK_BYTES)
        dma_len = DEN_MSC_BLOCK_BYTES;

    svc->rx_dst = data;
    svc->rx_len = len;
    if (svc->ops.bulk_rx(&svc->usb, 2u, svc->bulk_rx_buf, dma_len) != DEN_OK)
    {
        svc->rx_dst = NULL;
        svc->rx_len = 0u;
        return false;
    }
    return true;
}

static void svc_bulk_stall(void *ctx, uint8_t ep, bool stalled)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if ((svc == NULL) || (svc->ops.bulk_stall == NULL))
        return;
    (void)svc->ops.bulk_stall(&svc->usb, svc_ep_num(ep), svc_ep_dir(ep),
                              (uint8_t)(stalled ? 1u : 0u));
}

static void svc_usb_setup(void *ctx, const den_usb_setup *setup,
                          const void *data, uint32_t len)
{
    den_boot_service *svc = (den_boot_service *)ctx;
    uint8_t raw[8];

    (void)data;
    (void)len;
    if ((svc == NULL) || (setup == NULL))
        return;
    raw[0] = setup->bmRequestType;
    raw[1] = setup->bRequest;
    raw[2] = (uint8_t)(setup->wValue & 0xFFu);
    raw[3] = (uint8_t)(setup->wValue >> 8);
    raw[4] = (uint8_t)(setup->wIndex & 0xFFu);
    raw[5] = (uint8_t)(setup->wIndex >> 8);
    raw[6] = (uint8_t)(setup->wLength & 0xFFu);
    raw[7] = (uint8_t)(setup->wLength >> 8);
    den_msc_set_speed(&svc->msc, svc->usb.high_speed != 0u);
    (void)den_msc_handle_setup(&svc->msc, raw);
}

static void svc_usb_bulk_out(void *ctx, uint8_t ep, const void *data,
                             uint32_t len)
{
    den_boot_service *svc = (den_boot_service *)ctx;
    uint32_t n = len;

    (void)ep;
    if ((svc == NULL) || (data == NULL) || (svc->rx_dst == NULL))
        return;
    if (n > svc->rx_len)
        n = svc->rx_len;
    svc_copy(svc->rx_dst, data, (size_t)n);
    svc->rx_dst = NULL;
    svc->rx_len = 0u;
    den_msc_rx_done(&svc->msc, n);
}

static void svc_usb_bulk_in(void *ctx, uint8_t ep, uint32_t len)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    (void)ep;
    if (svc != NULL)
        den_msc_tx_done(&svc->msc, len);
}

static void svc_configure_msc(den_boot_service *svc, uint8_t cfg)
{
    uint8_t setup[8];

    if (cfg > 1u)
        return;
    setup[0] = 0x00u;
    setup[1] = 0x09u;
    setup[2] = cfg;
    setup[3] = 0x00u;
    setup[4] = 0x00u;
    setup[5] = 0x00u;
    setup[6] = 0x00u;
    setup[7] = 0x00u;
    den_msc_set_speed(&svc->msc, svc->usb.high_speed != 0u);
    svc->configuring = 1u;
    (void)den_msc_handle_setup(&svc->msc, setup);
    svc->configuring = 0u;
    /* SET_CONFIGURATION ran den_msc_reset() inside the MSC, which restored
     * read-only when write unlock was enabled. Keep the mirror in step on
     * this path too (the configured callback, not just bus reset). */
    svc->write_unlocked = 0u;
    svc->unlock_centre_holding = 0u;
}

static void svc_usb_bus_reset(void *ctx)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if (svc == NULL)
        return;
    den_msc_set_speed(&svc->msc, false);
    /* A bus reset / re-enumeration ends any Service Mode unlock, so it can
     * never leak across the reset. den_msc_reset() (inside the
     * SET_CONFIGURATION below) restores read-only too; doing it here keeps
     * this layer's write_unlocked mirror in step either way. */
    den_msc_set_read_only(&svc->msc, true);
    svc->write_unlocked = 0u;
    svc->unlock_centre_holding = 0u;
    svc_configure_msc(svc, 0u);
}

static void svc_usb_configured(void *ctx, uint8_t cfg)
{
    den_boot_service *svc = (den_boot_service *)ctx;

    if (svc != NULL)
        svc_configure_msc(svc, cfg);
}

static const den_usb_callbacks svc_usb_callbacks = {
    svc_usb_setup,
    svc_usb_bulk_out,
    svc_usb_bulk_in,
    svc_usb_bus_reset,
    svc_usb_configured
};

den_err den_boot_service_init(den_boot_service *svc,
                              const den_boot_service_media *media,
                              const den_boot_service_usb_ops *ops,
                              uint32_t (*wheel_read)(void),
                              uint32_t (*now_us)(void),
                              uint8_t (*vbus_read)(void *),
                              void *vbus_context, uint16_t refusal_code)
{
    struct den_msc_usb usb_if;
    struct den_msc_disk disk_if;
    den_err err;

    /* A missing struct or a missing read callback is an argument error,
     * dead disk or not. A 0-sector medium is not: it is the intentionally
     * dead-disk shape (see the media_present handling below), and it must
     * still initialise so USB enumerates for diagnostics/recovery. */
    if ((svc == NULL) || (media == NULL) || (media->read_512 == NULL))
        return DEN_ERR_ARGUMENT;

    svc_zero(svc, sizeof *svc);
    svc->media = *media;
    svc->ops = (ops != NULL) ? *ops : den_boot_service_device_usb_ops();
    svc->wheel_read = wheel_read;
    svc->now_us = now_us;
    svc->vbus_read = vbus_read;
    svc->vbus_context = vbus_context;
    svc->refusal_code = refusal_code;

    usb_if.context = svc;
    usb_if.ep0_tx = svc_ep0_tx;
    usb_if.ep0_stall = svc_ep0_stall;
    usb_if.ep0_ack = svc_ep0_ack;
    usb_if.set_address = svc_set_address;
    usb_if.config_eps = svc_config_eps;
    usb_if.bulk_tx = svc_bulk_tx;
    usb_if.bulk_rx = svc_bulk_rx;
    usb_if.bulk_stall = svc_bulk_stall;

    disk_if.sector_count_512 = media->total_sectors_512;
    disk_if.base_sector_512 = 0u; /* Whole physical disk in Service Mode. */
    disk_if.read_only = true;     /* Always starts read-only (§8.6). */
    disk_if.read_512 = svc_disk_read;
    disk_if.write_512 = svc_disk_write;
    disk_if.flush = svc_disk_flush;
    disk_if.on_eject = svc_disk_eject;
    disk_if.context = svc;

    err = den_msc_init(&svc->msc, &usb_if, &disk_if);
    if (err != DEN_OK)
        return err;
    if (media->total_sectors_512 == 0u)
    {
        /* Dead or never-identified disk: withdraw the medium so INQUIRY
         * still answers as "DenPod Service" while TEST UNIT READY / READ
         * CAPACITY / READ return NOT READY (02/3A/00). den_msc_init()
         * accepts the zero sector count and defaults media present. */
        den_msc_set_media_present(&svc->msc, false);
    }
    err = den_msc_set_product(&svc->msc, "DenPod Service");
    if (err != DEN_OK)
        return err;
    den_msc_set_service_info(&svc->msc, refusal_code);
    /* No medium presented has nothing to write to, so no unlock to grant. */
    if ((media->write_512 != NULL) && (media->total_sectors_512 != 0u))
    {
        err = den_msc_set_write_unlock(&svc->msc, true,
                                       svc_write_unlock_confirm, svc);
        if (err != DEN_OK)
            return err;
    }
    return DEN_OK;
}

den_err den_boot_service_start(den_boot_service *svc)
{
    den_err err;

    if ((svc == NULL) || (svc->ops.init == NULL))
        return DEN_ERR_ARGUMENT;
    if (svc->active != 0u)
        return DEN_OK;

    err = svc->ops.init(&svc->usb, &svc_usb_callbacks, svc);
    if (err != DEN_OK)
        return err;
    svc->active = 1u;
    svc->ejected = 0u;
    svc->write_unlocked = 0u;
    svc->unlock_centre_holding = 0u;
    return DEN_OK;
}

den_err den_boot_service_poll(den_boot_service *svc)
{
    if (svc == NULL)
        return DEN_ERR_ARGUMENT;
    if (svc->active == 0u)
        return DEN_ERR_STATE;
    svc_sample_unlock_centre(svc);
    if (svc->ops.poll != NULL)
        svc->ops.poll(&svc->usb);
    return den_msc_poll(&svc->msc);
}

den_err den_boot_service_stop(den_boot_service *svc)
{
    den_err err = DEN_OK;

    if (svc == NULL)
        return DEN_ERR_ARGUMENT;
    if (svc->active != 0u)
    {
        if (svc->media.flush != NULL)
            (void)svc->media.flush(svc->media.context);
        if (svc->ops.stop != NULL)
            err = svc->ops.stop(&svc->usb);
        den_msc_set_read_only(&svc->msc, true);
        svc->write_unlocked = 0u;
        svc->unlock_centre_holding = 0u;
        svc->active = 0u;
    }
    return err;
}

den_err den_boot_service_run(den_boot_service *svc)
{
    den_err err;

    uint32_t absent_since = 0u;
    uint8_t absent = 0u;

    err = den_boot_service_start(svc);
    if (err != DEN_OK)
        return err;

    for (;;)
    {
        (void)den_boot_service_poll(svc);
        if (svc->ejected != 0u)
            break;
        /* Only a successful ABSENT sample counts toward exit. UNKNOWN and
         * CONNECTED both break the continuous-absence window; a PMU glitch
         * therefore cannot masquerade as an unplugged cable. */
        if ((svc->vbus_read != NULL)
            && (svc->vbus_read(svc->vbus_context) == DEN_BOOT_VBUS_ABSENT))
        {
            uint32_t now;
            if (svc->now_us == NULL)
                break;
            now = svc->now_us();
            if (absent == 0u)
            {
                absent_since = now;
                absent = 1u;
            }
            if ((uint32_t)(now - absent_since) >= 100000u)
                break;
        }
        else
            absent = 0u;
        if ((svc->wheel_read != NULL)
            && ((svc->wheel_read()
                 & (DEN_WHEEL_RAW_MENU | DEN_WHEEL_RAW_CENTRE))
                == (DEN_WHEEL_RAW_MENU | DEN_WHEEL_RAW_CENTRE)))
            break;
    }
    return den_boot_service_stop(svc);
}
