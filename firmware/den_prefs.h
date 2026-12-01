/* den_prefs.h — the settings the device keeps across a power cut, in §9.5's
 * state partition.
 *
 * The state partition is an append-only log (shared/services/state/den_state_log.h)
 * and this module is the firmware's one reader and writer of it. It exists so a
 * setting is not a second copy of the format: the log owns the frames, the CRC
 * and the banks; this file owns the record's meaning — one type, one key, and a
 * one-byte payload — and nothing else.
 *
 * The partition's window is not known to this image yet. §10.8's "state
 * partition opened" is still a gap (den_gaps.c): no partition-map reader is
 * composed, so main.c has no base and length to hand this module. The seam is
 * here, tested, and unbound; a setting therefore lives for the session until the
 * window exists. That is a deliberate absence, not a silent fallback: opening a
 * guessed offset on the disk is how a state log overwrites the music volume
 * (§9.4).
 *
 * The record is:
 *
 *   type DEN_PREFS_TYPE_SETTING (1) · key DEN_PREFS_KEY_ACCENT (1)
 *   payload one byte, the den_ui_accent value
 *
 * A reader keeps the last record for the key, which is the log's own live-set
 * rule; this module does not need an index to read a handful of settings.
 */
#ifndef DEN_PREFS_H_INCLUDED
#define DEN_PREFS_H_INCLUDED

#include <stdint.h>

#include "den_disk.h"
#include "den_err.h"
#include "den_state_log.h"

/* The record vocabulary. A type is a namespace, a key is a setting inside it,
 * so a later setting is a new key and never a new format. */
#define DEN_PREFS_TYPE_SETTING 1u
#define DEN_PREFS_KEY_ACCENT 1u
#define DEN_PREFS_KEY_BACKLIGHT 2u

/* One live setting per slot, and this module writes at most two; sixteen is
 * room for a later handful without an arena that has to grow. */
#define DEN_PREFS_INDEX_SLOTS 16u

typedef struct den_prefs
{
    struct den_state_log log;
    /* The window the log writes through. The log copies the media struct, and
     * its context points at this disk, so the disk must outlive the log: it is
     * a member here and never a local in den_prefs_open. */
    struct den_disk_state state;
    union den_state_index_slot index[DEN_PREFS_INDEX_SLOTS];
    uint8_t scratch[DEN_STATE_MAX_PAYLOAD];
    uint8_t open;        /* the log opened on the medium */
    uint8_t have_accent; /* load_accent has answered at least once */
    uint8_t accent;      /* the last accent read or written */
    uint8_t have_backlight; /* load_backlight has answered at least once */
    uint8_t backlight;   /* §4.7 row 5's option index, 0..4 */
    uint32_t writes;     /* appends that reached the log */
    uint32_t faults;     /* appends the medium refused */
} den_prefs;

/* Open the store on a state partition window. The window's base and length are
 * the caller's, because only the partition map knows them; this module never
 * guesses an offset (§9.4).
 *
 * A partition that was never formatted opens as DEN_STATE_CORRUPT and this call
 * reports DEN_ERR_STATE: formatting is the companion's act and never a surprise
 * write (§9.4, den_state_log.h's format contract). The caller may treat an
 * unavailable store as "settings do not persist" and boot on.
 *
 * Errors: DEN_ERR_ARGUMENT (a NULL), DEN_ERR_STATE (a window that does not fit,
 * or a log that did not open). */
den_err den_prefs_open(den_prefs *prefs, struct den_ata *ata,
                       const struct den_ata_ident *ident, den_offset_t base,
                       den_offset_t length, void (*yield)(void *context),
                       void *yield_context);

/* The same, on a media the caller already has. This is the host suite's door
 * and the shape a future in-memory or card-backed partition would use. */
den_err den_prefs_open_media(den_prefs *prefs,
                             const struct den_state_media *media);

/* Read the last stored accent. DEN_OK and the value when a record exists;
 * DEN_ERR_STATE when the store is not open or nothing has been written yet
 * (the caller keeps its default, which is §5.6's terracotta). */
den_err den_prefs_load_accent(den_prefs *prefs, uint8_t *accent);

/* Append one accent record. Compaction is attempted once when the active bank
 * is full, because a setting is small and the log should not stop persisting
 * before the next boot; a medium that refuses is a fault the caller may count
 * and ignore. DEN_ERR_STATE when the store is not open. */
den_err den_prefs_save_accent(den_prefs *prefs, uint8_t accent);

/* §4.7 row 5's "Backlight timeout", as the option's row index 0..4 — 5 s,
 * 15 s, 30 s, 60 s, Always on. The index is what the UI row cycles, so storing
 * the index and not the millisecond value keeps the setting stable if the
 * table's numbers are ever corrected. DEN_ERR_STATE when nothing has been
 * stored (the caller keeps its default) or the store is not open. */
den_err den_prefs_load_backlight(den_prefs *prefs, uint8_t *index);
den_err den_prefs_save_backlight(den_prefs *prefs, uint8_t index);

#endif /* DEN_PREFS_H_INCLUDED */
