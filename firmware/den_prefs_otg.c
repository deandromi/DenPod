/* den_prefs_otg.c — an On-the-Go snapshot is one atomic state-log record. */
#include "den_prefs_otg.h"

#define OTG_MAX_BYTES (DEN_PREFS_OTG_HEADER_BYTES + DEN_PREFS_OTG_MAX_TRACKS * 8u)
typedef char den_prefs_otg_fits_record[OTG_MAX_BYTES <= DEN_STATE_MAX_PAYLOAD ? 1 : -1];

struct otg_scan
{
    den_prefs_otg list;
    den_err status;
};

static den_state_status otg_visit(void *context, uint16_t type, uint32_t key,
                                  const void *payload, uint32_t length)
{
    struct otg_scan *scan = context;
    const uint8_t *bytes = payload;
    uint16_t count;

    if (type != DEN_PREFS_TYPE_OTG || key != DEN_PREFS_KEY_OTG)
        return DEN_STATE_OK;
    scan->status = DEN_ERR_STATE;
    if (length < DEN_PREFS_OTG_HEADER_BYTES ||
        den_prefs_le32(bytes) != DEN_PREFS_OTG_VERSION ||
        den_prefs_le16(&bytes[6]) != 0u)
        return DEN_STATE_OK;
    count = den_prefs_le16(&bytes[4]);
    if (count > DEN_PREFS_OTG_MAX_TRACKS ||
        length != DEN_PREFS_OTG_HEADER_BYTES + (uint32_t)count * 8u)
        return DEN_STATE_OK;
    for (uint32_t i = 0u; i < count; ++i)
    {
        uint64_t hash = den_prefs_le64(&bytes[DEN_PREFS_OTG_HEADER_BYTES + i * 8u]);
        if (hash == 0u)
            return DEN_STATE_OK;
        scan->list.hashes[i] = hash;
    }
    scan->list.count = count;
    scan->status = DEN_OK;
    return DEN_STATE_OK;
}

den_err den_prefs_load_otg(den_prefs *prefs, den_prefs_otg *out)
{
    struct otg_scan scan;
    den_err err;

    if (prefs == NULL || out == NULL)
        return DEN_ERR_ARGUMENT;
    scan.list.count = 0u;
    scan.status = DEN_OK;
    err = den_prefs_read_log(prefs, otg_visit, &scan);
    if (err != DEN_OK)
        return err;
    if (scan.status != DEN_OK)
        return scan.status;
    for (uint32_t i = 0u; i < scan.list.count; ++i)
        out->hashes[i] = scan.list.hashes[i];
    out->count = scan.list.count;
    return DEN_OK;
}

den_err den_prefs_save_otg(den_prefs *prefs, const den_prefs_otg *list)
{
    uint8_t bytes[OTG_MAX_BYTES];

    if (prefs == NULL || list == NULL || list->count > DEN_PREFS_OTG_MAX_TRACKS)
        return DEN_ERR_ARGUMENT;
    if (!prefs->open)
        return DEN_ERR_STATE;
    den_prefs_put32(bytes, DEN_PREFS_OTG_VERSION);
    den_prefs_put16(&bytes[4], list->count);
    den_prefs_put16(&bytes[6], 0u);
    for (uint32_t i = 0u; i < list->count; ++i)
    {
        if (list->hashes[i] == 0u)
            return DEN_ERR_ARGUMENT;
        den_prefs_put64(&bytes[DEN_PREFS_OTG_HEADER_BYTES + i * 8u], list->hashes[i]);
    }
    return den_prefs_append(prefs, DEN_PREFS_TYPE_OTG, DEN_PREFS_KEY_OTG, bytes,
        DEN_PREFS_OTG_HEADER_BYTES + (uint32_t)list->count * 8u);
}
