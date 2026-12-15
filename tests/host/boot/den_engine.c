/* den_engine.c — a thin shell over the boot path, driven by the Python suites.
 *
 * It makes no decisions. Every assertion lives in `run_suites.py`, so that the
 * evidence for §14.9's "Boot: verification" is one readable file rather than two
 * halves that can disagree. What this program adds is the one thing Python cannot do:
 * run the real C, in the real order, with a disk whose power can be cut.
 *
 * Commands, one per line, answers prefixed with the command name:
 *
 *   load zero <sectors>          a disk that has never been written
 *   load file <path> <sectors>   a disk from a raw image
 *   save <path>                  write the disk back out
 *   board <hex>                  the board we are running on
 *   window <lo> <hi>             where an image may be loaded, inclusive
 *   cut <n>                      power goes after n completed writes
 *   uncut
 *   ioerr <code>                 force a transport error on every write
 *   iofail <count> <code>        force `count` write errors, then the transport heals
 *   readfail <first> <count> <code>  refuse reads overlapping that sector range
 *   readok                       the medium answers again
 *   writefail <first> <count> <code> refuse writes overlapping that sector range
 *   writeok                      writes answer again
 *   decide                       one boot: select, verify, hand off
 *   verify <slot>                §10.3 over one slot, without selecting
 *   promote <slot>               the firmware's self-test passed
 *   fail <slot>                  mark a slot failed directly
 *   reload                       forget everything but the medium (a power-on)
 *   state                        what the boot state reads back as
 *   put <sector> <hex>           one sector, written by the suite
 *   get <sector>                 one sector, hex
 *   info                         the boot-info page, hex, if a decide succeeded
 *   infocheck <hex>              the firmware's side of the handoff
 *   writes                       how many writes the disk has taken
 *   quit
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "den_boot_flow.h"
#include "den_boot_info.h"
#include "den_bootstate.h"
#include "den_fake_disk.h"
#include "den_records.h"
#include "den_verify.h"

#define MAX_SECTORS 200000u

static uint8_t *g_bytes;
static den_fake_disk g_disk;
static den_boot_state g_state;
static den_boot_state_cache g_cache;
static den_boot_decision g_decision;
static den_verify_context g_context;

/* The suite can make a range of the medium unreadable: the engine owns the disk,
 * so it wraps the fake's read instead of teaching the boot code that a disk can
 * lie. That is how a physically truncated image is simulated -- the manifest is
 * intact and claims its full length, and the sectors past a point refuse. */
static den_refusal (*g_disk_read)(den_sector_io *, uint64_t, uint32_t, uint8_t *);
static uint64_t g_read_fail_first;
static uint32_t g_read_fail_count;
static den_refusal g_read_fail_code;
static uint8_t g_read_fail_armed;

static den_refusal engine_read(den_sector_io *self, uint64_t sector,
                               uint32_t count, uint8_t *into)
{
    if ((g_read_fail_armed != 0u)
        && (sector < (g_read_fail_first + (uint64_t)g_read_fail_count))
        && ((sector + (uint64_t)count) > g_read_fail_first)) {
        return g_read_fail_code;
    }
    return g_disk_read(self, sector, count, into);
}

/* The write twin of the read wrapper above: a range of the medium that will not
 * take a write, while every other sector still answers. That is how an alternate
 * state sector that persistently refuses is simulated -- the newest state copy
 * stays writable, so a bootloader that "worked around" the failure by overwriting
 * it would succeed here and be caught by the state the suite reads back. */
static den_refusal (*g_disk_write)(den_sector_io *, uint64_t, uint32_t, const uint8_t *);
static uint64_t g_write_fail_first;
static uint32_t g_write_fail_count;
static den_refusal g_write_fail_code;
static uint8_t g_write_fail_armed;

static den_refusal engine_write(den_sector_io *self, uint64_t sector,
                                uint32_t count, const uint8_t *from)
{
    if ((g_write_fail_armed != 0u)
        && (sector < (g_write_fail_first + (uint64_t)g_write_fail_count))
        && ((sector + (uint64_t)count) > g_write_fail_first)) {
        return g_write_fail_code;
    }
    return g_disk_write(self, sector, count, from);
}

static void show_state(void)
{
    printf("state loaded=%u gen=%u active=%u s0=%u a0=%u s1=%u a1=%u reason=%u\n",
           (unsigned)g_cache.loaded,
           (unsigned)g_state.generation,
           (unsigned)g_state.active_slot,
           (unsigned)g_state.slot_state[0],
           (unsigned)g_state.attempts[0],
           (unsigned)g_state.slot_state[1],
           (unsigned)g_state.attempts[1],
           (unsigned)g_state.last_reason);
}

static int load_file(const char *path, uint32_t sectors)
{
    FILE *file = fopen(path, "rb");
    size_t got;

    if (file == NULL) {
        return 0;
    }
    memset(g_bytes, 0, (size_t)sectors * DEN_SECTOR_BYTES);
    got = fread(g_bytes, 1u, (size_t)sectors * DEN_SECTOR_BYTES, file);
    fclose(file);
    return got > 0u;
}

static void save_file(const char *path, uint32_t sectors)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL) {
        return;
    }
    fwrite(g_bytes, 1u, (size_t)sectors * DEN_SECTOR_BYTES, file);
    fclose(file);
}

int main(void)
{
    char line[4096];
    uint32_t sectors = 0u;

    g_bytes = (uint8_t *)calloc(MAX_SECTORS, DEN_SECTOR_BYTES);
    if (g_bytes == NULL) {
        return 2;
    }
    den_fake_disk_init(&g_disk, g_bytes, MAX_SECTORS);
    g_disk_read = g_disk.io.read;
    g_disk.io.read = engine_read;
    g_disk_write = g_disk.io.write;
    g_disk.io.write = engine_write;
    g_context.board_id = 0u;
    g_context.window.load_min = 0u;
    g_context.window.load_max = 0xFFFFFFFFu;
    memset(&g_state, 0, sizeof g_state);
    memset(&g_cache, 0, sizeof g_cache);
    memset(&g_decision, 0, sizeof g_decision);

    while (fgets(line, sizeof line, stdin) != NULL) {
        char word[32];
        if (sscanf(line, "%31s", word) != 1) {
            continue;
        }
        if (strcmp(word, "load") == 0) {
            char kind[16];
            char path[256];
            if (sscanf(line, "%31s %15s", word, kind) == 2) {
                if ((strcmp(kind, "file") == 0)
                    && (sscanf(line, "%31s %15s %255s %u", word, kind, path, &sectors) == 4)
                    && (sectors <= MAX_SECTORS)) {
                    g_disk.sectors = sectors;
                    (void)load_file(path, sectors);
                    printf("load %u\n", (unsigned)sectors);
                } else if ((strcmp(kind, "zero") == 0)
                           && (sscanf(line, "%31s %15s %u", word, kind, &sectors) == 3)
                           && (sectors <= MAX_SECTORS)) {
                    g_disk.sectors = sectors;
                    memset(g_bytes, 0, (size_t)sectors * DEN_SECTOR_BYTES);
                    printf("load %u\n", (unsigned)sectors);
                }
            }
        } else if (strcmp(word, "save") == 0) {
            char path[256];
            if (sscanf(line, "%31s %255s", word, path) == 2) {
                save_file(path, g_disk.sectors);
                printf("save ok\n");
            }
        } else if (strcmp(word, "board") == 0) {
            unsigned value = 0u;
            if (sscanf(line, "%31s %x", word, &value) == 2) {
                g_context.board_id = (uint32_t)value;
                printf("board %08x\n", (unsigned)g_context.board_id);
            }
        } else if (strcmp(word, "window") == 0) {
            unsigned lo = 0u;
            unsigned hi = 0u;
            if (sscanf(line, "%31s %x %x", word, &lo, &hi) == 3) {
                g_context.window.load_min = (uint32_t)lo;
                g_context.window.load_max = (uint32_t)hi;
                printf("window %08x %08x\n", lo, hi);
            }
        } else if (strcmp(word, "cut") == 0) {
            unsigned n = 0u;
            if (sscanf(line, "%31s %u", word, &n) == 2) {
                den_fake_disk_cut_after(&g_disk, n);
                printf("cut %u\n", n);
            }
        } else if (strcmp(word, "uncut") == 0) {
            den_fake_disk_clear_cut(&g_disk);
            printf("uncut ok\n");
        } else if (strcmp(word, "ioerr") == 0) {
            unsigned code = 0u;
            if (sscanf(line, "%31s %u", word, &code) == 2) {
                den_fake_disk_fail_writes(&g_disk, 0xFFFFFFFFu, (den_refusal)code);
                printf("ioerr %u\n", code);
            }
        } else if (strcmp(word, "iofail") == 0) {
            unsigned count = 0u;
            unsigned code = 0u;
            if (sscanf(line, "%31s %u %u", word, &count, &code) == 3) {
                den_fake_disk_fail_writes(&g_disk, count, (den_refusal)code);
                printf("iofail %u %u\n", count, code);
            }
        } else if (strcmp(word, "readfail") == 0) {
            unsigned long long first = 0u;
            unsigned count = 0u;
            unsigned code = 0u;
            if (sscanf(line, "%31s %llu %u %u", word, &first, &count, &code) == 4) {
                g_read_fail_first = (uint64_t)first;
                g_read_fail_count = (uint32_t)count;
                g_read_fail_code = (den_refusal)code;
                g_read_fail_armed = 1u;
                printf("readfail %llu %u %u\n", first, count, code);
            }
        } else if (strcmp(word, "readok") == 0) {
            g_read_fail_armed = 0u;
            printf("readok ok\n");
        } else if (strcmp(word, "writefail") == 0) {
            unsigned long long first = 0u;
            unsigned count = 0u;
            unsigned code = 0u;
            if (sscanf(line, "%31s %llu %u %u", word, &first, &count, &code) == 4) {
                g_write_fail_first = (uint64_t)first;
                g_write_fail_count = (uint32_t)count;
                g_write_fail_code = (den_refusal)code;
                g_write_fail_armed = 1u;
                printf("writefail %llu %u %u\n", first, count, code);
            }
        } else if (strcmp(word, "writeok") == 0) {
            g_write_fail_armed = 0u;
            printf("writeok ok\n");
        } else if (strcmp(word, "reload") == 0) {
            /* A fresh power-on: nothing is remembered but what is on the disk. */
            memset(&g_state, 0, sizeof g_state);
            memset(&g_cache, 0, sizeof g_cache);
            printf("reload ok\n");
        } else if (strcmp(word, "put") == 0) {
            /* put <sector> <1024 hex chars>: one sector, written by the suite rather
             * than by the boot code, so a test can build a record the bootloader
             * would never write itself. */
            unsigned sector = 0u;
            char hex[2u * DEN_SECTOR_BYTES + 8u];
            int at = 4;
            if (sscanf(line, "%31s %u %1031s", word, &sector, hex) == 3) {
                unsigned i;
                (void)at;
                if ((sector < g_disk.sectors) && (strlen(hex) == 2u * DEN_SECTOR_BYTES)) {
                    for (i = 0u; i < DEN_SECTOR_BYTES; i++) {
                        unsigned value = 0u;
                        if (sscanf(hex + (2u * i), "%2x", &value) != 1) {
                            return 1;
                        }
                        g_bytes[(sector * DEN_SECTOR_BYTES) + i] = (uint8_t)value;
                    }
                    printf("put %u\n", sector);
                } else {
                    printf("put bad\n");
                }
            }
        } else if (strcmp(word, "get") == 0) {
            unsigned sector = 0u;
            if (sscanf(line, "%31s %u", word, &sector) == 2) {
                unsigned i;
                if (sector < g_disk.sectors) {
                    printf("get ");
                    for (i = 0u; i < DEN_SECTOR_BYTES; i++) {
                        printf("%02x", (unsigned)g_bytes[(sector * DEN_SECTOR_BYTES) + i]);
                    }
                    printf("\n");
                } else {
                    printf("get bad\n");
                }
            }
        } else if (strcmp(word, "decide") == 0) {
            den_refusal err;
            err = den_state_read(&g_disk.io, &g_state, &g_cache);
            if (err != DEN_REFUSE_NONE) {
                printf("decide %d state-unreadable\n", (int)err);
            } else {
                err = den_boot_decide(&g_disk.io, &g_context, &g_state, &g_cache, &g_decision);
                printf("decide %d %u\n", (int)err, (unsigned)g_decision.slot);
            }
        } else if (strcmp(word, "verify") == 0) {
            unsigned slot = 0u;
            den_verified verified;
            if (sscanf(line, "%31s %u", word, &slot) == 2) {
                memset(&verified, 0, sizeof verified);
                printf("verify %d\n", (int)den_verify_slot(&g_disk.io, &g_context, slot, &verified));
            }
        } else if (strcmp(word, "promote") == 0) {
            unsigned slot = 0u;
            if (sscanf(line, "%31s %u", word, &slot) == 2) {
                printf("promote %d\n", (int)den_bootstate_promote(&g_disk.io, &g_state, &g_cache, slot));
            }
        } else if (strcmp(word, "fail") == 0) {
            unsigned slot = 0u;
            if (sscanf(line, "%31s %u", word, &slot) == 2) {
                printf("fail %d\n", (int)den_bootstate_mark_failed(&g_disk.io, &g_state, &g_cache, slot));
            }
        } else if (strcmp(word, "state") == 0) {
            /* Read it back from the disk, so a suite is asking what the device
             * would find on its next power-on rather than what this process
             * happens to remember. */
            den_refusal read_err = den_state_read(&g_disk.io, &g_state, &g_cache);
            if (read_err != DEN_REFUSE_NONE) {
                printf("state read=%d\n", (int)read_err);
            } else {
                show_state();
            }
        } else if (strcmp(word, "info") == 0) {
            uint8_t block[DEN_BOOT_INFO_BYTES];
            uint32_t i;
            if (den_boot_info_encode(&g_decision.info, block) == DEN_REFUSE_NONE) {
                printf("info ");
                for (i = 0u; i < DEN_BOOT_INFO_BYTES; i++) {
                    printf("%02x", (unsigned)block[i]);
                }
                printf("\n");
            }
        } else if (strcmp(word, "infocheck") == 0) {
            /* The firmware's side of the handoff: does this build accept the page? */
            char hex[2u * DEN_BOOT_INFO_BYTES + 8u];
            if (sscanf(line, "%31s %259s", word, hex) == 2) {
                uint8_t block[DEN_BOOT_INFO_BYTES];
                den_boot_info decoded;
                unsigned i;
                if (strlen(hex) == 2u * DEN_BOOT_INFO_BYTES) {
                    for (i = 0u; i < DEN_BOOT_INFO_BYTES; i++) {
                        unsigned value = 0u;
                        if (sscanf(hex + (2u * i), "%2x", &value) != 1) {
                            return 1;
                        }
                        block[i] = (uint8_t)value;
                    }
                    printf("infocheck %d %u\n",
                           (int)den_boot_info_decode(block, &decoded),
                           (unsigned)decoded.verified);
                }
            }
        } else if (strcmp(word, "writes") == 0) {
            printf("writes %u\n", (unsigned)g_disk.writes);
        } else if (strcmp(word, "quit") == 0) {
            break;
        } else {
            printf("unknown\n");
        }
        fflush(stdout);
    }
    free(g_bytes);
    return 0;
}
