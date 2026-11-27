/* Host suite: CRC-32C, the checksum of §9.5's log.
 *
 * The vectors are the published ones — iSCSI's RFC 3720 appendix B and the
 * nine digits every CRC catalogue lists — so they are evidence rather than a
 * restatement: a test that checks a checksum against itself only proves that
 * it is deterministic.
 *
 * The API is the seed form, one function: `seed` is the previous result, or 0
 * for the first chunk. There is no begin and no end to test, because the seed
 * subsumes both — 0 is the begin, and the final xor lives inside every call,
 * so a chained stream and a single whole-buffer call are the same
 * computation and the chaining case below is the one that has to prove it.
 */
#include <stdint.h>

#include "den_crc32c.h"
#include "den_test.h"

static int case_nine_digits(void)
{
    static const uint8_t digits[] = {'1', '2', '3', '4', '5', '6', '7', '8',
                                     '9'};

    CHECK_EQ(den_crc32c(0u, digits, (uint32_t)sizeof(digits)), 0xe3069283u);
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

    CHECK_EQ(den_crc32c(0u, zeros, 32u), 0x8a9136aau);
    CHECK_EQ(den_crc32c(0u, ones, 32u), 0x62a8ab43u);
    CHECK_EQ(den_crc32c(0u, bytes, 32u), 0x46dd794eu);

    for (index = 0u; index < 32u; ++index) {
        bytes[index] = (uint8_t)(31u - index);
    }
    CHECK_EQ(den_crc32c(0u, bytes, 32u), 0x113fdb5cu);
    return 0;
}

static int case_chaining_equals_whole(void)
{
    static const uint8_t digits[] = {'1', '2', '3', '4', '5', '6', '7', '8',
                                     '9'};
    uint32_t chained;

    /* Pieces chained through the seed equal the whole: this is what the log
     * relies on, because a record's checksum covers a header and a payload
     * that are not adjacent in memory, and a bank is scanned in chunks. The
     * empty piece in the middle is there because the chunked scan may hand
     * one to the seed. */
    chained = den_crc32c(0u, digits, 1u);
    chained = den_crc32c(chained, digits + 1, 0u);
    chained = den_crc32c(chained, digits + 1, 8u);

    CHECK_EQ(chained, den_crc32c(0u, digits, 9u));
    CHECK_EQ(chained, 0xe3069283u);
    return 0;
}

static int case_zero_length_is_identity(void)
{
    /* A null buffer is allowed only for zero length, which is the contract
     * in den_crc32c.h and the reason this is the whole of the case. */
    CHECK_EQ(den_crc32c(0u, 0, 0u), 0u);
    CHECK_EQ(den_crc32c(0xe3069283u, 0, 0u), 0xe3069283u);
    return 0;
}

static const struct den_test_case cases[] = {
    {"nine digits", case_nine_digits},
    {"RFC 3720 vectors", case_rfc3720_vectors},
    {"chaining equals whole", case_chaining_equals_whole},
    {"zero length", case_zero_length_is_identity},
};

int main(void)
{
    return den_test_run("crc32c", cases, (int)(sizeof(cases) / sizeof(cases[0])));
}
