/* den_promote.c — see den_promote.h. */
#include "den_promote.h"

#include <stddef.h>

#include "den_prefs.h"

void den_promote_log_to_prefs(void *context, uint16_t code, uint32_t detail,
                              uint64_t log_context)
{
    (void)den_prefs_log_failure((den_prefs *)context,
                                DEN_PREFS_FAIL_SRC_FIRMWARE, code, detail,
                                log_context);
}

/* The page as the failure record can carry it: one byte of facts, one of
 * verified, the slot above them. */
static uint64_t page_facts(uint8_t page_valid, uint8_t page_verified,
                           uint32_t page_slot)
{
    return (uint64_t)page_valid | ((uint64_t)page_verified << 8)
           | ((uint64_t)(page_slot & 0xFFFFu) << 16);
}

void den_promote_after_self_test(const den_promote_io *io,
                                 uint8_t page_valid, uint8_t page_verified,
                                 uint32_t page_slot)
{
    den_err err;

    if ((io == NULL) || (io->promote_slot == NULL)
        || (io->promote_active == NULL))
        return;

    if (page_valid != 0u)
    {
        if (page_verified == 0u)
            return;             /* the page itself denies what the fallback assumes */
        err = io->promote_slot(io->promote_context, page_slot);
    }
    else
    {
        /* No usable page: the state is the only account of which slot runs. */
        err = io->promote_active(io->promote_context);
    }

    if ((err != DEN_OK) && (io->log_failure != NULL))
    {
        io->log_failure(io->log_context, DEN_PROMOTE_FAILURE_CODE,
                        (uint32_t)err,
                        page_facts(page_valid, page_verified, page_slot));
    }
}
