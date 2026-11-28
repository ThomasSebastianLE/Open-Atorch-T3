#include "lvgl.h"
#include "system/includes.h"

#include "t3_board.h"
#include "t3_bsp.h"
#include "t3_meter_app.h"

extern const lv_font_t t3_font_num44;

#define T3_METER_VM_ID    49U
#define T3_METER_VM_MAGIC 0x54334D35UL /* 'T3M5' */
#define T3_BANK_COUNT     3U

/* --- Pages (9 focused screens, pure 2-button navigation) --- */
typedef enum {
    PAGE_LIVE = 0,
    PAGE_BIG,
    PAGE_RING,
    PAGE_SCOPE,
    PAGE_CURVE,
    PAGE_CABLE,
    PAGE_ENV,
    PAGE_AUDIO,
    PAGE_SETUP,
    PAGE_COUNT
} meter_page_t;

static const char *const PAGE_TITLES[PAGE_COUNT] = {
    "LIVE", "BIG", "RING", "SCOPE", "CURVE", "CABLE", "ENV", "AUDIO", "SETUP"
};

typedef struct {
    u64 mah_in_uahs;
    u64 wh_in_uwhs;
    u64 mah_out_uahs;
    u64 wh_out_uwhs;
    u32 uptime_ticks;
} meter_bank_t;

typedef struct {
    u32 magic;
    u8  brightness;
    u8  motor_on;
    u8  tilt_nav_on;
    u8  ble_on;
    u8  alarms_on;
    u8  active_bank;
    u8  screen_off_mode; /* 0=Never, 1=60s, 2=300s */
    u8  cable_len_idx;   /* 0=0.3m, 1=1.0m, 2=1.5m, 3=2.0m, 4=3.0m */
    u8  ring_max_idx;    /* 0..5 -> 20/45/65/100/140/240 W */
    u8  bat_vol_idx;     /* 0..4 -> 3.7/3.2/3.8/5.0/12.0 V */
    u8  bat_eff_pct;     /* 80/85/90/95 */
    u8  reserved;
    s32 ibus_zero_ma;
    s32 v_gain_permille;
    s32 i_gain_permille;
    u32 sea_level_pa;
    s32 alarm_ov_mv;
    s32 alarm_oc_ma;
    s16 alarm_ot_deci_c;
    s16 alarm_full_ma;
} t3_meter_vm_cfg_t;

static const u16 RING_MAX_W[]   = { 20, 45, 65, 100, 140, 240 };
static const u16 BAT_VOL_MV[]   = { 3700, 3200, 3850, 5000, 12000 };
static const char *const CABLE_LEN_NAMES[] = { "0.3m", "1.0m", "1.5m", "2.0m", "3.0m" };
static const u16 CABLE_THRESH[5][3] = {
    {  40,  80, 119 }, /* 0.3m */
    {  80, 120, 179 }, /* 1.0m */
    { 100, 140, 199 }, /* 1.5m */
    { 140, 180, 219 }, /* 2.0m */
    { 180, 220, 299 }, /* 3.0m */
};

/* --- Persistent State & Live Readings --- */
static meter_page_t s_page = PAGE_LIVE;
static t3_meter_vm_cfg_t s_cfg;
static meter_bank_t s_banks[T3_BANK_COUNT];
static u8 s_oem_cal_loaded = 0;

static s32 s_v_min_mv     = 0x7FFFFFFF;
static s32 s_v_max_mv     = 0;
static s32 s_i_max_ma     = 0;
static s32 s_p_max_mw     = 0;
static u16 s_brownout_cnt = 0;
static u8  s_brownout_latched = 0;

static s32 s_last_v_mv    = 0;
static s32 s_last_i_ma    = 0;
static s32 s_last_p_mw    = 0;
static s32 s_last_dp_mv   = 0;
static s32 s_last_dm_mv   = 0;
static s16 s_last_temp_dc = 250;
static u32 s_last_baro_pa = 0;
static u8  s_alarm_latched = 0;
static u8  s_full_seen_load = 0;
static const char *s_last_alarm_short = NULL;
static u32 s_last_alarm_col = 0x991B1B;

/* --- Oscilloscope State (SCOPE) --- */
#define OSC_PTS 114
#define OSC_CAP 160
static u16 s_osc_raw[OSC_CAP];
static lv_point_t s_osc_pts[OSC_PTS];
static u8  s_osc_hold = 0;
static u8  s_osc_scale_idx = 0; /* 0=AUTO, 1=20, 2=50, 3=100 mV/div */
static u32 s_osc_avg_mv = 0;

/* --- Dual-Trace Curve State (CURVE) --- */
#define CURVE_PTS 114
typedef struct {
    u16 v_mv;
    s16 i_ma;
    u16 dp_mv;
    u16 dm_mv;
} curve_sample_t;
static curve_sample_t s_curve_hist[CURVE_PTS];
static lv_point_t s_curve_pts1[CURVE_PTS];
static lv_point_t s_curve_pts2[CURVE_PTS];
static u8  s_curve_mode = 0; /* 0=V/A, 1=D+/D- */
static u8  s_curve_tb   = 0; /* 0=30s, 1=2m, 2=10m */

/* --- Cable Test State (CABLE) --- */
static s32 s_cable_v0_mv = 0;
static s32 s_cable_mohm  = -1;

/* --- Audio State (AUDIO) --- */
static u8  s_audio_peak_hold = 1;
static u8  s_audio_peaks[16] = {0};

/* --- 2-Button State (PA11=L, PB07=R) + Screen Dim + Tilt --- */
static u16 s_tick_div = 0;
static u32 s_idle_ticks = 0;
static u8  s_screen_dimmed = 0;
static u8  s_wake_eat = 0;
static u32 s_prev_keys = 0;
static u16 s_l_ticks = 0;
static u16 s_r_ticks = 0;
static u8  s_l_long = 0;
static u8  s_r_long = 0;
static u8  s_chord_armed = 0;
static u8  s_tilt_armed = 1;
static u8  s_tilt_cd = 0;

/* --- Capacitive Touch State (CST816D via t3_bsp_get_touch, 25 ms poll) --- */
static u8  s_tp_prev = 0;
static s16 s_tp_sx = 0, s_tp_sy = 0;
static s16 s_tp_lx = 0, s_tp_ly = 0;
static u16 s_tp_ticks = 0;
static u8  s_tp_long = 0;
static u8  s_tp_swiped = 0;
static u8  s_tp_eat = 0;

/* --- Top/Bottom Frame Widgets --- */
static lv_obj_t *s_pages[PAGE_COUNT];
static lv_obj_t *s_hdr_title;
static lv_obj_t *s_hdr_badge;
static lv_obj_t *s_hdr_dots[PAGE_COUNT];
static lv_obj_t *s_ftr_left;
static lv_obj_t *s_ftr_right;

/* LIVE */
static lv_obj_t *s_lbl_live_v;
static lv_obj_t *s_lbl_live_i;
static lv_obj_t *s_lbl_live_idir;
static lv_obj_t *s_lbl_live_w;
static lv_obj_t *s_lbl_live_mah;
static lv_obj_t *s_lbl_live_wh;
static lv_obj_t *s_lbl_live_pk;
static lv_obj_t *s_lbl_live_proto;

/* BIG */
static lv_obj_t *s_lbl_big_v;
static lv_obj_t *s_lbl_big_i;
static lv_obj_t *s_lbl_big_w;
static lv_obj_t *s_lbl_big_idir;
static lv_obj_t *s_lbl_big_stat;

/* RING */
static lv_obj_t *s_ring_arc;
static lv_obj_t *s_lbl_ring_w;
static lv_obj_t *s_lbl_ring_max;
static lv_obj_t *s_lbl_ring_va;
static lv_obj_t *s_lbl_ring_eng;

/* SCOPE */
static lv_obj_t *s_osc_line;
static lv_obj_t *s_lbl_osc_scale;
static lv_obj_t *s_lbl_osc_run;
static lv_obj_t *s_lbl_osc_vpp;
static lv_obj_t *s_lbl_osc_freq;
static lv_obj_t *s_osc_pill;
static lv_obj_t *s_lbl_osc_psu;

/* CURVE */
static lv_obj_t *s_curve_line1;
static lv_obj_t *s_curve_line2;
static lv_obj_t *s_lbl_crv_mode;
static lv_obj_t *s_lbl_crv_tb;
static lv_obj_t *s_lbl_crv_stat;

/* CABLE */
static lv_obj_t *s_lbl_cbl_len;
static lv_obj_t *s_lbl_cbl_v0;
static lv_obj_t *s_lbl_cbl_load;
static lv_obj_t *s_lbl_cbl_res;
static lv_obj_t *s_cbl_pill;
static lv_obj_t *s_lbl_cbl_qual;

/* ENV */
static lv_obj_t *s_lbl_env_proto;
static lv_obj_t *s_lbl_env_dpdm;
static lv_obj_t *s_lbl_env_baro;
static lv_obj_t *s_lbl_env_alt;
static lv_obj_t *s_obj_bubble;
static lv_obj_t *s_lbl_env_tilt;

/* AUDIO */
static lv_obj_t *s_lbl_aud_db;
static lv_obj_t *s_aud_pill;
static lv_obj_t *s_lbl_aud_rate;
static lv_obj_t *s_lbl_aud_baro;
static lv_obj_t *s_aud_bars[16];
static lv_obj_t *s_aud_caps[16];

/* SETUP */
#define SETUP_ITEM_COUNT 12
static u8 s_setup_idx = 0;
static lv_obj_t *s_setup_list;
static lv_obj_t *s_setup_rows[SETUP_ITEM_COUNT];
static lv_obj_t *s_setup_vals[SETUP_ITEM_COUNT];

/* --- Helpers --- */
static void buzz_ms(u16 ms)
{
    if (s_cfg.motor_on) {
        t3_bsp_motor_buzz(ms, 80);
    }
}

static void fmt_fixed(char *dst, size_t sz, s32 milli, const char *unit, int decimals)
{
    const char *sign = "";
    s32 av = milli;
    if (av < 0) {
        sign = "-";
        av = -av;
    }
    if (decimals == 3) {
        lv_snprintf(dst, sz, "%s%ld.%03ld%s", sign, (long)(av / 1000), (long)(av % 1000), unit);
    } else if (decimals == 2) {
        s32 c = (av + 5) / 10;
        lv_snprintf(dst, sz, "%s%ld.%02ld%s", sign, (long)(c / 100), (long)(c % 100), unit);
    } else {
        s32 d = (av + 50) / 100;
        lv_snprintf(dst, sz, "%s%ld.%ld%s", sign, (long)(d / 10), (long)(d % 10), unit);
    }
}

static const char *detect_usb_proto(s32 vbus_mv, s32 dp_mv, s32 dm_mv)
{
    if (vbus_mv > 16500) return "PD/QC 20V";
    if (vbus_mv > 13500) return "PD 15V";
    if (vbus_mv > 10800) return "PD/QC 12V";
    if (vbus_mv > 7800)  return "PD/QC 9V";
    if (vbus_mv > 5600)  return "QC3.0/PPS";
    if (dp_mv > 2500 && dm_mv > 2500) return "Apple 2.4A";
    if (dp_mv > 2500 && dm_mv > 1800) return "Apple 1/2A";
    if (dp_mv > 1800 && dm_mv < 400)  return "AFC / FCP";
    if (dp_mv > 400 && dm_mv > 400 && (dp_mv - dm_mv) < 200 && (dm_mv - dp_mv) < 200) return "DCP 1.5A";
    if (dp_mv > 400 && dm_mv < 200)   return "QC2.0 5V";
    return "USB 5V";
}

static void apply_oem_cal(u8 buzz)
{
    float vg = 1.0f, ig = 1.0f, iz = 0.0f;
    if (t3_bsp_read_oem_cal(&vg, &ig, &iz) == 0) {
        s_cfg.v_gain_permille = (s32)(vg * 1000.0f + 0.5f);
        s_cfg.i_gain_permille = (s32)(ig * 1000.0f + 0.5f);
        s_cfg.ibus_zero_ma    = (s32)(iz * 1000.0f + (iz >= 0.0f ? 0.5f : -0.5f));
        s_oem_cal_loaded = 1;
        if (buzz) buzz_ms(30);
    }
}

static void vm_load_defaults(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    memset(s_banks, 0, sizeof(s_banks));
    s_cfg.magic           = T3_METER_VM_MAGIC;
    s_cfg.brightness      = 90;
    s_cfg.motor_on        = 1;
    s_cfg.tilt_nav_on     = 0;
    s_cfg.ble_on          = 1;
    s_cfg.alarms_on       = 1;
    s_cfg.active_bank     = 0;
    s_cfg.screen_off_mode = 0;
    s_cfg.cable_len_idx   = 1; /* 1.0m */
    s_cfg.ring_max_idx    = 2; /* 65W */
    s_cfg.bat_vol_idx     = 0; /* 3.7V */
    s_cfg.bat_eff_pct     = 85;
    s_cfg.ibus_zero_ma    = 0;
    s_cfg.v_gain_permille = 1000;
    s_cfg.i_gain_permille = 1000;
    s_cfg.sea_level_pa    = 101325U;
    s_cfg.alarm_ov_mv     = 21000;
    s_cfg.alarm_oc_ma     = 5000;
    s_cfg.alarm_ot_deci_c = 600;
    s_cfg.alarm_full_ma   = 50;
    apply_oem_cal(0);
}

static void vm_load(void)
{
    memset(s_banks, 0, sizeof(s_banks));
    t3_meter_vm_cfg_t tmp;
    int r = syscfg_read(T3_METER_VM_ID, &tmp, sizeof(tmp));
    if (r == (int)sizeof(tmp) && tmp.magic == T3_METER_VM_MAGIC) {
        s_cfg = tmp;
        if (s_cfg.brightness < 10 || s_cfg.brightness > 100) s_cfg.brightness = 90;
        if (s_cfg.active_bank >= T3_BANK_COUNT) s_cfg.active_bank = 0;
        if (s_cfg.screen_off_mode > 2) s_cfg.screen_off_mode = 0;
        if (s_cfg.cable_len_idx > 4) s_cfg.cable_len_idx = 1;
        if (s_cfg.ring_max_idx > 5) s_cfg.ring_max_idx = 2;
        if (s_cfg.bat_vol_idx > 4) s_cfg.bat_vol_idx = 0;
        if (s_cfg.bat_eff_pct < 30 || s_cfg.bat_eff_pct > 100) s_cfg.bat_eff_pct = 85;
        if (s_cfg.v_gain_permille < 850 || s_cfg.v_gain_permille > 1150) s_cfg.v_gain_permille = 1000;
        if (s_cfg.i_gain_permille < 850 || s_cfg.i_gain_permille > 1150) s_cfg.i_gain_permille = 1000;
        if (s_cfg.sea_level_pa < 80000U || s_cfg.sea_level_pa > 110000U) s_cfg.sea_level_pa = 101325U;
    } else {
        vm_load_defaults();
    }
}

static void vm_save_now(void)
{
    s_cfg.magic = T3_METER_VM_MAGIC;
    syscfg_write(T3_METER_VM_ID, &s_cfg, sizeof(s_cfg));
}

static lv_obj_t *make_lbl(lv_obj_t *parent, int x, int y, u32 hex_col, const lv_font_t *font, const char *txt)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_style_text_color(lbl, lv_color_hex(hex_col), LV_PART_MAIN);
    lv_obj_set_style_text_font(lbl, font, LV_PART_MAIN);
    lv_label_set_text(lbl, txt);
    lv_obj_set_pos(lbl, x, y);
    return lbl;
}

static lv_obj_t *make_card(lv_obj_t *parent, int x, int y, int w, int h, u32 bg_hex, u32 border_hex, u32 accent_hex)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_size(c, w, h);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_style_bg_color(c, lv_color_hex(bg_hex), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(c, lv_color_hex(border_hex), LV_PART_MAIN);
    lv_obj_set_style_border_width(c, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(c, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_all(c, 0, LV_PART_MAIN);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    if (accent_hex != 0U) {
        lv_obj_t *bar = lv_obj_create(c);
        lv_obj_set_size(bar, 3, h - 8);
        lv_obj_set_pos(bar, 4, 3);
        lv_obj_set_style_bg_color(bar, lv_color_hex(accent_hex), LV_PART_MAIN);
        lv_obj_set_style_border_width(bar, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 2, LV_PART_MAIN);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    return c;
}

static void add_grid(lv_obj_t *vp, int w, int h, int cols, int rows)
{
    for (int i = 1; i < cols; i++) {
        lv_obj_t *v = lv_obj_create(vp);
        lv_obj_set_size(v, 1, h - 2);
        lv_obj_set_pos(v, (w * i) / cols, 0);
        lv_obj_set_style_bg_color(v, lv_color_hex(0x1E293B), LV_PART_MAIN);
        lv_obj_set_style_border_width(v, 0, LV_PART_MAIN);
        lv_obj_clear_flag(v, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    for (int j = 1; j < rows; j++) {
        lv_obj_t *hl = lv_obj_create(vp);
        lv_obj_set_size(hl, w - 2, 1);
        lv_obj_set_pos(hl, 0, (h * j) / rows);
        lv_obj_set_style_bg_color(hl, lv_color_hex((j == rows / 2) ? 0x334155 : 0x1E293B), LV_PART_MAIN);
        lv_obj_set_style_border_width(hl, 0, LV_PART_MAIN);
        lv_obj_clear_flag(hl, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
}

static void update_frame_bars(void)
{
    if (s_hdr_title) {
        lv_label_set_text(s_hdr_title, PAGE_TITLES[s_page]);
    }
    if (s_hdr_badge) {
        if (s_last_alarm_short) {
            lv_obj_set_style_text_color(s_hdr_badge, lv_color_hex(s_last_alarm_col == 0x166534 ? 0x4ADE80 : 0xF87171), LV_PART_MAIN);
            lv_label_set_text(s_hdr_badge, s_last_alarm_short);
        } else {
            static char bdg[20];
            lv_obj_set_style_text_color(s_hdr_badge, lv_color_hex(s_cfg.ble_on ? 0x38BDF8 : 0x64748B), LV_PART_MAIN);
            lv_snprintf(bdg, sizeof(bdg), "%c | %s", 'A' + s_cfg.active_bank, s_cfg.ble_on ? "BLE" : "---");
            lv_label_set_text(s_hdr_badge, bdg);
        }
    }
    for (int i = 0; i < PAGE_COUNT; i++) {
        if (s_hdr_dots[i]) {
            lv_obj_set_style_bg_color(
                s_hdr_dots[i],
                lv_color_hex((i == (int)s_page) ? 0x38BDF8 : 0x334155),
                LV_PART_MAIN
            );
        }
    }

    static const char *const L_HINTS[PAGE_COUNT] = {
        "L:Bank / ZeroI",
        "L:Bank / ZeroI",
        "L:MaxW / Reset",
        "L:Hold / Scale",
        "L:Time / Mode",
        "L:Step / Len",
        "L:Alt0 / Tilt",
        "L:PeakHold",
        "L:Next / Edit"
    };
    static const char *const R_HINTS[PAGE_COUNT] = {
        "R:Next / Rst",
        "R:Next / Rst",
        "R:Next / Rst",
        "R:Next",
        "R:Next / Rst",
        "R:Next / Clr",
        "R:Next",
        "R:Next",
        "R:Next / Save"
    };
    if (s_ftr_left)  lv_label_set_text(s_ftr_left,  L_HINTS[s_page]);
    if (s_ftr_right) lv_label_set_text(s_ftr_right, R_HINTS[s_page]);
}

static void update_setup_focus(void)
{
    for (int i = 0; i < SETUP_ITEM_COUNT; i++) {
        if (s_setup_rows[i]) {
            if (i == (int)s_setup_idx) {
                lv_obj_set_style_bg_color(s_setup_rows[i], lv_color_hex(0x16243B), LV_PART_MAIN);
                lv_obj_set_style_border_color(s_setup_rows[i], lv_color_hex(0x38BDF8), LV_PART_MAIN);
                lv_obj_set_style_border_width(s_setup_rows[i], 2, LV_PART_MAIN);
                lv_obj_scroll_to_view(s_setup_rows[i], LV_ANIM_OFF);
            } else {
                lv_obj_set_style_bg_color(s_setup_rows[i], lv_color_hex(0x0F172A), LV_PART_MAIN);
                lv_obj_set_style_border_color(s_setup_rows[i], lv_color_hex(0x1E293B), LV_PART_MAIN);
                lv_obj_set_style_border_width(s_setup_rows[i], 1, LV_PART_MAIN);
            }
        }
    }
}

static void refresh_setup_values(void)
{
    static char b[12][20];
    if (!s_setup_vals[0]) return;

    lv_snprintf(b[0], sizeof(b[0]), "%u%%", (unsigned)s_cfg.brightness);
    lv_label_set_text(s_setup_vals[0], b[0]);

    lv_label_set_text(s_setup_vals[1], s_cfg.screen_off_mode == 0 ? "NEVER" : (s_cfg.screen_off_mode == 1 ? "1 MIN" : "5 MIN"));
    lv_label_set_text(s_setup_vals[2], s_cfg.motor_on ? "ON" : "OFF");
    lv_label_set_text(s_setup_vals[3], s_cfg.tilt_nav_on ? "ON" : "OFF");
    lv_label_set_text(s_setup_vals[4], s_cfg.ble_on ? "ON" : "OFF");
    lv_label_set_text(s_setup_vals[5], s_cfg.alarms_on ? "ON" : "OFF");

    lv_snprintf(b[6], sizeof(b[6]), "BANK %c", 'A' + s_cfg.active_bank);
    lv_label_set_text(s_setup_vals[6], b[6]);

    u16 bv = BAT_VOL_MV[s_cfg.bat_vol_idx];
    lv_snprintf(b[7], sizeof(b[7]), "%u.%02uV", (unsigned)(bv / 1000U), (unsigned)((bv % 1000U) / 10U));
    lv_label_set_text(s_setup_vals[7], b[7]);

    lv_snprintf(b[8], sizeof(b[8]), "%u%%", (unsigned)s_cfg.bat_eff_pct);
    lv_label_set_text(s_setup_vals[8], b[8]);

    lv_snprintf(b[9], sizeof(b[9]), "%ldmA", (long)s_cfg.ibus_zero_ma);
    lv_label_set_text(s_setup_vals[9], b[9]);

    lv_snprintf(b[10], sizeof(b[10]), "%ld/%ld", (long)(s_cfg.v_gain_permille / 10), (long)(s_cfg.i_gain_permille / 10));
    lv_label_set_text(s_setup_vals[10], s_oem_cal_loaded ? "OEM OK" : b[10]);

    lv_label_set_text(s_setup_vals[11], "ENTER");
    update_frame_bars();
}

static void switch_page(meter_page_t next)
{
    if (next >= PAGE_COUNT) next = PAGE_LIVE;
    if (s_page == PAGE_AUDIO && next != PAGE_AUDIO) {
        t3_bsp_audio_stop();
    }
    s_page = next;
    if (s_page == PAGE_AUDIO) {
        t3_bsp_audio_start();
    } else if (s_page == PAGE_SETUP) {
        s_setup_idx = 0;
        refresh_setup_values();
        update_setup_focus();
    }
    for (int i = 0; i < PAGE_COUNT; i++) {
        if (s_pages[i]) {
            if (i == (int)next) lv_obj_clear_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(s_pages[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    update_frame_bars();
}

static void reset_active_bank(void)
{
    meter_bank_t *b = &s_banks[s_cfg.active_bank];
    memset(b, 0, sizeof(*b));
    s_v_min_mv = 0x7FFFFFFF;
    s_v_max_mv = 0;
    s_i_max_ma = 0;
    s_p_max_mw = 0;
    s_brownout_cnt = 0;
    s_full_seen_load = 0;
    buzz_ms(45);
}

static void bank_cycle(void)
{
    s_cfg.active_bank = (u8)((s_cfg.active_bank + 1U) % T3_BANK_COUNT);
    refresh_setup_values();
    update_frame_bars();
    buzz_ms(20);
}

static void do_zero_curr(void)
{
    t3_meter_sample_t s;
    if (t3_bsp_read_ina226(&s) == 0 && s.valid) {
        if (s.ibus_ma > -250 && s.ibus_ma < 250) {
            s_cfg.ibus_zero_ma = s.ibus_ma;
            buzz_ms(35);
            refresh_setup_values();
        }
    }
}

static void do_baro_zero(void)
{
    t3_baro_sample_t b;
    if (t3_bsp_read_baro(&b, s_cfg.sea_level_pa) == 0 && b.valid && b.pressure_pa > 0U) {
        s_cfg.sea_level_pa = b.pressure_pa;
        buzz_ms(25);
    }
}

static void refresh_cable_ui(void)
{
    if (!s_lbl_cbl_len) return;
    static char lbuf[28], v0buf[28], ldbuf[28], rbuf[32], qbuf[20];
    lv_snprintf(lbuf, sizeof(lbuf), "Cable: %s", CABLE_LEN_NAMES[s_cfg.cable_len_idx]);
    lv_label_set_text(s_lbl_cbl_len, lbuf);

    if (s_cable_v0_mv <= 0) {
        lv_label_set_text(s_lbl_cbl_v0, "Step 1 V0: -- (Press L)");
        lv_label_set_text(s_lbl_cbl_load, "Step 2 Load: wait V0");
        lv_label_set_text(s_lbl_cbl_res, "--- mOhm");
        lv_obj_set_style_bg_color(s_cbl_pill, lv_color_hex(0x334155), LV_PART_MAIN);
        lv_label_set_text(s_lbl_cbl_qual, "READY");
        return;
    }

    static char vs0[16];
    fmt_fixed(vs0, sizeof(vs0), s_cable_v0_mv, "V", 3);
    lv_snprintf(v0buf, sizeof(v0buf), "Step 1 V0: %s", vs0);
    lv_label_set_text(s_lbl_cbl_v0, v0buf);

    if (s_cable_mohm < 0) {
        lv_label_set_text(s_lbl_cbl_load, "Apply load & press L");
        lv_label_set_text(s_lbl_cbl_res, "--- mOhm");
        lv_obj_set_style_bg_color(s_cbl_pill, lv_color_hex(0x0369A1), LV_PART_MAIN);
        lv_label_set_text(s_lbl_cbl_qual, "STEP 2");
        return;
    }

    s32 dv = s_cable_v0_mv - s_last_v_mv;
    if (dv < 0) dv = 0;
    s32 abs_i = (s_last_i_ma >= 0) ? s_last_i_ma : -s_last_i_ma;
    s32 pct10 = (s_cable_v0_mv > 0) ? ((dv * 1000) / s_cable_v0_mv) : 0;
    static char vs1[16], is1[16];
    fmt_fixed(vs1, sizeof(vs1), s_last_v_mv, "V", 3);
    fmt_fixed(is1, sizeof(is1), abs_i, "A", 2);
    lv_snprintf(ldbuf, sizeof(ldbuf), "%s @ %s  (-%ldmV)", vs1, is1, (long)dv);
    lv_label_set_text(s_lbl_cbl_load, ldbuf);

    lv_snprintf(rbuf, sizeof(rbuf), "%ld mOhm", (long)s_cable_mohm);
    lv_label_set_text(s_lbl_cbl_res, rbuf);

    const u16 *th = CABLE_THRESH[s_cfg.cable_len_idx];
    u32 col = 0xDC2626;
    const char *q = "POOR";
    if (s_cable_mohm < (s32)th[0])      { q = "EXCELLENT"; col = 0x16A34A; }
    else if (s_cable_mohm < (s32)th[1]) { q = "GOOD";      col = 0x0284C7; }
    else if (s_cable_mohm <= (s32)th[2]){ q = "NORMAL";    col = 0xD97706; }

    lv_snprintf(qbuf, sizeof(qbuf), "%s -%ld.%ld%%", q, (long)(pct10 / 10), (long)(pct10 % 10));
    lv_obj_set_style_bg_color(s_cbl_pill, lv_color_hex(col), LV_PART_MAIN);
    lv_label_set_text(s_lbl_cbl_qual, qbuf);
}

static void handle_cable_step(void)
{
    if (s_cable_v0_mv <= 0) {
        s_cable_v0_mv = s_last_v_mv;
        s_cable_mohm = -1;
        buzz_ms(25);
    } else if (s_cable_mohm < 0) {
        s32 abs_i = (s_last_i_ma >= 0) ? s_last_i_ma : -s_last_i_ma;
        if (abs_i < 100) {
            if (s_lbl_cbl_load) lv_label_set_text(s_lbl_cbl_load, "Need >=0.10A load!");
            buzz_ms(60);
            return;
        }
        s32 dv = s_cable_v0_mv - s_last_v_mv;
        if (dv < 0) dv = 0;
        s_cable_mohm = (dv * 1000) / abs_i;
        buzz_ms(30);
    } else {
        s_cable_v0_mv = 0;
        s_cable_mohm = -1;
        buzz_ms(20);
    }
    refresh_cable_ui();
}

static void execute_setup_item(u8 idx)
{
    switch (idx) {
    case 0: {
        int nxt = (int)s_cfg.brightness + 20;
        if (nxt > 100) nxt = 20;
        s_cfg.brightness = (u8)nxt;
        t3_bsp_backlight_set(s_cfg.brightness);
        break;
    }
    case 1:
        s_cfg.screen_off_mode = (u8)((s_cfg.screen_off_mode + 1U) % 3U);
        break;
    case 2:
        s_cfg.motor_on ^= 1U;
        break;
    case 3:
        s_cfg.tilt_nav_on ^= 1U;
        break;
    case 4:
        s_cfg.ble_on ^= 1U;
        break;
    case 5:
        s_cfg.alarms_on ^= 1U;
        s_alarm_latched = 0;
        break;
    case 6:
        s_cfg.active_bank = (u8)((s_cfg.active_bank + 1U) % T3_BANK_COUNT);
        break;
    case 7:
        s_cfg.bat_vol_idx = (u8)((s_cfg.bat_vol_idx + 1U) % 5U);
        break;
    case 8:
        s_cfg.bat_eff_pct = (u8)(s_cfg.bat_eff_pct + 5U);
        if (s_cfg.bat_eff_pct > 95U) s_cfg.bat_eff_pct = 80U;
        break;
    case 9:
        do_zero_curr();
        return;
    case 10:
        apply_oem_cal(1);
        if (s_lbl_cbl_len) refresh_cable_ui();
        break;
    case 11:
        buzz_ms(80);
        t3_bsp_enter_uboot();
        return;
    default:
        break;
    }
    buzz_ms(20);
    refresh_setup_values();
}

static void handle_left_short(void)
{
    switch (s_page) {
    case PAGE_LIVE:
    case PAGE_BIG:
        bank_cycle();
        break;
    case PAGE_RING:
        s_cfg.ring_max_idx = (u8)((s_cfg.ring_max_idx + 1U) % 6U);
        buzz_ms(20);
        break;
    case PAGE_SCOPE:
        s_osc_hold ^= 1U;
        if (s_lbl_osc_run) {
            lv_label_set_text(s_lbl_osc_run, s_osc_hold ? "HOLD" : "RUN");
            lv_obj_set_style_text_color(s_lbl_osc_run, lv_color_hex(s_osc_hold ? 0xFACC15 : 0x4ADE80), LV_PART_MAIN);
        }
        buzz_ms(20);
        break;
    case PAGE_CURVE:
        s_curve_tb = (u8)((s_curve_tb + 1U) % 3U);
        memset(s_curve_hist, 0, sizeof(s_curve_hist));
        buzz_ms(20);
        break;
    case PAGE_CABLE:
        handle_cable_step();
        break;
    case PAGE_ENV:
        do_baro_zero();
        break;
    case PAGE_AUDIO:
        s_audio_peak_hold ^= 1U;
        if (!s_audio_peak_hold) memset(s_audio_peaks, 0, sizeof(s_audio_peaks));
        buzz_ms(20);
        break;
    case PAGE_SETUP:
        s_setup_idx = (u8)((s_setup_idx + 1U) % SETUP_ITEM_COUNT);
        update_setup_focus();
        buzz_ms(12);
        break;
    default:
        break;
    }
}

static void handle_left_long(void)
{
    switch (s_page) {
    case PAGE_LIVE:
    case PAGE_BIG:
        do_zero_curr();
        break;
    case PAGE_RING:
        reset_active_bank();
        break;
    case PAGE_SCOPE:
        s_osc_scale_idx = (u8)((s_osc_scale_idx + 1U) % 4U);
        buzz_ms(25);
        break;
    case PAGE_CURVE:
        s_curve_mode ^= 1U;
        buzz_ms(25);
        break;
    case PAGE_CABLE:
        s_cfg.cable_len_idx = (u8)((s_cfg.cable_len_idx + 1U) % 5U);
        refresh_cable_ui();
        buzz_ms(25);
        break;
    case PAGE_ENV:
        s_cfg.tilt_nav_on ^= 1U;
        refresh_setup_values();
        buzz_ms(25);
        break;
    case PAGE_AUDIO:
        memset(s_audio_peaks, 0, sizeof(s_audio_peaks));
        buzz_ms(25);
        break;
    case PAGE_SETUP:
        execute_setup_item(s_setup_idx);
        break;
    default:
        break;
    }
}

static void handle_right_long(void)
{
    switch (s_page) {
    case PAGE_LIVE:
    case PAGE_BIG:
    case PAGE_RING:
    case PAGE_CURVE:
        reset_active_bank();
        break;
    case PAGE_CABLE:
        s_cable_v0_mv = 0;
        s_cable_mohm = -1;
        refresh_cable_ui();
        buzz_ms(30);
        break;
    case PAGE_SETUP:
        vm_save_now();
        buzz_ms(40);
        switch_page(PAGE_LIVE);
        break;
    default:
        switch_page((meter_page_t)((s_page + PAGE_COUNT - 1) % PAGE_COUNT));
        buzz_ms(25);
        break;
    }
}

/* --- ATorch 36-Byte GATT Telemetry (WebBLE) --- */
static void send_atorch_gatt_telemetry(void)
{
    if (!s_cfg.ble_on) return;

    meter_bank_t *b = &s_banks[s_cfg.active_bank];
    u32 mah_tot = (u32)((b->mah_out_uahs + b->mah_in_uahs) / 3600000ULL);
    static u8 pkt[36];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0xFF; pkt[1] = 0x55; pkt[2] = 0x01; pkt[3] = 0x03;

    u32 v_c  = (u32)((s_last_v_mv > 0 ? s_last_v_mv : 0) / 10);
    u32 i_c  = (u32)((s_last_i_ma >= 0 ? s_last_i_ma : -s_last_i_ma) / 10);
    u32 wh_c = (u32)((b->wh_out_uwhs + b->wh_in_uwhs) / 36000000ULL);
    u16 dm_c = (u16)((s_last_dm_mv > 0 ? s_last_dm_mv : 0) / 10);
    u16 dp_c = (u16)((s_last_dp_mv > 0 ? s_last_dp_mv : 0) / 10);
    s16 tc   = (s16)(s_last_temp_dc / 10);
    u32 sec  = b->uptime_ticks / 10U;
    u16 hrs  = (u16)(sec / 3600U);
    u8  mins = (u8)((sec % 3600U) / 60U);
    u8  secs = (u8)(sec % 60U);

    pkt[4]  = (u8)(v_c >> 16);   pkt[5]  = (u8)(v_c >> 8);   pkt[6]  = (u8)v_c;
    pkt[7]  = (u8)(i_c >> 16);   pkt[8]  = (u8)(i_c >> 8);   pkt[9]  = (u8)i_c;
    pkt[10] = (u8)(mah_tot >> 16); pkt[11] = (u8)(mah_tot >> 8); pkt[12] = (u8)mah_tot;
    pkt[13] = (u8)(wh_c >> 24);  pkt[14] = (u8)(wh_c >> 16); pkt[15] = (u8)(wh_c >> 8); pkt[16] = (u8)wh_c;
    pkt[17] = (u8)(dm_c >> 8);   pkt[18] = (u8)dm_c;
    pkt[19] = (u8)(dp_c >> 8);   pkt[20] = (u8)dp_c;
    pkt[21] = (u8)((u16)tc >> 8); pkt[22] = (u8)((u16)tc & 0xFFU);
    pkt[23] = (u8)(hrs >> 8);    pkt[24] = (u8)hrs;
    pkt[25] = mins;              pkt[26] = secs;
    pkt[27] = s_cfg.brightness;
    pkt[28] = 0x13; pkt[29] = 0x88;
    pkt[32] = 0x02; pkt[33] = 0x8A;
    u8 sum = 0;
    for (int k = 2; k < 35; k++) sum += pkt[k];
    pkt[35] = (u8)(sum ^ 0x44U);
    t3_ble_gatt_notify(pkt, sizeof(pkt));
}

void t3_ble_on_rx(const u8 *data, u16 len)
{
    if (!data || len < 10 || data[0] != 0xFF || data[1] != 0x55) return;
    u8 cmd = data[4];
    if (cmd == 0x01 || cmd == 0x02 || cmd == 0x03) {
        reset_active_bank();
    } else if (cmd == 0x10) {
        bank_cycle();
    } else if (cmd == 0x11) {
        do_zero_curr();
    }
}

/* --- Page Update Helpers --- */
static void update_scope_view(void)
{
    if (s_osc_hold || !s_osc_line) return;
    u32 vpp = 0, freq = 0;
    if (t3_bsp_capture_ripple(s_osc_raw, OSC_CAP, &vpp, &freq) != 0) return;

    u16 vmin = 0xFFFFU, vmax = 0U;
    u32 sum = 0U;
    for (int i = 0; i < OSC_CAP; i++) {
        u16 v = s_osc_raw[i];
        sum += v;
        if (v < vmin) vmin = v;
        if (v > vmax) vmax = v;
    }
    s32 mid_mv = (s32)(sum / OSC_CAP);
    s_osc_avg_mv = (s_osc_avg_mv == 0U) ? vpp : ((s_osc_avg_mv * 3U + vpp) / 4U);

    /* Rising-edge trigger around midpoint for a rock-steady waveform */
    int trig = 0;
    int max_search = OSC_CAP - OSC_PTS - 1;
    for (int i = 1; i <= max_search; i++) {
        if ((s32)s_osc_raw[i - 1] < mid_mv && (s32)s_osc_raw[i] >= mid_mv) {
            trig = i;
            break;
        }
    }

    s32 full_span_mv;
    static const char *const SCALE_TXT[] = { "AUTO", "20mV/", "50mV/", "100mV/" };
    if (s_osc_scale_idx == 0) {
        full_span_mv = (s32)vmax - (s32)vmin + 12;
        if (full_span_mv < 24) full_span_mv = 24;
    } else if (s_osc_scale_idx == 1) {
        full_span_mv = 80;
    } else if (s_osc_scale_idx == 2) {
        full_span_mv = 200;
    } else {
        full_span_mv = 400;
    }

    const int vp_h = 128;
    const int cy = vp_h / 2;
    for (int i = 0; i < OSC_PTS; i++) {
        s32 dv = (s32)s_osc_raw[trig + i] - mid_mv;
        s32 py = cy - (dv * (vp_h - 10)) / full_span_mv;
        if (py < 3) py = 3;
        if (py > vp_h - 4) py = vp_h - 4;
        s_osc_pts[i].x = (lv_coord_t)(i * 2);
        s_osc_pts[i].y = (lv_coord_t)py;
    }
    lv_line_set_points(s_osc_line, s_osc_pts, OSC_PTS);

    static char sbuf[16], vbuf[28], fbuf[20];
    if (s_osc_scale_idx == 0) {
        lv_snprintf(sbuf, sizeof(sbuf), "AUTO %ldmV/", (long)((full_span_mv + 3) / 4));
    } else {
        lv_snprintf(sbuf, sizeof(sbuf), "%sdiv", SCALE_TXT[s_osc_scale_idx]);
    }
    lv_label_set_text(s_lbl_osc_scale, sbuf);

    lv_snprintf(vbuf, sizeof(vbuf), "Vpp:%lumV  Avg:%lumV", (unsigned long)vpp, (unsigned long)s_osc_avg_mv);
    lv_label_set_text(s_lbl_osc_vpp, vbuf);

    if (freq >= 1000U) {
        lv_snprintf(fbuf, sizeof(fbuf), "%lu.%lukHz", (unsigned long)(freq / 1000U), (unsigned long)((freq % 1000U) / 100U));
    } else {
        lv_snprintf(fbuf, sizeof(fbuf), "%lu Hz", (unsigned long)freq);
    }
    lv_label_set_text(s_lbl_osc_freq, fbuf);

    u32 pcol = (vpp < 30U) ? 0x16A34A : ((vpp < 80U) ? 0x0284C7 : 0xDC2626);
    const char *ptxt = (vpp < 30U) ? "CLEAN" : ((vpp < 80U) ? "OK" : "NOISY");
    lv_obj_set_style_bg_color(s_osc_pill, lv_color_hex(pcol), LV_PART_MAIN);
    lv_label_set_text(s_lbl_osc_psu, ptxt);
}

static void update_curve_view(void)
{
    if (!s_curve_line1 || !s_curve_line2) return;
    static const char *const TB_TXT[] = { "30s", "2m", "10m" };
    const int vp_h = 128;

    s32 max_1 = (s_curve_mode == 0) ? 5500 : 3600;
    s32 max_2 = (s_curve_mode == 0) ? 1000 : 3600;
    if (s_curve_mode == 0) {
        for (int i = 0; i < CURVE_PTS; i++) {
            s32 v = s_curve_hist[i].v_mv;
            s32 ai = s_curve_hist[i].i_ma >= 0 ? s_curve_hist[i].i_ma : -s_curve_hist[i].i_ma;
            if (v > max_1) max_1 = v;
            if (ai > max_2) max_2 = ai;
        }
        max_1 = ((max_1 + 999) / 1000) * 1000;
        max_2 = ((max_2 + 499) / 500) * 500;
    }

    for (int i = 0; i < CURVE_PTS; i++) {
        s32 s1 = (s_curve_mode == 0) ? (s32)s_curve_hist[i].v_mv : (s32)s_curve_hist[i].dp_mv;
        s32 s2 = (s_curve_mode == 0) ? (s32)(s_curve_hist[i].i_ma >= 0 ? s_curve_hist[i].i_ma : -s_curve_hist[i].i_ma)
                                     : (s32)s_curve_hist[i].dm_mv;
        s32 y1 = (vp_h - 6) - (s1 * (vp_h - 12)) / max_1;
        s32 y2 = (vp_h - 6) - (s2 * (vp_h - 12)) / max_2;
        if (y1 < 3) y1 = 3; if (y1 > vp_h - 4) y1 = vp_h - 4;
        if (y2 < 3) y2 = 3; if (y2 > vp_h - 4) y2 = vp_h - 4;
        s_curve_pts1[i].x = (lv_coord_t)(i * 2); s_curve_pts1[i].y = (lv_coord_t)y1;
        s_curve_pts2[i].x = (lv_coord_t)(i * 2); s_curve_pts2[i].y = (lv_coord_t)y2;
    }

    lv_obj_set_style_line_color(s_curve_line1, lv_color_hex(s_curve_mode == 0 ? 0xFACC15 : 0xF472B6), LV_PART_MAIN);
    lv_obj_set_style_line_color(s_curve_line2, lv_color_hex(s_curve_mode == 0 ? 0x38BDF8 : 0xFB923C), LV_PART_MAIN);
    lv_line_set_points(s_curve_line1, s_curve_pts1, CURVE_PTS);
    lv_line_set_points(s_curve_line2, s_curve_pts2, CURVE_PTS);

    lv_label_set_text(s_lbl_crv_mode, s_curve_mode == 0 ? "V(Y) / A(C)" : "D+(M) / D-(O)");
    lv_label_set_text(s_lbl_crv_tb, TB_TXT[s_curve_tb]);

    static char cbuf[44];
    if (s_curve_mode == 0) {
        s32 vmin = (s_v_min_mv == 0x7FFFFFFF) ? 0 : s_v_min_mv;
        lv_snprintf(cbuf, sizeof(cbuf), "V:%ld.%02ld..%ld.%02ldV  Ip:%ld.%02ldA  Drp:%u",
                    (long)(vmin / 1000), (long)((vmin % 1000) / 10),
                    (long)(s_v_max_mv / 1000), (long)((s_v_max_mv % 1000) / 10),
                    (long)(s_i_max_ma / 1000), (long)((s_i_max_ma % 1000) / 10),
                    (unsigned)s_brownout_cnt);
    } else {
        lv_snprintf(cbuf, sizeof(cbuf), "D+: %ld.%02ldV   D-: %ld.%02ldV   %s",
                    (long)(s_last_dp_mv / 1000), (long)((s_last_dp_mv % 1000) / 10),
                    (long)(s_last_dm_mv / 1000), (long)((s_last_dm_mv % 1000) / 10),
                    detect_usb_proto(s_last_v_mv, s_last_dp_mv, s_last_dm_mv));
    }
    lv_label_set_text(s_lbl_crv_stat, cbuf);
}

static void update_audio_view(void)
{
    static u8 bands[16];
    u8 db = 35;
    if (t3_bsp_audio_get_levels(&db, bands) != 0) return;

    static char dbbuf[16], bbuf[20];
    lv_snprintf(dbbuf, sizeof(dbbuf), "%u", (unsigned)db);
    lv_label_set_text(s_lbl_aud_db, dbbuf);

    const char *rate = "QUIET";
    u32 col = 0x16A34A;
    if (db >= 85)      { rate = "LOUD";   col = 0xDC2626; }
    else if (db >= 72) { rate = "NOISY";  col = 0xEA580C; }
    else if (db >= 60) { rate = "MOD";    col = 0xD97706; }
    else if (db >= 46) { rate = "NORMAL"; col = 0x0284C7; }
    lv_obj_set_style_bg_color(s_aud_pill, lv_color_hex(col), LV_PART_MAIN);
    lv_label_set_text(s_lbl_aud_rate, rate);

    if (s_last_baro_pa > 0U) {
        lv_snprintf(bbuf, sizeof(bbuf), "%lu.%luhPa",
                    (unsigned long)(s_last_baro_pa / 100U),
                    (unsigned long)((s_last_baro_pa % 100U) / 10U));
    } else {
        lv_snprintf(bbuf, sizeof(bbuf), "MIC 16kHz");
    }
    lv_label_set_text(s_lbl_aud_baro, bbuf);

    const int max_h = 96;
    for (int i = 0; i < 16; i++) {
        int h = (bands[i] * max_h) / 100;
        if (h < 3) h = 3;
        if (h > max_h) h = max_h;
        if (s_aud_bars[i]) {
            lv_obj_set_size(s_aud_bars[i], 10, h);
            lv_obj_set_pos(s_aud_bars[i], 4 + i * 14, max_h - h);
            u32 bc = (bands[i] > 75) ? 0xEF4444 : ((bands[i] > 45) ? 0xFACC15 : 0x22C55E);
            lv_obj_set_style_bg_color(s_aud_bars[i], lv_color_hex(bc), LV_PART_MAIN);
        }
        if (s_aud_caps[i]) {
            if (s_audio_peak_hold) {
                if (bands[i] > s_audio_peaks[i]) s_audio_peaks[i] = bands[i];
                else if (s_audio_peaks[i] > 2) s_audio_peaks[i] -= 2;
                int ph = (s_audio_peaks[i] * max_h) / 100;
                if (ph < 3) ph = 3;
                lv_obj_clear_flag(s_aud_caps[i], LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_pos(s_aud_caps[i], 4 + i * 14, max_h - ph - 2);
            } else {
                lv_obj_add_flag(s_aud_caps[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}

/* --- Capacitive Touch Gesture & Tap Controller (CST816D, 25 ms poll) --- */
static void handle_touch_tap(s16 x, s16 y)
{
    /* Top header bar: < title | page dots | badge > */
    if (y <= 28) {
        if (x < 68) {
            buzz_ms(12);
            switch_page((meter_page_t)((s_page + PAGE_COUNT - 1) % PAGE_COUNT));
        } else if (x <= 165) {
            int idx = (x - 68) / 11;
            if (idx < 0) idx = 0;
            if (idx >= PAGE_COUNT) idx = PAGE_COUNT - 1;
            buzz_ms(15);
            switch_page((meter_page_t)idx);
        } else {
            buzz_ms(12);
            switch_page((meter_page_t)((s_page + 1) % PAGE_COUNT));
        }
        return;
    }

    /* Bottom softkey bar: Left=Context action, Right=Next page */
    if (y >= 212) {
        if (x < 120) {
            handle_left_short();
        } else {
            buzz_ms(15);
            switch_page((meter_page_t)((s_page + 1) % PAGE_COUNT));
        }
        return;
    }

    switch (s_page) {
    case PAGE_LIVE:
        if (y >= 150 && y < 185) {
            bank_cycle();
        } else if (y < 150) {
            buzz_ms(15);
            switch_page(PAGE_BIG);
        }
        break;
    case PAGE_BIG:
        buzz_ms(15);
        switch_page(PAGE_LIVE);
        break;
    case PAGE_RING:
        handle_left_short();
        break;
    case PAGE_SCOPE:
        if (y < 60 && x < 120) {
            handle_left_long();
        } else {
            handle_left_short();
        }
        break;
    case PAGE_CURVE:
        if (y < 60 && x < 130) {
            handle_left_long();
        } else {
            handle_left_short();
        }
        break;
    case PAGE_CABLE:
        if (y < 52) {
            handle_left_long();
        } else {
            handle_cable_step();
        }
        break;
    case PAGE_ENV:
        if (y >= 82 && x < 145) {
            do_baro_zero();
        } else if (y >= 82 && x >= 145) {
            handle_left_long();
        }
        break;
    case PAGE_AUDIO:
        handle_left_short();
        break;
    case PAGE_SETUP:
        for (int i = 0; i < SETUP_ITEM_COUNT; i++) {
            if (!s_setup_rows[i]) continue;
            lv_area_t a;
            lv_obj_get_coords(s_setup_rows[i], &a);
            if (y >= a.y1 && y <= a.y2 && x >= a.x1 && x <= a.x2) {
                if (i == 11 && s_setup_idx != 11) {
                    s_setup_idx = 11;
                    update_setup_focus();
                    buzz_ms(15);
                } else {
                    s_setup_idx = (u8)i;
                    update_setup_focus();
                    execute_setup_item((u8)i);
                }
                break;
            }
        }
        break;
    default:
        break;
    }
}

static void touch_poll_cb(lv_timer_t *tmr)
{
    (void)tmr;
    s16 tx = 0, ty = 0;
    u8 pressed = 0;
    t3_bsp_get_touch(&tx, &ty, &pressed);

    if (pressed) {
        s_idle_ticks = 0U;
        if (s_screen_dimmed) {
            s_screen_dimmed = 0U;
            t3_bsp_backlight_set(s_cfg.brightness);
            s_tp_eat = 1U;
        }
        if (!s_tp_prev) {
            s_tp_sx = s_tp_lx = tx;
            s_tp_sy = s_tp_ly = ty;
            s_tp_ticks = 0U;
            s_tp_long = 0U;
            s_tp_swiped = 0U;
        } else if (!s_tp_eat) {
            s_tp_lx = tx;
            s_tp_ly = ty;
            s_tp_ticks++;

            s16 dx = tx - s_tp_sx;
            s16 dy = ty - s_tp_sy;
            s16 adx = (dx >= 0) ? dx : -dx;
            s16 ady = (dy >= 0) ? dy : -dy;

            if (s_page == PAGE_SETUP && !s_tp_long && ady >= 22 && ady > adx) {
                int nxt = (int)s_setup_idx + ((dy < 0) ? 1 : -1);
                if (nxt < 0) nxt = 0;
                if (nxt >= SETUP_ITEM_COUNT) nxt = SETUP_ITEM_COUNT - 1;
                if (nxt != (int)s_setup_idx) {
                    s_setup_idx = (u8)nxt;
                    update_setup_focus();
                    buzz_ms(10);
                }
                s_tp_sy = ty;
                s_tp_swiped = 1U;
            } else if (!s_tp_long && !s_tp_swiped && s_tp_ticks >= 26U && adx < 20 && ady < 20) {
                s_tp_long = 1U;
                if (s_page == PAGE_SETUP) {
                    vm_save_now();
                    buzz_ms(40);
                    switch_page(PAGE_LIVE);
                } else if (ty >= 210 && tx >= 120) {
                    handle_right_long();
                } else {
                    handle_left_long();
                }
            }
        }
    } else if (s_tp_prev) {
        if (!s_tp_eat && !s_tp_long && !s_tp_swiped) {
            s16 dx = s_tp_lx - s_tp_sx;
            s16 dy = s_tp_ly - s_tp_sy;
            s16 adx = (dx >= 0) ? dx : -dx;
            s16 ady = (dy >= 0) ? dy : -dy;

            if (adx >= 38 && adx * 10 > ady * 12) {
                buzz_ms(15);
                if (dx < 0) {
                    switch_page((meter_page_t)((s_page + 1) % PAGE_COUNT));
                } else {
                    switch_page((meter_page_t)((s_page + PAGE_COUNT - 1) % PAGE_COUNT));
                }
            } else if (s_page != PAGE_SETUP && ady >= 48 && ady * 10 > adx * 15) {
                if (s_page == PAGE_LIVE || s_page == PAGE_BIG) {
                    buzz_ms(20);
                    switch_page((s_page == PAGE_BIG) ? PAGE_LIVE : PAGE_BIG);
                } else if (s_page == PAGE_SCOPE || s_page == PAGE_CURVE) {
                    handle_left_long();
                }
            } else if (adx < 24 && ady < 24) {
                handle_touch_tap(s_tp_lx, s_tp_ly);
            }
        }
        s_tp_eat = 0U;
        s_tp_long = 0U;
        s_tp_swiped = 0U;
        s_tp_ticks = 0U;
    }

    s_tp_prev = pressed;
}

/* --- 100 ms Periodic Sampling, Button State Machine & UI Refresh --- */
static void meter_tick_cb(lv_timer_t *tmr)
{
    (void)tmr;
    s_tick_div++;
    meter_bank_t *bank = &s_banks[s_cfg.active_bank];

    /* 0. Pure 2-button handler: R=PB07 (bit0), L=PA11 (bit1), L+R chord=LIVE<->BIG */
    u32 keys = t3_bsp_scan_keys(NULL);
    if (keys != 0U) {
        s_idle_ticks = 0U;
        if (s_screen_dimmed) {
            s_screen_dimmed = 0U;
            t3_bsp_backlight_set(s_cfg.brightness);
            s_wake_eat = 1U;
        }
    } else {
        s_idle_ticks++;
        if (s_cfg.screen_off_mode != 0U && !s_screen_dimmed) {
            u32 limit = (s_cfg.screen_off_mode == 1U) ? 600U : 3000U;
            if (s_idle_ticks >= limit) {
                s_screen_dimmed = 1U;
                t3_bsp_backlight_set(5);
            }
        }
    }

    if (s_wake_eat) {
        if (keys == 0U) {
            s_wake_eat = 0U;
            s_prev_keys = 0U;
            s_l_ticks = 0U; s_r_ticks = 0U;
            s_l_long = 0U;  s_r_long = 0U;
            s_chord_armed = 0U;
        }
    } else {
        if ((keys & 0x03U) == 0x03U) {
            s_chord_armed = 1U;
        }
        if (s_chord_armed) {
            if (keys == 0U) {
                s_chord_armed = 0U;
                s_l_ticks = 0U; s_r_ticks = 0U;
                s_l_long = 0U;  s_r_long = 0U;
                buzz_ms(20);
                switch_page((s_page == PAGE_BIG) ? PAGE_LIVE : PAGE_BIG);
            }
        } else {
            if (keys & 0x01U) {
                s_r_ticks++;
                if (!s_r_long && s_r_ticks >= 8U) {
                    s_r_long = 1U;
                    handle_right_long();
                }
            } else {
                if ((s_prev_keys & 0x01U) && !s_r_long && s_r_ticks > 0U) {
                    buzz_ms(15);
                    switch_page((meter_page_t)((s_page + 1) % PAGE_COUNT));
                }
                s_r_ticks = 0U;
                s_r_long = 0U;
            }

            if (keys & 0x02U) {
                s_l_ticks++;
                if (!s_l_long && s_l_ticks >= 8U) {
                    s_l_long = 1U;
                    handle_left_long();
                }
            } else {
                if ((s_prev_keys & 0x02U) && !s_l_long && s_l_ticks > 0U) {
                    handle_left_short();
                }
                s_l_ticks = 0U;
                s_l_long = 0U;
            }
        }
        s_prev_keys = keys;
    }

    /* 1. INA226 Fast Sampling (100 ms) */
    static t3_meter_sample_t m;
    if (t3_bsp_read_ina226(&m) == 0 && m.valid) {
        s32 v_mv = (m.vbus_mv * s_cfg.v_gain_permille) / 1000;
        s32 raw_i = m.ibus_ma - s_cfg.ibus_zero_ma;
        s32 i_ma = (raw_i * s_cfg.i_gain_permille) / 1000;
        if (i_ma > -2 && i_ma < 2) i_ma = 0;

        s32 abs_i = (i_ma >= 0) ? i_ma : -i_ma;
        s32 p_mw = (v_mv * abs_i) / 1000;

        s_last_v_mv = v_mv;
        s_last_i_ma = i_ma;
        s_last_p_mw = p_mw;

        if (v_mv < s_v_min_mv) s_v_min_mv = v_mv;
        if (v_mv > s_v_max_mv) s_v_max_mv = v_mv;
        if (abs_i > s_i_max_ma) s_i_max_ma = abs_i;
        if (p_mw > s_p_max_mw) s_p_max_mw = p_mw;

        if (abs_i > 100 && v_mv < 4500) {
            if (!s_brownout_latched) {
                s_brownout_cnt++;
                s_brownout_latched = 1;
            }
        } else if (v_mv > 4650) {
            s_brownout_latched = 0;
        }

        if (abs_i > 150) s_full_seen_load = 1;

        if (abs_i > 0) {
            bank->uptime_ticks++;
            if (i_ma >= 0) {
                bank->mah_out_uahs += (u64)abs_i * 100ULL;
                bank->wh_out_uwhs  += (u64)p_mw * 100ULL;
            } else {
                bank->mah_in_uahs  += (u64)abs_i * 100ULL;
                bank->wh_in_uwhs   += (u64)p_mw * 100ULL;
            }
        }

        /* Alarms check -> reflected cleanly in top-bar badge */
        s_last_alarm_short = NULL;
        if (s_cfg.alarms_on) {
            if (v_mv > s_cfg.alarm_ov_mv) {
                s_last_alarm_short = "OVP!"; s_last_alarm_col = 0x991B1B;
            } else if (abs_i > s_cfg.alarm_oc_ma) {
                s_last_alarm_short = "OCP!"; s_last_alarm_col = 0x991B1B;
            } else if (s_last_temp_dc > s_cfg.alarm_ot_deci_c) {
                s_last_alarm_short = "OTP!"; s_last_alarm_col = 0x991B1B;
            } else if (s_full_seen_load && s_cfg.alarm_full_ma > 0 && abs_i > 2 && abs_i < s_cfg.alarm_full_ma) {
                s_last_alarm_short = "FULL"; s_last_alarm_col = 0x166534;
            }
        }
        if (s_last_alarm_short && !s_alarm_latched) {
            buzz_ms(120);
            s_alarm_latched = 1;
        } else if (!s_last_alarm_short) {
            s_alarm_latched = 0;
        }

        /* Active Page UI Updates */
        if (s_page == PAGE_LIVE) {
            static char vs[16], is[16], ws[16], mbuf[28], wbuf[32], pkbuf[32], prbuf[32];
            fmt_fixed(vs, sizeof(vs), v_mv, " V", 3);
            fmt_fixed(is, sizeof(is), abs_i, " A", 3);
            fmt_fixed(ws, sizeof(ws), p_mw / 10, " W", 2);
            lv_label_set_text(s_lbl_live_v, vs);
            lv_label_set_text(s_lbl_live_i, is);
            lv_label_set_text(s_lbl_live_w, ws);
            lv_label_set_text(s_lbl_live_idir, (i_ma < 0) ? "<- IN" : "-> OUT");
            lv_obj_set_style_text_color(s_lbl_live_idir, lv_color_hex((i_ma < 0) ? 0xF472B6 : 0x38BDF8), LV_PART_MAIN);

            u32 mah_out = (u32)(bank->mah_out_uahs / 3600000ULL);
            u32 mah_in  = (u32)(bank->mah_in_uahs  / 3600000ULL);
            u64 wh_uwhs = bank->wh_out_uwhs + bank->wh_in_uwhs;
            u32 wh_c    = (u32)(wh_uwhs / 36000000ULL);
            u32 bv_mv   = BAT_VOL_MV[s_cfg.bat_vol_idx];
            u32 bat_mah = (u32)((wh_uwhs * (u64)s_cfg.bat_eff_pct * 10ULL) / (3600000ULL * (u64)bv_mv));

            lv_snprintf(mbuf, sizeof(mbuf), "+%lu/-%lumAh", (unsigned long)mah_out, (unsigned long)mah_in);
            lv_snprintf(wbuf, sizeof(wbuf), "%lu.%02luWh  %lumAh", (unsigned long)(wh_c / 100U), (unsigned long)(wh_c % 100U), (unsigned long)bat_mah);
            lv_label_set_text(s_lbl_live_mah, mbuf);
            lv_label_set_text(s_lbl_live_wh,  wbuf);

            u32 sec = bank->uptime_ticks / 10U;
            s32 pmax_cw = s_p_max_mw / 10;
            lv_snprintf(pkbuf, sizeof(pkbuf), "%ld.%02ldW  %02lu:%02lu:%02lu",
                        (long)(pmax_cw / 100), (long)(pmax_cw % 100),
                        (unsigned long)(sec / 3600U), (unsigned long)((sec % 3600U) / 60U), (unsigned long)(sec % 60U));
            lv_label_set_text(s_lbl_live_pk, pkbuf);

            lv_snprintf(prbuf, sizeof(prbuf), "%s  %ld.%ldC",
                        detect_usb_proto(v_mv, s_last_dp_mv, s_last_dm_mv),
                        (long)(s_last_temp_dc / 10),
                        (long)((s_last_temp_dc >= 0 ? s_last_temp_dc : -s_last_temp_dc) % 10));
            lv_label_set_text(s_lbl_live_proto, prbuf);
        } else if (s_page == PAGE_BIG) {
            static char bvs[16], bis[16], bws[16], bstat[36];
            fmt_fixed(bvs, sizeof(bvs), v_mv, "V", 2);
            fmt_fixed(bis, sizeof(bis), abs_i, "A", 2);
            fmt_fixed(bws, sizeof(bws), p_mw / 10, "W", 2);
            lv_label_set_text(s_lbl_big_v, bvs);
            lv_label_set_text(s_lbl_big_i, bis);
            lv_label_set_text(s_lbl_big_w, bws);
            lv_label_set_text(s_lbl_big_idir, (i_ma < 0) ? "IN" : "OUT");
            lv_obj_set_style_text_color(s_lbl_big_idir, lv_color_hex((i_ma < 0) ? 0xF472B6 : 0x38BDF8), LV_PART_MAIN);
            lv_snprintf(bstat, sizeof(bstat), "%s  |  %ld.%ldC  |  Bank %c",
                        detect_usb_proto(v_mv, s_last_dp_mv, s_last_dm_mv),
                        (long)(s_last_temp_dc / 10),
                        (long)((s_last_temp_dc >= 0 ? s_last_temp_dc : -s_last_temp_dc) % 10),
                        'A' + s_cfg.active_bank);
            lv_label_set_text(s_lbl_big_stat, bstat);
        } else if (s_page == PAGE_RING) {
            static char rws[16], rmx[16], rva[28], ren[32];
            u16 rmax = RING_MAX_W[s_cfg.ring_max_idx];
            s32 pct = (p_mw / 10) / (s32)rmax;
            if (pct > 100) pct = 100;
            if (pct < 0) pct = 0;
            u32 acol = (pct >= 85) ? 0xEF4444 : ((pct >= 60) ? 0xFACC15 : 0x22C55E);
            lv_obj_set_style_arc_color(s_ring_arc, lv_color_hex(acol), LV_PART_INDICATOR);
            lv_arc_set_value(s_ring_arc, (int16_t)pct);

            fmt_fixed(rws, sizeof(rws), p_mw / 10, "W", 2);
            lv_label_set_text(s_lbl_ring_w, rws);
            lv_snprintf(rmx, sizeof(rmx), "MAX %uW", (unsigned)rmax);
            lv_label_set_text(s_lbl_ring_max, rmx);

            static char vs1[14], is1[14];
            fmt_fixed(vs1, sizeof(vs1), v_mv, "V", 3);
            fmt_fixed(is1, sizeof(is1), abs_i, "A", 3);
            lv_snprintf(rva, sizeof(rva), "%s   %s", vs1, is1);
            lv_label_set_text(s_lbl_ring_va, rva);

            u32 mah_tot = (u32)((bank->mah_out_uahs + bank->mah_in_uahs) / 3600000ULL);
            u32 wh_c    = (u32)((bank->wh_out_uwhs + bank->wh_in_uwhs) / 36000000ULL);
            lv_snprintf(ren, sizeof(ren), "%lumAh  |  %lu.%02luWh", (unsigned long)mah_tot, (unsigned long)(wh_c / 100U), (unsigned long)(wh_c % 100U));
            lv_label_set_text(s_lbl_ring_eng, ren);
        }

        if ((s_tick_div % 10U) == 0U) {
            update_frame_bars();
            send_atorch_gatt_telemetry();
        }

        /* Curve sampling according to selected timebase */
        u16 tb_div = (s_curve_tb == 0) ? 2U : ((s_curve_tb == 1) ? 10U : 50U);
        if ((s_tick_div % tb_div) == 0U) {
            memmove(&s_curve_hist[0], &s_curve_hist[1], sizeof(curve_sample_t) * (CURVE_PTS - 1));
            s_curve_hist[CURVE_PTS - 1].v_mv  = (v_mv > 0) ? (u16)v_mv : 0U;
            s_curve_hist[CURVE_PTS - 1].i_ma  = (s16)i_ma;
            s_curve_hist[CURVE_PTS - 1].dp_mv = (u16)(s_last_dp_mv > 0 ? s_last_dp_mv : 0);
            s_curve_hist[CURVE_PTS - 1].dm_mv = (u16)(s_last_dm_mv > 0 ? s_last_dm_mv : 0);
            if (s_page == PAGE_CURVE) {
                update_curve_view();
            }
        }
    }

    /* 2. SCOPE & AUDIO fast refresh */
    if (s_page == PAGE_SCOPE && (s_tick_div % 2U) == 0U) {
        update_scope_view();
    } else if (s_page == PAGE_AUDIO) {
        update_audio_view();
    } else if (s_page == PAGE_CABLE && (s_tick_div % 3U) == 0U) {
        refresh_cable_ui();
    }

    /* 3. D+/D- & NTC every 500 ms */
    if ((s_tick_div % 5U) == 0U) {
        t3_bsp_read_usb_dp_dm(&s_last_dp_mv, &s_last_dm_mv);
        t3_bsp_read_ntc_deci_c(&s_last_temp_dc);
    }

    /* 4. Barometer & SC7A20 (every 200 ms) */
    if ((s_tick_div % 2U) == 0U) {
        if (s_tilt_cd > 0U) s_tilt_cd--;
        static t3_baro_sample_t baro;
        if (t3_bsp_read_baro(&baro, s_cfg.sea_level_pa) == 0 && baro.valid) {
            s_last_baro_pa = baro.pressure_pa;
            if (s_page == PAGE_ENV && s_lbl_env_baro) {
                static char pbuf[24], abuf[24], dbuf[32];
                lv_snprintf(pbuf, sizeof(pbuf), "%lu.%luhPa",
                            (unsigned long)(baro.pressure_pa / 100U),
                            (unsigned long)((baro.pressure_pa % 100U) / 10U));
                s32 adm = baro.altitude_dm;
                lv_snprintf(abuf, sizeof(abuf), "Alt: %s%ld.%ldm",
                            (adm < 0) ? "-" : "",
                            (long)((adm < 0 ? -adm : adm) / 10),
                            (long)((adm < 0 ? -adm : adm) % 10));
                lv_label_set_text(s_lbl_env_baro, pbuf);
                lv_label_set_text(s_lbl_env_alt, abuf);

                lv_label_set_text(s_lbl_env_proto, detect_usb_proto(s_last_v_mv, s_last_dp_mv, s_last_dm_mv));
                lv_snprintf(dbuf, sizeof(dbuf), "D+:%ld.%02ldV  D-:%ld.%02ldV  NTC:%ld.%ldC",
                            (long)(s_last_dp_mv / 1000), (long)((s_last_dp_mv % 1000) / 10),
                            (long)(s_last_dm_mv / 1000), (long)((s_last_dm_mv % 1000) / 10),
                            (long)(s_last_temp_dc / 10), (long)((s_last_temp_dc >= 0 ? s_last_temp_dc : -s_last_temp_dc) % 10));
                lv_label_set_text(s_lbl_env_dpdm, dbuf);
            }
        }

        static t3_accel_sample_t acc;
        if (t3_bsp_read_sc7a20(&acc) == 0 && acc.valid) {
            if (s_page == PAGE_ENV && s_obj_bubble) {
                int bx = 32 + (acc.ax * 26) / 1024;
                int by = 32 - (acc.ay * 26) / 1024;
                if (bx < 4) bx = 4; if (bx > 60) bx = 60;
                if (by < 4) by = 4; if (by > 60) by = 60;
                lv_obj_set_pos(s_obj_bubble, bx, by);
                u8 level = (acc.ax > -45 && acc.ax < 45 && acc.ay > -45 && acc.ay < 45);
                lv_obj_set_style_bg_color(s_obj_bubble, lv_color_hex(level ? 0x4ADE80 : 0x38BDF8), LV_PART_MAIN);
                static char tbuf[24];
                lv_snprintf(tbuf, sizeof(tbuf), "X:%d Y:%d%s",
                            (int)(acc.ax / 11), (int)(acc.ay / 11),
                            s_cfg.tilt_nav_on ? " [T]" : "");
                lv_label_set_text(s_lbl_env_tilt, tbuf);
            }
            if (s_cfg.tilt_nav_on) {
                if (acc.ax > -250 && acc.ax < 250) {
                    s_tilt_armed = 1;
                } else if (s_tilt_armed && s_tilt_cd == 0) {
                    if (acc.ax > 550) {
                        s_tilt_armed = 0; s_tilt_cd = 6; buzz_ms(15);
                        switch_page((meter_page_t)((s_page + 1) % PAGE_COUNT));
                    } else if (acc.ax < -550) {
                        s_tilt_armed = 0; s_tilt_cd = 6; buzz_ms(15);
                        switch_page((meter_page_t)((s_page + PAGE_COUNT - 1) % PAGE_COUNT));
                    }
                }
            }
        }
    }
}

/* --- Page Builders (240x200 clean canvas per page) --- */
static lv_obj_t *create_page_container(lv_obj_t *scr)
{
    lv_obj_t *p = lv_obj_create(scr);
    lv_obj_set_size(p, 240, 200);
    lv_obj_set_pos(p, 0, 22);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x0B1018), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(p, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(p, 0, LV_PART_MAIN);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

static void build_live_page(lv_obj_t *p)
{
    lv_obj_t *cv = make_card(p, 6, 4, 228, 38, 0x0F172A, 0x1E293B, 0x4ADE80);
    s_lbl_live_v = make_lbl(cv, 14, 3, 0x4ADE80, &lv_font_montserrat_28, "0.000 V");

    lv_obj_t *ci = make_card(p, 6, 46, 228, 38, 0x0F172A, 0x1E293B, 0x38BDF8);
    s_lbl_live_i    = make_lbl(ci, 14, 3, 0x38BDF8, &lv_font_montserrat_28, "0.000 A");
    s_lbl_live_idir = make_lbl(ci, 168, 11, 0x38BDF8, &lv_font_montserrat_12, "-> OUT");

    lv_obj_t *cw = make_card(p, 6, 88, 228, 38, 0x0F172A, 0x1E293B, 0xFACC15);
    s_lbl_live_w = make_lbl(cw, 14, 3, 0xFACC15, &lv_font_montserrat_28, "0.00 W");

    lv_obj_t *ce = make_card(p, 6, 130, 228, 32, 0x0F172A, 0x1E293B, 0);
    s_lbl_live_mah = make_lbl(ce, 8, 1, 0xE2E8F0, &lv_font_montserrat_12, "+0/-0mAh");
    s_lbl_live_wh  = make_lbl(ce, 8, 15, 0x94A3B8, &lv_font_montserrat_12, "0.00Wh  0mAh");

    lv_obj_t *cp = make_card(p, 6, 165, 228, 32, 0x0F172A, 0x1E293B, 0);
    s_lbl_live_pk    = make_lbl(cp, 8, 1, 0x94A3B8, &lv_font_montserrat_12, "0.00W  00:00:00");
    s_lbl_live_proto = make_lbl(cp, 8, 15, 0xF472B6, &lv_font_montserrat_12, "USB 5V  25.0C");
}

static void build_big_page(lv_obj_t *p)
{
    s_lbl_big_v    = make_lbl(p, 12, 8,   0x4ADE80, &t3_font_num44, "0.00V");
    s_lbl_big_i    = make_lbl(p, 12, 62,  0x38BDF8, &t3_font_num44, "0.00A");
    s_lbl_big_idir = make_lbl(p, 198, 78, 0x38BDF8, &lv_font_montserrat_14, "OUT");
    s_lbl_big_w    = make_lbl(p, 12, 116, 0xFACC15, &t3_font_num44, "0.00W");

    lv_obj_t *div = lv_obj_create(p);
    lv_obj_set_size(div, 216, 1);
    lv_obj_set_pos(div, 12, 172);
    lv_obj_set_style_bg_color(div, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_border_width(div, 0, LV_PART_MAIN);
    lv_obj_clear_flag(div, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_big_stat = make_lbl(p, 12, 178, 0x94A3B8, &lv_font_montserrat_12, "USB 5V  |  25.0C  |  Bank A");
}

static void build_ring_page(lv_obj_t *p)
{
    s_ring_arc = lv_arc_create(p);
    lv_obj_set_size(s_ring_arc, 144, 144);
    lv_obj_set_pos(s_ring_arc, 48, 4);
    lv_arc_set_rotation(s_ring_arc, 135);
    lv_arc_set_bg_angles(s_ring_arc, 0, 270);
    lv_arc_set_range(s_ring_arc, 0, 100);
    lv_arc_set_value(s_ring_arc, 0);
    lv_obj_remove_style(s_ring_arc, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(s_ring_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_color(s_ring_arc, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring_arc, 13, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring_arc, lv_color_hex(0x22C55E), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(s_ring_arc, 13, LV_PART_INDICATOR);

    s_lbl_ring_w = lv_label_create(p);
    lv_obj_set_style_text_font(s_lbl_ring_w, &lv_font_montserrat_28, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_ring_w, lv_color_hex(0xFACC15), LV_PART_MAIN);
    lv_label_set_text(s_lbl_ring_w, "0.00W");
    lv_obj_set_width(s_lbl_ring_w, 130);
    lv_obj_set_style_text_align(s_lbl_ring_w, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_pos(s_lbl_ring_w, 55, 58);

    s_lbl_ring_max = lv_label_create(p);
    lv_obj_set_style_text_font(s_lbl_ring_max, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_ring_max, lv_color_hex(0x94A3B8), LV_PART_MAIN);
    lv_label_set_text(s_lbl_ring_max, "MAX 65W");
    lv_obj_set_width(s_lbl_ring_max, 110);
    lv_obj_set_style_text_align(s_lbl_ring_max, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_pos(s_lbl_ring_max, 65, 92);

    lv_obj_t *c = make_card(p, 8, 152, 224, 44, 0x0F172A, 0x1E293B, 0);
    s_lbl_ring_va  = make_lbl(c, 10, 4,  0xE2E8F0, &lv_font_montserrat_14, "0.000V   0.000A");
    s_lbl_ring_eng = make_lbl(c, 10, 24, 0x38BDF8, &lv_font_montserrat_12, "0mAh  |  0.00Wh");
}

static void build_scope_page(lv_obj_t *p)
{
    lv_obj_t *vp = make_card(p, 6, 4, 228, 128, 0x05080F, 0x334155, 0);
    add_grid(vp, 228, 128, 8, 4);

    s_osc_line = lv_line_create(vp);
    lv_obj_set_pos(s_osc_line, 0, 0);
    lv_obj_set_size(s_osc_line, 226, 126);
    lv_obj_set_style_line_color(s_osc_line, lv_color_hex(0x22C55E), LV_PART_MAIN);
    lv_obj_set_style_line_width(s_osc_line, 2, LV_PART_MAIN);
    lv_obj_set_style_line_rounded(s_osc_line, true, LV_PART_MAIN);

    s_lbl_osc_scale = make_lbl(vp, 4, 2, 0x94A3B8, &lv_font_montserrat_12, "AUTO 10mV/");
    s_lbl_osc_run   = make_lbl(vp, 186, 2, 0x4ADE80, &lv_font_montserrat_12, "RUN");

    lv_obj_t *c = make_card(p, 6, 136, 228, 60, 0x0F172A, 0x1E293B, 0);
    s_lbl_osc_vpp  = make_lbl(c, 8, 6,  0xE2E8F0, &lv_font_montserrat_14, "Vpp:0mV  Avg:0mV");
    s_lbl_osc_freq = make_lbl(c, 8, 32, 0x38BDF8, &lv_font_montserrat_14, "0 Hz");

    s_osc_pill = lv_obj_create(c);
    lv_obj_set_size(s_osc_pill, 72, 22);
    lv_obj_set_pos(s_osc_pill, 146, 30);
    lv_obj_set_style_bg_color(s_osc_pill, lv_color_hex(0x16A34A), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_osc_pill, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_osc_pill, 11, LV_PART_MAIN);
    lv_obj_clear_flag(s_osc_pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_lbl_osc_psu = lv_label_create(s_osc_pill);
    lv_obj_set_style_text_font(s_lbl_osc_psu, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_osc_psu, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_label_set_text(s_lbl_osc_psu, "CLEAN");
    lv_obj_center(s_lbl_osc_psu);
}

static void build_curve_page(lv_obj_t *p)
{
    lv_obj_t *vp = make_card(p, 6, 4, 228, 128, 0x05080F, 0x334155, 0);
    add_grid(vp, 228, 128, 6, 4);

    s_curve_line1 = lv_line_create(vp);
    lv_obj_set_pos(s_curve_line1, 0, 0);
    lv_obj_set_size(s_curve_line1, 226, 126);
    lv_obj_set_style_line_color(s_curve_line1, lv_color_hex(0xFACC15), LV_PART_MAIN);
    lv_obj_set_style_line_width(s_curve_line1, 2, LV_PART_MAIN);

    s_curve_line2 = lv_line_create(vp);
    lv_obj_set_pos(s_curve_line2, 0, 0);
    lv_obj_set_size(s_curve_line2, 226, 126);
    lv_obj_set_style_line_color(s_curve_line2, lv_color_hex(0x38BDF8), LV_PART_MAIN);
    lv_obj_set_style_line_width(s_curve_line2, 2, LV_PART_MAIN);

    s_lbl_crv_mode = make_lbl(vp, 4, 2, 0xE2E8F0, &lv_font_montserrat_12, "V(Y) / A(C)");
    s_lbl_crv_tb   = make_lbl(vp, 194, 2, 0x38BDF8, &lv_font_montserrat_12, "30s");

    lv_obj_t *c = make_card(p, 6, 136, 228, 60, 0x0F172A, 0x1E293B, 0);
    s_lbl_crv_stat = make_lbl(c, 8, 10, 0xE2E8F0, &lv_font_montserrat_12, "V:0.00..0.00V  Ip:0.00A  Drp:0");
    lv_label_set_long_mode(s_lbl_crv_stat, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_lbl_crv_stat, 212);
}

static void build_cable_page(lv_obj_t *p)
{
    lv_obj_t *c1 = make_card(p, 6, 4, 228, 88, 0x0F172A, 0x1E293B, 0x0284C7);
    s_lbl_cbl_len  = make_lbl(c1, 14, 6,  0xFACC15, &lv_font_montserrat_14, "Cable: 1.0m");
    s_lbl_cbl_v0   = make_lbl(c1, 14, 30, 0xE2E8F0, &lv_font_montserrat_14, "Step 1 V0: -- (Press L)");
    s_lbl_cbl_load = make_lbl(c1, 14, 54, 0x94A3B8, &lv_font_montserrat_12, "Step 2 Load: wait V0");

    lv_obj_t *c2 = make_card(p, 6, 98, 228, 96, 0x0F172A, 0x1E293B, 0x22C55E);
    s_lbl_cbl_res = make_lbl(c2, 14, 10, 0x4ADE80, &lv_font_montserrat_28, "--- mOhm");

    s_cbl_pill = lv_obj_create(c2);
    lv_obj_set_size(s_cbl_pill, 196, 26);
    lv_obj_set_pos(s_cbl_pill, 16, 56);
    lv_obj_set_style_bg_color(s_cbl_pill, lv_color_hex(0x334155), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_cbl_pill, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_cbl_pill, 6, LV_PART_MAIN);
    lv_obj_clear_flag(s_cbl_pill, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_lbl_cbl_qual = lv_label_create(s_cbl_pill);
    lv_obj_set_style_text_font(s_lbl_cbl_qual, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_cbl_qual, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_label_set_text(s_lbl_cbl_qual, "READY");
    lv_obj_center(s_lbl_cbl_qual);
}

static void build_env_page(lv_obj_t *p)
{
    lv_obj_t *cu = make_card(p, 6, 4, 228, 52, 0x0F172A, 0x1E293B, 0xF472B6);
    s_lbl_env_proto = make_lbl(cu, 14, 4,  0xF472B6, &lv_font_montserrat_20, "USB 5V");
    s_lbl_env_dpdm  = make_lbl(cu, 14, 28, 0x38BDF8, &lv_font_montserrat_12, "D+:0.00V  D-:0.00V  NTC:25.0C");

    lv_obj_t *cb = make_card(p, 6, 62, 134, 132, 0x0F172A, 0x1E293B, 0x4ADE80);
    make_lbl(cb, 14, 8, 0x94A3B8, &lv_font_montserrat_12, "BAROMETER");
    s_lbl_env_baro = make_lbl(cb, 14, 30, 0x4ADE80, &lv_font_montserrat_20, "-- hPa");
    s_lbl_env_alt  = make_lbl(cb, 14, 62, 0xE2E8F0, &lv_font_montserrat_14, "Alt: -- m");
    s_lbl_env_tilt = make_lbl(cb, 14, 98, 0x38BDF8, &lv_font_montserrat_12, "X:0 Y:0");

    lv_obj_t *lvl = lv_obj_create(p);
    lv_obj_set_size(lvl, 76, 76);
    lv_obj_set_pos(lvl, 152, 74);
    lv_obj_set_style_bg_color(lvl, lv_color_hex(0x05080F), LV_PART_MAIN);
    lv_obj_set_style_border_color(lvl, lv_color_hex(0x475569), LV_PART_MAIN);
    lv_obj_set_style_border_width(lvl, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(lvl, 38, LV_PART_MAIN);
    lv_obj_set_style_pad_all(lvl, 0, LV_PART_MAIN);
    lv_obj_clear_flag(lvl, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *ch = lv_obj_create(lvl);
    lv_obj_set_size(ch, 72, 1); lv_obj_set_pos(ch, 0, 36);
    lv_obj_set_style_bg_color(ch, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_border_width(ch, 0, LV_PART_MAIN);

    lv_obj_t *cv = lv_obj_create(lvl);
    lv_obj_set_size(cv, 1, 72); lv_obj_set_pos(cv, 36, 0);
    lv_obj_set_style_bg_color(cv, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_border_width(cv, 0, LV_PART_MAIN);

    s_obj_bubble = lv_obj_create(lvl);
    lv_obj_set_size(s_obj_bubble, 12, 12);
    lv_obj_set_pos(s_obj_bubble, 32, 32);
    lv_obj_set_style_bg_color(s_obj_bubble, lv_color_hex(0x4ADE80), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_obj_bubble, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_obj_bubble, 6, LV_PART_MAIN);

    make_lbl(p, 160, 162, 0x64748B, &lv_font_montserrat_12, "LEVEL");
}

static void build_audio_page(lv_obj_t *p)
{
    lv_obj_t *ct = make_card(p, 6, 4, 228, 66, 0x0F172A, 0x1E293B, 0x38BDF8);
    s_lbl_aud_db = make_lbl(ct, 14, 8, 0xE2E8F0, &t3_font_num44, "42");
    make_lbl(ct, 74, 30, 0x94A3B8, &lv_font_montserrat_14, "dB");

    s_aud_pill = lv_obj_create(ct);
    lv_obj_set_size(s_aud_pill, 78, 22);
    lv_obj_set_pos(s_aud_pill, 138, 10);
    lv_obj_set_style_bg_color(s_aud_pill, lv_color_hex(0x0284C7), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_aud_pill, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s_aud_pill, 11, LV_PART_MAIN);
    s_lbl_aud_rate = lv_label_create(s_aud_pill);
    lv_obj_set_style_text_font(s_lbl_aud_rate, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_lbl_aud_rate, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_label_set_text(s_lbl_aud_rate, "NORMAL");
    lv_obj_center(s_lbl_aud_rate);

    s_lbl_aud_baro = make_lbl(ct, 138, 40, 0x94A3B8, &lv_font_montserrat_12, "MIC 16kHz");

    lv_obj_t *sp = make_card(p, 6, 76, 228, 118, 0x05080F, 0x334155, 0);
    for (int i = 0; i < 16; i++) {
        s_aud_bars[i] = lv_obj_create(sp);
        lv_obj_set_size(s_aud_bars[i], 10, 4);
        lv_obj_set_pos(s_aud_bars[i], 4 + i * 14, 92);
        lv_obj_set_style_bg_color(s_aud_bars[i], lv_color_hex(0x22C55E), LV_PART_MAIN);
        lv_obj_set_style_border_width(s_aud_bars[i], 0, LV_PART_MAIN);
        lv_obj_set_style_radius(s_aud_bars[i], 2, LV_PART_MAIN);

        s_aud_caps[i] = lv_obj_create(sp);
        lv_obj_set_size(s_aud_caps[i], 10, 2);
        lv_obj_set_pos(s_aud_caps[i], 4 + i * 14, 88);
        lv_obj_set_style_bg_color(s_aud_caps[i], lv_color_hex(0xE2E8F0), LV_PART_MAIN);
        lv_obj_set_style_border_width(s_aud_caps[i], 0, LV_PART_MAIN);
    }
    make_lbl(sp, 6, 100, 0x64748B, &lv_font_montserrat_12, "250Hz                       Spectrum                      7.7kHz");
}

static void build_setup_page(lv_obj_t *p)
{
    static const char *const NAMES[SETUP_ITEM_COUNT] = {
        "Brightness", "Screen Off", "Haptics", "Tilt Nav",
        "BLE GATT", "Alarms", "Active Bank", "Bat Calc V",
        "Bat Calc Eff", "Zero Current", "Load OEM Cal", "USB UBOOT"
    };

    s_setup_list = lv_obj_create(p);
    lv_obj_set_size(s_setup_list, 232, 192);
    lv_obj_set_pos(s_setup_list, 4, 4);
    lv_obj_set_style_bg_color(s_setup_list, lv_color_hex(0x0B1018), LV_PART_MAIN);
    lv_obj_set_style_border_width(s_setup_list, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_setup_list, 2, LV_PART_MAIN);

    for (int i = 0; i < SETUP_ITEM_COUNT; i++) {
        lv_obj_t *row = lv_obj_create(s_setup_list);
        lv_obj_set_size(row, 224, 28);
        lv_obj_set_pos(row, 2, i * 31);
        lv_obj_set_style_radius(row, 5, LV_PART_MAIN);
        lv_obj_set_style_pad_all(row, 0, LV_PART_MAIN);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

        make_lbl(row, 10, 5, 0xE2E8F0, &lv_font_montserrat_14, NAMES[i]);
        lv_obj_t *val = lv_label_create(row);
        lv_obj_set_style_text_font(val, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_style_text_color(val, lv_color_hex(0x38BDF8), LV_PART_MAIN);
        lv_obj_set_width(val, 96);
        lv_obj_set_style_text_align(val, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
        lv_obj_set_pos(val, 118, 5);

        s_setup_rows[i] = row;
        s_setup_vals[i] = val;
    }
    refresh_setup_values();
    update_setup_focus();
}

void t3_meter_app_create(void)
{
    t3_bsp_init();
    vm_load();
    t3_bsp_backlight_set(s_cfg.brightness);

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1018), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 22 px Top Header */
    lv_obj_t *hdr = lv_obj_create(scr);
    lv_obj_set_size(hdr, 240, 22);
    lv_obj_set_pos(hdr, 0, 0);
    lv_obj_set_style_bg_color(hdr, lv_color_hex(0x111827), LV_PART_MAIN);
    lv_obj_set_style_border_width(hdr, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(hdr, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(hdr, 0, LV_PART_MAIN);
    lv_obj_clear_flag(hdr, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_hdr_title = make_lbl(hdr, 6, 3, 0x38BDF8, &lv_font_montserrat_14, "LIVE");
    for (int i = 0; i < PAGE_COUNT; i++) {
        s_hdr_dots[i] = lv_obj_create(hdr);
        lv_obj_set_size(s_hdr_dots[i], 6, 6);
        lv_obj_set_pos(s_hdr_dots[i], 70 + i * 10, 8);
        lv_obj_set_style_radius(s_hdr_dots[i], 3, LV_PART_MAIN);
        lv_obj_set_style_border_width(s_hdr_dots[i], 0, LV_PART_MAIN);
        lv_obj_clear_flag(s_hdr_dots[i], LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    s_hdr_badge = lv_label_create(hdr);
    lv_obj_set_style_text_font(s_hdr_badge, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_width(s_hdr_badge, 68);
    lv_obj_set_style_text_align(s_hdr_badge, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_obj_set_pos(s_hdr_badge, 166, 4);

    for (int i = 0; i < PAGE_COUNT; i++) {
        s_pages[i] = create_page_container(scr);
    }

    build_live_page(s_pages[PAGE_LIVE]);
    build_big_page(s_pages[PAGE_BIG]);
    build_ring_page(s_pages[PAGE_RING]);
    build_scope_page(s_pages[PAGE_SCOPE]);
    build_curve_page(s_pages[PAGE_CURVE]);
    build_cable_page(s_pages[PAGE_CABLE]);
    build_env_page(s_pages[PAGE_ENV]);
    build_audio_page(s_pages[PAGE_AUDIO]);
    build_setup_page(s_pages[PAGE_SETUP]);

    /* 18 px Bottom 2-Button Softkey Bar */
    lv_obj_t *ftr = lv_obj_create(scr);
    lv_obj_set_size(ftr, 240, 18);
    lv_obj_set_pos(ftr, 0, 222);
    lv_obj_set_style_bg_color(ftr, lv_color_hex(0x111827), LV_PART_MAIN);
    lv_obj_set_style_border_width(ftr, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(ftr, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(ftr, 0, LV_PART_MAIN);
    lv_obj_clear_flag(ftr, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);

    s_ftr_left  = make_lbl(ftr, 6, 2, 0x94A3B8, &lv_font_montserrat_12, "L:Bank / ZeroI");
    s_ftr_right = lv_label_create(ftr);
    lv_obj_set_style_text_font(s_ftr_right, &lv_font_montserrat_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ftr_right, lv_color_hex(0x94A3B8), LV_PART_MAIN);
    lv_obj_set_width(s_ftr_right, 108);
    lv_obj_set_style_text_align(s_ftr_right, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
    lv_obj_set_pos(s_ftr_right, 126, 2);

    switch_page(PAGE_LIVE);
    meter_tick_cb(NULL);
    lv_timer_create(meter_tick_cb, 100, NULL);
    lv_timer_create(touch_poll_cb, 25, NULL);
}

void jl_gui_init(void)
{
    t3_meter_app_create();
}
