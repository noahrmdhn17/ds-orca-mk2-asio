#include "core/uac2_desc.h"

#define DSORCA_MAX_UAC2_ENTITIES 16u
#define DSORCA_MAX_MIXER_SRCS    8u

typedef struct _UAC2_CS_INFO {
    uint8_t id;
    uint8_t attr;
    uint8_t ctrl;
} UAC2_CS_INFO;

typedef struct _UAC2_IT_INFO {
    uint8_t  id;
    uint8_t  clk_id;
    uint16_t type;
} UAC2_IT_INFO;

typedef struct _UAC2_OT_INFO {
    uint8_t  id;
    uint8_t  src_id;
    uint8_t  clk_id;
    uint8_t  reserved;
    uint16_t type;
} UAC2_OT_INFO;

typedef struct _UAC2_FU_INFO {
    uint8_t id;
    uint8_t src_id;
} UAC2_FU_INFO;

typedef struct _UAC2_MX_INFO {
    uint8_t id;
    uint8_t nr_in;
    uint8_t srcs[DSORCA_MAX_MIXER_SRCS];
} UAC2_MX_INFO;

typedef struct _UAC2_TOPOLOGY_TABLE {
    UAC2_CS_INFO cs[DSORCA_MAX_UAC2_ENTITIES];
    UAC2_IT_INFO it[DSORCA_MAX_UAC2_ENTITIES];
    UAC2_OT_INFO ot[DSORCA_MAX_UAC2_ENTITIES];
    UAC2_FU_INFO fu[DSORCA_MAX_UAC2_ENTITIES];
    UAC2_MX_INFO mx[DSORCA_MAX_UAC2_ENTITIES];
    size_t       cs_count;
    size_t       it_count;
    size_t       ot_count;
    size_t       fu_count;
    size_t       mx_count;
} UAC2_TOPOLOGY_TABLE;

typedef struct _UAC2_SCAN_STATE {
    bool    in_if;
    uint8_t if_num;
    uint8_t if_alt;
    uint8_t if_class;
    uint8_t if_subclass;
    bool    has_as_gen;
    uint8_t as_term_link;
    bool    has_fmt;
    uint8_t fmt_type;
    uint8_t fmt_subslot;
    uint8_t fmt_bitres;
    uint8_t pb_term_link;
    uint8_t cap_term_link;
} UAC2_SCAN_STATE;

static void zero_bytes(void* dst, size_t bytes) {
    uint8_t* p = (uint8_t*)dst;
    for (size_t i = 0u; i < bytes; ++i) {
        p[i] = 0u;
    }
}

static uint16_t rd_u16_le(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static const UAC2_CS_INFO* find_cs(const UAC2_TOPOLOGY_TABLE* tbl, uint8_t id) {
    for (size_t i = 0u; i < tbl->cs_count; ++i) {
        if (tbl->cs[i].id == id) {
            return &tbl->cs[i];
        }
    }
    return NULL;
}

static const UAC2_IT_INFO* find_it(const UAC2_TOPOLOGY_TABLE* tbl, uint8_t id) {
    for (size_t i = 0u; i < tbl->it_count; ++i) {
        if (tbl->it[i].id == id) {
            return &tbl->it[i];
        }
    }
    return NULL;
}

static const UAC2_OT_INFO* find_ot(const UAC2_TOPOLOGY_TABLE* tbl, uint8_t id) {
    for (size_t i = 0u; i < tbl->ot_count; ++i) {
        if (tbl->ot[i].id == id) {
            return &tbl->ot[i];
        }
    }
    return NULL;
}

static const UAC2_FU_INFO* find_fu(const UAC2_TOPOLOGY_TABLE* tbl, uint8_t id) {
    for (size_t i = 0u; i < tbl->fu_count; ++i) {
        if (tbl->fu[i].id == id) {
            return &tbl->fu[i];
        }
    }
    return NULL;
}

static const UAC2_MX_INFO* find_mx(const UAC2_TOPOLOGY_TABLE* tbl, uint8_t id) {
    for (size_t i = 0u; i < tbl->mx_count; ++i) {
        if (tbl->mx[i].id == id) {
            return &tbl->mx[i];
        }
    }
    return NULL;
}

static uint8_t walk_back_for_fu(const UAC2_TOPOLOGY_TABLE* tbl, uint8_t start_id) {
    uint8_t cur = start_id;
    for (size_t hop = 0u; hop < 8u && cur != 0u; ++hop) {
        const UAC2_FU_INFO* fu = find_fu(tbl, cur);
        const UAC2_OT_INFO* ot;
        const UAC2_MX_INFO* mx;
        if (fu != NULL) {
            return fu->id;
        }
        ot = find_ot(tbl, cur);
        if (ot != NULL) {
            cur = ot->src_id;
            continue;
        }
        mx = find_mx(tbl, cur);
        if (mx != NULL && mx->nr_in > 0u) {
            cur = mx->srcs[0];
            continue;
        }
        break;
    }
    return 0u;
}

static bool parse_ac_cs_descriptor(
    const uint8_t* d,
    uint8_t d_len,
    DSORCA_UAC2_DESC* out_desc,
    UAC2_TOPOLOGY_TABLE* tbl)
{
    uint8_t sub = d[2];
    if (sub == 0x01u && d_len >= 9u) {
        out_desc->ac_bcd_adc = rd_u16_le(d + 3);
    } else if (sub == 0x0Au && d_len >= 8u) {
        if (tbl->cs_count < DSORCA_MAX_UAC2_ENTITIES) {
            tbl->cs[tbl->cs_count].id = d[3];
            tbl->cs[tbl->cs_count].attr = d[4];
            tbl->cs[tbl->cs_count].ctrl = d[5];
            tbl->cs_count++;
        }
    } else if (sub == 0x02u && d_len >= 17u) {
        if (tbl->it_count < DSORCA_MAX_UAC2_ENTITIES) {
            tbl->it[tbl->it_count].id = d[3];
            tbl->it[tbl->it_count].type = rd_u16_le(d + 4);
            tbl->it[tbl->it_count].clk_id = d[7];
            tbl->it_count++;
        }
    } else if (sub == 0x03u && d_len >= 12u) {
        if (tbl->ot_count < DSORCA_MAX_UAC2_ENTITIES) {
            tbl->ot[tbl->ot_count].id = d[3];
            tbl->ot[tbl->ot_count].type = rd_u16_le(d + 4);
            tbl->ot[tbl->ot_count].src_id = d[7];
            tbl->ot[tbl->ot_count].clk_id = d[8];
            tbl->ot_count++;
        }
    } else if (sub == 0x06u && d_len >= 10u) {
        if (tbl->fu_count < DSORCA_MAX_UAC2_ENTITIES) {
            tbl->fu[tbl->fu_count].id = d[3];
            tbl->fu[tbl->fu_count].src_id = d[4];
            tbl->fu_count++;
        }
    } else if (sub == 0x04u && d_len >= 13u) {
        uint8_t nr_in = d[4];
        if ((size_t)d_len < (size_t)(5u + nr_in + 8u)) {
            return false;
        }
        if (tbl->mx_count < DSORCA_MAX_UAC2_ENTITIES) {
            UAC2_MX_INFO* mx = &tbl->mx[tbl->mx_count];
            mx->id = d[3];
            mx->nr_in = nr_in;
            for (uint8_t s = 0u; s < nr_in && s < DSORCA_MAX_MIXER_SRCS; ++s) {
                mx->srcs[s] = d[5u + s];
            }
            tbl->mx_count++;
        }
    }
    return true;
}

static void record_as_endpoint(
    const uint8_t* d,
    const UAC2_SCAN_STATE* st,
    UAC2_SCAN_STATE* st_mut,
    DSORCA_UAC2_DESC* out_desc)
{
    uint8_t ep_addr = d[2];
    uint8_t ep_attr = d[3];
    uint16_t ep_mps = rd_u16_le(d + 4);
    uint8_t ep_int = d[6];

    if ((ep_attr & 0x03u) != 0x01u || !st->has_as_gen || !st->has_fmt || st->fmt_type != 1u) {
        return;
    }

    if ((ep_addr & 0x80u) == 0u) {
        out_desc->pb_iface = st->if_num;
        out_desc->pb_ep = ep_addr;
        out_desc->pb_ep_attr = ep_attr;
        out_desc->pb_binterval = ep_int;
        st_mut->pb_term_link = st->as_term_link;
        if (st->fmt_subslot == 2u && st->fmt_bitres == 16u) {
            out_desc->pb_alt16 = st->if_alt;
            out_desc->pb_mps16 = ep_mps;
        } else if (st->fmt_subslot == 3u && st->fmt_bitres == 24u) {
            out_desc->pb_alt24 = st->if_alt;
            out_desc->pb_mps24 = ep_mps;
        }
    } else {
        out_desc->cap_iface = st->if_num;
        out_desc->cap_ep = ep_addr;
        out_desc->cap_ep_attr = ep_attr;
        out_desc->cap_binterval = ep_int;
        st_mut->cap_term_link = st->as_term_link;
        if (st->fmt_subslot == 2u && st->fmt_bitres == 16u) {
            out_desc->cap_alt16 = st->if_alt;
            out_desc->cap_mps16 = ep_mps;
        } else if (st->fmt_subslot == 3u && st->fmt_bitres == 24u) {
            out_desc->cap_alt24 = st->if_alt;
            out_desc->cap_mps24 = ep_mps;
        }
    }
}

static bool resolve_uac2_topology(
    const UAC2_TOPOLOGY_TABLE* tbl,
    uint8_t pb_term_link,
    uint8_t cap_term_link,
    DSORCA_UAC2_DESC* out_desc)
{
    const UAC2_IT_INFO* pb_it = find_it(tbl, pb_term_link);
    const UAC2_CS_INFO* pb_cs;
    const UAC2_OT_INFO* cap_ot = find_ot(tbl, cap_term_link);
    const UAC2_CS_INFO* cap_cs;

    if (pb_it == NULL || cap_ot == NULL) {
        return false;
    }

    pb_cs = find_cs(tbl, pb_it->clk_id);
    cap_cs = find_cs(tbl, cap_ot->clk_id);
    if (pb_cs == NULL || cap_cs == NULL) {
        return false;
    }

    out_desc->it_playback_id = pb_it->id;
    out_desc->clk_playback_id = pb_cs->id;
    out_desc->clk_playback_attr = pb_cs->attr;
    out_desc->clk_playback_ctrl = pb_cs->ctrl;

    for (size_t i = 0u; i < tbl->ot_count; ++i) {
        if (tbl->ot[i].clk_id == pb_cs->id && tbl->ot[i].type != 0x0101u) {
            const UAC2_FU_INFO* pb_fu;
            out_desc->ot_playback_id = tbl->ot[i].id;
            out_desc->fu_playback_id = walk_back_for_fu(tbl, tbl->ot[i].src_id);
            pb_fu = (out_desc->fu_playback_id != 0u) ? find_fu(tbl, out_desc->fu_playback_id) : NULL;
            if (pb_fu != NULL) {
                const UAC2_MX_INFO* mx = find_mx(tbl, pb_fu->src_id);
                if (mx != NULL) {
                    out_desc->mixer_id = mx->id;
                    for (uint8_t s = 0u; s < mx->nr_in && s < DSORCA_MAX_MIXER_SRCS; ++s) {
                        const UAC2_FU_INFO* mon_fu = find_fu(tbl, mx->srcs[s]);
                        if (mon_fu != NULL) {
                            out_desc->fu_monitor_id = mon_fu->id;
                            break;
                        }
                    }
                }
            }
            break;
        }
    }

    out_desc->ot_capture_id = cap_ot->id;
    out_desc->clk_capture_id = cap_cs->id;
    out_desc->clk_capture_attr = cap_cs->attr;
    out_desc->clk_capture_ctrl = cap_cs->ctrl;
    out_desc->fu_capture_id = walk_back_for_fu(tbl, cap_ot->src_id);
    if (out_desc->fu_capture_id != 0u) {
        const UAC2_FU_INFO* cap_fu = find_fu(tbl, out_desc->fu_capture_id);
        const UAC2_IT_INFO* cap_it = (cap_fu != NULL) ? find_it(tbl, cap_fu->src_id) : NULL;
        if (cap_it != NULL) {
            out_desc->it_capture_id = cap_it->id;
        }
    }

    return true;
}

bool dsorca_parse_uac2_config(
    const uint8_t* cfg,
    size_t cfg_len,
    DSORCA_UAC2_DESC* out_desc)
{
    UAC2_TOPOLOGY_TABLE tbl;
    UAC2_SCAN_STATE st;
    uint16_t w_total;
    size_t offset;

    if (out_desc == NULL) {
        return false;
    }
    zero_bytes(out_desc, sizeof(*out_desc));

    if (cfg == NULL || cfg_len < 9u || cfg[0] < 9u || cfg[1] != 0x02u) {
        return false;
    }

    w_total = rd_u16_le(cfg + 2);
    if ((size_t)w_total != cfg_len) {
        return false;
    }

    zero_bytes(&tbl, sizeof(tbl));
    zero_bytes(&st, sizeof(st));
    out_desc->total_length = w_total;

    offset = cfg[0];
    while (offset < cfg_len) {
        uint8_t d_len = cfg[offset];
        const uint8_t* d = cfg + offset;
        uint8_t d_type;

        if (d_len < 2u || offset + (size_t)d_len > cfg_len) {
            zero_bytes(out_desc, sizeof(*out_desc));
            return false;
        }

        d_type = d[1];
        if (d_type == 0x04u) {
            if (d_len < 9u) {
                zero_bytes(out_desc, sizeof(*out_desc));
                return false;
            }
            st.in_if = true;
            st.if_num = d[2];
            st.if_alt = d[3];
            st.if_class = d[5];
            st.if_subclass = d[6];
            st.has_as_gen = false;
            st.as_term_link = 0u;
            st.has_fmt = false;
            st.fmt_type = 0u;
            st.fmt_subslot = 0u;
            st.fmt_bitres = 0u;
            if (st.if_class == 0x01u && st.if_subclass == 0x01u) {
                out_desc->ac_iface = st.if_num;
            }
        } else if (d_type == 0x24u && d_len >= 3u && st.in_if) {
            if (st.if_class == 0x01u && st.if_subclass == 0x01u) {
                if (!parse_ac_cs_descriptor(d, d_len, out_desc, &tbl)) {
                    zero_bytes(out_desc, sizeof(*out_desc));
                    return false;
                }
            } else if (st.if_class == 0x01u && st.if_subclass == 0x02u) {
                uint8_t sub = d[2];
                if (sub == 0x01u && d_len >= 16u) {
                    st.has_as_gen = true;
                    st.as_term_link = d[3];
                } else if (sub == 0x02u && d_len >= 6u) {
                    st.has_fmt = true;
                    st.fmt_type = d[3];
                    st.fmt_subslot = d[4];
                    st.fmt_bitres = d[5];
                }
            }
        } else if (d_type == 0x05u && d_len >= 7u && st.in_if) {
            if (st.if_class == 0x01u && st.if_subclass == 0x02u) {
                record_as_endpoint(d, &st, &st, out_desc);
            }
        }

        offset += (size_t)d_len;
    }

    if (out_desc->ac_bcd_adc != 0x0200u ||
        out_desc->pb_ep == 0u || out_desc->pb_mps24 == 0u ||
        out_desc->cap_ep == 0u || out_desc->cap_mps24 == 0u) {
        zero_bytes(out_desc, sizeof(*out_desc));
        return false;
    }

    if (!resolve_uac2_topology(&tbl, st.pb_term_link, st.cap_term_link, out_desc)) {
        zero_bytes(out_desc, sizeof(*out_desc));
        return false;
    }

    return true;
}
