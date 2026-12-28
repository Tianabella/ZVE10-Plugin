#include "zvp_ui_internal.h"
#if !defined(ZVP_HOST_TEST)
#include "../hal/zvp_hal.h"
#endif

/* ============================================================================
 * 右上角合并状态浮窗（极简无边框，按需重绘）
 *
 * 右上角单行温度浮窗，右侧对齐到原厂电量位，取消方框背景与边框，
 * 取消“机身/电池”等文字标签，用颜色区分两路温度：
 *   [31.6°] [36.7°]
 *   - 机身温度：白（≥50.0°C 琥珀，≥60.0°C 红）
 *   - 电池温度：绿（≥45.0°C 琥珀，≥55.0°C 红）
 * 无底色时用 4 向 1px 黑色文字副本描边保证在画面上的可读性。
 * 仅文本/颜色/位置/显隐变化时置 redraw_pending，由主循环按需渲染。
 * ========================================================================== */
#define ZVP_OV_WIN_W      264
#define ZVP_OV_WIN_H      30
#define ZVP_OV_WIN_Y      42
#define ZVP_OV_WIN_RIGHT  628   /* 原厂右上角电池图标右缘（458 + 170） */
#define ZVP_OV_WIN_X      (ZVP_OV_WIN_RIGHT - ZVP_OV_WIN_W)
#define ZVP_OV_TEXT_Y     5
#define ZVP_OV_PAD_R      2

#if ZVP_FEAT_LUT
/* 左下角当前滤镜名浮窗：紧贴原厂底部拍照参数栏（y=428..479）上沿 */
#define ZVP_OV_LUT_X      12
#define ZVP_OV_LUT_Y      398
#define ZVP_OV_LUT_W      200
#define ZVP_OV_LUT_H      30
#define ZVP_OV_LUT_TEXT_X 1
#endif

#if ZVP_FEAT_HIRES
/* Tiempo real de grabacion sobre el contador original de Sony (estilo nativo) */
#define ZVP_OV_REC_X      136
#define ZVP_OV_REC_Y      4
#define ZVP_OV_REC_W      104
#define ZVP_OV_REC_H      28
#define ZVP_REC_POS_PATH    "/setting/zvp/rec_pos.txt"
#define ZVP_REC_POS_SD_PATH "B:/ZVP/REC_POS.TXT"
#endif

enum {
    OV_AWBL = 0,
    OV_BOX,
    OV_BATT,
    OV_ITEM_CNT
};

typedef struct {
    lv_obj_t *lbl;
    lv_obj_t *sh[4];
    int32_t   last_x;
    int32_t   w;
    uint32_t  col_rgb;
    bool      vis;
    bool      shown_flag;
} ov_item_t;

typedef struct {
    lv_obj_t *win;
    ov_item_t it[OV_ITEM_CNT];
    bool      shown;
#if ZVP_FEAT_LUT
    lv_obj_t *lut_win;
    ov_item_t lut_it;
    bool      lut_shown;
#endif
#if ZVP_FEAT_HIRES
    lv_obj_t *rec_win;
    lv_obj_t *rec_lbl;
    bool      rec_shown;
    uint64_t  rec_last_ms;
    uint32_t  rec_free_mb;
    bool      rec_free_ok;
    int32_t   rec_x;
    int32_t   rec_y;
    int32_t   rec_w;
    int32_t   rec_h;
    /* Micro-calibrador temporal (se elimina al fijar coordenadas finales) */
    lv_obj_t *rec_cal_panel;
    lv_obj_t *rec_cal_info;
    lv_obj_t *rec_cal_step_lbl;
    int32_t   rec_cal_step;
    bool      rec_cal_active;
#endif
    bool      pending;
} ov_state_t;

static ov_state_t s_ov;

static const int32_t k_sh_dx[4] = { -1, 1, 0, 0 };
static const int32_t k_sh_dy[4] = { 0, 0, -1, 1 };

static uint32_t ov_rgb(lv_color_t c)
{
    return ((uint32_t)c.red << 16) | ((uint32_t)c.green << 8) | (uint32_t)c.blue;
}

static lv_obj_t *ov_make_lbl(lv_obj_t *parent, lv_color_t col)
{
    lv_obj_t *l = zvp_ui_make_label(parent, "", &zvp_font_zh18, col);
    lv_obj_set_pos(l, 0, ZVP_OV_TEXT_Y);
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    return l;
}

static void ov_item_build(ov_item_t *it, lv_obj_t *parent, lv_color_t col)
{
    memset(it, 0, sizeof(*it));
    it->last_x = -9999;
    /* 4 向黑色描边副本先建（在下层），主文字后建（在上层） */
    for (int k = 0; k < 4; ++k) {
        it->sh[k] = ov_make_lbl(parent, ZVP_COLOR_BG_BLACK);
    }
    it->lbl = ov_make_lbl(parent, col);
    it->col_rgb = ov_rgb(col);
}

#if ZVP_FEAT_HIRES
static void rec_apply_geom(void)
{
    if (s_ov.rec_x < 0) s_ov.rec_x = 0;
    if (s_ov.rec_x > 580) s_ov.rec_x = 580;
    if (s_ov.rec_y < 0) s_ov.rec_y = 0;
    if (s_ov.rec_y > 120) s_ov.rec_y = 120;
    if (s_ov.rec_w < 48) s_ov.rec_w = 48;
    if (s_ov.rec_w > 220) s_ov.rec_w = 220;
    if (s_ov.rec_h < 20) s_ov.rec_h = 20;
    if (s_ov.rec_h > 64) s_ov.rec_h = 64;
    if (s_ov.rec_win) {
        lv_obj_set_pos(s_ov.rec_win, s_ov.rec_x, s_ov.rec_y);
        lv_obj_set_size(s_ov.rec_win, s_ov.rec_w, s_ov.rec_h);
    }
    if (s_ov.rec_lbl) {
        int32_t ly = (s_ov.rec_h > 22) ? ((s_ov.rec_h - 22) / 2) : 0;
        lv_obj_set_pos(s_ov.rec_lbl, 6, ly);
        lv_obj_set_width(s_ov.rec_lbl, (s_ov.rec_w > 8) ? (s_ov.rec_w - 8) : s_ov.rec_w);
    }
    if (s_ov.rec_cal_info) {
        char buf[48];
        snprintf(buf, sizeof(buf), "X:%d  Y:%d  W:%d  H:%d",
                 (int)s_ov.rec_x, (int)s_ov.rec_y, (int)s_ov.rec_w, (int)s_ov.rec_h);
        lv_label_set_text(s_ov.rec_cal_info, buf);
    }
    s_ov.pending = true;
}

static void rec_load_pos(void)
{
    s_ov.rec_x = ZVP_OV_REC_X;
    s_ov.rec_y = ZVP_OV_REC_Y;
    s_ov.rec_w = ZVP_OV_REC_W;
    s_ov.rec_h = ZVP_OV_REC_H;
#if !defined(ZVP_HOST_TEST)
    char buf[64];
    size_t len = 0u;
    if (zvp_hal_read_file(ZVP_REC_POS_PATH, buf, sizeof(buf) - 1u, &len) == 0 && len > 0u) {
        buf[len] = '\0';
        int x = 0, y = 0, w = 0, h = 0;
        if (sscanf(buf, "%d %d %d %d", &x, &y, &w, &h) == 4) {
            s_ov.rec_x = x;
            s_ov.rec_y = y;
            s_ov.rec_w = w;
            s_ov.rec_h = h;
        }
    }
#endif
}

static void rec_save_pos(void)
{
    char buf[48];
    int n = snprintf(buf, sizeof(buf), "%d %d %d %d\n",
                     (int)s_ov.rec_x, (int)s_ov.rec_y, (int)s_ov.rec_w, (int)s_ov.rec_h);
    if (n <= 0) return;
#if !defined(ZVP_HOST_TEST)
    (void)zvp_hal_atomic_write_file("/setting/zvp", ZVP_REC_POS_PATH, buf, (size_t)n);
    (void)zvp_hal_atomic_write_file("B:/ZVP", ZVP_REC_POS_SD_PATH, buf, (size_t)n);
    zvp_logf("[rec_pos] saved X=%d Y=%d W=%d H=%d",
             (int)s_ov.rec_x, (int)s_ov.rec_y, (int)s_ov.rec_w, (int)s_ov.rec_h);
#endif
}

static void on_rec_cal_btn(lv_event_t *e)
{
    intptr_t code = (intptr_t)lv_event_get_user_data(e);
    int32_t st = (s_ov.rec_cal_step > 0) ? s_ov.rec_cal_step : 2;
    switch (code) {
    case 1: s_ov.rec_x -= st; break;
    case 2: s_ov.rec_x += st; break;
    case 3: s_ov.rec_y -= st; break;
    case 4: s_ov.rec_y += st; break;
    case 5: s_ov.rec_w -= st; break;
    case 6: s_ov.rec_w += st; break;
    case 7: s_ov.rec_h -= st; break;
    case 8: s_ov.rec_h += st; break;
    case 9:
        s_ov.rec_cal_step = (st == 1) ? 2 : ((st == 2) ? 8 : 1);
        if (s_ov.rec_cal_step_lbl) {
            char sb[16];
            snprintf(sb, sizeof(sb), "Paso:%dpx", (int)s_ov.rec_cal_step);
            lv_label_set_text(s_ov.rec_cal_step_lbl, sb);
        }
        s_ov.pending = true;
        return;
    case 10: {
        zvp_runtime_t *rt = zvp_runtime_get();
        if (rt) {
            zvp_ui_overlay_rec_cal_close(&rt->ui, true);
            rt->input.menu_visible = false;
            zvp_runtime_handle_action_mask(ZVP_ACT_CLOSE_MENU);
        }
        return;
    }
    default:
        return;
    }
    rec_apply_geom();
}

static lv_obj_t *rec_cal_make_btn(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h,
                                  const char *txt, intptr_t code, bool accent)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_size(b, w, h);
    zvp_ui_style_m1_mini_btn(b, accent ? ZVP_UI_TONE_AMBER : ZVP_UI_TONE_NEUTRAL);
    lv_obj_add_event_cb(b, on_rec_cal_btn, LV_EVENT_CLICKED, (void *)code);
    lv_obj_t *l = zvp_ui_make_label(b, txt, &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_center(l);
    return b;
}

static void rec_cal_build(lv_obj_t *scr)
{
    s_ov.rec_cal_step = 2;
    s_ov.rec_cal_panel = lv_obj_create(scr);
    lv_obj_set_pos(s_ov.rec_cal_panel, 60, 276);
    lv_obj_set_size(s_ov.rec_cal_panel, 520, 144);
    lv_obj_set_style_bg_color(s_ov.rec_cal_panel, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_ov.rec_cal_panel, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_ov.rec_cal_panel, ZVP_COLOR_M1_BORDER, 0);
    lv_obj_set_style_border_width(s_ov.rec_cal_panel, 1, 0);
    lv_obj_set_style_radius(s_ov.rec_cal_panel, 10, 0);
    lv_obj_set_style_pad_all(s_ov.rec_cal_panel, 0, 0);
    lv_obj_clear_flag(s_ov.rec_cal_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ov.rec_cal_panel, LV_OBJ_FLAG_HIDDEN);

    s_ov.rec_cal_info = zvp_ui_make_label(s_ov.rec_cal_panel, "", &zvp_font_zh18, ZVP_COLOR_WHITE);
    lv_obj_set_pos(s_ov.rec_cal_info, 14, 12);

    lv_obj_t *b_step = rec_cal_make_btn(s_ov.rec_cal_panel, 286, 8, 104, 34, "Paso:2px", 9, false);
    s_ov.rec_cal_step_lbl = lv_obj_get_child(b_step, 0);
    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 398, 8, 108, 34, "Guardar", 10, true);

    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 14,  50, 116, 38, "X -", 1, false);
    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 138, 50, 116, 38, "X +", 2, false);
    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 266, 50, 116, 38, "Y -", 3, false);
    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 390, 50, 116, 38, "Y +", 4, false);

    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 14,  96, 116, 38, "Ancho -", 5, false);
    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 138, 96, 116, 38, "Ancho +", 6, false);
    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 266, 96, 116, 38, "Alto -", 7, false);
    (void)rec_cal_make_btn(s_ov.rec_cal_panel, 390, 96, 116, 38, "Alto +", 8, false);
}
#endif

void zvp_ui_overlay_status_build(zvp_ui_t *ui, lv_obj_t *scr)
{
    (void)ui;
    memset(&s_ov, 0, sizeof(s_ov));

    s_ov.win = lv_obj_create(scr);
    lv_obj_set_pos(s_ov.win, ZVP_OV_WIN_X, ZVP_OV_WIN_Y);
    lv_obj_set_size(s_ov.win, ZVP_OV_WIN_W, ZVP_OV_WIN_H);
    lv_obj_set_style_bg_opa(s_ov.win, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ov.win, 0, 0);
    lv_obj_set_style_outline_width(s_ov.win, 0, 0);
    lv_obj_set_style_outline_opa(s_ov.win, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(s_ov.win, 0, 0);
    lv_obj_set_style_radius(s_ov.win, 0, 0);
    lv_obj_set_style_pad_all(s_ov.win, 0, 0);
    lv_obj_clear_flag(s_ov.win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_ov.win, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ov.win, LV_OBJ_FLAG_HIDDEN);

    ov_item_build(&s_ov.it[OV_AWBL], s_ov.win, ZVP_COLOR_FOCUS_AMBER);
    ov_item_build(&s_ov.it[OV_BOX], s_ov.win, ZVP_COLOR_WHITE);
    ov_item_build(&s_ov.it[OV_BATT], s_ov.win, ZVP_COLOR_TEXT_SUB_B1);

#if ZVP_FEAT_LUT
    s_ov.lut_win = lv_obj_create(scr);
    lv_obj_set_pos(s_ov.lut_win, ZVP_OV_LUT_X, ZVP_OV_LUT_Y);
    lv_obj_set_size(s_ov.lut_win, ZVP_OV_LUT_W, ZVP_OV_LUT_H);
    lv_obj_set_style_bg_opa(s_ov.lut_win, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ov.lut_win, 0, 0);
    lv_obj_set_style_outline_width(s_ov.lut_win, 0, 0);
    lv_obj_set_style_outline_opa(s_ov.lut_win, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(s_ov.lut_win, 0, 0);
    lv_obj_set_style_radius(s_ov.lut_win, 0, 0);
    lv_obj_set_style_pad_all(s_ov.lut_win, 0, 0);
    lv_obj_clear_flag(s_ov.lut_win, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_ov.lut_win, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ov.lut_win, LV_OBJ_FLAG_HIDDEN);

    ov_item_build(&s_ov.lut_it, s_ov.lut_win, ZVP_COLOR_WHITE);
    s_ov.lut_it.last_x = ZVP_OV_LUT_TEXT_X;
    lv_obj_set_pos(s_ov.lut_it.lbl, ZVP_OV_LUT_TEXT_X, ZVP_OV_TEXT_Y);
    for (int k = 0; k < 4; ++k) {
        lv_obj_set_pos(s_ov.lut_it.sh[k],
                       ZVP_OV_LUT_TEXT_X + k_sh_dx[k],
                       ZVP_OV_TEXT_Y + k_sh_dy[k]);
    }
#endif

#if ZVP_FEAT_HIRES
    rec_load_pos();
    s_ov.rec_win = lv_obj_create(scr);
    lv_obj_set_style_bg_color(s_ov.rec_win, ZVP_COLOR_BG_BLACK, 0);
    lv_obj_set_style_bg_opa(s_ov.rec_win, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_ov.rec_win, ZVP_COLOR_FOCUS_AMBER, 0);
    lv_obj_set_style_border_width(s_ov.rec_win, 0, 0);
    lv_obj_set_style_radius(s_ov.rec_win, 0, 0);
    lv_obj_set_style_pad_all(s_ov.rec_win, 0, 0);
    lv_obj_clear_flag(s_ov.rec_win, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_ov.rec_win, LV_OBJ_FLAG_HIDDEN);

    s_ov.rec_lbl = zvp_ui_make_label(s_ov.rec_win, "", &zvp_font_zh20, ZVP_COLOR_WHITE);
    lv_label_set_long_mode(s_ov.rec_lbl, LV_LABEL_LONG_CLIP);
    rec_cal_build(scr);
    rec_apply_geom();
    s_ov.pending = false;
#endif
}

static void ov_set_text(ov_item_t *it, const char *txt)
{
    if (!it->lbl || !txt) {
        return;
    }
    const char *cur = lv_label_get_text(it->lbl);
    if (cur && strcmp(cur, txt) == 0) {
        return;
    }
    lv_label_set_text(it->lbl, txt);
    for (int k = 0; k < 4; ++k) {
        if (it->sh[k]) {
            lv_label_set_text(it->sh[k], txt);
        }
    }
    s_ov.pending = true;
}

static void ov_set_color(ov_item_t *it, lv_color_t col)
{
    if (!it->lbl) {
        return;
    }
    uint32_t rgb = ov_rgb(col);
    if (it->col_rgb == rgb) {
        return;
    }
    it->col_rgb = rgb;
    lv_obj_set_style_text_color(it->lbl, col, 0);
    s_ov.pending = true;
}

static void ov_set_vis(ov_item_t *it, bool vis)
{
    it->vis = vis;
    if (it->shown_flag == vis) {
        return;
    }
    it->shown_flag = vis;
    if (vis) {
        lv_obj_clear_flag(it->lbl, LV_OBJ_FLAG_HIDDEN);
        for (int k = 0; k < 4; ++k) {
            lv_obj_clear_flag(it->sh[k], LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        lv_obj_add_flag(it->lbl, LV_OBJ_FLAG_HIDDEN);
        for (int k = 0; k < 4; ++k) {
            lv_obj_add_flag(it->sh[k], LV_OBJ_FLAG_HIDDEN);
        }
    }
    s_ov.pending = true;
}

static int32_t ov_gap(int left, int right)
{
    if (left == OV_AWBL) {
        return 10;
    }
    if (left == OV_BOX && right == OV_BATT) {
        return 10;
    }
    return 6;
}

/* 从右向左对齐到原厂电池位右缘；只做增量摆放，位置不变不触碰对象 */
static void ov_relayout(void)
{
    static const int k_order[OV_ITEM_CNT] = { OV_AWBL, OV_BOX, OV_BATT };
    int seq[OV_ITEM_CNT];
    int n = 0;
    int32_t total = 0;

    for (int i = 0; i < OV_ITEM_CNT; ++i) {
        ov_item_t *it = &s_ov.it[k_order[i]];
        if (!it->vis) {
            it->w = 0;
            continue;
        }
        const char *t = lv_label_get_text(it->lbl);
        it->w = t ? lv_text_get_width(t, (uint32_t)strlen(t), &zvp_font_zh18, 0) : 0;
        seq[n++] = k_order[i];
    }
    for (int i = 0; i < n; ++i) {
        total += s_ov.it[seq[i]].w;
        if (i + 1 < n) {
            total += ov_gap(seq[i], seq[i + 1]);
        }
    }

    int32_t x = ZVP_OV_WIN_W - ZVP_OV_PAD_R - total;
    if (x < 0) {
        x = 0;
    }
    for (int i = 0; i < n; ++i) {
        ov_item_t *it = &s_ov.it[seq[i]];
        if (it->last_x != x) {
            it->last_x = x;
            lv_obj_set_pos(it->lbl, x, ZVP_OV_TEXT_Y);
            for (int k = 0; k < 4; ++k) {
                lv_obj_set_pos(it->sh[k], x + k_sh_dx[k], ZVP_OV_TEXT_Y + k_sh_dy[k]);
            }
            s_ov.pending = true;
        }
        x += it->w;
        if (i + 1 < n) {
            x += ov_gap(seq[i], seq[i + 1]);
        }
    }
}

static void ov_fmt_temp(char *dst, size_t cap, const char *tag, int c10)
{
    if (c10 < 0) {
        if (cap > 0u) {
            dst[0] = '\0';
        }
        return;
    }
    int deg = (c10 + 5) / 10;
    snprintf(dst, cap, "%s %d°", tag ? tag : "", deg);
}

void zvp_ui_overlay_status_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!s_ov.win || !rt) {
        return;
    }

    /* AWB 锁定指示（琥珀色 "AWB-L"）与机身/电池温度数值 */
#if ZVP_FEAT_REC_LOCK
    bool awbl_vis = !rt->input.playback_active &&
                    zvp_rec_lock_is_awb_locked(&rt->rec_lock);
#else
    bool awbl_vis = false;
#endif
    ov_set_vis(&s_ov.it[OV_AWBL], awbl_vis);
    if (awbl_vis) {
        ov_set_text(&s_ov.it[OV_AWBL], "AWB-L");
        ov_set_color(&s_ov.it[OV_AWBL], ZVP_COLOR_FOCUS_AMBER);
    }

    bool temp_on = rt->temp_display_enabled && rt->temp_valid;
    bool box_vis = temp_on && rt->temp_box_c10 >= 0;
    bool batt_vis = temp_on && rt->temp_batt_c10 >= 0;

    ov_set_vis(&s_ov.it[OV_BOX], box_vis);
    if (box_vis) {
        char buf[20];
        ov_fmt_temp(buf, sizeof(buf), "CAM", rt->temp_box_c10);
        ov_set_text(&s_ov.it[OV_BOX], buf);
        ov_set_color(&s_ov.it[OV_BOX],
                     (rt->temp_box_c10 >= 600) ? ZVP_COLOR_DANGER_RED
                     : (rt->temp_box_c10 >= 500) ? ZVP_COLOR_FOCUS_AMBER
                                                 : ZVP_COLOR_WHITE);
    }
    ov_set_vis(&s_ov.it[OV_BATT], batt_vis);
    if (batt_vis) {
        char buf[20];
        ov_fmt_temp(buf, sizeof(buf), "BAT", rt->temp_batt_c10);
        ov_set_text(&s_ov.it[OV_BATT], buf);
        ov_set_color(&s_ov.it[OV_BATT],
                     (rt->temp_batt_c10 >= 550) ? ZVP_COLOR_DANGER_RED
                     : (rt->temp_batt_c10 >= 450) ? ZVP_COLOR_FOCUS_AMBER
                                                  : ZVP_COLOR_TEXT_SUB_B1);
    }

    ov_relayout();
}

void zvp_ui_overlay_status_sync(zvp_ui_t *ui, bool show, const zvp_runtime_t *rt)
{
    if (!s_ov.win) {
        return;
    }
    if (show) {
        if (!s_ov.shown) {
            s_ov.shown = true;
            lv_obj_clear_flag(s_ov.win, LV_OBJ_FLAG_HIDDEN);
            s_ov.pending = true;
        }
        zvp_ui_overlay_status_refresh(ui, rt);
    } else if (s_ov.shown) {
        s_ov.shown = false;
        lv_obj_add_flag(s_ov.win, LV_OBJ_FLAG_HIDDEN);
        s_ov.pending = true;
    }
}

#if ZVP_FEAT_HIRES
void zvp_ui_overlay_rec_sync(zvp_ui_t *ui, bool show, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!s_ov.rec_win || !s_ov.rec_lbl || !rt) {
        return;
    }
    if (!show) {
        if (s_ov.rec_shown) {
            s_ov.rec_shown = false;
            lv_obj_add_flag(s_ov.rec_win, LV_OBJ_FLAG_HIDDEN);
            s_ov.pending = true;
        }
        return;
    }
#if !defined(ZVP_HOST_TEST)
    uint64_t now = zvp_monotonic_ms();
    if (!s_ov.rec_free_ok || s_ov.rec_last_ms == 0u ||
        (now >= s_ov.rec_last_ms && (now - s_ov.rec_last_ms) >= 5000u)) {
        uint32_t mb = 0u;
        if (zvp_hal_fsys_get_free_mb_drv('B', &mb) == 0) {
            s_ov.rec_free_mb = mb;
            s_ov.rec_free_ok = true;
        }
        s_ov.rec_last_ms = now;
    }
#endif
    char rbuf[16];
    if (s_ov.rec_free_ok) {
        uint32_t mbps = 150u;
        switch (rt->hires.mode) {
        case ZVP_HIRES_MODE_49K_100M:
        case ZVP_HIRES_MODE_49K_8B_100M:
        case ZVP_HIRES_MODE_HD_8B_420_100M:
        case ZVP_HIRES_MODE_HD_8B_422_100M:
        case ZVP_HIRES_MODE_HD_10B_422_100M:
            mbps = 100u;
            break;
        case ZVP_HIRES_MODE_49K_200M:
        case ZVP_HIRES_MODE_49K_8B_200M:
        case ZVP_HIRES_MODE_HD_8B_420_200M:
        case ZVP_HIRES_MODE_HD_8B_422_200M:
        case ZVP_HIRES_MODE_HD_10B_422_200M:
            mbps = 200u;
            break;
        case ZVP_HIRES_MODE_HD_8B_422_50M:
        case ZVP_HIRES_MODE_HD_10B_422_50M:
            mbps = 50u;
            break;
        default:
            mbps = 150u;
            break;
        }
        uint32_t mins = (uint32_t)(((uint64_t)s_ov.rec_free_mb * 8u) / ((uint64_t)(mbps + 2u) * 60u));
        if (mins >= 60u) {
            snprintf(rbuf, sizeof(rbuf), "%uh%02um", (unsigned)(mins / 60u), (unsigned)(mins % 60u));
        } else {
            snprintf(rbuf, sizeof(rbuf), "%um", (unsigned)mins);
        }
    } else if (s_ov.rec_cal_active) {
        snprintf(rbuf, sizeof(rbuf), "3h35m");
    } else {
        return;
    }

    const char *cur = lv_label_get_text(s_ov.rec_lbl);
    if (!cur || strcmp(cur, rbuf) != 0) {
        lv_label_set_text(s_ov.rec_lbl, rbuf);
        s_ov.pending = true;
    }
    if (!s_ov.rec_shown) {
        s_ov.rec_shown = true;
        lv_obj_clear_flag(s_ov.rec_win, LV_OBJ_FLAG_HIDDEN);
        s_ov.pending = true;
    }
}

bool zvp_ui_overlay_rec_cal_active(void)
{
    return s_ov.rec_cal_active;
}

void zvp_ui_overlay_rec_cal_open(zvp_ui_t *ui)
{
    if (!ui || !s_ov.rec_cal_panel || !s_ov.rec_win) return;
    s_ov.rec_cal_active = true;
    lv_obj_set_style_border_width(s_ov.rec_win, 1, 0);
    rec_apply_geom();
    lv_obj_clear_flag(s_ov.rec_cal_panel, LV_OBJ_FLAG_HIDDEN);
    zvp_ui_set_workbench_active(ui, true);
    zvp_ui_sync_overlay(ui);
}

void zvp_ui_overlay_rec_cal_close(zvp_ui_t *ui, bool save)
{
    if (!s_ov.rec_cal_active) return;
    if (save) {
        rec_save_pos();
    }
    s_ov.rec_cal_active = false;
    if (s_ov.rec_win) {
        lv_obj_set_style_border_width(s_ov.rec_win, 0, 0);
    }
    if (s_ov.rec_cal_panel) {
        lv_obj_add_flag(s_ov.rec_cal_panel, LV_OBJ_FLAG_HIDDEN);
    }
    s_ov.pending = true;
    if (ui) {
        zvp_ui_set_workbench_active(ui, false);
        zvp_ui_sync_overlay(ui);
    }
}

bool zvp_ui_overlay_rec_cal_on_key(zvp_ui_t *ui, uint32_t act_mask)
{
    if (!s_ov.rec_cal_active) return false;
    int32_t st = (s_ov.rec_cal_step > 0) ? s_ov.rec_cal_step : 2;
    if (act_mask & ZVP_ACT_NAV_LEFT)       { s_ov.rec_x -= st; rec_apply_geom(); return true; }
    if (act_mask & ZVP_ACT_NAV_RIGHT)      { s_ov.rec_x += st; rec_apply_geom(); return true; }
    if (act_mask & ZVP_ACT_NAV_UP)         { s_ov.rec_y -= st; rec_apply_geom(); return true; }
    if (act_mask & ZVP_ACT_NAV_DOWN)       { s_ov.rec_y += st; rec_apply_geom(); return true; }
    if (act_mask & ZVP_ACT_DIAL_PREV)      { s_ov.rec_w -= st; rec_apply_geom(); return true; }
    if (act_mask & ZVP_ACT_DIAL_NEXT)      { s_ov.rec_w += st; rec_apply_geom(); return true; }
    if (act_mask & ZVP_ACT_NAV_ENTER) {
        zvp_ui_overlay_rec_cal_close(ui, true);
        zvp_runtime_t *rt = zvp_runtime_get();
        if (rt) {
            rt->input.menu_visible = false;
            zvp_runtime_handle_action_mask(ZVP_ACT_CLOSE_MENU);
        }
        return true;
    }
    return true;
}
#endif

#if ZVP_FEAT_LUT
void zvp_ui_overlay_lut_badge_refresh(zvp_ui_t *ui, const zvp_runtime_t *rt)
{
    (void)ui;
    if (!s_ov.lut_win || !rt) {
        return;
    }
    uint32_t sel = rt->lut.active_sel;
    bool valid = (sel > 0u && sel < rt->lut.num_slots);
    ov_set_vis(&s_ov.lut_it, valid);
    if (!valid) {
        return;
    }
    const char *name = rt->lut.look_short_names[sel][0]
                           ? rt->lut.look_short_names[sel]
                           : zvp_lut_short_display_name(rt->lut.look_ids[sel],
                                                        rt->lut.look_names[sel]);
    if (!name || !name[0]) {
        name = rt->lut.look_names[sel];
    }
    ov_set_text(&s_ov.lut_it, name ? name : "");
    ov_set_color(&s_ov.lut_it, ZVP_COLOR_WHITE);
}

void zvp_ui_overlay_lut_badge_sync(zvp_ui_t *ui, bool show, const zvp_runtime_t *rt)
{
    if (!s_ov.lut_win) {
        return;
    }
    if (show) {
        if (!s_ov.lut_shown) {
            s_ov.lut_shown = true;
            lv_obj_clear_flag(s_ov.lut_win, LV_OBJ_FLAG_HIDDEN);
            s_ov.pending = true;
        }
        zvp_ui_overlay_lut_badge_refresh(ui, rt);
    } else if (s_ov.lut_shown) {
        s_ov.lut_shown = false;
        lv_obj_add_flag(s_ov.lut_win, LV_OBJ_FLAG_HIDDEN);
        s_ov.pending = true;
    }
}
#endif

bool zvp_ui_overlay_status_redraw_pending(void)
{
    return s_ov.pending;
}

void zvp_ui_overlay_status_redraw_clear(void)
{
    s_ov.pending = false;
}
