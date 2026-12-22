/* den_boot_service.h — bootloader battery cutoff, refusal logging & Service Mode.
 *
 * §3.9 / §8.5 / §8.6:
 *   1. Before spinning up ATA on a cold boot, check battery state: below 10%
 *      off external power/charge, blink the #C63A2E red room for 5 seconds and
 *      power off cleanly.
 *   2. On a boot refusal after the disk is ready, inspect MBR for a valid,
 *      already-formatted 0xDF state partition and append one failure record
 *      (type 4, key 1, source 1). Never format or erase unformatted media.
 *   3. When a host USB cable is attached on refusal or Service Mode hold,
 *      expose the whole disk as a read-only USB MSC LUN ("DenPod Service") and
 *      gate SCSI 0xE0 write-unlock behind physical CENTRE confirmation.
 */
#ifndef DEN_BOOT_SERVICE_H
#define DEN_BOOT_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "den_board_6g.h"
#include "den_boot_disk.h"
#include "den_boot_refuse.h"
#include "den_boot_splash.h"
#include "den_err.h"
#include "den_msc.h"
#include "den_state_log.h"
#include "den_usb.h"
#include "den_wheel.h"

#define DEN_BOOT_SERVICE_LOW_BATT_PCT 10u
#define DEN_BOOT_SERVICE_BLINK_CYCLES 5u
#define DEN_BOOT_SERVICE_BLINK_HALF_US 500000u

#define DEN_BOOT_SERVICE_STATE_TYPE 0xDFu
#define DEN_BOOT_SERVICE_FAIL_TYPE 4u
#define DEN_BOOT_SERVICE_FAIL_KEY 1u
#define DEN_BOOT_SERVICE_FAIL_SOURCE_BOOT 1u
#define DEN_BOOT_SERVICE_FAIL_BYTES 16u

/* Host retry budget for a nonblocking physical confirmation. The device
 * never waits this long inside a USB callback. */
#define DEN_BOOT_SERVICE_CONFIRM_US 10000000u
#define DEN_BOOT_SERVICE_CONFIRM_HOLD_US 500000u
#define DEN_BOOT_SERVICE_HOLD_RAW (DEN_WHEEL_RAW_PLAY | DEN_WHEEL_RAW_CENTRE)

/* The early-boot Service Mode entry window: Play+Centre must be sampled
 * inside this window after the DFU settle, held continuously for the
 * debounce interval. 250 ms bounds the boot pause the gesture may add;
 * 20 ms rejects contact bounce and a glancing brush of both contacts. */
#define DEN_BOOT_SERVICE_DETECT_WINDOW_US 250000u
#define DEN_BOOT_SERVICE_DEBOUNCE_US 20000u

typedef struct den_boot_service_media
{
    void *context;
    uint64_t total_sectors_512;
    bool (*read_512)(void *context, uint64_t lba, uint32_t count,
                     void *buffer);
    bool (*write_512)(void *context, uint64_t lba, uint32_t count,
                      const void *buffer);
    bool (*flush)(void *context);
} den_boot_service_media;

typedef struct den_boot_service_usb_ops
{
    den_err (*init)(den_usb *usb, const den_usb_callbacks *cb, void *cb_ctx);
    den_err (*stop)(den_usb *usb);
    void (*poll)(den_usb *usb);
    den_err (*ep0_send)(den_usb *usb, const void *data, uint32_t len);
    den_err (*ep0_ack)(den_usb *usb);
    den_err (*ep0_stall)(den_usb *usb);
    den_err (*set_address)(den_usb *usb, uint8_t address);
    den_err (*ep_enable_bulk)(den_usb *usb, uint8_t ep, uint8_t dir);
    den_err (*bulk_tx)(den_usb *usb, uint8_t ep, const void *data,
                       uint32_t len);
    den_err (*bulk_rx)(den_usb *usb, uint8_t ep, void *data, uint32_t len);
    den_err (*bulk_stall)(den_usb *usb, uint8_t ep, uint8_t dir,
                          uint8_t stall);
} den_boot_service_usb_ops;

typedef struct den_boot_service
{
    den_usb usb;
    struct den_msc msc;
    den_boot_service_media media;
    den_boot_service_usb_ops ops;

    uint32_t (*wheel_read)(void);
    uint32_t (*now_us)(void);
    /* Returns DEN_BOOT_VBUS_ABSENT, CONNECTED or UNKNOWN. UNKNOWN is a
     * failed PMU read, not a confirmed cable absence. */
    uint8_t (*vbus_read)(void *context);
    void *vbus_context;

    uint8_t ep0_bounce[DEN_USB_EP0_MAX_PACKET] __attribute__((aligned(32)));
    uint8_t bulk_tx_buf[DEN_MSC_BLOCK_BYTES] __attribute__((aligned(32)));
    uint8_t bulk_rx_buf[DEN_MSC_BLOCK_BYTES] __attribute__((aligned(32)));
    uint8_t *rx_dst;
    uint32_t rx_len;

    uint16_t refusal_code;
    uint8_t active;
    uint8_t configuring;
    uint8_t ejected;
    uint8_t write_unlocked;
    uint8_t unlock_centre_holding;
    uint32_t unlock_centre_since;
} den_boot_service;

/* Poll the Play+Centre hold for up to DEN_BOOT_SERVICE_DETECT_WINDOW_US,
 * requiring DEN_BOOT_SERVICE_HOLD_RAW held continuously for at least
 * DEN_BOOT_SERVICE_DEBOUNCE_US; returns 1u as soon as that threshold is met
 * and 0u when the window expires (a hold begun too near the window's end to
 * debounce inside it is a miss, never an extension of the window).
 * `wheel_read`/`now_us` are the injected readers' shapes; a NULL
 * `wheel_read` returns 0u at once, and a NULL `now_us` degrades to one
 * raw sample. Elapsed time uses wrap-safe unsigned subtraction. */
uint8_t den_boot_service_hold_requested(uint32_t (*wheel_read)(void),
                                        uint32_t (*now_us)(void));

/* Returns 1 when battery is strictly below 10% and neither USB nor charging
 * is present; returns 0 otherwise. */
uint8_t den_boot_service_low_battery_check(const den_battery_status *batt);

/* ATA may start only after a successful battery read that is not below the
 * cutoff. UNKNOWN is not evidence of sufficient charge and fails closed. */
uint8_t den_boot_service_battery_allows_ata(den_err battery_result,
                                            const den_battery_status *batt);

/* Blinks the #C63A2E red room 5 times (5 seconds) and cuts power cleanly via
 * den_board_6g_power_off(). */
void den_boot_service_low_battery_shutdown(den_boot_splash *splash,
                                           den_pmu *pmu,
                                           void (*dwell_us)(uint32_t));

/* Inspect MBR for an already-formatted 0xDF partition and append one boot
 * failure record (type 4, key 1, source 1). Never calls den_state_log_format().
 * Returns 1 when a record was appended, 0 when skipped/refused. */
uint8_t den_boot_service_log_refusal(const den_boot_service_media *media,
                                     uint32_t step, uint32_t detail,
                                     uint8_t diag);

/* Convenience wrapper binding a ready den_boot_disk as raw 512-byte media. */
den_boot_service_media den_boot_service_disk_media(den_boot_disk *disk);

/* Default device USB ops table backed by den_usb. */
den_boot_service_usb_ops den_boot_service_device_usb_ops(void);

/* Initialise whole-disk read-only USB MSC Service Mode ("DenPod Service") with
 * SCSI 0xE0 write-unlock gated on physical CENTRE confirmation. A 0-sector
 * medium (dead / never-identified disk) still initialises: the medium is
 * withdrawn, INQUIRY answers and the media commands return NOT READY. */
den_err den_boot_service_init(den_boot_service *svc,
                              const den_boot_service_media *media,
                              const den_boot_service_usb_ops *ops,
                              uint32_t (*wheel_read)(void),
                              uint32_t (*now_us)(void),
                              uint8_t (*vbus_read)(void *),
                              void *vbus_context, uint16_t refusal_code);

den_err den_boot_service_start(den_boot_service *svc);
den_err den_boot_service_poll(den_boot_service *svc);
den_err den_boot_service_stop(den_boot_service *svc);

/* Start USB MSC Service Mode and poll until host eject, VBUS drop, or
 * Menu+Select DFU hold. Returns DEN_OK on clean exit. */
den_err den_boot_service_run(den_boot_service *svc);

#endif /* DEN_BOOT_SERVICE_H */
