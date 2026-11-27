/* den_sha256.c — see den_sha256.h.
 *
 * The round constants and the initial state are the fractional parts of the cube
 * and square roots of the first primes — the definition, not a remembered table.
 * They were generated from that definition and checked by reproducing
 * `hashlib.sha256` on four messages before being written here (§14.2).
 */

#include "den_sha256.h"

static const uint32_t k256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static const uint32_t h256[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
};

static uint32_t rotr32(uint32_t value, unsigned count)
{
    return (value >> count) | (value << (32u - count));
}

static void sha256_block(den_sha256 *ctx, const uint8_t block[64])
{
    uint32_t w[64];
    uint32_t a;
    uint32_t b;
    uint32_t c;
    uint32_t d;
    uint32_t e;
    uint32_t f;
    uint32_t g;
    uint32_t h;
    unsigned i;

    for (i = 0u; i < 16u; i++) {
        uint32_t at = i * 4u;
        w[i] = ((uint32_t)block[at] << 24)
             | ((uint32_t)block[at + 1u] << 16)
             | ((uint32_t)block[at + 2u] << 8)
             | (uint32_t)block[at + 3u];
    }
    for (i = 16u; i < 64u; i++) {
        uint32_t s0 = rotr32(w[i - 15u], 7u) ^ rotr32(w[i - 15u], 18u) ^ (w[i - 15u] >> 3);
        uint32_t s1 = rotr32(w[i - 2u], 17u) ^ rotr32(w[i - 2u], 19u) ^ (w[i - 2u] >> 10);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    for (i = 0u; i < 64u; i++) {
        uint32_t s1 = rotr32(e, 6u) ^ rotr32(e, 11u) ^ rotr32(e, 25u);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + s1 + ch + k256[i] + w[i];
        uint32_t s0 = rotr32(a, 2u) ^ rotr32(a, 13u) ^ rotr32(a, 22u);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

void den_sha256_init(den_sha256 *ctx)
{
    unsigned i;

    if (ctx == 0) {
        return;
    }
    for (i = 0u; i < 8u; i++) {
        ctx->state[i] = h256[i];
    }
    ctx->total_bytes = 0u;
    ctx->block_used = 0u;
}

void den_sha256_update(den_sha256 *ctx, const uint8_t *data, size_t length)
{
    size_t i = 0u;

    if ((ctx == 0) || ((data == 0) && (length != 0u))) {
        return;
    }
    ctx->total_bytes += (uint64_t)length;

    while (i < length) {
        uint32_t room = 64u - ctx->block_used;
        size_t take = length - i;

        if (take > (size_t)room) {
            take = (size_t)room;
        }
        {
            size_t k;
            for (k = 0u; k < take; k++) {
                ctx->block[ctx->block_used + (uint32_t)k] = data[i + k];
            }
        }
        ctx->block_used += (uint32_t)take;
        i += take;

        if (ctx->block_used == 64u) {
            sha256_block(ctx, ctx->block);
            ctx->block_used = 0u;
        }
    }
}

void den_sha256_final(den_sha256 *ctx, uint8_t out[DEN_SHA256_BYTES])
{
    uint64_t bits;
    unsigned i;

    if ((ctx == 0) || (out == 0)) {
        return;
    }
    bits = ctx->total_bytes * 8u;

    ctx->block[ctx->block_used] = 0x80u;
    ctx->block_used++;

    if (ctx->block_used > 56u) {
        while (ctx->block_used < 64u) {
            ctx->block[ctx->block_used] = 0u;
            ctx->block_used++;
        }
        sha256_block(ctx, ctx->block);
        ctx->block_used = 0u;
    }
    while (ctx->block_used < 56u) {
        ctx->block[ctx->block_used] = 0u;
        ctx->block_used++;
    }
    for (i = 0u; i < 8u; i++) {
        ctx->block[56u + i] = (uint8_t)(bits >> (56u - (8u * i)));
    }
    sha256_block(ctx, ctx->block);
    ctx->block_used = 0u;

    for (i = 0u; i < 8u; i++) {
        out[i * 4u] = (uint8_t)(ctx->state[i] >> 24);
        out[(i * 4u) + 1u] = (uint8_t)(ctx->state[i] >> 16);
        out[(i * 4u) + 2u] = (uint8_t)(ctx->state[i] >> 8);
        out[(i * 4u) + 3u] = (uint8_t)ctx->state[i];
    }
}

void den_sha256_hash(const uint8_t *data, size_t length, uint8_t out[DEN_SHA256_BYTES])
{
    den_sha256 ctx;

    den_sha256_init(&ctx);
    den_sha256_update(&ctx, data, length);
    den_sha256_final(&ctx, out);
}
