/*
 * ATORCH T3 Open Firmware — draw the real UI pages on a PC
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Runs ui_task() from firmware/ui/t3_ui_minimal.c with sample readings and a fake LCD.
 *   ui_render OUT_DIR   writes OUT_DIR/<theme>_<font>_<page>.ppm for every combination
 */
#define T3_UI_STRICT_GLYPHS 1
#include <math.h>
#include <setjmp.h>
#include <stdlib.h>
#include "../../firmware/ui/t3_ui_minimal.c"

static u16     s_fb[DISP_W * DISP_H];
static int     s_ax, s_ay, s_aw;
static jmp_buf s_stop;
static int     s_ticks, s_dly_count;
static void   (*s_on_dly)(void);
static uint32_t s_now_ms = 120000U, s_tick_ms; /* the clock stands still unless s_tick_ms is set */
static u32     s_keys;
static int     s_zeroed;
static uint8_t s_red_badges;
static const char *s_popup_text, *s_adv_text;
static uint32_t s_draw_ms;             /* simulated time per LCD transfer */
static int      s_draws, s_draw_px;
static int      s_locked, s_uboots, s_acks, s_blocked, s_unlocks;
static int      s_tx = -1, s_ty;       /* finger position, x < 0 = up */
static void   (*s_script)(void);
static uint8_t  s_local_lock;

struct ui_stub_dbi    dbi_var;
struct ui_stub_vdocom ui_stub_vdocom;

static void fake_area(u16 x0, u16 x1, u16 y0, u16 y1)
{
    (void)y1;
    s_ax = x0; s_ay = y0; s_aw = x1 - x0 + 1;
}
static void fake_draw(u8 *buf, u16 x0, u16 x1, u16 y0, u16 y1)
{
    const u16 *p = (const u16 *)(void *)buf;
    (void)x0; (void)x1;
    s_now_ms += s_draw_ms;
    s_draws++;
    s_draw_px += s_aw * (y1 - y0 + 1);
    for (int y = y0; y <= y1; y++) {
        memcpy(&s_fb[y * DISP_W + s_ax], p, (size_t)s_aw * 2U);
        p += s_aw;
    }
}
static struct lcd_interface s_fake_lcd = { NULL, fake_area, fake_draw };
struct lcd_interface *lcd_get_hdl(void) { return &s_fake_lcd; }
void lcd_wait_busy(void) {}
void lcd_write_cmd(u32 cmd, u8 *buf, u32 len) { (void)cmd; (void)buf; (void)len; }
void os_time_dly(int ticks)
{
    s_now_ms += s_script ? (uint32_t)ticks * 10U : s_tick_ms;
    if (s_script) s_script();
    s_dly_count++;
    if (s_on_dly) s_on_dly();
    if (--s_ticks <= 0) longjmp(s_stop, 1);
}
void udelay(u32 us) { (void)us; }
unsigned long jiffies_msec(void) { return s_now_ms; }
unsigned long jiffies_usec(void) { return s_now_ms * 1000UL; }
int  jiffies_usec2offset(unsigned long a, unsigned long b) { return (int)(b - a); }
void t3_app_get_task_rcs(int out4[4]) { memset(out4, 0, 4U * sizeof(int)); }

static int s_extreme; /* widest readings: 1 = most negative, 2 = most positive */
static uint8_t s_baro_ok = 1U;
static uint8_t s_mic_en  = 1U;
static uint16_t s_popup_rem = 42U;

static void sample_snapshot(t3_meas_snapshot_t *s)
{
    memset(s, 0, sizeof(*s));
    s->vbus_uv = 20123400; s->ibus_ua = -1234500; s->power_uw = 24842337;
    s->vbus_min_uv = 4987000; s->vbus_max_uv = 20310000;
    s->ibus_min_ua = -3021000; s->ibus_smax_ua = 12000; s->ibus_max_ua = 3021000;
    s->power_min_uw = 0; s->power_max_uw = 60789000;
    s->charge_uas = 5432100000ULL; s->energy_uws = 98765400000ULL;
    s->session_time_ms = 7384000U; s->active_time_ms = 7000000U; s->timestamp_ms = 7390000U;
    s->dp_uv = 2380000; s->dm_uv = 2350000;
    s->pressure_pa = 101325U; s->sea_level_pa = 101725U; s->altitude_dm = 334;
    s->ripple_vpp_uv = 48000U; s->ripple_freq_hz = 1200U;
    s->heap_total_b = 200000U; s->heap_free_b = 90000U; s->heap_min_free_sampled = 80000U;
    s->ina_avg_count = 4U; s->temp_deci_c = 274; s->baro_temp_cc = 2912;
    s->accel_z = 1000; s->seq = 73900U; s->max_loop_ms = 9U;
    s->ina_valid = s->temp_valid = s->ripple_valid = 1U;
    s->baro_valid = s_baro_ok;
    s->accel_valid = s->minmax_valid = 1U;
    if (s_extreme) {
        int32_t sg = (s_extreme == 1) ? -1 : 1;
        s->vbus_uv = 85312600; s->ibus_ua = sg * 54680000; s->power_uw = (int64_t)sg * 4664892968LL;
        s->vbus_min_uv = -85312600; s->vbus_max_uv = 85312600;
        s->ibus_min_ua = -54680000; s->ibus_smax_ua = 54680000; s->ibus_max_ua = 54680000;
        s->power_min_uw = -4664892968LL; s->power_max_uw = 4664892968LL;
    }
}
int t3_sampler_get_snapshot(t3_meas_snapshot_t *out) { sample_snapshot(out); return 0; }
static int s_ble_off;
int t3_ble_scpi_get_link_info(t3_ble_link_info_t *o) { o->connected = !s_ble_off; o->mtu = 247U; o->notify_en = 1U; return 0; }
uint32_t t3_ble_scpi_get_rx_bytes(void) { return 1234U; }
uint32_t t3_ble_scpi_get_tx_bytes(void) { return 56789U; }

/* Steady load in INA226 steps: each column of the power graphs then spans one step up and down, stored like
 * the sampler does. 0 = the moving sample curves. */
static int32_t s_steady_v, s_steady_i, s_steady_n = 1;
static void steady_col(uint8_t ch, int32_t *mn, int32_t *mx)
{
    int32_t a[2], b[2];
    const float v = T3_MODEL_VBUS_LSB_V * 1e6f, i = T3_MODEL_IBUS_LSB_A * 1e6f;
    t3_graph_vi_to_steps((int32_t)((float)(s_steady_v - s_steady_n) * v), (int32_t)((float)(s_steady_i - s_steady_n) * i), a);
    t3_graph_vi_to_steps((int32_t)((float)(s_steady_v + s_steady_n) * v), (int32_t)((float)(s_steady_i + s_steady_n) * i), b);
    *mn = (ch < 2U) ? a[ch] * T3_MODEL_GRAPH_VI_DIV : t3_graph_steps_to_mw(a[0], a[1]);
    *mx = (ch < 2U) ? b[ch] * T3_MODEL_GRAPH_VI_DIV : t3_graph_steps_to_mw(b[0], b[1]);
}

void t3_sampler_query_graph(t3_graph_grp_t grp, uint32_t win_ms,
                            const uint8_t *ch_list, uint8_t num_ch,
                            graph_val_cache_t *c)
{
    if (!c || !c->pu16Min || !c->pu16Max || !c->pu8ValidMask) return;
    if (c->u8Held) return;
    uint16_t cols = c->u16Cols;
    if (num_ch > graphCASCADE_MAX_CH) num_ch = graphCASCADE_MAX_CH;
    c->u8NumCh        = num_ch;
    c->u32Win_ms      = win_ms;
    c->u8WinValidMask = 0U;
    memset(c->pu8ValidMask, 0, cols);
    for (uint8_t s = 0U; s < num_ch; s++) {
        uint8_t ch = ch_list ? ch_list[s] : s;
        c->au8ChMap[s] = ch;
        memset(&c->asChDesc[s], 0, sizeof(c->asChDesc[s]));
        c->asChDesc[s].eT1Type     = graphCH_I16;
        c->asChDesc[s].eEnvType    = graphCH_I16;
        c->asChDesc[s].u16EnvScale = 1U;
        if (grp == T3_GRAPH_GRP_PWR) {
            if (ch == 0U)      { c->asChDesc[s].eEnvType = graphCH_U16; }
            else if (ch == 1U) { c->asChDesc[s].eEnvType = graphCH_I16; }
            else               { c->asChDesc[s].eEnvType = graphCH_U16; c->asChDesc[s].u16EnvScale = 10U; }
        } else if (grp == T3_GRAPH_GRP_VIB) {
            c->asChDesc[s].eEnvType = graphCH_U16;
        } else if (grp == T3_GRAPH_GRP_MIC) {
            c->asChDesc[s].eEnvType = graphCH_U8;
        }
        int32_t wmin = 0, wmax = 0;
        int64_t wsum = 0;
        uint16_t scale = (c->asChDesc[s].u16EnvScale > 1U) ? c->asChDesc[s].u16EnvScale : 1U;
        for (uint16_t i = 0U; i < cols; i++) {
            double a = (double)i * 0.05;
            int32_t val = 0, spread = 0;
            if (grp == T3_GRAPH_GRP_PWR) {
                int32_t v = 20000 + (int32_t)(300.0 * sin(a));
                int32_t cur = 1500 + (int32_t)(900.0 * sin(a * 1.7));
                if (ch == 0U)      { val = v; spread = 25; }
                else if (ch == 1U) { val = cur; spread = 45; }
                else               { val = (int32_t)((int64_t)v * (int64_t)cur / 1000); spread = 600; }
            } else if (grp == T3_GRAPH_GRP_USB) {
                if (ch == 0U)      { val = 2380 + (int32_t)(40.0 * sin(a)); spread = 5; }
                else if (ch == 1U) { val = 2100 + (int32_t)(40.0 * cos(a)); spread = 5; }
                else               { val = 270 + (int32_t)(i / 20U); spread = 0; }
            } else if (grp == T3_GRAPH_GRP_VIB) {
                val = (ch == 0U) ? (20 + (int32_t)(10.0 * (1.0 + sin(a * 3.0))))
                                 : (60 + (int32_t)(40.0 * (1.0 + sin(a * 2.0))));
            } else {
                val = 40 + (int32_t)(25.0 * (1.0 + sin(a)));
                spread = 3;
            }
            int32_t mn = val - spread;
            int32_t mx = val + spread;
            if (grp == T3_GRAPH_GRP_PWR && s_steady_v) steady_col(ch, &mn, &mx);
            if (grp == T3_GRAPH_GRP_USB && ch == 2U && s_steady_v) mn = mx = 252 + (i * 7 / 5) % 3 - 1;
            if (c->asChDesc[s].eEnvType != graphCH_I16 && mn < 0) mn = 0;
            if (c->asChDesc[s].eEnvType != graphCH_I16 && mx < 0) mx = 0;
            size_t idx = (size_t)s * (size_t)cols + (size_t)i;
            if (c->asChDesc[s].eEnvType == graphCH_I16) {
                c->pu16Min[idx] = (uint16_t)(int16_t)(mn / (int32_t)scale);
                c->pu16Max[idx] = (uint16_t)(int16_t)(mx / (int32_t)scale);
            } else {
                c->pu16Min[idx] = (uint16_t)(mn / (int32_t)scale);
                c->pu16Max[idx] = (uint16_t)(mx / (int32_t)scale);
            }
            c->pu8ValidMask[i] |= (uint8_t)(1U << s);
            if (i == 0U || mn < wmin) wmin = mn;
            if (i == 0U || mx > wmax) wmax = mx;
            wsum += val;
        }
        c->ai32WinMin[s] = wmin;
        c->ai32WinAvg[s] = (int32_t)(wsum / (int64_t)cols);
        c->ai32WinMax[s] = wmax;
        c->u8WinValidMask |= (uint8_t)(1U << s);
    }
}
int t3_sampler_get_ripple_wave(uint16_t out[256], uint32_t *vpp, uint32_t *hz)
{
    for (int i = 0; i < 256; i++) out[i] = (uint16_t)(1650 + 24 * sin(i * 0.15));
    if (vpp) *vpp = 48000U;
    if (hz)  *hz = 1200U;
    return 0;
}

void t3_sampler_vib_get_info(t3_vib_state_t *o, uint64_t *up)
{
    memset(o, 0, sizeof(*o));
    o->enabled = 1U; o->active = s_red_badges; o->range_g = 4U; o->threshold_mg = 120U;
    o->last_rms_mg = 24U; o->last_peak_mg = 88U;
    if (up) *up = 0U;
}
void t3_sampler_mic_get_info(t3_mic_state_t *o)
{
    memset(o, 0, sizeof(*o));
    o->enabled = s_mic_en; o->seeded = s_mic_en; o->zone = 1U; o->last_dbrel = 62U; o->gain = 3U; o->dcc = 8U;
    o->fft_window = 1U; o->sample_rate = 48000U; o->fft_size = 512U;
    o->low_dbrel = 45; o->high_dbrel = 80; o->hyst_dbrel = 2; o->dwell_ms = 300U; o->transitions = 7U;
}
uint32_t t3_audio_peek_fft_seq(void) { return (uint32_t)(1000 - s_ticks); }
int t3_audio_peek_fft(t3_fft_result_t *o)
{
    memset(o, 0, sizeof(*o));
    o->seq = t3_audio_peek_fft_seq(); o->peak_hz_deci = 44000U; o->fft_size = 512U;
    o->sample_rate = 48000U; o->window = 1U; o->valid = 1U;
    for (int b = 0; b < (int)T3_FFT_BINS_DISPLAY; b++) {
        o->bins64[b] = (uint8_t)(20 + 60 * exp(-(b - 12) * (b - 12) / 30.0) + 8 * sin(b + o->seq * 0.5) + 8);
    }
    return 0;
}
void    t3_audio_set_spec_active(uint8_t a) { (void)a; }
uint8_t t3_audio_cap_get_state(void) { return s_red_badges ? (uint8_t)T3_AUD_STATE_REC : (uint8_t)T3_AUD_STATE_IDLE; }
void    t3_audio_diag_get_ring_stats(uint32_t *h, uint32_t *o) { *h = 3U; *o = 0U; }

int t3_sampler_att_get(t3_att_state_t *o)
{
    memset(o, 0, sizeof(*o));
    o->fx = 120.0f; o->fy = -200.0f; o->fz = 970.0f;
    o->pitch_d10 = -114; o->roll_d10 = 70; o->tilt_d10 = 134; o->g_mag_mg = 998U;
    o->flags = s_red_badges ? 0U : T3_ATT_F_VALID;
    return 0;
}
void t3_sampler_att_set_view(uint8_t a, uint16_t r) { (void)a; (void)r; }
int  t3_sampler_att_zero(void) { return 0; }
void t3_sampler_att_zero_clear(void) {}

int t3_sampler_popup_get_ui(t3_popup_state_t *o, uint32_t *seq, uint16_t *rem, uint16_t *vib)
{
    t3_popup_init(o);
    if (s_popup_text) (void)t3_popup_show(o, s_popup_text, (int32_t)s_popup_rem, 0, 0U);
    *seq = 1U; *rem = s_popup_rem; *vib = 0U;
    return 0;
}
int t3_sampler_adv_get_ui(t3_adv_state_t *o, uint32_t *seq)
{
    memset(o, 0, sizeof(*o));
    if (s_adv_text) (void)t3_adv_show(o, NULL, s_adv_text, 5000U, 1U, 0U);
    *seq = 1U;
    return 0;
}
int  t3_sampler_popup_ack(void)
{
    if (!s_popup_text) return 0;
    s_popup_text = NULL;
    s_acks++;
    return 1;
}
int  t3_sampler_adv_dismiss(void) { int was = (s_adv_text != NULL); s_adv_text = NULL; return was; }
int  t3_sampler_adv_show(const char *t, uint32_t d, uint8_t a) { (void)t; (void)d; (void)a; return 0; }

uint8_t t3_sampler_get_lock_mask(void) 
{
    return (uint8_t)(((s_red_badges || s_locked) ? T3_LOCK_REMOTE : 0U) | (s_local_lock ? T3_LOCK_LOCAL : 0U));
}
int t3_sampler_toggle_local_lock(void)
{
    if (!s_local_lock && t3_sampler_get_lock_mask() != T3_LOCK_NONE) return 0;
    s_local_lock = !s_local_lock;
    return s_local_lock ? 1 : 2;
}
uint8_t t3_sampler_diag_is_unlocked(void) { return s_red_badges; }
uint8_t t3_sampler_is_time_synced(void) { return 1U; }
void    t3_sampler_get_ui_diag(uint32_t *a, uint16_t *b) { *a = 0U; *b = 0U; }
uint8_t t3_sampler_ble_acl_is_enabled(void) { return 0U; }
void    t3_sampler_ble_acl_clear_local(void) {}
static t3_ble_pair_view_t s_pair;
static uint8_t s_pair_req;
void    t3_sampler_ble_pair_get_view(t3_ble_pair_view_t *o) { *o = s_pair; }
void    t3_sampler_ble_pair_request(uint8_t r) { s_pair_req = r; }
uint8_t t3_sampler_ble_radio_off(void) { return s_pair.radio_off; }
uint8_t t3_sampler_get_curr_reverse(void) { return 1U; }
uint8_t t3_sampler_get_curr_rev_mode(void) { return T3_I_REV_AUTO; }
uint8_t t3_sampler_get_board(void) { return T3_BOARD_UNKNOWN + 1U; }
void    t3_sampler_cycle_curr_reverse_local(void) {}
uint16_t t3_sampler_get_avg_count(void) { return 4U; }
int  t3_sampler_set_avg_count(uint16_t a, uint8_t s) { (void)a; (void)s; return 0; }
int  t3_sampler_set_rotation(int16_t d) { return t3_ui_set_rotation(d); }
int  t3_sampler_popup_get_status(uint8_t *active, uint16_t *rem, uint8_t *ack)
{
    if (active) *active = s_popup_text ? 1U : 0U;
    if (ack) *ack = 0U;
    if (rem) *rem = 0U;
    return 0;
}
void t3_sampler_zero_current(void) { s_zeroed++; }
void t3_sampler_zero_altitude(void) {}
void t3_sampler_reset_accumulators(void) {}
void t3_sampler_trigger_ripple(void) {}
static t3_ota_view_t s_ota_sim;
static int s_ota_reqs, s_ota_last_req;
void t3_sampler_ota_get_view(t3_ota_view_t *o) { *o = s_ota_sim; }
static uint8_t s_ota_diag_ok;
uint8_t t3_sampler_ota_diag_ok(void) { return s_ota_diag_ok; }
void t3_sampler_ota_request(uint8_t req) { s_ota_reqs++; s_ota_last_req = req; }
int  t3_sampler_lock_on_hold_3s(void) { s_unlocks++; s_locked = 0; return 2; }
void t3_sampler_lock_on_blocked_input(void) { s_blocked++; }
void t3_sampler_ui_cfg_changed(void) {}
void t3_sampler_log_event(uint8_t s, uint8_t r, const char *t, int32_t a, int32_t b) { (void)s; (void)r; (void)t; (void)a; (void)b; }
#define NOP_SET(name) int name(int32_t v, uint8_t s) { (void)v; (void)s; return 0; }
NOP_SET(t3_sampler_vib_set_range)
NOP_SET(t3_sampler_vib_set_threshold)
NOP_SET(t3_sampler_mic_set_gain)
NOP_SET(t3_sampler_mic_set_srate)
NOP_SET(t3_sampler_mic_set_dcc)
NOP_SET(t3_sampler_mic_set_fft_size)
NOP_SET(t3_sampler_mic_set_low)
NOP_SET(t3_sampler_mic_set_high)
NOP_SET(t3_sampler_mic_set_hyst)
NOP_SET(t3_sampler_mic_set_dwell)
int t3_sampler_vib_set_state(uint8_t v, uint8_t s) { (void)v; (void)s; return 0; }
int t3_sampler_mic_set_state(uint8_t v, uint8_t s) { (void)v; (void)s; return 0; }
int t3_sampler_mic_set_fft_window(uint8_t v, uint8_t s) { (void)v; (void)s; return 0; }

static const t3_sensor_inventory_t s_inv = { 1U, 0x2260U, 1U, 1U, 0U };
const t3_sensor_inventory_t *t3_bsp_get_inventory(void) { return &s_inv; }
static u8 s_backlight;
void t3_bsp_backlight_set(u8 p) { s_backlight = p; }
void t3_bsp_enter_uboot(void) { s_uboots++; }
void t3_bsp_motor_buzz_ex(u16 ms, u8 d, u8 f) { (void)ms; (void)d; (void)f; }
void t3_bsp_get_touch(s16 *x, s16 *y, u8 *p) 
{
    *x = (s16)(s_tx < 0 ? 0 : s_tx);
    *y = (s16)s_ty;
    *p = (s_tx >= 0) ? 1U : 0U;
}
u32  t3_bsp_scan_keys(void) { return s_keys; }

static uint8_t help_diag(void *c) { (void)c; return 1U; }

static void run_ui(int ticks)
{
    s_ticks = ticks;
    s_dly_count = 0;
    if (setjmp(s_stop) == 0) ui_task(NULL);
}

static void shot(const char *dir, uint8_t theme, const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s_%s.ppm", dir, t3_theme_name(theme), name);
    FILE *f = fopen(path, "wb");
    if (!f) {
        perror(path);
        exit(1);
    }
    fprintf(f, "P6\n%d %d\n255\n", DISP_W, DISP_H);
    for (int i = 0; i < DISP_W * DISP_H; i++) {
        u16 c = s_fb[i];
        fputc(((c >> 11) & 31) * 255 / 31, f);
        fputc(((c >> 5) & 63) * 255 / 63, f);
        fputc((c & 31) * 255 / 31, f);
    }
    fclose(f);
}

static const char *s_case = "pages";
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "[ui_render] %s:%d (%s): %s\n", __FILE__, __LINE__, \
                                          s_case, #c); exit(1); } } while (0)

/* Every HOME layout with and without unit letters: the outer 3 pixel columns of the V / A / W cards
 * stay empty and, on BIG and HERO, so does the gap beside the letter. */
static void check_home(const char *dir, uint8_t theme)
{
    static const char *const name[T3_HOME_COUNT] = { "HOME_MINMAX", "HOME_HERO", "HOME_BIG" };
    static const char *const kind[3] = { "", "_NEG", "_POS" };
    set_page(PAGE_HOME);
    for (uint8_t l = 0U; l < T3_HOME_COUNT; l++) {
        for (uint8_t u = 0U; u < 2U; u++) {
            (void)t3_ui_set_home_layout(l, 1U);
            (void)t3_ui_set_units(u, 1U);
            for (s_extreme = 0; s_extreme < 3; s_extreme++) {
                char nm[40];
                memset(s_fb, 0xA5, sizeof(s_fb));
                s_need_full_clear = 1;
                run_ui(20);
                snprintf(nm, sizeof(nm), "%s%s%s", name[l], u ? "" : "_NOUNITS", kind[s_extreme]);
                shot(dir, theme, nm);
                int gap = !u ? -1 : (l == T3_HOME_BIG) ? 199 : (l == T3_HOME_HERO) ? 161 : -1;
                int y1  = (l == T3_HOME_BIG) ? 217 : (l == T3_HOME_HERO) ? 138 : 116;
                for (int y = 24; y < y1; y++) {
                    const u16 *row = &s_fb[y * DISP_W];
                    for (int x = 1; x < 3; x++) CHECK(row[x] == row[0] && row[DISP_W - 1 - x] == row[0]);
                    CHECK(row[DISP_W - 1] == row[0] && (gap < 0 || row[gap] == row[0]));
                }
            }
            s_extreme = 0;
        }
    }
    /* Tapping HOME steps through all three */
    static const uint8_t order[4] = { T3_HOME_HERO, T3_HOME_MINMAX, T3_HOME_BIG, T3_HOME_HERO };
    (void)t3_ui_set_home_layout(T3_HOME_HERO, 1U);
    for (int i = 1; i < 4; i++) {
        handle_tap(120, 100);
        CHECK(s_home_layout == order[i] && s_page == PAGE_HOME);
    }
    /* CFG_DISP rows: theme (24..59), home layout (61..96), units (98..133), brightness (135..170),
     * display off time (172..209) */
    set_page(PAGE_CFG_DISP);
    handle_tap(120, 79);
    CHECK(s_home_layout == T3_HOME_MINMAX);
    handle_tap(120, 79);
    CHECK(s_home_layout == T3_HOME_BIG);
    handle_tap(120, 79);
    CHECK(s_home_layout == T3_HOME_HERO);
    handle_tap(120, 116);
    CHECK(s_units == 0U);
    handle_tap(120, 116);
    CHECK(s_units == 1U && s_home_layout == T3_HOME_HERO);
    CHECK(s_bright == 50U);
    for (int want = 40, i = 0; i < 6; i++, want -= (want > 10) ? 10 : 0) { /* [-] stops at 10 % */
        handle_tap(20, 152);
        run_ui(2);
        CHECK(s_bright == want && s_backlight == want);
    }
    for (int i = 0; i < 12; i++) handle_tap(215, 152);
    run_ui(2);
    CHECK(s_bright == 100U && s_backlight == 100U);
    (void)t3_ui_set_bright(T3_BRIGHT_DEFAULT, 1U);
    for (uint8_t i = 1U; i <= T3_SCR_OFF_COUNT; i++) {
        handle_tap(215, 190);
        CHECK(s_scr_off == i % T3_SCR_OFF_COUNT);
    }
    handle_tap(20, 190);
    CHECK(s_scr_off == T3_SCR_OFF_COUNT - 1U);
    handle_tap(215, 190);
    CHECK(s_scr_off == 0U && t3_scr_off_min(0U) == 0U);
    set_page(PAGE_HOME);
}

static uint8_t pair_tap(int16_t y)
{
    s_pair_req = T3_BLE_PAIR_REQ_NONE;
    handle_tap(120, y);
    return s_pair_req;
}

/* CFG_BLE rows: require pairing (24..69), pair new device (71..116), forget all (118..163), Bluetooth (165..210) */
static void check_cfg_ble(const char *dir, uint8_t theme)
{
    set_page(PAGE_SETTINGS);
    handle_tap(60, 195);
    CHECK(s_page == PAGE_DIAG);
    set_page(PAGE_SETTINGS);
    handle_tap(180, 195);
    CHECK(s_page == PAGE_CFG_BLE);

    /* OTA ARM: on and off with a tap, with DIAG:TOUCh:TAP only if that connection sent SYST:DIAG ON */
    set_page(PAGE_SETTINGS);
    CHECK(t3_ui_diag_tap(120, 165) == 0);
    run_ui(5);
    CHECK(!t3_ui_is_ota_armed(NULL));
    s_ota_diag_ok = 1U;
    CHECK(t3_ui_diag_tap(120, 165) == 0);
    run_ui(5);
    CHECK(t3_ui_is_ota_armed(NULL));
    s_ota_diag_ok = 0U;
    handle_tap(120, 165);
    CHECK(!t3_ui_is_ota_armed(NULL));
    handle_tap(120, 165);
    CHECK(t3_ui_is_ota_armed(NULL));
    handle_tap(120, 165);
    CHECK(!t3_ui_is_ota_armed(NULL));
    set_page(PAGE_CFG_BLE);

    memset(&s_pair, 0, sizeof(s_pair));
    CHECK(pair_tap(94) == T3_BLE_PAIR_REQ_NONE); /* nothing to open while pairing is not required */
    CHECK(pair_tap(47) == T3_BLE_PAIR_REQ_ON);
    s_pair = (t3_ble_pair_view_t){ .require = 1U, .connected = 1U, .window_s = 60U, .count = 2U };
    run_ui(20);
    shot(dir, theme, "CFG_BLE_OPEN");
    CHECK(pair_tap(94) == T3_BLE_PAIR_REQ_WINDOW);

    s_pair.window_s = 0U;
    s_pair.encrypted = 1U;
    s_pair.result = T3_BLE_PAIR_RES_PAIRED;
    run_ui(20);
    shot(dir, theme, "CFG_BLE_PAIRED");

    /* Switching off and forgetting take two taps on the same row */
    CHECK(pair_tap(47) == T3_BLE_PAIR_REQ_NONE);
    CHECK(pair_tap(141) == T3_BLE_PAIR_REQ_NONE);
    run_ui(20);
    shot(dir, theme, "CFG_BLE_FORGET");
    CHECK(pair_tap(47) == T3_BLE_PAIR_REQ_NONE);
    run_ui(20);
    shot(dir, theme, "CFG_BLE_OFF");
    CHECK(pair_tap(47) == T3_BLE_PAIR_REQ_OFF);
    CHECK(pair_tap(141) == T3_BLE_PAIR_REQ_NONE);
    CHECK(pair_tap(141) == T3_BLE_PAIR_REQ_FORGET);
    CHECK(pair_tap(188) == T3_BLE_PAIR_REQ_NONE);
    CHECK(pair_tap(188) == T3_BLE_PAIR_REQ_RADIO_OFF);
    s_pair.radio_off = 1U;
    s_pair.connected = s_pair.encrypted = 0U;
    run_ui(20);
    shot(dir, theme, "CFG_BLE_RADIO_OFF");
    CHECK(pair_tap(94) == T3_BLE_PAIR_REQ_NONE);
    CHECK(pair_tap(188) == T3_BLE_PAIR_REQ_RADIO_ON);
    s_pair.radio_off = 0U;

    /* DIAG:TOUCh:TAP reaches the page but changes nothing */
    for (int16_t y = 24; y < 212; y += 47) {
        s_pair_req = T3_BLE_PAIR_REQ_NONE;
        CHECK(t3_ui_diag_tap(120, y) == 0 && t3_ui_diag_tap(120, y) == 0);
        run_ui(5);
        CHECK(s_pair_req == T3_BLE_PAIR_REQ_NONE && s_ble_ask == BLE_ASK_NONE);
    }
    s_pair.require = 0U;
    CHECK(t3_ui_diag_tap(120, 47) == 0);
    run_ui(5);
    CHECK(s_pair_req == T3_BLE_PAIR_REQ_NONE && s_page == PAGE_CFG_BLE);

    s_pair.unsaved = T3_BLE_PAIR_UNSAVED_REQUIRE | T3_BLE_PAIR_UNSAVED_RADIO;
    run_ui(20);
    shot(dir, theme, "CFG_BLE_NOSAVE");
    memset(&s_pair, 0, sizeof(s_pair));
    set_page(PAGE_HOME);
}

static void ota_sim(uint8_t phase, uint8_t pct, uint8_t fail, const char *detail)
{
    memset(&s_ota_sim, 0, sizeof(s_ota_sim));
    s_ota_sim.phase = phase; s_ota_sim.pct = pct; s_ota_sim.fail = fail;
    s_ota_sim.total_b = 648770U; s_ota_sim.done_b = (phase == T3_OTA_PH_UPLOAD) ? 6487U * pct : 648770U;
    snprintf(s_ota_sim.detail, sizeof(s_ota_sim.detail), "%s", detail);
}
static void ev_ota_ready(void) { ota_sim(T3_OTA_PH_READY, 100U, 0U, ""); }
static void ev_ota_gone(void)  { memset(&s_ota_sim, 0, sizeof(s_ota_sim)); }

#if !T3_MODEL_HAS_TOUCH
static void press(u32 keys, int ms)
{
    s_draws = s_draw_px = 0; /* unused here, and would overflow in the long waits */
    s_keys = keys; run_ui(ms / 10);
    s_keys = 0U;   run_ui(10);
}
#define CLICK(k) press((k), 200)
#define HOLD(k)  press((k), 800)
#define FN T3_KEY_FN
#define BR T3_KEY_BR

static void go_home(void)
{
    set_page(PAGE_HOME);
    memset(s_nav_pos, 0, sizeof(s_nav_pos));
    s_spec_mode = 0U;
}

/* Every page and setting must be reachable with the two keys alone */
static void check_keys(const char *dir, uint8_t theme)
{
    s_tick_ms = 10U;
    go_home();

    /* Function steps through the pages and back to HOME; SPECTRUM has two views */
    static const ui_page_t ring[] = {
        PAGE_GRAPH_VI, PAGE_GRAPH_VP, PAGE_GRAPH_IP, PAGE_GRAPH_USB, PAGE_GRAPH_RIPP, PAGE_GRAPH_VIB,
        PAGE_ATT, PAGE_GRAPH_MIC, PAGE_SPEC, PAGE_SPEC, PAGE_BARO, PAGE_ABOUT, PAGE_HOME
    };
    for (size_t i = 0U; i < sizeof(ring) / sizeof(ring[0]); i++) {
        CLICK(FN);
        CHECK(s_page == ring[i]);
        CHECK(s_spec_mode == ((i == 9U) ? 1U : 0U));
    }

    /* Brightness steps the same way back */
    for (size_t i = sizeof(ring) / sizeof(ring[0]) - 1U; i-- > 0U; ) {
        CLICK(BR);
        CHECK(s_page == ring[i]);
        CHECK(s_spec_mode == ((i == 9U) ? 1U : 0U));
    }
    CLICK(BR); CHECK(s_page == PAGE_HOME && s_backlight == T3_BRIGHT_DEFAULT);

    /* A hold acts while the key is still down, and only once. Short contact dropouts change nothing. */
    s_keys = FN; run_ui(50); CHECK(s_page == PAGE_HOME);
    s_keys = 0U; run_ui(2);
    s_keys = FN; run_ui(20); CHECK(s_page == PAGE_MENU);
    run_ui(120);             CHECK(s_page == PAGE_MENU && s_nav_pos[PAGE_MENU] == 0U);
    s_keys = 0U; run_ui(10); CHECK(s_page == PAGE_MENU && s_nav_pos[PAGE_MENU] == 0U);

    /* MENU: every tile, backwards and around; the frame is on screen and the old one is gone */
    static const ui_page_t tiles[6] = {
        PAGE_GRAPHS, PAGE_VIBMENU, PAGE_GRAPH_MIC, PAGE_SPEC, PAGE_BARO, PAGE_SETTINGS
    };
    const u16 sel = rgb565(240, 246, 255);
    for (int i = 0; i < 6; i++) {
        const nav_item_t *it = &k_nav_2x3[i];
        CHECK(s_nav_pos[PAGE_MENU] == i);
        for (int j = 0; j < 6; j++) {
            const nav_item_t *o = &k_nav_2x3[j];
            CHECK((s_fb[(o->y + 30) * DISP_W + o->x + 1] == sel) == (j == i));
        }
        if (i == 1) shot(dir, theme, "KEYS_MENU");
        HOLD(FN);
        CHECK(s_page == tiles[i]);
        set_page(PAGE_MENU);
        run_ui(10);
        CHECK(s_fb[(it->y + 30) * DISP_W + it->x + 1] == sel);
        CLICK(FN);
    }
    CHECK(s_nav_pos[PAGE_MENU] == 0U);
    CLICK(BR); CHECK(s_nav_pos[PAGE_MENU] == 5U);
    HOLD(FN);  CHECK(s_page == PAGE_SETTINGS);
    HOLD(BR);  CHECK(s_page == PAGE_MENU);
    HOLD(BR);  CHECK(s_page == PAGE_HOME);

    /* GRAPHS: the last tile steps the time window */
    go_home();
    HOLD(FN); HOLD(FN); CHECK(s_page == PAGE_GRAPHS);
    uint8_t tw = s_twin_idx;
    CLICK(BR); HOLD(FN);
    CHECK(s_page == PAGE_GRAPHS && s_twin_idx == (tw + 1U) % T3_TWIN_COUNT);
    shot(dir, theme, "KEYS_GRAPHS");
    s_twin_idx = tw;

    /* A graph: hold pauses, clicks move the cursor, hold goes on */
    CLICK(FN); HOLD(FN); CHECK(s_page == PAGE_GRAPH_VI && !s_graph_hold);
    HOLD(FN); CHECK(s_graph_hold);
    uint16_t cur = s_graph_cursor_col;
    CLICK(FN); CLICK(FN); CLICK(BR); CHECK(s_graph_cursor_col == cur + 4U);
    shot(dir, theme, "KEYS_PAUSE");
    HOLD(FN); CHECK(s_page == PAGE_GRAPH_VI && !s_graph_hold);

    /* SETTINGS > DISPLAY: edit the theme, leave the edit, change the units */
    go_home();
    HOLD(FN); CLICK(BR); HOLD(FN); CLICK(FN); HOLD(FN);
    CHECK(s_page == PAGE_CFG_DISP);
    HOLD(FN); CHECK(s_nav_edit);
    shot(dir, theme, "KEYS_EDIT");
    CLICK(FN); CHECK(s_theme == (theme + 1U) % T3_THEME_COUNT && s_nav_edit);
    CLICK(BR); CHECK(s_theme == theme && s_nav_edit);
    HOLD(FN); CHECK(!s_nav_edit && s_page == PAGE_CFG_DISP);
    CLICK(FN); CLICK(FN); CHECK(s_nav_pos[PAGE_CFG_DISP] == 2U);
    HOLD(FN); CHECK(s_units == 0U);
    HOLD(FN); CHECK(s_units == 1U);
    HOLD(BR); CHECK(s_page == PAGE_SETTINGS);
    shot(dir, theme, "KEYS_SETTINGS");
    CLICK(BR); CLICK(BR); CLICK(BR); HOLD(FN); CHECK(s_page == PAGE_DIAG);
    HOLD(FN); CHECK(s_page == PAGE_SETTINGS);

    /* The remaining pages: HELP and its topics, sound and vibration settings */
    set_page(PAGE_ABOUT); HOLD(FN); CHECK(s_page == PAGE_HELP);
    CLICK(FN); HOLD(FN); CHECK(s_page == PAGE_HELP_TOPIC && s_help_topic_idx == 1U);
    CLICK(FN); CHECK(s_page == PAGE_HELP_TOPIC);
    HOLD(BR); CHECK(s_page == PAGE_HELP);
    HOLD(BR); CHECK(s_page == PAGE_ABOUT);
    set_page(PAGE_GRAPH_MIC); HOLD(FN); CHECK(s_page == PAGE_CFG_MIC);
    HOLD(BR); CHECK(s_page == PAGE_GRAPH_MIC);
    set_page(PAGE_SPEC); HOLD(FN); CHECK(s_page == PAGE_CFG_AUD);
    HOLD(BR); CHECK(s_page == PAGE_SPEC);
    go_home();
    HOLD(FN); CLICK(FN); HOLD(FN); CLICK(FN); HOLD(FN); CHECK(s_page == PAGE_CFG_VIB);
    HOLD(BR); CHECK(s_page == PAGE_VIBMENU);

    /* A hold of Brightness too short for the lock does nothing */
    go_home();
    HOLD(BR); CHECK(s_backlight == T3_BRIGHT_DEFAULT && s_page == PAGE_HOME && !s_local_lock);

    /* BRIGHTNESS stops at both ends */
    set_page(PAGE_CFG_DISP);
    CLICK(BR); CLICK(BR); CHECK(s_nav_pos[PAGE_CFG_DISP] == 3U);
    HOLD(FN); CHECK(s_nav_edit);
    for (int i = 1; i <= 6; i++) { CLICK(BR); CHECK(s_backlight == ((i < 4) ? 50 - 10 * i : 10)); }
    shot(dir, theme, "KEYS_BRIGHT");
    for (int i = 1; i <= 11; i++) { CLICK(FN); CHECK(s_backlight == ((i < 9) ? 10 + 10 * i : 100)); }
    for (int i = 0; i < 5; i++) CLICK(BR);
    CHECK(s_backlight == 50U);
    HOLD(FN); CHECK(!s_nav_edit);

    /* SCREEN OFF AFTER: set it to 1 minute with the keys; any press or a popup wakes, and does nothing else */
    go_home();
    press(0U, 200000); CHECK(s_backlight == T3_BRIGHT_DEFAULT); /* NEVER */
    s_nav_pos[PAGE_CFG_DISP] = 0U;
    set_page(PAGE_CFG_DISP);
    CLICK(BR); CHECK(s_nav_pos[PAGE_CFG_DISP] == 4U);
    HOLD(FN); CLICK(FN); CLICK(FN); CLICK(BR); HOLD(FN); CHECK(s_scr_off == 1U);
    shot(dir, theme, "KEYS_DISP_OFF");
    go_home();
    CLICK(FN); press(0U, 58000); CHECK(s_backlight == T3_BRIGHT_DEFAULT && s_page == PAGE_GRAPH_VI);
    CLICK(FN); press(0U, 58000); CHECK(s_backlight == T3_BRIGHT_DEFAULT && s_page == PAGE_GRAPH_VP);
    press(0U, 3000);   CHECK(s_backlight == 0U);
    press(0U, 100000); CHECK(s_backlight == 0U);
    s_bright = 70U;
    press(FN, 2500); CHECK(s_backlight == 70U && s_page == PAGE_GRAPH_VP && !s_zdlg.active);
    s_bright = T3_BRIGHT_DEFAULT;
    go_home();
    press(0U, 61000); CHECK(s_backlight == 0U);
    press(FN | BR, 3200); CHECK(s_uboots == 1 && s_backlight == T3_BRIGHT_DEFAULT); /* both keys always work */
    s_uboots = 0;
    press(0U, 61000); CHECK(s_backlight == 0U);
    press(BR, 2500); CHECK(s_backlight == T3_BRIGHT_DEFAULT && !s_local_lock);
    press(0U, 61000); CHECK(s_backlight == 0U);
    s_popup_text = "HELLO"; run_ui(5); CHECK(s_backlight == T3_BRIGHT_DEFAULT);
    press(0U, 70000); CHECK(s_backlight == T3_BRIGHT_DEFAULT);
    press(BR, 2500); CHECK(s_popup_text == NULL && s_page == PAGE_HOME && !s_local_lock);
    CLICK(FN); CHECK(s_page == PAGE_GRAPH_VI);
    s_scr_off = 0U;

    /* 2 s of Brightness lock and unlock the keys, with a bar from 1 s on */
    go_home();
    s_keys = BR; run_ui(90); CHECK(!s_lock_was_vis);
    run_ui(60);  CHECK(s_lock_was_vis && !s_local_lock);
    shot(dir, theme, "KEYS_LOCK_HOLD");
    s_keys = 0U; run_ui(20); CHECK(!s_lock_was_vis && !s_local_lock);
    press(BR, 5000); CHECK(s_local_lock && !s_lock_was_vis && s_page == PAGE_HOME && s_backlight == T3_BRIGHT_DEFAULT);
    CLICK(FN); HOLD(FN); CLICK(BR); press(FN, 3500);
    CHECK(s_local_lock && s_page == PAGE_HOME && s_backlight == T3_BRIGHT_DEFAULT && !s_zdlg.active);
    s_blocked = 0;
    press(BR, 2200); CHECK(!s_local_lock && s_blocked == 0);
    /* In a menu the hold goes back first */
    set_page(PAGE_SETTINGS); HOLD(BR); CHECK(s_page == PAGE_MENU && !s_local_lock);
    press(BR, 2200); CHECK(s_page == PAGE_HOME && s_local_lock);
    press(BR, 2200); CHECK(!s_local_lock);

    /* 2 s of Function on HOME ask to zero the current, and only there */
    s_zeroed = 0;
    press(FN, 1800); CHECK(s_page == PAGE_MENU && !s_zdlg.active);
    press(FN, 2500); CHECK(s_page == PAGE_GRAPHS && !s_zdlg.active);
    go_home();
    press(FN, 5000); CHECK(s_page == PAGE_HOME && s_zdlg.active && s_zeroed == 0);
    press(BR, 2500); CHECK(!s_zdlg.active && s_zeroed == 0 && !s_local_lock);
    press(FN, 2500); CHECK(s_zdlg.active);
    press(FN, 1500); CHECK(!s_zdlg.active && s_zeroed == 1 && s_page == PAGE_HOME);

    /* Lock from the host: keys only blink the padlock, 3 s of Function unlock */
    go_home();
    s_locked = 1;
    CLICK(FN); HOLD(BR); CHECK(s_page == PAGE_HOME && s_backlight == T3_BRIGHT_DEFAULT && s_locked);
    press(FN, 2800); CHECK(s_locked);
    press(FN, 3200); CHECK(!s_locked && s_page == PAGE_HOME);

    /* Both keys restart into the bootloader after 3 s, not before, also while locked; then nothing else */
    s_locked = 1;
    press(FN | BR, 2800); CHECK(s_uboots == 0 && s_page == PAGE_HOME);
    s_keys = FN; run_ui(5);
    press(FN | BR, 3200); CHECK(s_uboots == 1 && s_page == PAGE_HOME);
    s_uboots = 0;
    s_locked = 0;
    s_tick_ms = 0U;
    go_home();
}

/* BLE page, OTA ARM and the firmware update screen, worked with the two keys */
static void check_keys_ble(const char *dir, uint8_t theme)
{
    s_tick_ms = 10U;
    go_home();
    memset(&s_pair, 0, sizeof(s_pair));
    s_pair_req = T3_BLE_PAIR_REQ_NONE;
    set_page(PAGE_SETTINGS);
    CLICK(BR); HOLD(FN); CHECK(s_page == PAGE_CFG_BLE);
    HOLD(FN); CHECK(s_pair_req == T3_BLE_PAIR_REQ_ON);
    s_pair = (t3_ble_pair_view_t){ .require = 1U, .count = 1U };
    shot(dir, theme, "KEYS_BLE");
    CLICK(FN); HOLD(FN); CHECK(s_pair_req == T3_BLE_PAIR_REQ_WINDOW);
    CLICK(FN); HOLD(FN); CHECK(s_pair_req == T3_BLE_PAIR_REQ_WINDOW && s_ble_ask == BLE_ASK_FORGET);
    shot(dir, theme, "KEYS_BLE_FORGET");
    HOLD(FN); CHECK(s_pair_req == T3_BLE_PAIR_REQ_FORGET);
    CLICK(FN); HOLD(FN); HOLD(FN); CHECK(s_pair_req == T3_BLE_PAIR_REQ_RADIO_OFF);
    s_pair_req = T3_BLE_PAIR_REQ_NONE;
    for (int i = 0; i < 4; i++) { CHECK(t3_ui_diag_key(FN) == 0); run_ui(5); }
    CHECK(s_pair_req == T3_BLE_PAIR_REQ_NONE);
    HOLD(BR); CHECK(s_page == PAGE_SETTINGS);
    memset(&s_pair, 0, sizeof(s_pair));

    /* OTA ARM: on and off with the key */
    s_nav_pos[PAGE_SETTINGS] = 6U;
    CHECK(!t3_ui_is_ota_armed(NULL));
    HOLD(FN); CHECK(t3_ui_is_ota_armed(NULL));
    HOLD(FN); CHECK(!t3_ui_is_ota_armed(NULL));

    /* Update screen: Function = right button, Brightness = CANCEL */
    s_ota_reqs = s_ota_last_req = 0;
    ota_sim(T3_OTA_PH_UPLOAD, 40U, 0U, ""); run_ui(10);
    CLICK(FN); HOLD(FN); press(FN, 2500); CLICK(BR);
    CHECK(s_ota_reqs == 0 && s_page == PAGE_SETTINGS && !s_zdlg.active);
    press(BR, 3000); CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_CANCEL && !s_local_lock);
    s_ota_reqs = 0;
    ota_sim(T3_OTA_PH_UPLOADED, 100U, 0U, ""); run_ui(10);
    shot(dir, theme, "KEYS_OTA_UPLOADED");
    CLICK(FN); CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_VERIFY);
    s_ota_reqs = 0;
    s_keys = FN; run_ui(20);
    ev_ota_ready(); run_ui(300); s_keys = 0U; run_ui(10);
    CHECK(s_ota_reqs == 0); /* INSTALL appeared under the key */
    shot(dir, theme, "KEYS_OTA_READY");
    CLICK(FN); HOLD(FN); CHECK(s_ota_reqs == 0);
    CHECK(t3_ui_diag_key(FN) == 0); run_ui(5); CHECK(s_ota_reqs == 0);
    press(BR, 700); CHECK(s_ota_reqs == 0);
    press(FN, 1300); CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_INSTALL);
    s_ota_reqs = 0;
    s_local_lock = 1U; run_ui(10);
    shot(dir, theme, "KEYS_OTA_LOCKED");
    press(FN, 1500); CHECK(s_ota_reqs == 0 && s_local_lock);
    press(BR, 2300); CHECK(s_ota_reqs == 0 && !s_local_lock);
    press(FN, 1300); CHECK(s_ota_reqs == 1);
    s_ota_reqs = 0;
    press(FN | BR, 3200); CHECK(s_uboots == 1 && s_ota_reqs == 0);
    s_uboots = 0;
    /* A key held since before the screen appeared does nothing on it, or on the page after it */
    ev_ota_gone(); run_ui(10);
    s_keys = BR; run_ui(10); ev_ota_ready(); run_ui(300);
    CHECK(s_ota_reqs == 0 && !s_local_lock);
    ev_ota_gone(); run_ui(100); s_keys = 0U; run_ui(10);
    CHECK(s_page == PAGE_SETTINGS && !s_local_lock);
    s_tick_ms = 0U;
    go_home();
}

/* ZERO CURRENT? dialog, opened from SETTINGS. The hold that opens it must not confirm it. */
static void check_zero_dialog(const char *dir, uint8_t theme)
{
    s_zeroed  = 0;
    s_tick_ms = 10U;
    go_home();
    set_page(PAGE_SETTINGS);
    s_nav_pos[PAGE_SETTINGS] = 3U;
    press(FN, 2500);
    CHECK(s_zdlg.active && s_zdlg.shown && s_zdlg_fill == 0U && s_zeroed == 0);
    shot(dir, theme, "ZERO_IDLE");
    s_keys = FN; run_ui(61);
    CHECK(s_zdlg.active && s_zdlg_fill > 45U && s_zdlg_fill < 70U && s_zeroed == 0);
    shot(dir, theme, "ZERO_HOLD");
    s_keys = 0U; run_ui(20);
    CHECK(s_zdlg.active && s_zdlg_fill == 0U && s_zeroed == 0);
    CLICK(BR); CHECK(!s_zdlg.active && s_zeroed == 0 && s_page == PAGE_SETTINGS);
    HOLD(FN);  CHECK(s_zdlg.active);
    press(FN, 1500);
    CHECK(!s_zdlg.active && s_zeroed == 1 && s_page == PAGE_SETTINGS);
    s_tick_ms = 0U;
    go_home();
}
#else
/* ZERO CURRENT? dialog, worked with the right key: open, hold, let go early, hold to the end */
static void check_zero_dialog(const char *dir, uint8_t theme)
{
    static u16 home[DISP_W * DISP_H];
    set_page(PAGE_HOME);
    (void)t3_ui_set_home_layout(T3_HOME_HERO, 1U);
    s_need_full_clear = 1;
    run_ui(20);
    memcpy(home, s_fb, sizeof(home));
    s_zeroed  = 0;
    s_tick_ms = 10U;
    s_keys = 1U; run_ui(3);
    s_keys = 0U; run_ui(20);
    CHECK(s_zdlg.active && s_zdlg.shown && s_zdlg_fill == 0U);
    shot(dir, theme, "ZERO_IDLE");
    s_keys = 1U; run_ui(61);
    CHECK(s_zdlg.active && s_zdlg_fill > 45U && s_zdlg_fill < 70U && s_zeroed == 0);
    shot(dir, theme, "ZERO_HOLD");
    s_keys = 0U; run_ui(20);
    CHECK(s_zdlg.active && s_zdlg_fill == 0U && s_zeroed == 0);
    s_keys = 1U; run_ui(120);
    CHECK(!s_zdlg.active && s_zeroed == 1);
    s_keys = 0U; run_ui(20);
    s_tick_ms = 0U;
    s_need_full_clear = 1;
    run_ui(20);
    CHECK(s_zeroed == 1 && memcmp(home, s_fb, sizeof(home)) == 0);
}

#endif /* T3_MODEL_HAS_TOUCH */

/* Top-bar red padlock: steady red + inverted white-on-red blink contrast across all 7 themes */
static void check_lock_padlock(const char *dir, uint8_t theme)
{
    const u16 k_steady_red = rgb565_fixed(235, 32, 32);
    const u16 k_flash_bg   = rgb565_fixed(200, 20, 20);
    const u16 k_flash_fg   = rgb565_fixed(255, 255, 255);
    const u16 k_bar_bg     = rgb565(12, 24, 42);
    const int bx = LOCK_ICO_X + 3;

    set_page(PAGE_HOME);
    (void)t3_ui_set_home_layout(T3_HOME_HERO, 1U);
    s_red_badges = 1U;
    s_lock_blinking = 0U;
    s_lock_flash = 0U;
    s_need_full_clear = 1;
    run_ui(20);
    shot(dir, theme, "LOCK_STEADY");
    CHECK(s_fb[12 * DISP_W + (bx + 1)] == k_steady_red);
    CHECK(s_fb[12 * DISP_W + (bx + 5)] == k_bar_bg); /* keyhole */

    /* Blocked input triggers inverted white-on-red blink (must stay crisp on LIGHT & BLACK) */
    s_tick_ms = 10U;
    on_blocked_input();
    run_ui(2);
    CHECK(s_lock_flash == 1U);
    shot(dir, theme, "LOCK_BLINK");
    CHECK(s_fb[LOCK_ICO_Y * DISP_W + LOCK_ICO_X] == k_flash_bg);
    CHECK(s_fb[12 * DISP_W + (bx + 5)] == k_flash_bg); /* keyhole */
    CHECK(s_fb[12 * DISP_W + (bx + 1)] == k_flash_fg);
    CHECK(s_fb[15 * DISP_W + (bx + 9)] == k_flash_fg);

    /* Advance past LOCK_BLINK_MS into un-inverted blink phase, then past all blink steps */
    run_ui(16);
    CHECK(s_lock_flash == 0U);
    CHECK(s_fb[12 * DISP_W + (bx + 1)] == k_steady_red);
    run_ui(90);
    CHECK(s_lock_blinking == 0U && s_lock_flash == 0U);
    s_tick_ms = 0U;
    s_red_badges = 0U;
}

/* Periodic safety_refresh (heal_begin / heal_gaps at T3_UI_CACHE_SAFETY_TICKS) heals gap noise */
static u16 s_heal_ref_fb[DISP_W * DISP_H];
static int s_heal_stage;

static void safety_heal_dly_cb(void)
{
    if (s_dly_count == 10) {
        memcpy(s_heal_ref_fb, s_fb, sizeof(s_heal_ref_fb));
        /* Inject 0xA5A5 sentinel noise into unpainted margins and inter-tile gaps */
        for (int y = 22; y <= 23; y++) {
            for (int x = 0; x < DISP_W; x++) s_fb[y * DISP_W + x] = 0xA5A5U;
        }
        for (int y = 214; y <= 217; y++) {
            for (int x = 0; x < DISP_W; x++) s_fb[y * DISP_W + x] = 0xA5A5U;
        }
        for (int y = 26; y < 210; y++) {
            s_fb[y * DISP_W + 119] = 0xA5A5U;
        }
        s_heal_stage = 1;
    } else if (s_dly_count == (int)T3_UI_CACHE_SAFETY_TICKS - 1) {
        /* Normal cached ticks before safety_refresh must not clear margins (no blink) */
        CHECK(s_fb[22 * DISP_W + 10] == 0xA5A5U);
        s_heal_stage = 2;
    } else if (s_dly_count == (int)T3_UI_CACHE_SAFETY_TICKS + 1) {
        /* Crossing tick == T3_UI_CACHE_SAFETY_TICKS runs heal_begin()/heal_gaps() */
        CHECK(s_heal == NULL);
        CHECK(memcmp(s_fb, s_heal_ref_fb, sizeof(s_fb)) == 0);
        s_heal_stage = 3;
    }
}

static void check_safety_heal(void)
{
    static const ui_page_t k_pages[5] = { PAGE_MENU, PAGE_SETTINGS, PAGE_HELP, PAGE_CFG_DISP, PAGE_CFG_BLE };

    for (size_t pi = 0U; pi < 5U; pi++) {
        set_page(k_pages[pi]);
#if !T3_MODEL_HAS_TOUCH
        s_nav_pos[PAGE_SETTINGS] = 2U; /* keep the frame off the margin that is checked */
#endif
        s_heal_stage = 0;
        s_on_dly = safety_heal_dly_cb;
        run_ui((int)T3_UI_CACHE_SAFETY_TICKS + 2);
        s_on_dly = NULL;
        CHECK(s_heal_stage == 3);
    }
    set_page(PAGE_HOME);
}

static int count_px(u16 c)
{
    int n = 0;
    for (int y = 40; y < 165; y++) for (int x = 0; x < DISP_W; x++) n += (s_fb[y * DISP_W + x] == c);
    return n;
}
/* A steady reading must stay a thin line and not fill the plot, however large the noise */
static void check_steady_graphs(const char *dir, uint8_t theme)
{
    static const struct { ui_page_t page; const char *name; } pg[4] = {
        { PAGE_GRAPH_VI, "STEADY_VI" }, { PAGE_GRAPH_VP, "STEADY_VP" }, { PAGE_GRAPH_IP, "STEADY_IP" },
        { PAGE_GRAPH_USB, "STEADY_NTC" }
    };
    const u16 col[4] = { rgb565(255, 190, 48), rgb565(46, 232, 255), rgb565(56, 240, 120), rgb565(255, 128, 56) };
    static const uint8_t shown[4] = { 3U, 5U, 6U, 8U }; /* V, I, P, temperature */
    for (int noise = 1; noise <= 60; noise += 59) {
        s_steady_n = noise;
        s_steady_v = (int32_t)(20.0f / T3_MODEL_VBUS_LSB_V);
        s_steady_i = (int32_t)(1.0f / T3_MODEL_IBUS_LSB_A);
        for (int k = 0; k < 4; k++) {
            char name[24];
            snprintf(name, sizeof(name), "%s%s", pg[k].name, (noise > 1) ? "_NOISY" : "");
            set_page(pg[k].page);
            s_need_full_clear = 1;
            run_ui(20);
            shot(dir, theme, name);
            for (int c = 0; c < 4; c++) {
                const int px = count_px(col[c]);
                CHECK((shown[k] & (1U << c)) ? (px > DISP_W / 3 && px <= 6 * DISP_W) : (px == 0));
            }
        }
    }
    s_steady_v = s_steady_i = 0;
    s_steady_n = 1;
    set_page(PAGE_HOME);
}

#if T3_MODEL_HAS_TOUCH
/* --- Scripted input: the whole UI task runs on simulated time --- */

typedef struct { uint32_t ms; int x, y; uint32_t keys; } step_t; /* hold this input for ms */
enum { UP = -1, KR = 1, KL = 2 };
static const step_t *s_step;
static uint32_t      s_step_end;
static uint32_t      s_event_at;
static void        (*s_event)(void);

static void step_apply(void)
{
    s_tx = s_step->x; s_ty = s_step->y; s_keys = s_step->keys;
    s_step_end = s_now_ms + s_step->ms;
}
static void play_script(void)
{
    if (s_event && (int32_t)(s_now_ms - s_event_at) >= 0) {
        void (*ev)(void) = s_event;
        s_event = NULL;
        ev();
    }
    while (s_step->ms && (int32_t)(s_now_ms - s_step_end) >= 0) {
        s_step++;
        if (s_step->ms) step_apply();
        else s_ticks = 1; /* end */
    }
}
static u16 s_clean[DISP_W * DISP_H];
/* Play steps on a page. The first step is preceded by a settled, clean page. */
static void play(const char *name, ui_page_t page, const step_t *steps, uint32_t event_after, void (*event)(void))
{
    static const step_t idle[] = { { 600U, UP, 0, 0U }, { 0U, 0, 0, 0U } };
    s_case = name;
    s_popup_text = s_adv_text = NULL;
    s_locked = 0;
    s_script = play_script;
    (void)t3_zdlg_cancel(&s_zdlg);
    set_page(page);
    s_event = NULL;
    s_step = idle; step_apply(); run_ui(1000000);
    memcpy(s_clean, s_fb, sizeof(s_fb));
    s_zeroed = s_uboots = s_acks = s_blocked = s_unlocks = 0;
    s_step = steps; step_apply();
    s_event_at = s_now_ms + event_after; s_event = event;
    run_ui(1000000);
}
static void play_end(void)
{
    s_case = "pages";
    s_script = NULL;
    s_event = NULL;
    s_draw_ms = 0U;
    s_tx = -1;
    s_keys = 0U;
    s_popup_text = s_adv_text = NULL;
    s_locked = 0;
}
static int clean(void) { return memcmp(s_clean, s_fb, sizeof(s_fb)) == 0; }
static uint8_t s_install_lit;
static void ev_popup(void) { s_popup_text = "OPERATOR|STEP"; }
static void ev_lock(void)  { s_locked = 1; }
static void ev_adv(void)   { s_adv_text = "ADVISORY|TEXT"; }

static void ev_lit(void)   { s_install_lit = s_ota_painted_once && s_backlight > 0U; }
static void ev_install(void)
{
    CHECK(s_backlight == 0U);
    s_ota_committing_ui = 1U;
    s_event    = ev_lit; /* the first frame: nothing may run after it on the meter */
    s_event_at = s_now_ms + 1U;
}

/* Finger positions */
#define ZTAP  200, 228   /* HOME footer ZERO */
#define ZBTN  170, 156   /* dialog ZERO */
#define OPEN_T { 80U, ZTAP, 0U }, { 300U, UP, 0, 0U }
#define TAIL   { 600U, UP, 0, 0U }, { 0U, 0, 0, 0U }
#define PLAY(name, page, after, ev, ...) \
    do { const step_t st[] = { __VA_ARGS__, TAIL }; play(name, page, st, after, ev); } while (0)

/* Touch and keys with a fast and a slow LCD: timing must not depend on drawing */
static void check_input(void)
{
    static const uint32_t draw_ms[] = { 0U, 5U };
    for (size_t i = 0; i < sizeof(draw_ms) / sizeof(draw_ms[0]); i++) {
        s_draw_ms = draw_ms[i];
        PLAY("tap only opens the zero dialog", PAGE_HOME, 0U, NULL, OPEN_T);
        CHECK(s_zdlg.active && s_zeroed == 0);
        PLAY("released early", PAGE_HOME, 0U, NULL, OPEN_T, { 700U, ZBTN, 0U });
        CHECK(s_zdlg.active && s_zeroed == 0);
        PLAY("held", PAGE_HOME, 0U, NULL, OPEN_T, { 1400U, ZBTN, 0U });
        CHECK(!s_zdlg.active && s_zeroed == 1 && s_page == PAGE_HOME);
        PLAY("popup takes the tap", PAGE_HOME, 0U, ev_popup, { 200U, UP, 0, 0U }, { 80U, ZTAP, 0U });
        CHECK(s_acks == 1 && !s_zdlg.active && clean());
        PLAY("locked: taps are blocked", PAGE_HOME, 0U, ev_lock, { 100U, UP, 0, 0U }, { 80U, ZTAP, 0U });
        CHECK(s_blocked == 1 && !s_zdlg.active);
        PLAY("a tap on an advisory only closes it", PAGE_HOME, 0U, ev_adv, { 200U, UP, 0, 0U }, { 80U, ZTAP, 0U });
        CHECK(!s_adv_text && !s_zdlg.active && s_page == PAGE_HOME);
        PLAY("3 s touch unlocks", PAGE_HOME, 0U, ev_lock, { 100U, UP, 0, 0U }, { 3400U, ZTAP, 0U });
        CHECK(s_unlocks == 1 && !s_zdlg.active);
        PLAY("both keys", PAGE_HOME, 0U, NULL, { 80U, UP, 0, KL | KR });
        CHECK(s_uboots == 1);

        /* Display off after 1 minute, at 30 % brightness */
        PLAY("never", PAGE_HOME, 0U, NULL, { 2000000U, UP, 0, 0U });
        CHECK(s_backlight == 50U);
        (void)t3_ui_set_bright(30U, 1U);
        (void)t3_ui_set_scr_off(1U, 1U);
        PLAY("input keeps it on", PAGE_HOME, 0U, NULL, { 50000U, UP, 0, 0U }, { 80U, 120, 5, 0U }, { 50000U, UP, 0, 0U });
        CHECK(s_backlight == 30U);
#define DARK { 61000U, UP, 0, 0U }
        PLAY("goes dark", PAGE_HOME, 0U, NULL, DARK);
        CHECK(s_backlight == 0U && s_scr_dark);
        t3_ui_restore_backlight(); /* *RST after DIAG:MIC:BL */
        s_backlight = 77U;
        PLAY("stays dark", PAGE_HOME, 0U, NULL, DARK);
        CHECK(s_backlight == 0U);
        PLAY("touch only wakes", PAGE_HOME, 0U, NULL, DARK, { 80U, ZTAP, 0U });
        CHECK(s_backlight == 30U && !s_zdlg.active && s_page == PAGE_HOME);
        PLAY("the next touch works", PAGE_HOME, 0U, NULL, DARK, { 80U, ZTAP, 0U }, { 300U, UP, 0, 0U }, { 80U, ZTAP, 0U });
        CHECK(s_backlight == 30U && s_zdlg.active);
        PLAY("right key only wakes", PAGE_HOME, 0U, NULL, DARK, { 2500U, UP, 0, KR });
        CHECK(s_backlight == 30U && !s_zdlg.active && s_zeroed == 0);
        PLAY("left key only wakes, also with a contact dropout", PAGE_HOME, 0U, NULL, DARK,
             { 200U, UP, 0, KL }, { 40U, UP, 0, 0U }, { 2500U, UP, 0, KL });
        CHECK(s_backlight == 30U && s_page == PAGE_HOME && s_blocked == 0);
        PLAY("the next key works", PAGE_HOME, 0U, NULL, DARK, { 80U, UP, 0, KL }, { 300U, UP, 0, 0U }, { 80U, UP, 0, KL });
        CHECK(s_page != PAGE_HOME);
        PLAY("both keys in the dark", PAGE_HOME, 0U, NULL, DARK, { 80U, UP, 0, KL }, { 80U, UP, 0, KL | KR });
        CHECK(s_uboots > 0);
        PLAY("locked: waking is not a blocked input", PAGE_HOME, 0U, ev_lock, DARK, { 80U, ZTAP, 0U });
        CHECK(s_backlight == 30U && s_blocked == 0 && s_locked);
        PLAY("a message wakes it and keeps it on", PAGE_HOME, 62000U, ev_popup, DARK, { 90000U, UP, 0, 0U });
        CHECK(s_backlight == 30U && s_popup_text);
        PLAY("an advisory wakes it", PAGE_HOME, 62000U, ev_adv, DARK, { 3000U, UP, 0, 0U });
        CHECK(s_backlight == 30U);
        PLAY("the install screen wakes it", PAGE_HOME, 62000U, ev_install, DARK, { 2000U, UP, 0, 0U });
        CHECK(s_ota_committing_ui && s_backlight == 30U && s_install_lit);
        s_ota_committing_ui = 0U;
        (void)t3_ui_set_bright(T3_BRIGHT_DEFAULT, 1U);
        (void)t3_ui_set_scr_off(0U, 1U);
    }
    play_end();
}

static void ev_adv_gone(void) { s_adv_text = NULL; }

static int      s_hold_vis;   /* what the hold panel showed when sampled */
static uint16_t s_hold_fill;
static ui_page_t s_hold_page;
static void ev_hold(void) { s_hold_page = s_page; s_hold_vis = s_lock_was_vis; s_hold_fill = s_lock_fill; s_draws = s_draw_px = 0; }

static int s_flashes;   /* times the padlock turned inverted in the picture */
static void ev_flash(void)
{
    static u16 prev;
    u16 now = s_fb[(LOCK_ICO_Y + 1) * DISP_W + LOCK_ICO_X + 1]; /* corner of the box */
    if (now == rgb565_fixed(200, 20, 20) && prev != now) s_flashes++;
    prev = now;
    s_event = ev_flash;   /* every tick */
}
static void ev_unlock(void) { s_local_lock = 0U; }

static void check_screen_lock(void)
{
    static const uint32_t draw_ms[] = { 0U, 5U };
    for (size_t i = 0; i < sizeof(draw_ms) / sizeof(draw_ms[0]); i++) {
        s_draw_ms = draw_ms[i];
        s_local_lock = 0U;
        PLAY("short left press", PAGE_HOME, 0U, NULL, { 400U, UP, 0, KL });
        CHECK(!s_local_lock && s_page == PAGE_GRAPH_VI);
        PLAY("page stays until release", PAGE_HOME, 350U, ev_hold, { 400U, UP, 0, KL });
        CHECK(s_hold_page == PAGE_HOME && s_page == PAGE_GRAPH_VI);
        PLAY("contact drops out while held", PAGE_HOME, 0U, NULL, { 200U, UP, 0, KL }, { 35U, UP, 0, 0U }, { 700U, UP, 0, KL },
             { 35U, UP, 0, 0U }, { 1400U, UP, 0, KL });
        CHECK(s_local_lock && s_page == PAGE_HOME);
        s_local_lock = 0U;
        PLAY("one press per contact bounce", PAGE_HOME, 0U, NULL, { 40U, UP, 0, KL }, { 35U, UP, 0, 0U }, { 100U, UP, 0, KL });
        CHECK(s_page == PAGE_GRAPH_VI);
        PLAY("left released, then right: no bootloader", PAGE_BARO, 0U, NULL, { 100U, UP, 0, KL }, { 30U, UP, 0, 0U },
             { 100U, UP, 0, KR });
        CHECK(s_uboots == 0);
        PLAY("hold cancelled: same page", PAGE_HOME, 0U, NULL, { 1800U, UP, 0, KL });
        CHECK(!s_local_lock && s_page == PAGE_HOME && clean());
        PLAY("short left press, then right joins", PAGE_HOME, 0U, NULL, { 200U, UP, 0, KL }, { 80U, UP, 0, KL | KR });
        CHECK(s_uboots == 1 && s_page == PAGE_HOME);
        PLAY("locked remotely during a short press", PAGE_HOME, 100U, ev_lock, { 300U, UP, 0, KL });
        CHECK(s_page == PAGE_HOME);
        PLAY("CANCEL in the zero dialog", PAGE_HOME, 0U, NULL, OPEN_T, { 300U, UP, 0, KL });
        CHECK(!s_zdlg.active && s_page == PAGE_HOME && clean());
        s_hold_vis = -1;
        PLAY("no panel on a short press", PAGE_HOME, 350U, ev_hold, { 400U, UP, 0, KL });
        CHECK(s_hold_vis == 0 && !s_lock_was_vis && s_page == PAGE_GRAPH_VI);
        PLAY("panel while holding", PAGE_HOME, 1000U, ev_hold, { 1500U, UP, 0, KL }, { 60U, UP, 0, 0U });
        CHECK(s_hold_vis == 1 && s_hold_fill >= 50U && s_hold_fill <= 66U && !s_lock_was_vis && !s_local_lock);
        PLAY("panel on a page that stays", PAGE_HOME, 1000U, ev_hold, OPEN_T, { 1500U, UP, 0, KL });
        CHECK(s_hold_vis == 1 && !s_zdlg.active && s_page == PAGE_HOME && clean()); /* nothing left behind */
        PLAY("only the bar is repainted", PAGE_HOME, 1000U, ev_hold, { 1900U, UP, 0, KL }, { 0U, 0, 0, 0U });
        CHECK(s_draws > 10 && s_draw_px / s_draws <= LOCK_BAR_W * STRIP_H);
        PLAY("no panel under a popup", PAGE_HOME, 0U, ev_popup, { 100U, UP, 0, 0U }, { 1500U, UP, 0, KL }, { 0U, 0, 0, 0U });
        CHECK(!s_lock_was_vis && s_popup_text);
        PLAY("no panel while remotely locked", PAGE_HOME, 0U, ev_lock, { 100U, UP, 0, 0U }, { 1500U, UP, 0, KL }, { 0U, 0, 0, 0U });
        CHECK(!s_lock_was_vis && !s_local_lock);
        PLAY("hold left locks on the same page", PAGE_HOME, 0U, NULL, { 2300U, UP, 0, KL });
        CHECK(s_local_lock && s_page == PAGE_HOME && s_uboots == 0);
        /* play() goes through set_page(), which the lock does not affect */
        PLAY("locked: touch and short keys", PAGE_HOME, 0U, NULL,
             { 80U, 120, 100, 0U }, { 200U, UP, 0, 0U }, { 80U, ZTAP, 0U }, { 200U, UP, 0, 0U },
             { 80U, 200, 100, 0U }, { 80U, 40, 100, 0U }, { 200U, UP, 0, 0U },
             { 80U, UP, 0, KL }, { 200U, UP, 0, 0U }, { 80U, UP, 0, KR });
        CHECK(s_local_lock && s_page == PAGE_HOME && !s_zdlg.active && s_zeroed == 0 && s_blocked == 5);
        s_flashes = 0;
        PLAY("locked: a tap blinks the padlock", PAGE_SETTINGS, 100U, ev_flash, { 80U, 120, 100, 0U }, { 1500U, UP, 0, 0U });
        CHECK(s_flashes == 3 && !s_lock_flash && s_page == PAGE_SETTINGS && clean());
        PLAY("locked: unlocked while it blinks", PAGE_HOME, 300U, ev_unlock, { 80U, 120, 100, 0U }, { 1500U, UP, 0, 0U });
        CHECK(!s_lock_flash && !s_lock_blinking && !s_local_lock);
        s_local_lock = 1U;
        PLAY("locked: hold right", PAGE_HOME, 0U, NULL, { 5000U, UP, 0, KR });
        CHECK(s_local_lock && s_page == PAGE_HOME && !s_zdlg.active && s_zeroed == 0);
        PLAY("locked: advisory gone before release", PAGE_HOME, 0U, ev_adv,
             { 200U, UP, 0, 0U }, { 200U, 20, 228, 0U });
        CHECK(s_page == PAGE_HOME && s_adv_text == NULL);
        PLAY("locked: both keys", PAGE_HOME, 0U, NULL, { 80U, UP, 0, KL | KR });
        CHECK(s_uboots == 1);
        PLAY("locked: left then both", PAGE_HOME, 0U, NULL, { 500U, UP, 0, KL }, { 3000U, UP, 0, KL | KR });
        CHECK(s_uboots == 1 && s_local_lock);
        PLAY("panel while unlocking", PAGE_HOME, 1000U, ev_hold, { 1500U, UP, 0, KL });
        CHECK(s_hold_vis == 1 && s_local_lock && s_page == PAGE_HOME && clean());
        PLAY("page is back right after unlocking", PAGE_HOME, 2150U, ev_hold, { 2600U, UP, 0, KL });
        CHECK(!s_local_lock && s_hold_vis == 0 && !s_adv_was_active && s_page == PAGE_HOME);
        s_local_lock = 1U;
        PLAY("hold left unlocks once", PAGE_HOME, 0U, NULL, { 9000U, UP, 0, KL });
        CHECK(!s_local_lock && s_page == PAGE_HOME && s_uboots == 0);
        PLAY("not while remotely locked", PAGE_HOME, 0U, ev_lock, { 100U, UP, 0, 0U }, { 2300U, UP, 0, KL });
        CHECK(!s_local_lock && s_page == PAGE_HOME);
        PLAY("from the zero dialog", PAGE_HOME, 0U, NULL, OPEN_T, { 2300U, UP, 0, KL });
        CHECK(s_local_lock && s_zeroed == 0 && !s_zdlg.active && s_page == PAGE_HOME);
        s_local_lock = 0U;
    }
    /* The advisory runs out between the last frame and the release: the tap must not reach MENU */
    s_local_lock = 1U;
    for (uint32_t t = 200U; t < 320U; t += 10U) {
        s_adv_text = NULL;
        const step_t st[] = { { 300U, 20, 228, 0U }, TAIL };
        s_draw_ms = 0U;
        play("advisory timeout race", PAGE_HOME, st, t, ev_adv_gone);
        CHECK(s_page == PAGE_HOME);
    }
    s_local_lock = 0U;
    play_end();
}

static void shot_screen_lock(const char *dir, uint8_t theme)
{
    s_case = "lock hold picture";
    set_page(PAGE_HOME);
    s_keys = KL;
    run_ui(5);
    s_now_ms += 1200U;
    run_ui(20);
    CHECK(s_lock_was_vis);
    shot(dir, theme, "LOCK_HOLD");
    s_local_lock = 1U;
    s_need_full_clear = 1;
    run_ui(5);
    shot(dir, theme, "UNLOCK_HOLD");
    s_local_lock = 0U;
    s_now_ms += 700U; /* past the short press; the release below must do nothing */
    s_keys = 0U;
    run_ui(2);
    s_now_ms += KEY_RELEASE_MS;
    run_ui(20);
    CHECK(!s_lock_was_vis && !s_local_lock);
    set_page(PAGE_HOME);
    run_ui(20);
    s_case = "pages";
}

/* --- Firmware update screen --- */

static void ev_ota_upload(void) { ota_sim(T3_OTA_PH_UPLOAD, 1U, 0U, ""); }
static void ev_ota_keys(void)  { (void)t3_ui_diag_tap(178, 200); (void)t3_ui_diag_key(2U); (void)t3_ui_diag_key(1U); }
#define OACT 178, 200    /* right button */
#define OCAN 62, 200     /* left button */
#define OMID 120, 200    /* CANCEL while it is alone; the gap otherwise */
#define PLAY_OTA(name, after, ev, ...) \
    do { s_ota_reqs = s_ota_last_req = 0; PLAY(name, PAGE_SETTINGS, after, ev, __VA_ARGS__); } while (0)

static void check_update_screen(void)
{
    static const uint32_t draw_ms[] = { 0U, 5U };
    for (size_t i = 0; i < sizeof(draw_ms) / sizeof(draw_ms[0]); i++) {
        s_draw_ms = draw_ms[i];
        ev_ota_gone();
        PLAY_OTA("page comes back unchanged", 0U, ev_ota_upload, { 500U, UP, 0, 0U });
        CHECK(!clean() && s_ota_scr.v.phase == T3_OTA_PH_UPLOAD);
        ev_ota_gone();
        PLAY_OTA("page comes back unchanged", 400U, ev_ota_gone, { 500U, UP, 0, 0U });
        CHECK(clean() && s_page == PAGE_SETTINGS);

        ota_sim(T3_OTA_PH_UPLOAD, 40U, 0U, "");
        PLAY_OTA("upload: taps, swipes and keys do nothing", 0U, NULL, { 80U, OMID, 0U }, { 200U, UP, 0, 0U },
                 { 80U, OACT, 0U }, { 200U, UP, 0, 0U }, { 80U, 200, 100, 0U }, { 80U, 40, 100, 0U },
                 { 200U, UP, 0, 0U }, { 80U, UP, 0, KL }, { 200U, UP, 0, 0U }, { 80U, UP, 0, KR });
        CHECK(s_ota_reqs == 0 && s_page == PAGE_SETTINGS && !s_zdlg.active && !s_ota_scr.paused);
        PLAY_OTA("upload stalls", 0U, NULL, { 11000U, UP, 0, 0U });
        CHECK(s_ota_scr.paused);
        s_ble_off = 1;
        PLAY_OTA("upload disconnected", 0U, NULL, { 200U, UP, 0, 0U });
        CHECK(s_ota_scr.paused);
        s_ble_off = 0;
        PLAY_OTA("hold CANCEL", 0U, NULL, { 3000U, OMID, 0U });
        CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_CANCEL);
        PLAY_OTA("CANCEL released early", 0U, NULL, { 700U, OMID, 0U }, { 100U, UP, 0, 0U }, { 700U, OMID, 0U });
        CHECK(s_ota_reqs == 0);

        ota_sim(T3_OTA_PH_UPLOADED, 100U, 0U, "");
        PLAY_OTA("tap VERIFY", 0U, NULL, { 80U, OACT, 0U });
        CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_VERIFY);
        PLAY_OTA("slide off VERIFY", 0U, NULL, { 80U, OACT, 0U }, { 80U, 178, 100, 0U });
        CHECK(s_ota_reqs == 0);
        PLAY_OTA("INSTALL appears under the finger", 300U, ev_ota_ready, { 4000U, OACT, 0U });
        CHECK(s_ota_reqs == 0);

        ota_sim(T3_OTA_PH_VERIFY, 30U, 0U, "");
        PLAY_OTA("no buttons while verifying", 0U, NULL, { 3000U, OACT, 0U }, { 200U, UP, 0, 0U }, { 3000U, OCAN, 0U });
        CHECK(s_ota_reqs == 0);

        ev_ota_ready();
        PLAY_OTA("a tap does not install", 0U, NULL, { 80U, OACT, 0U }, { 200U, UP, 0, 0U }, { 800U, OACT, 0U });
        CHECK(s_ota_reqs == 0);
        PLAY_OTA("remote input does not install", 100U, ev_ota_keys, { 3000U, UP, 0, 0U });
        CHECK(s_ota_reqs == 0 && s_page == PAGE_SETTINGS);
        PLAY_OTA("hold INSTALL", 0U, NULL, { 3000U, OACT, 0U });
        CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_INSTALL);
        PLAY_OTA("hold CANCEL when ready", 0U, NULL, { 1300U, OCAN, 0U });
        CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_CANCEL);
        PLAY_OTA("locked during the hold", 500U, ev_lock, { 2000U, OACT, 0U });
        CHECK(s_ota_reqs == 0 && s_ota_scr.locked);
        PLAY_OTA("popup waits behind the update screen", 100U, ev_popup, { 1300U, OACT, 0U });
        CHECK(s_ota_reqs == 1 && s_acks == 0 && s_popup_text);
        PLAY_OTA("both keys", 0U, NULL, { 80U, UP, 0, KL | KR });
        CHECK(s_uboots == 1);

        /* Screen lock during an update: no buttons, but the left key and, for REMOTE, a touch bring them back */
        ev_ota_ready();
        s_local_lock = 1U;
        PLAY_OTA("screen lock hides the buttons", 0U, NULL, { 1500U, OACT, 0U });
        CHECK(s_ota_reqs == 0 && !ota_has_buttons(&s_ota_scr) && s_ota_scr.locked == T3_LOCK_LOCAL);
        PLAY_OTA("left key shows progress", 0U, NULL, { 1500U, UP, 0, KL }, { 0U, 0, 0, 0U });
        CHECK(s_ota_scr.key_hold && s_ota_lock_fill >= 105U && s_local_lock);
        PLAY_OTA("left key unlocks, then INSTALL", 0U, NULL, { 2300U, UP, 0, KL }, { 200U, UP, 0, 0U }, { 1500U, OACT, 0U });
        CHECK(!s_local_lock && s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_INSTALL && !s_ota_scr.key_hold);
        PLAY_OTA("left key locks", 0U, NULL, { 2300U, UP, 0, KL }, { 200U, UP, 0, 0U }, { 1500U, OACT, 0U });
        CHECK(s_local_lock && s_ota_reqs == 0);
        s_local_lock = 0U;
        PLAY_OTA("touch clears a remote lock, then INSTALL", 0U, ev_lock, { 100U, UP, 0, 0U }, { 3400U, OACT, 0U },
                 { 200U, UP, 0, 0U }, { 1500U, OACT, 0U });
        CHECK(s_unlocks == 1 && s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_INSTALL);
        ota_sim(T3_OTA_PH_FAILED, 0U, T3_OTA_REQ_VERIFY, "comp_crc_mismatch");
        PLAY_OTA("RETRY", 0U, NULL, { 80U, OACT, 0U });
        CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_VERIFY);
        CHECK(strcmp(s_ota_scr.line1, "COMP CRC MISMATCH") == 0);
        ota_sim(T3_OTA_PH_FAILED, 0U, T3_OTA_REQ_INSTALL, "too_big");
        PLAY_OTA("install failed: only CANCEL", 0U, NULL, { 1500U, 200, 200, 0U }, { 200U, UP, 0, 0U }, { 1500U, OMID, 0U });
        CHECK(s_ota_reqs == 1 && s_ota_last_req == T3_OTA_REQ_CANCEL);
        ev_ota_gone();
    }
    play_end();
}

static void shot_update_screen(const char *dir, uint8_t theme)
{
    static const struct { const char *name; uint8_t phase, pct, fail; const char *detail; } k[] = {
        { "OTA_UPLOAD",   T3_OTA_PH_UPLOAD,   47U,  0U, "" },
        { "OTA_UPLOADED", T3_OTA_PH_UPLOADED, 100U, 0U, "" },
        { "OTA_VERIFY",   T3_OTA_PH_VERIFY,   63U,  0U, "" },
        { "OTA_READY",    T3_OTA_PH_READY,    100U, 0U, "" },
        { "OTA_INSTALL",  T3_OTA_PH_INSTALL,  0U,   0U, "" },
        { "OTA_FAILED",   T3_OTA_PH_FAILED,   0U,   T3_OTA_REQ_VERIFY, "comp_crc_mismatch" },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); i++) {
        ota_sim(k[i].phase, k[i].pct, k[i].fail, k[i].detail);
        memset(s_fb, 0xA5, sizeof(s_fb));
        run_ui(20);
        for (int p = 0; p < DISP_W * DISP_H; p++) CHECK(s_fb[p] != 0xA5A5U);
        if (k[i].phase == T3_OTA_PH_UPLOAD) {          /* show the time estimate too */
            s_ota_t0_b = 0U; s_ota_t0_ms = s_now_ms; s_now_ms += 90000U;
            s_ota_rx_ms = s_now_ms;
            run_ui(20);
        }
        shot(dir, theme, k[i].name);
    }
    ev_ota_ready();
    s_local_lock = 1U;
    run_ui(20);
    shot(dir, theme, "OTA_LOCKED");
    s_keys = KL;
    run_ui(5);
    s_now_ms += 1200U;
    run_ui(5);
    CHECK(s_ota_scr.key_hold);
    shot(dir, theme, "OTA_LOCK_HOLD");
    s_keys = 0U;
    run_ui(2);
    s_now_ms += KEY_RELEASE_MS;
    s_local_lock = 0U;
    run_ui(20);
    ota_sim(T3_OTA_PH_UPLOAD, 47U, 0U, "");
    s_ble_off = 1;
    run_ui(20);
    shot(dir, theme, "OTA_PAUSED");
    s_ble_off = 0;
    ev_ota_gone();
    run_ui(20);
}
#endif /* T3_MODEL_HAS_TOUCH */

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s OUT_DIR\n", argv[0]);
        return 2;
    }
    const char *dir = argv[1];
    (void)t3_help_init(help_diag, NULL, NULL, NULL);
    t3_ui_init();
    s_lcd_cfg = &s_fake_lcd;
    s_ui_missing_glyphs = 0U;
#if T3_MODEL_HAS_TOUCH
    check_input();
    check_screen_lock();
    check_update_screen();
#endif
    for (uint8_t theme = 0U; theme < T3_THEME_COUNT; theme++) {
        (void)t3_ui_set_theme(theme, 1U);
        for (int p = 0; p < PAGE_COUNT; p++) {
            memset(s_fb, 0xA5, sizeof(s_fb));
            set_page((p == 0) ? PAGE_MENU : PAGE_HOME);
            set_page((ui_page_t)p);
            run_ui(60);
            shot(dir, theme, s_page_names[p]);
        }
        set_page(PAGE_GRAPH_VI);
        run_ui(20);
        handle_tap(120, 200); /* enter HOLD */
        CHECK(s_graph_hold == 1U);
        handle_tap(80, 100);  /* place cursor */
        CHECK(s_graph_cursor_col == 80U);
        run_ui(20);
        shot(dir, theme, "GRAPH_VI_HOLD");
        handle_tap(120, 200); /* resume LIVE */
        CHECK(s_graph_hold == 0U);
        check_cfg_ble(dir, theme);
        /* Fault / disabled states: NO BARO, MIC IS OFF, NO IMU, ATT 3D */
        s_baro_ok = 0U;
        set_page(PAGE_BARO);
        run_ui(20);
        shot(dir, theme, "BARO_NOBARO");
        s_baro_ok = 1U;
        s_mic_en = 0U;
        set_page(PAGE_SPEC);
        run_ui(20);
        shot(dir, theme, "SPEC_MICOFF");
        set_page(PAGE_GRAPH_MIC);
        run_ui(20);
        shot(dir, theme, "MIC_OFF");
        s_mic_en = 1U;
        set_page(PAGE_ATT);
        s_att_ui.mode_3d = 1U;
        s_att_ui.reticle_drawn = 0U;
        s_need_full_clear = 1;
        run_ui(20);
        shot(dir, theme, "ATT_3D");
        s_att_ui.mode_3d = 0U;
        s_red_badges = 1U;
        s_att_ui.reticle_drawn = 0U;
        s_need_full_clear = 1;
        run_ui(20);
        shot(dir, theme, "ATT_NOIMU");
        set_page(PAGE_HOME);
        s_red_badges = 0U;
        check_home(dir, theme);
        check_zero_dialog(dir, theme);
        if (theme == 0U) check_steady_graphs(dir, theme);
#if !T3_MODEL_HAS_TOUCH
        check_keys(dir, theme);
        check_keys_ble(dir, theme);
#endif
        check_lock_padlock(dir, theme);
#if T3_MODEL_HAS_TOUCH
        shot_screen_lock(dir, theme);
        shot_update_screen(dir, theme);
#endif
        check_safety_heal();
        s_popup_rem = 42U;
        s_popup_text = "CONNECT LOAD|THEN TAP";
        run_ui(20);
        shot(dir, theme, "POPUP");
        s_popup_rem = 0U;
        run_ui(20);
        shot(dir, theme, "POPUP_GO");
        s_popup_text = NULL;
        s_adv_text = "AVG LOCKED BY RATE|LOWER RATE TO <=100HZ|OR SEND *RST";
        run_ui(20);
        shot(dir, theme, "ADVISORY");
        s_adv_text = NULL;
        run_ui(20);
        CHECK(s_ui_missing_glyphs == 0U);
    }
    return 0;
}
