/* den_boot_crc32c.h — CRC-32C (Castagnoli), the checksum of every boot record.
 *
 * §9.6: the boot partition's header states "checksum rules", and §9.5 uses CRC-32C
 * for the state log. The boot records use the same polynomial so that one
 * implementation and one test cover both, and so a person reading a hexdump meets
 * one checksum in this project instead of two.
 *
 * Bitwise, not table-driven: a 256-entry table costs 1 KiB of .rodata in an image
 * bounded at 129,024 bytes (§1.4) to save time that one boot does not spend.
 */
#ifndef DEN_BOOT_CRC32C_H
#define DEN_BOOT_CRC32C_H

#include <stddef.h>
#include <stdint.h>

/* The reflected form of 0x1EDC6F41, which is what a byte-at-a-time loop needs. */
#define DEN_BOOT_CRC32C_POLY 0x82F63B78u

/* Continues a running CRC. Start with 0, finish with den_boot_crc32c_finish(). */
uint32_t den_boot_crc32c_update(uint32_t crc, const uint8_t *data, size_t length);

/* The one-shot form, for a whole record: init, update, finish. */
uint32_t den_boot_crc32c(const uint8_t *data, size_t length);

#endif /* DEN_BOOT_CRC32C_H */
