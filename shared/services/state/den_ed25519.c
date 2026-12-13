/* den_ed25519.c — see den_ed25519.h.
 *
 * Field elements are ten limbs in the conventional 32-bit radix: limb i has weight
 * 2^offset[i], the offsets are 0, 26, 51, 77, 102, 128, 153, 179, 204, 230, and the
 * widths alternate 26, 25. Ten limbs cover exactly 255 bits, which is why the last
 * one is 25 wide: the wrap at limb 9 *is* the modulus, because 2^255 = 19 (mod p).
 *
 * One invariant holds everywhere below: **a den_fe always has v[i] < 2^width[i].**
 * Every producer reduces before it returns. That costs a carry chain in fe_add and
 * removes a class of bounds argument that would otherwise have to be repeated at
 * every call site.
 *
 * Subtraction is done by negating through the canonical 32-byte encoding. It is not
 * the fastest way to compute a - b, and it is the way with no corner cases: the
 * additive-constant trick needs a per-limb constant that does not exist for this
 * radix at the low limb, and the corner it leaves is exactly the kind of thing that
 * verifies nine signatures out of ten.
 */

#include "den_ed25519.h"

#define FE_LIMBS 10u

typedef struct den_fe {
    uint32_t v[FE_LIMBS];
} den_fe;

static const uint8_t fe_width[FE_LIMBS] = { 26u, 25u, 26u, 25u, 26u, 25u, 26u, 25u, 26u, 25u };
static const uint8_t fe_offset[FE_LIMBS] = { 0u, 26u, 51u, 77u, 102u, 128u, 153u, 179u, 204u, 230u };

/* The modulus, as bytes and as words. p = 2^255 - 19. */
static const uint8_t p_bytes[32] = {
    0xEDu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x7Fu
};
#define P_W0 0xFFFFFFFFFFFFFFEDull
#define P_W1 0xFFFFFFFFFFFFFFFFull
#define P_W2 0xFFFFFFFFFFFFFFFFull
#define P_W3 0x7FFFFFFFFFFFFFFFull

/* The group order L, for the malleability check. */
static const uint8_t order_bytes[32] = {
    0xEDu, 0xD3u, 0xF5u, 0x5Cu, 0x1Au, 0x63u, 0x12u, 0x58u,
    0xD6u, 0x9Cu, 0xF7u, 0xA2u, 0xDEu, 0xF9u, 0xDEu, 0x14u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x10u
};

/* The two curve constants, derived from their definitions rather than remembered:
 * d = -121665/121666, and 2d. */
static const den_fe fe_d = {{
    56195235u, 13857412u, 51736253u, 6949390u, 114729u,
    24766616u, 60832955u, 30306712u, 48412415u, 21499315u
}};
static const den_fe fe_d2 = {{
    45281625u, 27714825u, 36363642u, 13898781u, 229458u,
    15978800u, 54557047u, 27058993u, 29715967u, 9444199u
}};
/* sqrt(-1) = 2^((p-1)/4). */
static const den_fe fe_sqrtm1 = {{
    34513072u, 25610706u, 9377949u, 3500415u, 12389472u,
    33281959u, 41962654u, 31548777u, 326685u, 11406482u
}};
/* The base point, as limbs: y = 4/5 and the even x that goes with it. */
static const den_fe fe_bx = {{
    52811034u, 25909283u, 16144682u, 17082669u, 27570973u,
    30858332u, 40966398u, 8378388u, 20764389u, 8758491u
}};
static const den_fe fe_by = {{
    40265304u, 26843545u, 13421772u, 20132659u, 26843545u,
    6710886u, 53687091u, 13421772u, 40265318u, 26843545u
}};
/* p - 2 and (p + 3)/8, the two exponents this file needs, little-endian. */
static const uint8_t exp_invert[32] = {
    0xEBu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x7Fu
};
static const uint8_t exp_sqrt[32] = {
    0xFEu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu,
    0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x0Fu
};

/* ------------------------------------------------------------------------- */
/* Field arithmetic                                                          */
/* ------------------------------------------------------------------------- */

static uint32_t fe_mask(unsigned index)
{
    return ((uint32_t)1u << fe_width[index]) - (uint32_t)1u;
}

/* Brings ten loose limbs back into range.
 *
 * The loop runs until the wrap carry is gone rather than a fixed number of times.
 * A fixed count looks safe and is not: the carry out of limb 9 lands back on limb 0
 * multiplied by 19, which can push limb 0 one unit past its own width, and a limb
 * that is one bit too wide silently corrupts the byte packing downstream. Every
 * producer here leaves limbs below 2^60, so the first pass leaves a wrap below
 * 2^36, the second below one unit, and the third clears it. */
static void fe_close(den_fe *r, uint64_t t[FE_LIMBS])
{
    unsigned pass = 0u;
    uint64_t wrapped = 1u;

    while ((wrapped != 0u) && (pass < 6u)) {
        uint64_t carry = 0u;
        unsigned i;

        for (i = 0u; i < FE_LIMBS; i++) {
            uint64_t value = t[i] + carry;
            t[i] = value & (uint64_t)fe_mask(i);
            carry = value >> fe_width[i];
        }
        wrapped = carry;
        if (wrapped != 0u) {
            t[0] += 19u * wrapped;      /* 2^255 = 19 (mod p) */
        }
        pass++;
    }
    {
        unsigned i;
        for (i = 0u; i < FE_LIMBS; i++) {
            r->v[i] = (uint32_t)t[i];
        }
    }
}

/* The weight factor for a term f[i] * g[j].
 *
 * This radix is not uniform, so weights are not additive: o[i] = 25*i + ceil(i/2),
 * which gives o[i] + o[j] = o[i+j] + (1 if i and j are both odd else 0). That one
 * bit is a factor of two, and leaving it out is the classic way this
 * representation fails — for small operands every term with two odd indices is
 * zero, so the bug hides until the first real key is checked.
 *
 * Terms whose weight passes bit 255 are folded by 2^255 = 19 (mod p), so they get
 * the same factor multiplied by 19. */
static uint64_t fe_term_factor(unsigned i, unsigned j, int folded)
{
    uint64_t factor = 1u;

    if (((i & 1u) != 0u) && ((j & 1u) != 0u)) {
        factor = 2u;
    }
    if (folded != 0) {
        factor *= 19u;
    }
    return factor;
}

static void fe_mul(den_fe *r, const den_fe *f, const den_fe *g)
{
    uint64_t t[FE_LIMBS];
    unsigned k;
    unsigned i;

    for (k = 0u; k < FE_LIMBS; k++) {
        uint64_t acc = 0u;
        /* Terms that stay below bit 255 and land on limb k. */
        for (i = 0u; i <= k; i++) {
            acc += fe_term_factor(i, k - i, 0)
                 * ((uint64_t)f->v[i] * (uint64_t)g->v[k - i]);
        }
        /* Terms that spill past bit 255 and fold back onto limb k. */
        for (i = k + 1u; i < FE_LIMBS; i++) {
            unsigned j = (k + FE_LIMBS) - i;
            acc += fe_term_factor(i, j, 1)
                 * ((uint64_t)f->v[i] * (uint64_t)g->v[j]);
        }
        t[k] = acc;
    }
    fe_close(r, t);
}

static void fe_sq(den_fe *r, const den_fe *f)
{
    fe_mul(r, f, f);
}

static void fe_add(den_fe *r, const den_fe *a, const den_fe *b)
{
    uint64_t t[FE_LIMBS];
    unsigned i;

    for (i = 0u; i < FE_LIMBS; i++) {
        t[i] = (uint64_t)a->v[i] + (uint64_t)b->v[i];
    }
    fe_close(r, t);
}

static int fe_equal(const den_fe *a, const den_fe *b)
{
    unsigned i;

    for (i = 0u; i < FE_LIMBS; i++) {
        if (a->v[i] != b->v[i]) {
            return 0;
        }
    }
    return 1;
}

static void fe_one(den_fe *r)
{
    unsigned i;

    for (i = 0u; i < FE_LIMBS; i++) {
        r->v[i] = 0u;
    }
    r->v[0] = 1u;
}

static void fe_zero(den_fe *r)
{
    unsigned i;

    for (i = 0u; i < FE_LIMBS; i++) {
        r->v[i] = 0u;
    }
}

static void fe_from_words(den_fe *r, const uint64_t w[4])
{
    unsigned i;

    for (i = 0u; i < FE_LIMBS; i++) {
        unsigned off = fe_offset[i];
        unsigned word = off >> 6;
        unsigned shift = off & 63u;
        uint64_t value = w[word] >> shift;

        /* No limb crosses two words: the widest spill is limb 2 and limb 7, both of
         * which end below bit 64 of their second word. Checked by the field test. */
        if ((shift + fe_width[i]) > 64u) {
            value |= w[word + 1u] << (64u - shift);
        }
        r->v[i] = (uint32_t)(value & (uint64_t)fe_mask(i));
    }
}

/* Loads 32 little-endian bytes into words, without reducing. */
static void fe_words_from_bytes(uint64_t w[4], const uint8_t in[32])
{
    unsigned i;
    unsigned j;

    for (i = 0u; i < 4u; i++) {
        uint64_t value = 0u;
        for (j = 0u; j < 8u; j++) {
            value |= (uint64_t)in[(i * 8u) + j] << (8u * j);
        }
        w[i] = value;
    }
}

/* True when the words hold a value at or above the modulus, which is only possible
 * for the nineteen values p..p+18 that 255 bits can still express. */
static int fe_words_are_big(const uint64_t w[4])
{
    if ((w[3] != P_W3) || (w[2] != P_W2) || (w[1] != P_W1)) {
        return 0;
    }
    return (w[0] >= P_W0) ? 1 : 0;
}

/* Canonical 32 bytes: the value, reduced into [0, p). */
static void fe_tobytes(uint8_t out[32], const den_fe *a)
{
    uint64_t w[4] = { 0u, 0u, 0u, 0u };
    unsigned i;
    unsigned j;

    for (i = 0u; i < FE_LIMBS; i++) {
        unsigned off = fe_offset[i];
        unsigned word = off >> 6;
        unsigned shift = off & 63u;

        w[word] |= (uint64_t)a->v[i] << shift;
        if ((shift + fe_width[i]) > 64u) {
            w[word + 1u] |= (uint64_t)a->v[i] >> (64u - shift);
        }
    }
    if (fe_words_are_big(w) != 0) {
        /* The stored value is below 2^255, so "at or above p" means it is p + t for
         * some t below 19. Subtracting p therefore leaves t and nothing else: the
         * three upper words go to zero, they are not merely left alone. Leaving them
         * set is invisible for small values and wrong for every full-width one. */
        w[0] -= P_W0;
        w[1] = 0u;
        w[2] = 0u;
        w[3] = 0u;
    }
    for (i = 0u; i < 4u; i++) {
        for (j = 0u; j < 8u; j++) {
            out[(i * 8u) + j] = (uint8_t)(w[i] >> (8u * j));
        }
    }
}

/* From canonical bytes. Returns DEN_REFUSE_ARGUMENT when the value is at or above p,
 * which RFC 8032 requires a decoder to refuse rather than fold. */
static den_refusal fe_frombytes(den_fe *r, const uint8_t in[32])
{
    uint64_t w[4];

    fe_words_from_bytes(w, in);
    if (fe_words_are_big(w) != 0) {
        return DEN_REFUSE_ARGUMENT;
    }
    fe_from_words(r, w);
    return DEN_REFUSE_NONE;
}

static int fe_is_zero(const den_fe *a)
{
    uint8_t bytes[32];
    uint8_t any = 0u;
    unsigned i;

    fe_tobytes(bytes, a);
    for (i = 0u; i < 32u; i++) {
        any |= bytes[i];
    }
    return (any == 0u) ? 1 : 0;
}

/* r = a^exponent, big-endian walk from the top bit. */
static void fe_pow(den_fe *r, const den_fe *base, const uint8_t *exponent, unsigned bits)
{
    den_fe acc;
    unsigned i;

    fe_one(&acc);
    for (i = bits; i-- > 0u;) {
        fe_sq(&acc, &acc);
        if ((((unsigned)exponent[i >> 3] >> (i & 7u)) & 1u) != 0u) {
            fe_mul(&acc, &acc, base);
        }
    }
    *r = acc;
}

static void fe_invert(den_fe *r, const den_fe *a)
{
    fe_pow(r, a, exp_invert, 255u);
}

/* r = 0 - a. Through the canonical encoding, so there is no per-limb constant to
 * get wrong: p - 0 is p, and p is not a byte string this function will produce. */
static void fe_neg(den_fe *r, const den_fe *a)
{
    uint8_t a_bytes[32];
    uint8_t out[32];
    unsigned borrow = 0u;
    unsigned i;
    int nonzero = 0;

    fe_tobytes(a_bytes, a);
    for (i = 0u; i < 32u; i++) {
        if (a_bytes[i] != 0u) {
            nonzero = 1;
        }
    }
    if (nonzero == 0) {
        fe_zero(r);
        return;
    }
    for (i = 0u; i < 32u; i++) {
        unsigned diff = (unsigned)p_bytes[i] - (unsigned)a_bytes[i] - borrow;
        if ((diff & 0x100u) != 0u) {
            diff &= 0xFFu;
            borrow = 1u;
        } else {
            borrow = 0u;
        }
        out[i] = (uint8_t)diff;
    }
    if (fe_frombytes(r, out) != DEN_REFUSE_NONE) {
        /* p - a with 0 < a < p is always below p, so this cannot happen. */
        fe_zero(r);
    }
}

static void fe_sub(den_fe *r, const den_fe *a, const den_fe *b)
{
    den_fe negated;

    fe_neg(&negated, b);
    fe_add(r, a, &negated);
}

/* True when a is odd as an integer, which is the sign bit of an encoding. */
static int fe_is_odd(const den_fe *a)
{
    uint8_t bytes[32];
    int odd;

    fe_tobytes(bytes, a);
    odd = (int)(bytes[0] & 1u);
    return odd;
}

/* ------------------------------------------------------------------------- */
/* SHA-512, needed only by the verifier above                                */
/* ------------------------------------------------------------------------- */

static const uint64_t k512[80] = {
    0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull,
    0x3956c25bf348b538ull, 0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull,
    0xd807aa98a3030242ull, 0x12835b0145706fbeull, 0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull,
    0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull, 0xc19bf174cf692694ull,
    0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
    0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull,
    0x983e5152ee66dfabull, 0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull,
    0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull, 0x06ca6351e003826full, 0x142929670a0e6e70ull,
    0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull, 0x53380d139d95b3dfull,
    0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
    0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull,
    0xd192e819d6ef5218ull, 0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull,
    0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull, 0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull,
    0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull, 0x682e6ff3d6b2b8a3ull,
    0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
    0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull,
    0xca273eceea26619cull, 0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull,
    0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull, 0x113f9804bef90daeull, 0x1b710b35131c471bull,
    0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull, 0x431d67c49c100d4cull,
    0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull
};

static const uint64_t h512[8] = {
    0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
    0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull
};

typedef struct den_sha512 {
    uint64_t state[8];
    uint8_t  block[128];
    uint32_t used;
    uint64_t total;
} den_sha512;

static uint64_t rotr64(uint64_t value, unsigned count)
{
    return (value >> count) | (value << (64u - count));
}

static void sha512_block(den_sha512 *ctx, const uint8_t block[128])
{
    uint64_t w[80];
    uint64_t a;
    uint64_t b;
    uint64_t c;
    uint64_t d;
    uint64_t e;
    uint64_t f;
    uint64_t g;
    uint64_t h;
    unsigned i;
    unsigned j;

    for (i = 0u; i < 16u; i++) {
        uint64_t value = 0u;
        for (j = 0u; j < 8u; j++) {
            value |= (uint64_t)block[(i * 8u) + j] << (56u - (8u * j));
        }
        w[i] = value;
    }
    for (i = 16u; i < 80u; i++) {
        uint64_t s0 = rotr64(w[i - 15u], 1u) ^ rotr64(w[i - 15u], 8u) ^ (w[i - 15u] >> 7);
        uint64_t s1 = rotr64(w[i - 2u], 19u) ^ rotr64(w[i - 2u], 61u) ^ (w[i - 2u] >> 6);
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

    for (i = 0u; i < 80u; i++) {
        uint64_t s1 = rotr64(e, 14u) ^ rotr64(e, 18u) ^ rotr64(e, 41u);
        uint64_t ch = (e & f) ^ ((~e) & g);
        uint64_t t1 = h + s1 + ch + k512[i] + w[i];
        uint64_t s0 = rotr64(a, 28u) ^ rotr64(a, 34u) ^ rotr64(a, 39u);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t t2 = s0 + maj;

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

static void sha512_init(den_sha512 *ctx)
{
    unsigned i;

    for (i = 0u; i < 8u; i++) {
        ctx->state[i] = h512[i];
    }
    ctx->used = 0u;
    ctx->total = 0u;
}

static void sha512_update(den_sha512 *ctx, const uint8_t *data, size_t length)
{
    size_t i = 0u;

    ctx->total += (uint64_t)length;
    while (i < length) {
        uint32_t room = 128u - ctx->used;
        size_t take = length - i;
        size_t k;

        if (take > (size_t)room) {
            take = (size_t)room;
        }
        for (k = 0u; k < take; k++) {
            ctx->block[ctx->used + (uint32_t)k] = data[i + k];
        }
        ctx->used += (uint32_t)take;
        i += take;
        if (ctx->used == 128u) {
            sha512_block(ctx, ctx->block);
            ctx->used = 0u;
        }
    }
}

static void sha512_final(den_sha512 *ctx, uint8_t out[64])
{
    uint64_t bits = ctx->total * 8u;
    unsigned i;

    ctx->block[ctx->used] = 0x80u;
    ctx->used++;
    if (ctx->used > 112u) {
        while (ctx->used < 128u) {
            ctx->block[ctx->used] = 0u;
            ctx->used++;
        }
        sha512_block(ctx, ctx->block);
        ctx->used = 0u;
    }
    while (ctx->used < 112u) {
        ctx->block[ctx->used] = 0u;
        ctx->used++;
    }
    for (i = 0u; i < 8u; i++) {
        ctx->block[112u + i] = 0u;
    }
    for (i = 0u; i < 8u; i++) {
        ctx->block[120u + i] = (uint8_t)(bits >> (56u - (8u * i)));
    }
    sha512_block(ctx, ctx->block);
    ctx->used = 0u;

    for (i = 0u; i < 8u; i++) {
        unsigned j;
        for (j = 0u; j < 8u; j++) {
            out[(i * 8u) + j] = (uint8_t)(ctx->state[i] >> (56u - (8u * j)));
        }
    }
}

/* ------------------------------------------------------------------------- */
/* The group                                                                 */
/* ------------------------------------------------------------------------- */

/* Extended twisted Edwards coordinates: x = X/Z, y = Y/Z, x*y = T/Z. */
typedef struct den_ge {
    den_fe x;
    den_fe y;
    den_fe z;
    den_fe t;
} den_ge;

static void ge_identity(den_ge *r)
{
    fe_zero(&r->x);
    fe_one(&r->y);
    fe_one(&r->z);
    fe_zero(&r->t);
}

static void ge_base(den_ge *r)
{
    den_fe product;

    r->x = fe_bx;
    r->y = fe_by;
    fe_one(&r->z);
    fe_mul(&product, &fe_bx, &fe_by);
    r->t = product;
}

/* add-2008-hwcd-3, for a = -1. Complete for this curve, so the same routine may be
 * handed the identity and need not special-case it. */
static void ge_add(den_ge *r, const den_ge *p, const den_ge *q)
{
    den_fe a;
    den_fe b;
    den_fe c;
    den_fe d;
    den_fe e;
    den_fe f;
    den_fe g;
    den_fe h;
    den_fe t0;
    den_fe t1;

    fe_sub(&t0, &p->y, &p->x);
    fe_sub(&t1, &q->y, &q->x);
    fe_mul(&a, &t0, &t1);

    fe_add(&t0, &p->y, &p->x);
    fe_add(&t1, &q->y, &q->x);
    fe_mul(&b, &t0, &t1);

    fe_mul(&t0, &p->t, &q->t);
    fe_mul(&c, &t0, &fe_d2);

    fe_mul(&t0, &p->z, &q->z);
    fe_add(&d, &t0, &t0);

    fe_sub(&e, &b, &a);
    fe_sub(&f, &d, &c);
    fe_add(&g, &d, &c);
    fe_add(&h, &b, &a);

    fe_mul(&r->x, &e, &f);
    fe_mul(&r->y, &g, &h);
    fe_mul(&r->t, &e, &h);
    fe_mul(&r->z, &f, &g);
}

/* dbl-2008-hwcd, for a = -1. */
static void ge_double(den_ge *r, const den_ge *p)
{
    den_fe a;
    den_fe b;
    den_fe c;
    den_fe d;
    den_fe e;
    den_fe f;
    den_fe g;
    den_fe h;
    den_fe t0;

    fe_sq(&a, &p->x);
    fe_sq(&b, &p->y);
    fe_sq(&c, &p->z);
    fe_add(&c, &c, &c);
    fe_neg(&d, &a);                 /* a * A, and a = -1 */

    fe_add(&t0, &p->x, &p->y);
    fe_sq(&t0, &t0);
    fe_sub(&t0, &t0, &a);
    fe_sub(&e, &t0, &b);

    fe_add(&g, &d, &b);
    fe_sub(&f, &g, &c);
    fe_sub(&h, &d, &b);

    fe_mul(&r->x, &e, &f);
    fe_mul(&r->y, &g, &h);
    fe_mul(&r->t, &e, &h);
    fe_mul(&r->z, &f, &g);
}

/* r = [scalar] p, left to right over `bits` bits. No window and no table: a table
 * is rodata in an image with a hard ceiling (§1.4), and this runs once per boot. */
static void ge_scalarmult(den_ge *r, const den_ge *p, const uint8_t *scalar, unsigned bits)
{
    den_ge acc;
    unsigned i;

    ge_identity(&acc);
    for (i = bits; i-- > 0u;) {
        ge_double(&acc, &acc);
        if ((((unsigned)scalar[i >> 3] >> (i & 7u)) & 1u) != 0u) {
            ge_add(&acc, &acc, p);
        }
    }
    *r = acc;
}

static void ge_tobytes(uint8_t out[32], const den_ge *p)
{
    den_fe zinv;
    den_fe x;
    den_fe y;
    uint8_t y_bytes[32];
    unsigned i;

    fe_invert(&zinv, &p->z);
    fe_mul(&x, &p->x, &zinv);
    fe_mul(&y, &p->y, &zinv);
    fe_tobytes(y_bytes, &y);
    y_bytes[31] = (uint8_t)(y_bytes[31] | (uint8_t)((unsigned)fe_is_odd(&x) << 7));
    for (i = 0u; i < 32u; i++) {
        out[i] = y_bytes[i];
    }
}

/* Recovers a point from 32 bytes. Returns DEN_REFUSE_SIGNATURE when the encoding is
 * not a point on the curve, which is a refusal and not a fallback. */
static den_refusal ge_frombytes(den_ge *r, const uint8_t in[32])
{
    uint8_t y_bytes[32];
    unsigned i;
    unsigned sign;
    den_fe y;
    den_fe y2;
    den_fe u;
    den_fe v;
    den_fe v_inv;
    den_fe w;
    den_fe x;
    den_fe check;
    den_refusal err;

    for (i = 0u; i < 32u; i++) {
        y_bytes[i] = in[i];
    }
    sign = ((unsigned)in[31] >> 7) & 1u;
    y_bytes[31] = (uint8_t)(y_bytes[31] & 0x7Fu);

    err = fe_frombytes(&y, y_bytes);
    if (err != DEN_REFUSE_NONE) {
        return DEN_REFUSE_SIGNATURE;
    }

    fe_sq(&y2, &y);
    /* x^2 = (y^2 - 1) / (d y^2 + 1) */
    fe_one(&u);
    fe_sub(&u, &y2, &u);
    fe_mul(&v, &fe_d, &y2);
    fe_one(&w);
    fe_add(&v, &v, &w);

    fe_invert(&v_inv, &v);
    fe_mul(&w, &u, &v_inv);
    fe_pow(&x, &w, exp_sqrt, 252u);

    fe_sq(&check, &x);
    if (fe_equal(&check, &w) == 0) {
        /* Multiply by sqrt(-1) once; if that is not a square either, no point. */
        fe_mul(&x, &x, &fe_sqrtm1);
        fe_sq(&check, &x);
        if (fe_equal(&check, &w) == 0) {
            return DEN_REFUSE_SIGNATURE;
        }
    }

    /* RFC 8032: x = 0 with the sign bit set is not a valid encoding. */
    if ((fe_is_zero(&x) != 0) && (sign != 0u)) {
        return DEN_REFUSE_SIGNATURE;
    }
    if (((unsigned)fe_is_odd(&x) != sign)) {
        fe_neg(&x, &x);
    }

    r->x = x;
    r->y = y;
    fe_one(&r->z);
    fe_mul(&r->t, &x, &y);
    return DEN_REFUSE_NONE;
}

/* ------------------------------------------------------------------------- */
/* The one public entry point                                                */
/* ------------------------------------------------------------------------- */

static int bytes_are_at_least_order(const uint8_t value[32])
{
    int i;

    for (i = 31; i >= 0; i--) {
        if (value[i] < order_bytes[i]) {
            return 0;
        }
        if (value[i] > order_bytes[i]) {
            return 1;
        }
    }
    return 1;
}

static int ge_is_small_order(const den_ge *p)
{
    den_ge t = *p;

    ge_double(&t, &t);
    ge_double(&t, &t);
    ge_double(&t, &t);
    /* A point of order dividing the cofactor 8 maps to identity (X=0, Y=Z)
     * after three doublings. */
    return (fe_is_zero(&t.x) != 0) && (fe_equal(&t.y, &t.z) != 0);
}

den_refusal den_ed25519_verify(const uint8_t public_key[DEN_ED25519_PUBLIC_BYTES],
                           const uint8_t signature[DEN_ED25519_SIGNATURE_BYTES],
                           const uint8_t *message,
                           size_t message_length)
{
    den_ge a;
    den_ge r;
    den_ge sb;
    den_ge base;
    den_ge ka;
    den_ge sum;
    den_sha512 hash;
    uint8_t challenge[64];
    uint8_t lhs[32];
    uint8_t rhs[32];
    unsigned i;
    int equal = 1;

    if ((public_key == 0) || (signature == 0) || ((message == 0) && (message_length != 0u))) {
        return DEN_REFUSE_ARGUMENT;
    }

    /* S must be canonical, or the same signature has more than one encoding. */
    if (bytes_are_at_least_order(&signature[32]) != 0) {
        return DEN_REFUSE_SIGNATURE;
    }

    if ((ge_frombytes(&a, public_key) != DEN_REFUSE_NONE)
        || (ge_is_small_order(&a) != 0)) {
        return DEN_REFUSE_SIGNATURE;
    }
    if (ge_frombytes(&r, &signature[0]) != DEN_REFUSE_NONE) {
        return DEN_REFUSE_SIGNATURE;
    }

    /* k = SHA-512(R || A || M), and it is deliberately not reduced mod L. */
    sha512_init(&hash);
    sha512_update(&hash, &signature[0], 32u);
    sha512_update(&hash, public_key, DEN_ED25519_PUBLIC_BYTES);
    sha512_update(&hash, message, message_length);
    sha512_final(&hash, challenge);

    ge_base(&base);
    ge_scalarmult(&sb, &base, &signature[32], 256u);
    ge_scalarmult(&ka, &a, challenge, 512u);
    ge_add(&sum, &r, &ka);

    ge_tobytes(lhs, &sb);
    ge_tobytes(rhs, &sum);

    for (i = 0u; i < 32u; i++) {
        if (lhs[i] != rhs[i]) {
            equal = 0;
        }
    }
    return (equal != 0) ? DEN_REFUSE_NONE : DEN_REFUSE_SIGNATURE;
}
