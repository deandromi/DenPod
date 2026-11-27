/* DenPod core — the one error enumeration of §12.15.
 *
 * Returns by value. No errno, no global, no exception mechanism to unwind
 * with. `den_error` is an int32_t rather than an enum because §13.7 requires
 * an explicit width on anything that crosses an interface, and the width of a
 * bare enum in C99 is a compiler choice.
 */
#ifndef DEN_ERROR_H
#define DEN_ERROR_H

#include <stdint.h>

typedef int32_t den_error;

enum {
    DEN_OK = 0,          /* the call did what its contract says */
    DEN_ERR_ARGUMENT,    /* a null pointer, or a value the contract excludes */
    DEN_ERR_IO,          /* the hardware did not answer in the bound given */
    DEN_ERR_FORMAT,      /* bytes that do not match the format being read */
    DEN_ERR_CHECKSUM,    /* bytes that match the format but not their checksum */
    DEN_ERR_FULL,        /* no space left, and overwriting would lose a record */
    DEN_ERR_UNSUPPORTED, /* a value this build does not implement */
    DEN_END              /* not an error: there is nothing more to read */
};

#endif /* DEN_ERROR_H */
