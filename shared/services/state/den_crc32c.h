/* DenPod services — CRC-32C, the checksum of §9.5's state log.
 *
 * CRC-32C is the Castagnoli polynomial, reflected: 0x82F63B78. It is chosen
 * over zlib's polynomial because it is the one whose implementation can be
 * checked against a published value in one line:
 *
 *   den_crc32c(0, "123456789", 9) == 0xE3069283
 *
 * It is computed here eight shifts per byte, with no table. A 256-word table
 * would be 1 KiB of .rodata and about eight times faster, and §12.7 is
 * explicit that a speed trade needs a measurement before it becomes a
 * number: a 30-byte record is 240 shifts, which is nothing next to the disk
 * write that follows it. The table arrives when §14.10 has a counter that
 * says it should.
 *
 * The three-part form exists because a record's checksum covers a header
 * that is not adjacent in memory to its payload, so the update has to be
 * streamable and the init and final xor have to be explicit.
 */
#ifndef DEN_CRC32C_H
#define DEN_CRC32C_H

#include <stdint.h>

/* The value to start a stream with. */
uint32_t den_crc32c_begin(void);

/* Fold `length` bytes into a stream. `data` may be null when `length` is
 * zero, in which case the stream is returned unchanged. */
uint32_t den_crc32c_update(uint32_t stream, const uint8_t *data,
                           uint32_t length);

/* The checksum of everything folded in so far. `den_crc32c_update()` must
 * not be called with a value returned by this function. */
uint32_t den_crc32c_end(uint32_t stream);

/* The checksum of one contiguous buffer: begin, update, end. */
uint32_t den_crc32c(const uint8_t *data, uint32_t length);

#endif /* DEN_CRC32C_H */
