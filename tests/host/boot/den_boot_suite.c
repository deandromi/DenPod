/* den_boot_suite.c — the digests and the signature, against committed vectors.
 *
 * The vectors are a file, not a constant in this source, because they were produced
 * by something that is not this code: `hashlib` for the digests and OpenSSL's ed25519
 * for the signatures, through `tests/host/make_vectors.py`, whose header records the
 * command. A vector written down by hand is a vector that agrees with the bug it was
 * written next to.
 *
 * Usage: den_boot_suite <vectors-file>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_crc32c.h"
#include "den_ed25519.h"
#include "den_sha256.h"

#define MAX_MSG 4096u

static int unhex(const char *text, uint8_t *out, size_t capacity, size_t *length)
{
    size_t n;
    size_t i;

    if (strcmp(text, "-") == 0) {      /* the empty message, written as one dash */
        *length = 0u;
        return 1;
    }
    n = strlen(text);
    if ((n % 2u) != 0u) {
        return 0;
    }
    n /= 2u;
    if (n > capacity) {
        return 0;
    }
    for (i = 0u; i < n; i++) {
        unsigned value;
        if (sscanf(text + (2u * i), "%2x", &value) != 1) {
            return 0;
        }
        out[i] = (uint8_t)value;
    }
    *length = n;
    return 1;
}

/* Splits a line into at most five tokens, so a line with three fields and a line with
 * five are both read the same way. */
static unsigned tokenize(char *line, char *tokens[], unsigned capacity)
{
    unsigned count = 0u;
    char *at = line;

    while ((count < capacity) && (*at != '\0')) {
        while ((*at == ' ') || (*at == '\t') || (*at == '\n') || (*at == '\r')) {
            *at = '\0';
            at++;
        }
        if (*at == '\0') {
            break;
        }
        tokens[count] = at;
        count++;
        while ((*at != '\0') && (*at != ' ') && (*at != '\t') && (*at != '\n') && (*at != '\r')) {
            at++;
        }
        if (*at != '\0') {
            /* Terminate the token we just walked. Without this the last token on a
             * line keeps its newline and every comparison against it fails. */
            *at = '\0';
            at++;
        }
    }
    return count;
}

static void print_hex(const uint8_t *data, size_t length)
{
    size_t i;

    for (i = 0u; i < length; i++) {
        printf("%02x", (unsigned)data[i]);
    }
}

int main(int argc, char **argv)
{
    FILE *file;
    char line[3u * MAX_MSG];
    unsigned pass = 0u;
    unsigned fail = 0u;

    if (argc != 2) {
        printf("usage: %s <vectors-file>\n", argv[0]);
        return 2;
    }
    file = fopen(argv[1], "r");
    if (file == NULL) {
        printf("cannot open %s\n", argv[1]);
        return 2;
    }

    while (fgets(line, sizeof line, file) != NULL) {
        char *token[5];
        unsigned count;
        const char *kind;
        const char *a;
        const char *b;

        if ((line[0] == '#') || (line[0] == '\n')) {
            continue;
        }
        count = tokenize(line, token, 5u);
        if (count < 3u) {
            continue;
        }
        kind = token[0];
        a = token[1];
        b = token[2];

        if (strcmp(kind, "sha256") == 0) {
            uint8_t message[MAX_MSG];
            uint8_t want[32];
            uint8_t got[32];
            size_t message_length = 0u;
            size_t want_length = 0u;

            if ((unhex(a, message, MAX_MSG, &message_length) == 0)
                || (unhex(b, want, 32u, &want_length) == 0) || (want_length != 32u)) {
                printf("FAIL sha256 malformed\n");
                fail++;
                continue;
            }
            den_sha256_hash(message, message_length, got);
            if (memcmp(got, want, 32u) == 0) {
                pass++;
            } else {
                printf("FAIL sha256(%zu bytes) got ", message_length);
                print_hex(got, 32u);
                printf("\n");
                fail++;
            }
        } else if (strcmp(kind, "crc32c") == 0) {
            uint8_t message[MAX_MSG];
            size_t message_length = 0u;
            unsigned want = 0u;

            if ((unhex(a, message, MAX_MSG, &message_length) == 0)
                || (sscanf(b, "%8x", &want) != 1)) {
                printf("FAIL crc32c malformed\n");
                fail++;
                continue;
            }
            /* The vector is one message, so it is one chunk with the first-chunk
             * seed — the same call §9.5's log makes for a whole record. */
            if (den_crc32c(0u, message, message_length) == (uint32_t)want) {
                pass++;
            } else {
                printf("FAIL crc32c(%zu bytes) got %08x want %08x\n",
                       message_length, (unsigned)den_crc32c(0u, message, message_length), want);
                fail++;
            }
        } else if (strcmp(kind, "ed25519") == 0) {
            uint8_t public_key[32];
            uint8_t signature[64];
            uint8_t message[MAX_MSG];
            size_t public_length = 0u;
            size_t signature_length = 0u;
            size_t message_length = 0u;
            den_refusal err;
            int ok;

            if ((count < 5u)
                || ((unhex(a, public_key, 32u, &public_length) == 0) || (public_length != 32u))
                || ((unhex(b, signature, 64u, &signature_length) == 0) || (signature_length != 64u))
                || (unhex(token[3], message, MAX_MSG, &message_length) == 0)) {
                printf("FAIL ed25519 malformed\n");
                fail++;
                continue;
            }
            err = den_ed25519_verify(public_key, signature, message, message_length);
            ok = (err == DEN_REFUSE_NONE) ? 1 : 0;
            if (ok == (strcmp(token[4], "ok") == 0 ? 1 : 0)) {
                pass++;
            } else {
                printf("FAIL ed25519 expected %s got %s\n", token[4],
                       (err == DEN_REFUSE_NONE) ? "ok" : "refused");
                fail++;
            }
        } else {
            printf("FAIL unknown vector kind %s\n", kind);
            fail++;
        }
    }
    fclose(file);

    printf("vectors: %u passed, %u failed\n", pass, fail);
    return (fail == 0u) ? 0 : 1;
}
