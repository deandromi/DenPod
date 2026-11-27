/* den_err.h — the one error enumeration, returned by value (§12.15).
 *
 * No errno, no global, no exception to unwind with: on a machine with one
 * thread of control and no atomics, a value returned up the call chain is the
 * only error path that can be read off the source.
 *
 * §13.7: an enum that crosses an interface is given an explicit width, and C99
 * has no enum base type. The width is therefore stated by the typedef and the
 * values are enumerators of an unnamed enum: `int32_t`, not a bare `enum` whose
 * width would be the compiler's choice. They are enumerators and not macros, so
 * a debugger shows a name and no macro can rewrite a caller's identifier.
 *
 * **This is the tree's only core vocabulary** (§12.15, §3.1.2). Every module in
 * shared/core, the HAL, the services and both programs that returns an error
 * returns this type; there is no second core enumeration beside it and no caller
 * includes one. A module-local vocabulary is a different thing and stays with
 * its module: the boot chain's den_refusal, the state log's den_state_status,
 * the ATA driver's den_ata_status, the index's DEN_INDEX_ERR_*, the model's
 * DEN_MODEL_LIBRARY_ERR_* and HFS+'s DEN_HFS_ERR_* name their own failures with
 * their own prefix, and none of them spells DEN_OK.
 */
#ifndef DEN_ERR_H_INCLUDED
#define DEN_ERR_H_INCLUDED

#include <stdint.h>

typedef int32_t den_err;

enum {
    DEN_OK = 0,           /* the call did what its contract says */
    DEN_ERR_ARGUMENT,     /* a caller passed something impossible: NULL, a zero
                           * length, or a value the contract excludes */
    DEN_ERR_STATE,        /* the call is legal, the module is not initialised or
                           * is in the wrong state for it */
    DEN_ERR_BUSY,         /* the request has not completed; not an error (§12.12) */
    DEN_ERR_TIMEOUT,      /* a hardware handshake did not finish inside its limit;
                           * §10.9: reaching the limit is a refusal */
    DEN_ERR_UNSUPPORTED,  /* the board does not have it, or this build does not
                           * implement it */
    DEN_ERR_FULL          /* a fixed table has no room left */
};

#endif /* DEN_ERR_H_INCLUDED */
