/* Host unit tests for Zero-FPU 3-Axis IBIS Astrotracer math core (astro_math.h).
 * Covers APEX Tv, star extraction (hot pixels, narrow PSF, saturated square rejection),
 * 2D rigid Procrustes (high-precision nm/s & udeg/s, outlier trimming, stationary &
 * contradictory rejection), unified 30-min T_max, and long-exposure numerical accuracy.
 */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "astro_inc/astro_math.h"

static void draw_gaussian_star(uint8_t *img, int w, int h, double cx, double cy,
                               double amp, double sigma)
{
    int r = (int)ceil(sigma * 4.0) + 1;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int ix = (int)round(cx) + dx;
            int iy = (int)round(cy) + dy;
            if (ix < 0 || ix >= w || iy < 0 || iy >= h) continue;
            double d2 = ((ix - cx) * (ix - cx) + (iy - cy) * (iy - cy)) / (2.0 * sigma * sigma);
            int val = img[iy * w + ix] + (int)round(amp * exp(-d2));
            img[iy * w + ix] = (val > 255) ? 255 : (uint8_t)val;
        }
    }
}

int main(void)
{
    /* 1. APEX Q8 Tv -> ms */
    uint32_t t5  = astro_tv_to_ms(-597);
    uint32_t t30 = astro_tv_to_ms(-1280);
    uint32_t t60 = astro_tv_to_ms(-1536);
    uint32_t tb  = astro_tv_to_ms(ASTRO_TV_BULB);
    printf("Tv(-597)=%u ms, Tv(-1280)=%u ms, Tv(-1536)=%u ms, Bulb=%u\n", t5, t30, t60, tb);
    assert(t5 >= 4800 && t5 <= 5200);
    assert(t30 >= 30000 && t30 <= 33000);
    assert(t60 >= 60000 && t60 <= 66000);
    assert(tb == 0);

    /* 2. Synthetic 10-star field + 15 hot pixels + bright urban gradient */
    const int W = 600, H = 400;
    uint8_t *f1 = (uint8_t *)malloc((size_t)(W * H));
    uint8_t *f2 = (uint8_t *)malloc((size_t)(W * H));
    assert(f1 && f2);
    for (int y = 0; y < H; y++) {
        uint8_t bg = (uint8_t)(12 + (y * 28) / H); /* bright horizon gradient */
        memset(f1 + y * W, bg, (size_t)W);
        memset(f2 + y * W, bg, (size_t)W);
    }

    const double true_dx = 18.5;
    const double true_dy = -12.25;
    const double true_dtheta_deg = 0.4178; /* 10x polar rate on tiny 600x400 synthetic canvas */
    const double th = true_dtheta_deg * M_PI / 180.0;
    const double cx = W / 2.0, cy = H / 2.0;

    const double sx[10] = { 110, 180, 250, 340, 430, 490, 140, 290, 410, 470 };
    const double sy[10] = {  80, 150,  95, 120,  85, 160, 280, 310, 260, 300 };

    for (int i = 0; i < 10; i++) {
        draw_gaussian_star(f1, W, H, sx[i], sy[i], 180.0, 1.3);
        double rx = sx[i] - cx, ry = sy[i] - cy;
        double x2 = cx + rx * cos(th) - ry * sin(th) + true_dx;
        double y2 = cy + rx * sin(th) + ry * cos(th) + true_dy;
        draw_gaussian_star(f2, W, H, x2, y2, 180.0, 1.3);
    }
    /* Inject 15 single-pixel hot pixels */
    for (int i = 0; i < 15; i++) {
        int hx = 70 + i * 31;
        int hy = 60 + ((i * 53) % 270);
        f1[hy * W + hx] = 255;
        f2[hy * W + hx] = 255;
    }

    AstroStar st1[ASTRO_MAX_STARS], st2[ASTRO_MAX_STARS];
    uint32_t n1 = astro_extract_stars(f1, W, H, W, 2u, st1, ASTRO_MAX_STARS);
    uint32_t n2 = astro_extract_stars(f2, W, H, W, 2u, st2, ASTRO_MAX_STARS);
    printf("Extracted stars: n1=%u, n2=%u (expected 10, 0 hot pixels)\n", n1, n2);
    assert(n1 == 10 && n2 == 10);

    AstroCalResult cal;
    int rc = astro_solve_rigid_2d(st1, n1, st2, n2, W, H, 10000u, &cal);
    printf("Sidereal Cal rc=%d valid=%u inliers=%u vx=%d nm/s vy=%d nm/s om=%d udeg/s res_q4=%u\n",
           rc, cal.valid, cal.inliers, cal.vx_nm_s, cal.vy_nm_s, cal.omega_udeg_s, cal.residual_q4);
    assert(rc == 0 && cal.valid == 1 && cal.has_roll == 1 && cal.inliers == 10);
    assert(cal.omega_udeg_s >= 40000 && cal.omega_udeg_s <= 43500);

    /* 2b. Full-frame 6000x4000 exact polar sidereal (4.178 mdeg/s over 10 s) */
    AstroStar pf1[8], pf2[8];
    const double pth = (0.04178) * M_PI / 180.0;
    for (int i = 0; i < 8; i++) {
        double ang = i * M_PI / 4.0;
        double rx = 1800.0 * cos(ang), ry = 1200.0 * sin(ang);
        double x1 = 3000.0 + rx, y1 = 2000.0 + ry;
        double x2 = 3000.0 + rx * cos(pth) - ry * sin(pth) + 6.0;
        double y2 = 2000.0 + rx * sin(pth) + ry * cos(pth) - 3.0;
        pf1[i] = (AstroStar){ (int32_t)llround(x1 * 16.0), (int32_t)llround(y1 * 16.0), 1000 };
        pf2[i] = (AstroStar){ (int32_t)llround(x2 * 16.0), (int32_t)llround(y2 * 16.0), 1000 };
    }
    AstroCalResult pcal;
    int prc = astro_solve_rigid_2d(pf1, 8u, pf2, 8u, 6000u, 4000u, 10000u, &pcal);
    printf("6000x4000 Polar Sidereal rc=%d vx=%d nm/s (true 3564) om=%d udeg/s (true 4178)\n",
           prc, pcal.vx_nm_s, pcal.omega_udeg_s);
    assert(prc == 0 && pcal.valid == 1 && abs(pcal.vx_nm_s - 3564) <= 15 && abs(pcal.omega_udeg_s - 4178) <= 30);

    /* 3. Outlier trimming test (6 true stars + 2 airplane/satellite outliers) */
    AstroStar o1[8], o2[8];
    for (int i = 0; i < 6; i++) {
        o1[i] = st1[i];
        o2[i] = st2[i];
    }
    o1[6] = (AstroStar){ 200 * 16, 150 * 16, 500 };
    o2[6] = (AstroStar){ (200 + 26) * 16, (150 - 6) * 16, 500 };
    o1[7] = (AstroStar){ 380 * 16, 260 * 16, 500 };
    o2[7] = (AstroStar){ (380 + 10) * 16, (260 - 20) * 16, 500 };
    AstroCalResult cal_o;
    int rc_o = astro_solve_rigid_2d(o1, 8u, o2, 8u, W, H, 10000u, &cal_o);
    printf("Outlier-trimmed Cal rc=%d inliers=%u vx=%d vy=%d om=%d res_q4=%u\n",
           rc_o, cal_o.inliers, cal_o.vx_nm_s, cal_o.vy_nm_s, cal_o.omega_udeg_s, cal_o.residual_q4);
    assert(rc_o == 0 && cal_o.valid == 1 && cal_o.inliers == 6 && cal_o.residual_q4 <= 4);

    /* 4. Codex P0: Stationary foreground MUST be rejected */
    AstroCalResult cal_stat;
    int rc_stat = astro_solve_rigid_2d(st1, 6u, st1, 6u, W, H, 10000u, &cal_stat);
    printf("Stationary rejection rc=%d valid=%u\n", rc_stat, cal_stat.valid);
    assert(rc_stat != 0 && cal_stat.valid == 0);

    /* 5. Codex P0: Contradictory 0px vs +16px pairs MUST be rejected */
    AstroStar c1[2] = { { 150*16, 150*16, 500 }, { 400*16, 250*16, 500 } };
    AstroStar c2[2] = { { 150*16, 150*16, 500 }, { 416*16, 250*16, 500 } };
    AstroCalResult cal_bad;
    int rc_bad = astro_solve_rigid_2d(c1, 2u, c2, 2u, W, H, 10000u, &cal_bad);
    printf("Contradictory rejection rc=%d valid=%u\n", rc_bad, cal_bad.valid);
    assert(rc_bad != 0 && cal_bad.valid == 0);

    /* 6. Codex P0: Saturated 200x200 bright square MUST extract 0 stars */
    memset(f1, 15, (size_t)(W * H));
    for (int y = 100; y < 300; y++)
        memset(f1 + y * W + 200, 255, 200);
    uint32_t n_sq = astro_extract_stars(f1, W, H, W, 2u, st1, ASTRO_MAX_STARS);
    printf("Saturated 200x200 square stars=%u (expected 0)\n", n_sq);
    assert(n_sq == 0);

    /* 7. Codex P0: Narrow sigma=0.8px stars across all 2x2 sampling phases with step=2 */
    memset(f1, 12, (size_t)(W * H));
    for (int gy = 0; gy < 4; gy++) {
        for (int gx = 0; gx < 4; gx++) {
            double x = 100.0 + gx * 110.0 + (gx & 1) * 1.0 + 0.3;
            double y =  80.0 + gy *  70.0 + (gy & 1) * 1.0 + 0.3;
            draw_gaussian_star(f1, W, H, x, y, 80.0, 0.8);
        }
    }
    uint32_t n_nar = astro_extract_stars(f1, W, H, W, 2u, st1, ASTRO_MAX_STARS);
    printf("Narrow sigma=0.8px stars (step=2): %u/16\n", n_nar);
    assert(n_nar == 16);

    /* 8. Codex P0: Unified 30-min cap & < 0.05 px numerical precision over 900s */
    uint8_t lim_ax = 0u;
    uint32_t t24 = astro_compute_tmax_detail(1750, 0, 0, 9690, 9690, 756, &lim_ax);
    printf("24mm equatorial Mode 0x06 T_max = %u ms (~%u s), axis=%u\n", t24, t24 / 1000u, lim_ax);
    assert(t24 > 1000000u && t24 < 1200000u && lim_ax == ASTRO_LIM_X);

    /* Polar 4.178 mdeg/s + 3.564 um/s over 360 s: check numerical drift < 0.05 px */
    AstroPose p0 = astro_eval_pose(0u, 360000u, 3564, 0, 4178, 9690, 9690, 756);
    AstroPose p1 = astro_eval_pose(360000u, 360000u, 3564, 0, 4178, 9690, 9690, 756);
    double dx_um = (p1.x_0p1um - p0.x_0p1um) * 0.1;
    double dr_mdeg = (double)(p1.roll_mdeg - p0.roll_mdeg);
    double exp_dx_um = 3.564 * 360.0;
    double exp_dr_mdeg = 4.178 * 360.0;
    printf("360s precision: dx=%.1f um (true %.1f), droll=%.0f mdeg (true %.1f)\n",
           dx_um, exp_dx_um, dr_mdeg, exp_dr_mdeg);
    assert(fabs(dx_um - exp_dx_um) < 0.25);   /* < 0.04 px! */
    assert(fabs(dr_mdeg - exp_dr_mdeg) < 2.0); /* < 0.02 px at corner! */

    /* The 60" setting commands 64 s, centered within a much longer stroke. */
    uint32_t stroke = astro_stroke_duration(5049, -1697, 1305, 9690, 9690, 756, &lim_ax);
    assert(lim_ax == ASTRO_LIM_X && stroke == 383838u);
    assert(astro_travel_left_ms(stroke, t60, 0) == stroke / 2 + t60 / 2);
    assert(astro_travel_left_ms(stroke, t60, t60 / 2) == stroke / 2);
    assert(astro_travel_left_ms(stroke, t60, t60) == 0u);
    assert(astro_travel_left_ms(stroke, stroke, 13000u) == stroke - 13000u);
    assert(astro_travel_left_ms(UINT32_MAX, 1800000u, 100u) == 1799900u);
    assert(astro_travel_position(1698, 9690, 269) == 166);
    assert(astro_travel_position(-1698, 9690, 269) == -166);
    assert(astro_travel_position(1000, 756, 288) == 1000);
    assert(astro_travel_position(-1000, 256, 1000) == -1000);
    assert(astro_travel_position(0, 0, 256) == 0);
    assert(astro_stroke_duration(0, -500, 0, 9690, 9690, 756, &lim_ax) == 3876000u);
    assert(lim_ax == ASTRO_LIM_Y);
    assert(astro_compute_tmax_detail(0, -500, 0, 9690, 9690, 756, &lim_ax) == ASTRO_MAX_TRACK_MS);
    assert(lim_ax == ASTRO_LIM_CAP);
    assert(astro_stroke_duration(0, 0, -5000, 9690, 9690, 756, &lim_ax) == 302400u);
    assert(lim_ax == ASTRO_LIM_ROLL);
    assert(astro_compute_tmax_detail(0, 0, 0, 9690, 9690, 756, &lim_ax) == ASTRO_MAX_TRACK_MS);
    assert(lim_ax == ASTRO_LIM_CAP);

    free(f1);
    free(f2);
    printf("[PASS] All astro_math unit & Codex regression tests passed!\n");
    return 0;
}
