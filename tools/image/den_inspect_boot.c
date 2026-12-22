/* Offline §10.5 inspection. Use the actual release verifier, never
 * den_boot_decide: even a failed decision can consume an attempt. */
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "den_verify.h"
#include "den_state_log.h"

static int fd;
static uint64_t base;
static unsigned hidden;
static unsigned failures;

static uint32_t le32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static den_refusal read_sector(den_sector_io *io, uint64_t sector,
                               uint32_t count, uint8_t *out)
{
    size_t bytes = (size_t)count * DEN_SECTOR_BYTES;
    (void)io;
    if (hidden != 0 && sector == DEN_RECORDS_SECTOR + hidden) {
        memset(out, 0, bytes);
        return DEN_REFUSE_NONE;
    }
    return pread(fd, out, bytes, (off_t)(base + sector * DEN_SECTOR_BYTES))
        == (ssize_t)bytes ? DEN_REFUSE_NONE : DEN_REFUSE_IO;
}

static den_refusal reject_sector(den_sector_io *io, uint64_t sector,
                                 uint32_t count, const uint8_t *in)
{
    (void)io; (void)sector; (void)count; (void)in;
    return DEN_REFUSE_IO;
}

static const char *reason(unsigned code)
{
    static const char *names[] = {
        "ok", "argument", "io", "magic", "version", "board", "range",
        "digest", "signature", "key", "state", "no-image", "timeout",
        "size", "boot-info", "record-crc"
    };
    return code < sizeof(names)/sizeof(names[0]) ? names[code] : "unknown";
}

static void inspect(uint64_t offset)
{
    den_sector_io io = {read_sector, reject_sector, DEN_SECTOR_BYTES};
    den_verify_context ctx = {1, {0x08000000, 0x087fffff}};
    den_boot_header header;
    den_boot_state state;
    den_boot_state_cache cache;
    unsigned slot;
    int selected = 0;
    den_refusal err;
    base = offset - DEN_RECORDS_SECTOR * DEN_SECTOR_BYTES;
    err = den_header_read(&io, &header);
    printf("header byte=%" PRIu64 " check=%s\n", offset, reason(err));
    if (err != DEN_REFUSE_NONE) {
        ++failures;
        return;
    }
    /* Mask the sibling in memory to see each copy through den_state_read,
     * then restore both for the real generation and coherence decision. */
    for (unsigned i = 0; i < 3; ++i) {
        hidden = i == 0 ? DEN_SEC_STATE1 : i == 1 ? DEN_SEC_STATE0 : 0;
        err = den_state_read(&io, &state, &cache);
        printf("  %s ", i == 0 ? "copy0" : i == 1 ? "copy1" : "selected");
        if (err != DEN_REFUSE_NONE || !cache.loaded) {
            printf("%s\n", err ? reason(err) : "invalid or absent");
            if (i == 2) ++failures;
            continue;
        }
        static const char *names[] = {"empty", "trying", "good", "failed"};
        printf("generation=%u active=%u A=%s/%u B=%s/%u last=%s(%u)\n",
               state.generation, state.active_slot,
               names[state.slot_state[0]], state.attempts[0],
               names[state.slot_state[1]], state.attempts[1],
               reason(state.last_reason), state.last_reason);
        if (i == 2) selected = 1;
        if (i == 2 && state.slot_state[0] != DEN_SLOT_GOOD
                   && state.slot_state[1] != DEN_SLOT_GOOD)
            puts("  No confirmed fallback recorded.");
    }
    if (selected && state.slot_state[0] != DEN_SLOT_GOOD
        && state.slot_state[1] != DEN_SLOT_GOOD
        && !(state.slot_state[0] == DEN_SLOT_TRYING && state.attempts[0] < DEN_BOOT_ATTEMPTS_MAX)
        && !(state.slot_state[1] == DEN_SLOT_TRYING && state.attempts[1] < DEN_BOOT_ATTEMPTS_MAX)) {
        puts("  No eligible slot. Verification below is diagnostic only.");
        ++failures;
    }
    for (slot = 0; slot < 2; ++slot) {
        den_verified image;
        if (selected && state.slot_state[slot] == DEN_SLOT_EMPTY) {
            printf("  %c recorded empty\n", 'A'+slot);
            continue;
        }
        err = den_verify_slot(&io, &ctx, slot, &image);
        if (!err && image.load_address != ctx.window.load_min)
            err = DEN_REFUSE_RANGE;
        printf("  %c release verification=%s", 'A'+slot, reason(err));
        if (err == DEN_REFUSE_NONE) {
            printf(" bytes=%u sha256=", image.image_length);
            for (unsigned i = 0; i < sizeof(image.image_sha256); ++i)
                printf("%02x", image.image_sha256[i]);
        } else {
            ++failures;
        }
        putchar('\n');
    }
}

static int32_t log_read(void *ctx, uint64_t off, void *out, uint32_t n)
{
    uint64_t start = *(uint64_t *)ctx;
    return pread(fd, out, n, (off_t)(start + off)) == (ssize_t)n ? 0 : -1;
}

static int32_t refuse_write(void *ctx, uint64_t off, const void *buf, uint32_t n)
{
    (void)ctx; (void)off; (void)buf; (void)n;
    return -1;
}

static int32_t refuse_flush(void *ctx) { (void)ctx; return -1; }

static den_state_status visit(void *ctx, uint16_t type, uint32_t key,
                              const void *data, uint32_t n)
{
    const uint8_t *p = data;
    (void)ctx;
    if (type == 4 && key == 1 && n == 16)
        printf("  failure source=%u code=%u detail=%u context=%08x%08x\n",
               le32(p) & 65535u, le32(p) >> 16, le32(p+4), le32(p+12), le32(p+8));
    return DEN_STATE_OK;
}

/* Returns 1 when the log opened under this reading, 0 when it did not.
 * An open failure is not itself counted here: the MBR is read under both
 * units and exactly one of them is expected to open (the firmware chooses
 * the same way), so the caller counts the failure only when no reading of
 * the entry opens at all. */
static int inspect_log(uint64_t start)
{
    struct den_state_media media = {&start, log_read, refuse_write, refuse_flush};
    struct den_state_log log;
    uint8_t scratch[DEN_STATE_MAX_PAYLOAD];
    den_state_status status = den_state_log_open(&log, &media, NULL, 0);
    printf("state partition candidate byte=%" PRIu64 " %s\n",
           start, den_state_strerror(status));
    if (status != DEN_STATE_OK)
        return 0;
    if (den_state_log_read(&log, scratch, sizeof scratch, visit, NULL) != DEN_STATE_OK)
        ++failures;
    return 1;
}

int main(int argc, char **argv)
{
    static uint8_t chunk[1024*1024];
    unsigned found = 0;
    uint8_t mbr[512];
    if (argc != 2) {
        fprintf(stderr, "Usage: %s disk-image-or-buffered-disk\n", argv[0]);
        return 2;
    }
    fd = open(argv[1], O_RDONLY);
    if (fd < 0) { perror("open"); return 2; }
    /* Include every sector up to the largest known 256 MiB Apple prefix
     * plus alignment and record area. Also find stale, unselected headers. */
    for (uint64_t off = 0; off < 272u * 1024u * 1024u; off += sizeof chunk) {
        ssize_t n = pread(fd, chunk, sizeof chunk, (off_t)off);
        if (n < 0) { perror("scan"); return 2; }
        if (!n) break;
        for (size_t i = 0; i + 8 <= (size_t)n; i += DEN_SECTOR_BYTES) {
            if (off+i < DEN_RECORDS_SECTOR * DEN_SECTOR_BYTES ||
                memcmp(chunk+i, DEN_HEADER_MAGIC, 8)) continue;
            if (++found > 32) { fputs("Too many candidate headers\n", stderr); return 2; }
            inspect(off+i);
        }
        if ((size_t)n < sizeof chunk) break;
    }
    if (pread(fd, mbr, sizeof mbr, 0) == sizeof mbr &&
        mbr[510] == 0x55 && mbr[511] == 0xaa) {
        for (unsigned i = 0; i < 4; ++i) {
            const uint8_t *entry = mbr + 446 + 16*i;
            int tried = 0, opened = 0;
            if (entry[4] != 0xdf || !le32(entry+8)) continue;
            for (uint64_t unit = 512; unit <= 4096; unit *= 8)
                if (le32(entry+12)*unit >= DEN_STATE_PARTITION_BYTES) {
                    tried = 1;
                    opened |= inspect_log(le32(entry+8)*unit);
                }
            /* A state partition no reading opens is broken evidence, not a
             * report: until now the open failure printed and the tool still
             * exited 0. */
            if (tried && !opened) {
                printf("  state partition entry %u: no reading opens the log\n", i);
                ++failures;
            }
        }
    }
    close(fd);
    printf("Candidate headers in first 272 MiB: %u\n", found);
    return found == 1 && !failures ? 0 : 1;
}
