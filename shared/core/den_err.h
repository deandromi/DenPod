/* den_err.h — one error enumeration, returned by value (§12.15).
 *
 * No errno, no global, no exception to unwind with: on a machine with one
 * thread of control and no atomics, a value returned up the call chain is the
 * only error path that can be read off the source.
 */
#ifndef DEN_ERR_H_INCLUDED
#define DEN_ERR_H_INCLUDED

#include <stdint.h>

typedef enum den_err
{
    DEN_OK = 0,
    DEN_ERR_ARGUMENT,   /* a caller passed something impossible */
    DEN_ERR_STATE,      /* the call is legal, the device is in the wrong state */
    DEN_ERR_BUSY,       /* the previous request has not completed */
    DEN_ERR_TIMEOUT,    /* a hardware handshake did not finish inside its limit */
    DEN_ERR_UNSUPPORTED /* the board does not have this */
} den_err;

#endif /* DEN_ERR_H_INCLUDED */
