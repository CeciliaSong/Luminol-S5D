/* Lumix DC-S5 (V2.9) Authentic Solid-Silhouette OpenVG Vector Icon Library
 *
 * 100% original geometric vector paths authored for Luminol's S5-Native UI theme:
 *   - ZERO extracted Panasonic proprietary ROM assets (clean MIT open-source)
 *   - ZERO VGPath handle creation/destruction (uses DMP immediate-mode s5_fw_vg_draw_path_dmp)
 *   - ZERO FPU/VFP instructions (pure int16_t integer coordinates + IEEE-754 float32 constants)
 *   - Stack usage strictly minimal (<= 64 B per helper; safely under 1,024 B Gate 3 ceiling)
 *   - Resolution-independent hardware anti-aliasing across LCD (960x640), EVF (1024x768), HDMI
 */
#ifndef S5_UI_ICONS_H
#define S5_UI_ICONS_H

/* Built-in plugin & system FourCC constants for unified L1/L2 icon mapping */
#define S5_ICO_FOURCC_SYS   0x53595335u /* "5SYS" - 全局设置 */
#define S5_ICO_FOURCC_LUT17 0x3731544Cu /* "LT17" - LUT */
#define S5_ICO_FOURCC_VPAT  0x54415056u /* "VPAT" - 视频解锁 */
#define S5_ICO_FOURCC_SFX   0x58465353u /* "SSFX" - 提示音 */
#define S5_ICO_FOURCC_MNBG  0x47424E4Du /* "MNBG" - 菜单美化 */
#define S5_ICO_FOURCC_LEYE  0x4559454Cu /* "LEYE" - LidarEye */
#define S5_ICO_FOURCC_NEON  0x4E4F454Eu /* "NEON" - NEON测试 */

#define F32_3_0             0x40400000u
#define F32_3_5             0x40600000u

static void ui_ico_rect(int32_t surf_h, int32_t cx, int32_t cy,
                        int32_t dx, int32_t dy, int32_t w, int32_t h, int32_t r,
                        const uint32_t *col) {
    ui_set_solid(g_ui_state.paint_fill, col);
    if (r > 0)
        ui_draw_rrect(surf_h, cx + dx, cy + dy, w, h, r, VG_FILL_PATH);
    else
        ui_draw_rect(surf_h, cx + dx, cy + dy, w, h, VG_FILL_PATH);
}

static void ui_ico_stroke_rect(int32_t surf_h, int32_t cx, int32_t cy,
                               int32_t dx, int32_t dy, int32_t w, int32_t h, int32_t r,
                               uint32_t lw_f32, const uint32_t *col) {
    ui_set_solid(g_ui_state.paint_stroke, col);
    s5_fw_vg_setf(VG_STROKE_LINE_WIDTH, lw_f32);
    if (r > 0)
        ui_draw_rrect(surf_h, cx + dx, cy + dy, w, h, r, VG_STROKE_PATH);
    else
        ui_draw_rect(surf_h, cx + dx, cy + dy, w, h, VG_STROKE_PATH);
}

static void ui_ico_circle(int32_t surf_h, int32_t cx, int32_t cy,
                          int32_t dx, int32_t dy, int32_t r, const uint32_t *col) {
    ui_set_solid(g_ui_state.paint_fill, col);
    ui_draw_rrect(surf_h, cx + dx - r, cy + dy - r, r * 2, r * 2, r, VG_FILL_PATH);
}

static void ui_ico_poly(int32_t surf_h, int32_t cx, int32_t cy,
                        const int8_t *pts, uint32_t n, const uint32_t *col) {
    if (n < 3u || n > 8u) return;
    uint8_t segs[9];
    int16_t coords[16];
    segs[0] = SEG_MOVE_TO;
    for (uint32_t i = 0u; i < n; ++i) {
        if (i > 0u) segs[i] = SEG_LINE_TO;
        coords[i * 2u]      = (int16_t)(cx + (int32_t)pts[i * 2u]);
        coords[i * 2u + 1u] = (int16_t)(surf_h - (cy + (int32_t)pts[i * 2u + 1u]));
    }
    segs[n] = SEG_CLOSE;
    ui_set_solid(g_ui_state.paint_fill, col);
    s5_fw_vg_draw_path_dmp(0u, VG_PATH_DATATYPE_S_16, F32_1_0, F32_0_0,
                           (int32_t)(n + 1u), segs, coords, VG_FILL_PATH);
}

static void ui_ico_stroke_poly(int32_t surf_h, int32_t cx, int32_t cy,
                               const int8_t *pts, uint32_t n,
                               uint32_t lw_f32, const uint32_t *col) {
    if (n < 2u || n > 8u) return;
    uint8_t segs[8];
    int16_t coords[16];
    segs[0] = SEG_MOVE_TO;
    for (uint32_t i = 0u; i < n; ++i) {
        if (i > 0u) segs[i] = SEG_LINE_TO;
        coords[i * 2u]      = (int16_t)(cx + (int32_t)pts[i * 2u]);
        coords[i * 2u + 1u] = (int16_t)(surf_h - (cy + (int32_t)pts[i * 2u + 1u]));
    }
    ui_set_solid(g_ui_state.paint_stroke, col);
    s5_fw_vg_setf(VG_STROKE_LINE_WIDTH, lw_f32);
    s5_fw_vg_draw_path_dmp(0u, VG_PATH_DATATYPE_S_16, F32_1_0, F32_0_0,
                           (int32_t)n, segs, coords, VG_STROKE_PATH);
}

/* ========================= L1 PRIMARY RAIL ICONS ========================= */

static void ui_draw_l1_icon(int32_t surf_h, uint32_t fourcc, int32_t cx, int32_t cy,
                            const uint32_t *col, const uint32_t *bg_col) {
    if (fourcc == S5_ICO_FOURCC_LUT17) {
        /* Photo Camera silhouette (authentic S5 Photo tab) */
        static const int8_t prism[8] = { -14, -11,  -9, -22,  9, -22,  14, -11 };
        ui_ico_rect(surf_h, cx, cy, -27, -12, 54, 34, 4, col);
        ui_ico_poly(surf_h, cx, cy, prism, 4u, col);
        ui_ico_rect(surf_h, cx, cy, 13, -16, 9, 4, 1, col);
        ui_ico_circle(surf_h, cx, cy, 0, 5, 12, bg_col);
        ui_ico_circle(surf_h, cx, cy, 0, 5, 6, col);
    } else if (fourcc == S5_ICO_FOURCC_VPAT) {
        /* Cine Video Camera silhouette (authentic S5 Video tab) */
        static const int8_t cone[8] = { -14, 2,  -28, -5,  -28, 21,  -14, 14 };
        ui_ico_circle(surf_h, cx, cy, -10, -14, 9, col);
        ui_ico_circle(surf_h, cx, cy,  10, -14, 9, col);
        ui_ico_circle(surf_h, cx, cy, -10, -14, 3, bg_col);
        ui_ico_circle(surf_h, cx, cy,  10, -14, 3, bg_col);
        ui_ico_rect(surf_h, cx, cy, -16, -4, 32, 24, 3, col);
        ui_ico_poly(surf_h, cx, cy, cone, 4u, col);
    } else if (fourcc == S5_ICO_FOURCC_SFX) {
        /* Solid Speaker + Sound Waves silhouette */
        static const int8_t horn[8]  = { -14, -8,  3, -20,  3, 20,  -14, 8 };
        static const int8_t wav1[8]  = {  10, -10,  14, -4,  14, 4,  10, 10 };
        static const int8_t wav2[8]  = {  17, -17,  23, -7,  23, 7,  17, 17 };
        ui_ico_rect(surf_h, cx, cy, -24, -8, 11, 16, 2, col);
        ui_ico_poly(surf_h, cx, cy, horn, 4u, col);
        ui_ico_stroke_poly(surf_h, cx, cy, wav1, 4u, F32_3_5, col);
        ui_ico_stroke_poly(surf_h, cx, cy, wav2, 4u, F32_3_5, col);
    } else if (fourcc == S5_ICO_FOURCC_MNBG) {
        /* Solid Monitor / Wallpaper Frame silhouette */
        static const int8_t mtn[10] = { -17, 7,  -7, -5,  1, 2,  8, -4,  17, 7 };
        ui_ico_rect(surf_h, cx, cy, -25, -19, 50, 33, 3, col);
        ui_ico_rect(surf_h, cx, cy, -20, -14, 40, 23, 1, bg_col);
        ui_ico_poly(surf_h, cx, cy, mtn, 5u, col);
        ui_ico_circle(surf_h, cx, cy, -11, -8, 3, col);
        ui_ico_rect(surf_h, cx, cy, -4, 14, 8, 4, 0, col);
        ui_ico_rect(surf_h, cx, cy, -13, 18, 26, 4, 1, col);
    } else if (fourcc == S5_ICO_FOURCC_LEYE) {
        /* Laser Rangefinder Reticle silhouette */
        ui_ico_circle(surf_h, cx, cy, 0, 0, 18, col);
        ui_ico_circle(surf_h, cx, cy, 0, 0, 12, bg_col);
        ui_ico_circle(surf_h, cx, cy, 0, 0, 5, col);
        ui_ico_rect(surf_h, cx, cy, -2, -24, 4, 10, 0, col);
        ui_ico_rect(surf_h, cx, cy, -2,  14, 4, 10, 0, col);
        ui_ico_rect(surf_h, cx, cy, -24, -2, 10, 4, 0, col);
        ui_ico_rect(surf_h, cx, cy,  14, -2, 10, 4, 0, col);
    } else if (fourcc == S5_ICO_FOURCC_NEON) {
        /* SIMD IC Chip + Lightning Bolt cutout silhouette */
        static const int8_t bolt[12] = { 2, -11,  -7, 1,  0, 1,  -3, 11,  7, -1,  0, -1 };
        static const int8_t pins[3]  = { -10, -2, 6 };
        ui_ico_rect(surf_h, cx, cy, -15, -15, 30, 30, 3, col);
        for (uint32_t i = 0u; i < 3u; ++i) {
            ui_ico_rect(surf_h, cx, cy, pins[i], -21, 4, 6, 0, col);
            ui_ico_rect(surf_h, cx, cy, pins[i],  15, 4, 6, 0, col);
            ui_ico_rect(surf_h, cx, cy, -21, pins[i], 6, 4, 0, col);
            ui_ico_rect(surf_h, cx, cy,  15, pins[i], 6, 4, 0, col);
        }
        ui_ico_poly(surf_h, cx, cy, bolt, 6u, bg_col);
    } else if (fourcc == S5_ICO_FOURCC_SYS) {
        /* Setup Wrench silhouette (authentic S5 Setup tab) */
        static const int8_t shaft[8] = { -21, 13,  4, -12,  12, -4,  -13, 21 };
        static const int8_t jaw[8]   = {   6, -13,  24, -22,  24, -6,  11, -5 };
        ui_ico_poly(surf_h, cx, cy, shaft, 4u, col);
        ui_ico_circle(surf_h, cx, cy, -16, 17, 6, col);
        ui_ico_circle(surf_h, cx, cy, -16, 17, 2, bg_col);
        ui_ico_circle(surf_h, cx, cy,  10, -10, 13, col);
        ui_ico_poly(surf_h, cx, cy, jaw, 4u, bg_col);
    } else {
        /* Fallback for any future third-party .s5p plugin: S5 8-tooth Custom Gear */
        static const int8_t d1[8] = { -19, -13,  -13, -19,  19, 13,  13, 19 };
        static const int8_t d2[8] = {  13, -19,   19, -13, -13, 19, -19, 13 };
        ui_ico_rect(surf_h, cx, cy,  -4, -22,  8, 44, 2, col);
        ui_ico_rect(surf_h, cx, cy, -22,  -4, 44,  8, 2, col);
        ui_ico_poly(surf_h, cx, cy, d1, 4u, col);
        ui_ico_poly(surf_h, cx, cy, d2, 4u, col);
        ui_ico_circle(surf_h, cx, cy, 0, 0, 16, col);
        ui_ico_circle(surf_h, cx, cy, 0, 0, 7, bg_col);
    }
}

/* ========================= L2 SECONDARY RAIL ICONS ========================= */

static void ui_draw_l2_icon(int32_t surf_h, uint32_t l1_fourcc, uint32_t l2_idx,
                            int32_t cx, int32_t cy,
                            const uint32_t *col, const uint32_t *bg_col) {
    if (l1_fourcc == S5_ICO_FOURCC_LUT17) {
        /* Authentic S5 Image Quality triangle + halftone dots */
        static const int8_t tri[6] = { -21, 0,  4, -20,  4, 20 };
        static const int8_t dots[16] = {
            9, -12,  9, -4,  9, 4,  9, 12,
            16, -8,  16, 0,  16, 8,  22, 0
        };
        ui_ico_poly(surf_h, cx, cy, tri, 3u, col);
        for (uint32_t i = 0u; i < 8u; ++i)
            ui_ico_rect(surf_h, cx, cy, dots[i * 2u] - 2, dots[i * 2u + 1u] - 2, 4, 4, 0, col);
        if (l2_idx > 0u) {
            /* Subtle page pip cutout inside triangle for multi-page LUT list */
            for (uint32_t p = 0u; p <= l2_idx && p < 3u; ++p)
                ui_ico_rect(surf_h, cx, cy, -5, -7 + (int32_t)p * 6, 4, 4, 0, bg_col);
        }
    } else if (l1_fourcc == S5_ICO_FOURCC_VPAT) {
        /* Authentic S5 Film Strip with top & bottom sprocket holes */
        ui_ico_stroke_rect(surf_h, cx, cy, -21, -17, 42, 34, 1, F32_3_5, col);
        for (int32_t sx = -15; sx <= 12; sx += 9) {
            ui_ico_rect(surf_h, cx, cy, sx, -13, 5, 5, 0, col);
            ui_ico_rect(surf_h, cx, cy, sx,   8, 5, 5, 0, col);
        }
        if (l2_idx > 0u)
            ui_ico_rect(surf_h, cx, cy, -4, -3, 8, 6, 0, col);
    } else if (l1_fourcc == S5_ICO_FOURCC_SFX) {
        if (l2_idx == 0u) {
            /* Authentic S5 Microphone / Audio Global icon */
            static const int8_t cradle[10] = { -14, -4,  -12, 6,  0, 10,  12, 6,  14, -4 };
            ui_ico_rect(surf_h, cx, cy, -7, -19, 14, 22, 7, col);
            ui_ico_stroke_poly(surf_h, cx, cy, cradle, 5u, F32_3_5, col);
            ui_ico_rect(surf_h, cx, cy, -2, 10, 4, 9, 0, col);
            ui_ico_rect(surf_h, cx, cy, -10, 18, 20, 4, 0, col);
        } else {
            /* 28-Slot Sound Bank equalizer / slider bars icon */
            ui_ico_rect(surf_h, cx, cy, -18, -14, 36, 4, 0, col);
            ui_ico_rect(surf_h, cx, cy,  -8, -18,  8, 12, 1, col);
            ui_ico_rect(surf_h, cx, cy, -18,  -2, 36, 4, 0, col);
            ui_ico_rect(surf_h, cx, cy,   5,  -6,  8, 12, 1, col);
            ui_ico_rect(surf_h, cx, cy, -18,  10, 36, 4, 0, col);
            ui_ico_rect(surf_h, cx, cy, -12,   6,  8, 12, 1, col);
        }
    } else if (l1_fourcc == S5_ICO_FOURCC_MNBG) {
        /* Display / Picture frame icon */
        static const int8_t mtn[10] = { -14, 8,  -5, -3,  2, 3,  8, -2,  14, 8 };
        ui_ico_stroke_rect(surf_h, cx, cy, -20, -15, 40, 30, 2, F32_3_5, col);
        ui_ico_poly(surf_h, cx, cy, mtn, 5u, col);
    } else if (l1_fourcc == S5_ICO_FOURCC_SYS) {
        if (l2_idx == 0u) {
            /* Plugin List: 2x2 modular tiles (3 solid + 1 outlined) */
            ui_ico_rect(surf_h, cx, cy, -16, -16, 14, 14, 2, col);
            ui_ico_rect(surf_h, cx, cy,   2, -16, 14, 14, 2, col);
            ui_ico_rect(surf_h, cx, cy, -16,   2, 14, 14, 2, col);
            ui_ico_stroke_rect(surf_h, cx, cy, 3, 3, 12, 12, 2, F32_3_0, col);
        } else {
            /* Config Management: authentic S5 SD Card silhouette */
            static const int8_t card[10] = { -14, -19,  6, -19,  15, -10,  15, 19,  -14, 19 };
            ui_ico_poly(surf_h, cx, cy, card, 5u, col);
            ui_ico_rect(surf_h, cx, cy, -9, -15, 3, 7, 0, bg_col);
            ui_ico_rect(surf_h, cx, cy, -3, -15, 3, 7, 0, bg_col);
            ui_ico_rect(surf_h, cx, cy,  3, -15, 3, 7, 0, bg_col);
            ui_ico_rect(surf_h, cx, cy, -9,   2, 18, 12, 1, bg_col);
        }
    } else {
        /* Generic S5 framed page tile with staggered list bars */
        ui_ico_stroke_rect(surf_h, cx, cy, -18, -17, 36, 34, 2, F32_3_0, col);
        ui_ico_rect(surf_h, cx, cy, -11, -10, 22, 4, 0, col);
        ui_ico_rect(surf_h, cx, cy, -11,  -2, (l2_idx & 1u) ? 14 : 22, 4, 0, col);
        ui_ico_rect(surf_h, cx, cy, -11,   6, 18, 4, 0, col);
    }
}

/* Small solid scroll chevron triangle for L1/L2 rail overflow hints */
static void ui_draw_rail_arrow(int32_t surf_h, int32_t cx, int32_t cy, int down, const uint32_t *col) {
    static const int8_t tri_up[6]   = { -8,  5,  0, -5,  8,  5 };
    static const int8_t tri_down[6] = { -8, -5,  0,  5,  8, -5 };
    ui_ico_poly(surf_h, cx, cy, down ? tri_down : tri_up, 3u, col);
}

/* Authentic Panasonic S5D Headphone Volume open V-chevron (pixel-measured from 02_hpvol_slider.png):
 * 50x28px sharp-miter 7px vertical-thickness chevron drawn as a filled 6-vert polygon for identical
 * crisp rendering on DMP hardware OpenVG and software preview without stroke join drift. */
static void ui_draw_s5_gauge_chevron(int32_t surf_h, int32_t cx, int32_t cy, int down, const uint32_t *col) {
    static const int8_t chev_up[12] = {
          0, -14,   25,  14,   19,  14,
          0,  -7,  -19,  14,  -25,  14,
    };
    static const int8_t chev_dn[12] = {
        -25, -14,  -19, -14,    0,   7,
         19, -14,   25, -14,    0,  14,
    };
    ui_ico_poly(surf_h, cx, cy, down ? chev_dn : chev_up, 6u, col);
}

/* Authentic Panasonic S5D bottom-left U-turn return touch button (pixel-measured from real 14_power_save_mode.png):
 *   - Open-top U-shaped subtle #171717 (RGB 23,23,23) 3px rounded touch frame @ x=11..95, y=565..639 (r=10 bottom corners)
 *   - Crisp #DCDCDC sleek arrowhead (27,590)-(42,582)-(42,598) + smooth 14px semicircular U-turn (4.5px stroke) */
static void ui_draw_s5_return_icon(int32_t surf_h, int32_t vp_h, const uint32_t *fg_col) {
    int32_t y_top = vp_h - 50; /* 590 on 640px LCD */
    int32_t y_mid = vp_h - 36; /* 604 on 640px LCD */
    int32_t y_bot = vp_h - 22; /* 618 on 640px LCD */
    if (y_top < 20) return;

    /* 1. Subtle open-top U-shaped touch-tab frame (x=12..94, y=vp_h-75..vp_h-2, #171717 3px stroke) */
    static const uint32_t C_S5_RET_FRAME[4] = { 0x3DB8B8B9u, 0x3DB8B8B9u, 0x3DB8B8B9u, F32_1_0 }; /* #171717 (23/255) */
    int16_t fx0 = 12, fx1 = 94;
    int16_t fy_top = (int16_t)(surf_h - (vp_h - 75));
    int16_t fy_bot = (int16_t)(surf_h - (vp_h - 2));
    int16_t fr = 10;
    static const uint8_t tab_segs[6] = {
        SEG_MOVE_TO, SEG_LINE_TO, SEG_QUAD_TO, SEG_LINE_TO, SEG_QUAD_TO, SEG_LINE_TO
    };
    int16_t tab_coords[16] = {
        fx0, fy_top,
        fx0, (int16_t)(fy_bot + fr),
        fx0, fy_bot,  (int16_t)(fx0 + fr), fy_bot,
        (int16_t)(fx1 - fr), fy_bot,
        fx1, fy_bot,  fx1, (int16_t)(fy_bot + fr),
        fx1, fy_top,
    };
    ui_set_solid(g_ui_state.paint_stroke, C_S5_RET_FRAME);
    s5_fw_vg_setf(VG_STROKE_LINE_WIDTH, F32_3_0);
    s5_fw_vg_draw_path_dmp(0u, VG_PATH_DATATYPE_S_16, F32_1_0, F32_0_0, 6, tab_segs, tab_coords, VG_STROKE_PATH);

    /* 2. Sleek filled left-pointing arrowhead: tip=(27, y_top), right edge x=42, y_top +/- 8 */
    static const int8_t head[6] = { -15, 0,  0, -8,  0, 8 };
    ui_ico_poly(surf_h, 42, y_top, head, 3u, fg_col);

    /* 3. Smooth semicircular U-turn stem (4.5px stroke, top y=590 -> arc right x=79 -> bottom y=618 -> x=31) */
    ui_set_solid(g_ui_state.paint_stroke, fg_col);
    s5_fw_vg_setf(VG_STROKE_LINE_WIDTH, 0x40900000u); /* 4.5f */
    int16_t yt = (int16_t)(surf_h - y_top);
    int16_t ym = (int16_t)(surf_h - y_mid);
    int16_t yb = (int16_t)(surf_h - y_bot);
    static const uint8_t u_segs[5] = {
        SEG_MOVE_TO, SEG_LINE_TO, SEG_QUAD_TO, SEG_QUAD_TO, SEG_LINE_TO
    };
    int16_t u_coords[14] = {
        40, yt,
        65, yt,
        79, yt,  79, ym,
        79, yb,  65, yb,
        31, yb,
    };
    s5_fw_vg_draw_path_dmp(0u, VG_PATH_DATATYPE_S_16, F32_1_0, F32_0_0, 5, u_segs, u_coords, VG_STROKE_PATH);
}

#endif /* S5_UI_ICONS_H */
