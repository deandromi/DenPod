/* den_status.h — the one status type every public function returns.
 *
 * §13.7: an enum that crosses an interface is given an explicit width. C99 has
 * no enum base type, so the width is stated by the typedef and the values are
 * macros rather than an enum. That is the price of an interface whose size is
 * a fact instead of a compiler choice.
 *
 * §13.14: every public function documents the errors it can actually return,
 * which is a subset of this list and not the list itself.
 */
#ifndef DEN_STATUS_H
#define DEN_STATUS_H

#include <stdint.h>

typedef uint8_t den_status_t;

#define DEN_OK           0u   /* done, and nothing to report */
#define DEN_ERR_INVALID  1u   /* NULL, a zero length, or a table that breaks its own rule */
#define DEN_ERR_FULL     2u   /* the caller's fixed table has no room left */
#define DEN_ERR_NOT_READY 3u  /* called before init, or on a loop that has not started */
#define DEN_BUSY         4u   /* §12.12: a state machine that has not completed, which is not an error */
#define DEN_ERR_TIMEOUT  5u   /* §10.9: the limit was reached, and reaching it is a refusal */

/* One word per status, for a debug build's one-line report. It returns a string
 * literal, so it allocates nothing and needs no caller to free it (§12.10). */
const char *den_status_name(den_status_t status);

#endif /* DEN_STATUS_H */
