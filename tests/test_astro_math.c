/* Host-native unit test for plugins/astro_inc/astro_math.h */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../plugins/astro_inc/astro_math.h"

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] %s (line %d)\n", (msg), __LINE__); \
        return 1; \
    } \
} while (0)

static void draw_star(uint8_t *img, uint32_t w, uint32_t h, double cx, double cy, double amp, double sigma)
{
    int x0 = (int)floor(cx - 5.0), x1 = (int)ceil(cx + 5.0);
    int y0 = (int)floor(cy - 5.0), y1 = (int)ceil(cy + 5.0);
    for (int y = y0; y <= y1; y++) {
        if (y < 0 || y >= (int)h) continue;
        for (int x = x0; x <= x1; x++) {
            if (x < 0 || x >= (int)w) continue;
            double dx = (double)x - cx;
            double dy = (double)y - cy;
            double v = amp * exp(-(dx * dx + dy * dy) / (2.0 * sigma * sigma));
            int nv = (int)img[y * w + x] + (int)llround(v);
            img[y * w + x] = (uint8_t)(nv > 255 ? 255 : nv);
        }
    }
}

int main(void)
{
    /* 1. APEX Q8 Tv -> ms */
    uint32_t t5  = astro_tv_to_ms(-597);
    uint32_t t30 = astro_tv_to_ms(-1280);
    uint32_t t60 = astro_tv_to_ms(-1536);
    uint32_t tb  = astro_tv_to_ms((int16_t)ASTRO_TV_BULB);
    printf("Tv(-597)=%u ms, Tv(-1280)=%u ms, Tv(-1536)=%u ms, Bulb=%u\n", t5, t30, t60, tb);
    CHECK(t5 >= 4950u && t5 <= 5120u, "Tv(-597) ~ 5035 ms");
    CHECK(t30 >= 31900u && t30 <= 32100u, "Tv(-1280) ~ 32000 ms");
    CHECK(t60 >= 63800u && t60 <= 64200u, "Tv(-1536) ~ 64000 ms");
    CHECK(tb == 0u, "Bulb returns 0");

    /* 2. Synthetic 600x400 2-frame starfield with translation + Roll + hot pixels */
    const uint32_t W = 600u, H = 400u;
    uint8_t *img1 = (uint8_t *)malloc(W * H);
    uint8_t *img2 = (uint8_t *)malloc(W * H);
    memset(img1, 14, W * H);
    memset(img2, 14, W * H);

    /* Add 15 single-pixel hot pixels (must be rejected!) */
    for (uint32_t i = 0; i < 15u; i++) {
        img1[(40u + i * 21u) * W + (60u + i * 31u)] = 250u;
        img2[(40u + i * 21u) * W + (60u + i * 31u)] = 250u;
    }

    /* 10 real stars undergoing dx=+18.5 px, dy=-12.25 px, dtheta=+0.35 deg (+350 mdeg) around (300,200) */
    static const double sx[10] = { 120.3, 185.7, 250.2, 310.8, 410.4, 470.6, 155.1, 350.9, 440.2, 220.5 };
    static const double sy[10] = {  90.4, 280.6, 140.1, 310.3, 110.7, 260.8, 195.5, 225.2, 305.9,  85.8 };
    const double dx_true = 18.5, dy_true = -12.25;
    const double theta_deg = 0.35;
    const double theta_rad = theta_deg * 3.141592653589793 / 180.0;
    const double c = cos(theta_rad), s = sin(theta_rad);

    for (int i = 0; i < 10; i++) {
        draw_star(img1, W, H, sx[i], sy[i], 190.0, 1.3);
        double rx = sx[i] - 300.0;
        double ry = sy[i] - 200.0;
        double x2 = 300.0 + (c * rx - s * ry) + dx_true;
        double y2 = 200.0 + (s * rx + c * ry) + dy_true;
        draw_star(img2, W, H, x2, y2, 185.0, 1.3);
    }

    AstroStar f1[ASTRO_MAX_STARS], f2[ASTRO_MAX_STARS];
    uint32_t n1 = astro_extract_stars(img1, W, H, W, 2u, f1, ASTRO_MAX_STARS);
    uint32_t n2 = astro_extract_stars(img2, W, H, W, 2u, f2, ASTRO_MAX_STARS);
    printf("Extracted stars: n1=%u, n2=%u (expected 10, 0 hot pixels)\n", n1, n2);
    CHECK(n1 == 10u && n2 == 10u, "exact 10 stars extracted, all 15 hot pixels rejected");

    AstroCalResult cal;
    int rc = astro_solve_rigid_2d(f1, n1, f2, n2, W, H, 5000u, &cal);
    printf("Cal rc=%d valid=%u inliers=%u has_roll=%u vx=%d vy=%d omega=%d res_q4=%u\n",
           rc, cal.valid, cal.inliers, cal.has_roll,
           cal.vx_0p1um_s, cal.vy_0p1um_s, cal.omega_mdeg_s, cal.residual_q4);
    CHECK(rc == 0 && cal.valid == 1u && cal.has_roll == 1u && cal.inliers == 10u, "3-axis rigid solve valid");
    /* Expected: pitch_at_W600 = 59.4 um/px = 594 [0.1um/px]
     * vx = 18.5 * 594 / 5.0 = +2197.8 [0.1 um/s]
     * vy = -12.25 * 594 / 5.0 = -1455.3 [0.1 um/s]
     * omega = +350 / 5.0 = +70 mdeg/s
     */
    CHECK(astro_abs32(cal.vx_0p1um_s - 2198) <= 30, "vx accuracy within 1.5%");
    CHECK(astro_abs32(cal.vy_0p1um_s - (-1455)) <= 30, "vy accuracy within 2%");
    CHECK(astro_abs32(cal.omega_mdeg_s - 70) <= 3, "omega accuracy within 3 mdeg/s");

    /* 2b. Outlier rejection test: corrupt 2 matched stars in f2 by +10 px (satellite/airplane) */
    AstroStar f2_corrupt[ASTRO_MAX_STARS];
    memcpy(f2_corrupt, f2, sizeof(f2));
    f2_corrupt[0].x_q4 += 10 * 16;
    f2_corrupt[1].y_q4 -= 11 * 16;
    AstroCalResult cal2;
    int rc2 = astro_solve_rigid_2d(f1, n1, f2_corrupt, n2, W, H, 5000u, &cal2);
    printf("Outlier-trimmed Cal rc=%d inliers=%u vx=%d vy=%d omega=%d res_q4=%u\n",
           rc2, cal2.inliers, cal2.vx_0p1um_s, cal2.vy_0p1um_s, cal2.omega_mdeg_s, cal2.residual_q4);
    CHECK(rc2 == 0 && cal2.valid == 1u && cal2.inliers >= 6u && cal2.inliers <= 8u, "2-pass trim rejected outliers");
    CHECK(astro_abs32(cal2.vx_0p1um_s - 2198) <= 30, "trimmed vx accuracy");
    CHECK(astro_abs32(cal2.vy_0p1um_s - (-1455)) <= 30, "trimmed vy accuracy");
    CHECK(astro_abs32(cal2.omega_mdeg_s - 70) <= 3, "trimmed omega accuracy");

    /* 3. T_max, bottleneck axis, and centered pose clamping */
    uint8_t lim_axis = 0u;
    uint32_t tmax = astro_compute_tmax_detail(365, 200, 4, 10812, 11781, 807, &lim_axis);
    printf("T_max for 50mm sidereal (vx=36.5um/s, w=4mdeg/s): %u ms (~%u s), axis=%u\n", tmax, tmax / 1000u, lim_axis);
    CHECK(tmax >= 58000u && tmax <= 60000u && lim_axis == ASTRO_LIM_X, "T_max matches X limit ~59.2s");
    uint8_t lim_axis_r = 0u;
    uint32_t tmax_r = astro_compute_tmax_detail(100, 100, 40, 10812, 11781, 807, &lim_axis_r);
    CHECK(tmax_r >= 40000u && tmax_r <= 41000u && lim_axis_r == ASTRO_LIM_ROLL, "T_max matches Roll bottleneck");

    AstroPose p_start = astro_eval_pose(0u, 60000u, 365, 0, 4, 10812, 11781, 807);
    AstroPose p_mid   = astro_eval_pose(30000u, 60000u, 365, 0, 4, 10812, 11781, 807);
    AstroPose p_end   = astro_eval_pose(60000u, 60000u, 365, 0, 4, 10812, 11781, 807);
    CHECK(p_start.x_0p1um == -10812 && p_mid.x_0p1um == 0 && p_end.x_0p1um == 10812, "centered clamped X ramp");
    CHECK(p_start.roll_mdeg == -120 && p_mid.roll_mdeg == 0 && p_end.roll_mdeg == 120, "centered Roll ramp");

    free(img1);
    free(img2);
    printf("[PASS] All astro_math unit tests passed!\n");
    return 0;
}
