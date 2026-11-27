/* Host suite: CRC-32C, the checksum of §9.5's log.
 *
 * The vectors are the published ones — iSCSI's RFC 3720 appendix B and the
 * nine digits every CRC catalogue lists — so they are evidence rather than a
 * restatement: a test that checks a checksum against itself only proves that
 * it is deterministic.
 */
#include <stdint.h>

#include "den_crc32c.h"
#include "den_test.h"

static int case_nine_digits(void)
{
    static const uint8_t digits[] = {'1', '2', '3', '4', '5', '6', '7', '8',
                                     '9'};

    CHECK_EQ(den_crc32c(digits, (uint32_t)sizeof(digits)), 0xe3069283u);
    return 0;
}

static int case_empty(void)
{
    CHECK_EQ(den_crc32c(0, 0u), 0x00000000u);
    CHECK_EQ(den_crc32c_begin(), 0xffffffffu);
    CHECK_EQ(den_crc32c_end(den_crc32c_begin()), 0x00000000u);
    return 0;
}

static int case_rfc3720_vectors(void)
{
    uint8_t zeros[32];
    uint8_t ones[32];
    uint8_t bytes[32];
    uint32_t index;

    for (index = 0u; index < 32u; ++index) {
        zeros[index] = 0x00u;
        ones[index] = 0xffu;
        bytes[index] = (uint8_t)index;
    }

    CHECK_EQ(den_crc32c(zeros, 32u), 0x8a9136aau);
    CHECK_EQ(den_crc32c(ones, 32u), 0x62a8ab43u);
    CHECK_EQ(den_crc32c(bytes, 32u), 0x46dd794eu);

    for (index = 0u; index < 32u; ++index) {
        bytes[index] = (uint8_t)(31u - index);
    }
    CHECK_EQ(den_crc32c(bytes, 32u), 0x113fdb5cu);
    return 0;
}

static int case_stream_equals_whole(void)
{
    static const uint8_t digits[] = {'1', '2', '3', '4', '5', '6', '7', '8',
                                     '9'};
    uint32_t stream = den_crc32c_begin();

    /* Four pieces, then compared with the whole: this is what the log relies
     * on, because a record's checksum covers a header and a payload that are
     * not adjacent in memory. */
    stream = den_crc32c_update(stream, digits, 1u);
    stream = den_crc32c_update(stream, digits + 1, 3u);
    stream = den_crc32c_update(stream, digits + 4, 0u);
    stream = den_crc32c_update(stream, digits + 4, 5u);

    CHECK_EQ(den_crc32c_end(stream), den_crc32c(digits, 9u));
    CHECK_EQ(den_crc32c_end(stream), 0xe3069283u);
    return 0;
}

static int case_zero_length_is_identity(void)
{
    uint32_t stream = den_crc32c_begin();

    /* A null buffer is allowed only for zero length, which is the contract
     * in den_crc32c.h and the reason this is the whole of the case. */
    CHECK_EQ(den_crc32c_update(stream, 0, 0u), stream);
    return 0;
}

static const struct den_test_case cases[] = {
    {"nine digits", case_nine_digits},
    {"empty", case_empty},
    {"RFC 3720 vectors", case_rfc3720_vectors},
    {"stream equals whole", case_stream_equals_whole},
    {"zero length", case_zero_length_is_identity},
};

int main(void)
{
    return den_test_run("crc32c", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
