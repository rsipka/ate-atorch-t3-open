/*
 * Host test for the values of the other meters (built with -DT3_MODEL_XT369P=1 or -DT3_MODEL_B50=1)
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "t3_meas.h"
#include "t3_time.h"
#include "t3_sampler.h"

#ifdef T3_MODEL_B50
#define WANT_NAME   "B50"
#define WANT_I_UA   16934000 /* full scale */
#define WANT_I_TXT  "16.9"
#define WANT_P_TXT  "144"
#define WANT_DB_UA  1000U
#define WANT_REV    0U
#else
#define WANT_NAME   "XT369P"
#define WANT_I_UA   54680000
#define WANT_I_TXT  "54.6"
#define WANT_P_TXT  "466"
#define WANT_DB_UA  2000U
#define WANT_REV    1U
#endif

static int32_t derive_mw(const int32_t *raw, uint8_t mask, bool *valid, void *ctx)
{
    (void)mask; (void)ctx;
    *valid = true;
    return t3_graph_steps_to_mw(raw[0], raw[1]);
}

/* Full-scale readings must not clip in the 16-bit graph history, from either of its two kinds of storage */
static void test_graph_range(int32_t v_uv, int32_t i_ua)
{
    static uint8_t t1[64U * 4U], env[16U * 12U];
    static const uint32_t wins[2] = { 500U, 3200U };
    static const uint8_t ch[3] = { 0U, 1U, 2U };
    uint16_t cmin[3U * 16U], cmax[3U * 16U];
    uint8_t valid[16U];
    graph_cascade_t cas;
    graph_cascade_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.u8RawCh = 2U; cfg.u8DerCh = 1U; cfg.u16ActiveRate_hz = 100U;
    cfg.u32T1Cap = 64U; cfg.pvT1Buf = t1;
    cfg.asCh[0] = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, 1U, false, 0 };
    cfg.asCh[1] = (graph_ch_desc_t){ graphCH_I16, graphCH_I16, 1U, false, 0 };
    cfg.asCh[2] = (graph_ch_desc_t){ graphCH_U16, graphCH_U16, T3_MODEL_GRAPH_P_DIV, false, 0 };
    cfg.apfDerive[0] = derive_mw;
    cfg.u8NumTiers = 1U;
    cfg.asTiers[0] = (graph_tier_cfg_t){ 200U, 16U, graphENV_MINMAX, env };
    vGraphCascadeInit(&cas, &cfg);
    for (int n = 0; n < 400; n++) {
        int32_t steps[2];
        t3_graph_vi_to_steps(v_uv, i_ua, steps);
        vGraphCascadePush(&cas, steps);
    }

    const int32_t want[3] = { v_uv / 1000, i_ua / 1000,
                              (int32_t)((int64_t)v_uv * (i_ua < 0 ? -(int64_t)i_ua : i_ua) / 1000000000) };
    const int32_t tol[3] = { 2, 2, 250 };
    for (unsigned w = 0; w < 2U; w++) {
        graph_val_cache_t c;
        memset(&c, 0, sizeof(c));
        c.u16Cols = 16U; c.pu16Min = cmin; c.pu16Max = cmax; c.pu8ValidMask = valid;
        vGraphCascadeQueryWindow(&cas, wins[w], ch, 3U, &c);
        t3_graph_cache_to_milli(&c);
        for (uint8_t s = 0U; s < 3U; s++) {
            int32_t lo = 0, hi = 0;
            assert(bGraphValCacheGetCol(&c, 15U, s, &lo, &hi));
            assert(lo >= want[s] - tol[s] && hi <= want[s] + tol[s]);
            assert(c.ai32WinMin[s] == lo && c.ai32WinMax[s] == hi);
        }
    }
}

int main(void)
{
    const float v_uv = T3_MODEL_VBUS_LSB_V * 1e6f, i_ua = T3_MODEL_IBUS_LSB_A * 1e6f;

    /* Full scale: ~85.3 V, inside the int32 micro-unit range */
    int32_t v = t3_meas_apply_vbus_uv(32767U, v_uv, 0);
    int32_t i = t3_meas_apply_ibus_ua((int32_t)(32767.0f * i_ua), 0, 0U);
    assert(v > 85300000 && v < 85360000);
    assert(i > WANT_I_UA - 30000 && i < WANT_I_UA + 30000);

    test_graph_range(v, i);
    test_graph_range(v, -i);
    test_graph_range(5000000, 1000000);

    /* Values above the T3's range still fit the 6-character HOME fields */
    char s[7];
    t3_fmt_val6(v, s, sizeof(s));                          assert(strncmp(s, "85.3", 4) == 0);
    t3_fmt_val6(i, s, sizeof(s));                          assert(strncmp(s, WANT_I_TXT, 4) == 0);
    t3_fmt_val6(((int64_t)v * i) / 1000000, s, sizeof(s)); assert(strncmp(s, WANT_P_TXT, 3) == 0);

    /* The current direction does not depend on the barometer type; the manual setting still overrides it */
    for (uint8_t board = T3_BOARD_UNKNOWN; board <= T3_BOARD_ENS220; board++) {
        assert(t3_meas_i_reverse_auto(board) == WANT_REV);
        assert(t3_meas_i_reverse_eff(T3_I_REV_AUTO, t3_meas_i_reverse_auto(board)) == WANT_REV);
        assert(t3_meas_i_reverse_eff(T3_I_REV_OFF, t3_meas_i_reverse_auto(board)) == 0U);
        assert(t3_meas_i_reverse_eff(T3_I_REV_ON, t3_meas_i_reverse_auto(board)) == 1U);
    }

    /* An unknown barometer is still retried, but the current direction is settled: no warning */
    t3_board_guard_t guard = { 0U, 0U };
    for (unsigned n = 0; n < 100U; n++) {
        t3_board_act_t act = t3_board_guard_step(&guard, T3_BOARD_UNKNOWN, T3_I_REV_AUTO);
        assert(act == (n < T3_BOARD_RETRY_MAX ? T3_BOARD_ACT_RETRY : T3_BOARD_ACT_NONE));
        if (act == T3_BOARD_ACT_RETRY) guard.tries++;  /* as the sampler does after the probe */
        assert(t3_meas_i_dir_state(T3_BOARD_UNKNOWN, T3_I_REV_AUTO, guard.tries) == T3_I_DIR_OK);
    }

    t3_curr_db_t db;
    t3_curr_db_init(&db);
    assert(db.deadband_ua == WANT_DB_UA);

    assert(strcmp(T3_MODEL_NAME, WANT_NAME) == 0 && T3_MODEL_HAS_USB_DATA == 0);
    puts(WANT_NAME " model values: PASS");
    return 0;
}
