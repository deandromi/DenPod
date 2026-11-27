/* den_status.c — the names, for a report that has to say what went wrong.
 */
#include "den_status.h"

const char *den_status_name(den_status_t status)
{
    switch (status)
    {
    case DEN_OK:
        return "ok";
    case DEN_ERR_INVALID:
        return "invalid";
    case DEN_ERR_FULL:
        return "full";
    case DEN_ERR_NOT_READY:
        return "not ready";
    case DEN_BUSY:
        return "busy";
    case DEN_ERR_TIMEOUT:
        return "timeout";
    default:
        return "unknown";
    }
}
