/* Zero-FPU integer math core for Pentax-style 3-Axis IBIS Astrotracer (astro.s5p).
 *
 * Host-testable (included by both plugins/astro.c and host/QEMU unit tests):
 *   1. APEX Q8 Tv -> exposure duration (ms)
 *   2. Local-background-subtracted 5x5 star-centroid extraction with hot-pixel &
 *      extended-object/plateau rejection
 *   3. Robust pairwise-consensus + 2-pass outlier-trimmed 2D rigid Procrustes solver
 *      with strict residual, inlier-fraction, non-stationary & rate-plausibility gates
 *   4. High-precision fixed-point velocities (nm/s & udeg/s) -> < 0.05 px numerical
 *      error over 30-minute exposures
 *   5. Unified T_max duration cap (ASTRO_MAX_TRACK_MS) & rounded centered pose evaluator
 */
#ifndef S5_ASTRO_MATH_H
#define S5_ASTRO_MATH_H

#include <stdint.h>

#define ASTRO_MAX_STARS       24u
#define ASTRO_TV_BULB         0x4000    /* Firmware Bulb sentinel at 0x08CC57BE */
#define ASTRO_S5_PITCH_NM     5940u     /* DC-S5 full-frame 24MP pitch = 5.94 um/px */
#define ASTRO_S5_FULL_W       6000u
#define ASTRO_MAX_TRACK_MS    1800000u  /* Unified 30 min cap (matches S5 Bulb hardware limit) */

typedef struct {
    int32_t  x_q4;   /* Sub-pixel X in 1/16 px (Q4) */
    int32_t  y_q4;   /* Sub-pixel Y in 1/16 px (Q4) */
    uint32_t flux;   /* Local-background-subtracted 5x5 integrated flux */
} AstroStar;

typedef struct {
    int32_t  vx_nm_s;      /* X drift velocity in nm/s (0.001 um/s) */
    int32_t  vy_nm_s;      /* Y drift velocity in nm/s (0.001 um/s) */
    int32_t  omega_udeg_s; /* Roll angular velocity in udeg/s (0.001 mdeg/s) */
    uint32_t inliers;      /* Matched inlier star count */
    uint32_t residual_q4;  /* Mean L1 residual error in 1/16 px */
    uint8_t  valid;        /* 1 = valid, confidence-gated calibration */
    uint8_t  has_roll;     /* 1 = 3-axis (inliers >= 3), 0 = 2-axis only */
} AstroCalResult;

typedef struct {
    int32_t x_0p1um;
    int32_t y_0p1um;
    int32_t roll_mdeg;
} AstroPose;

static inline int32_t astro_abs32(int32_t v) { return (v < 0) ? -v : v; }

static inline int32_t astro_clamp32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Pure C 64-bit integer division (zero libgcc / __aeabi_ldivmod dependency) */
static inline uint64_t astro_udiv64(uint64_t num, uint64_t den)
{
    if (den == 0u) return 0u;
    if (num < den) return 0u;
    if (den <= 0xFFFFFFFFu && num <= 0xFFFFFFFFu)
        return (uint64_t)((uint32_t)num / (uint32_t)den);
    uint64_t q = 0u, r = 0u;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((num >> (uint32_t)i) & 1u);
        if (r >= den) {
            r -= den;
            q |= (1ull << (uint32_t)i);
        }
    }
    return q;
}

static inline int64_t astro_sdiv64(int64_t num, int64_t den)
{
    if (den == 0) return 0;
    int neg = ((num < 0) ^ (den < 0));
    uint64_t un = (num < 0) ? ((uint64_t)(-(num + 1)) + 1u) : (uint64_t)num;
    uint64_t ud = (den < 0) ? ((uint64_t)(-(den + 1)) + 1u) : (uint64_t)den;
    uint64_t q = astro_udiv64(un, ud);
    return neg ? -(int64_t)q : (int64_t)q;
}

/* Round-half-away-from-zero 64-bit signed division (eliminates truncation drift) */
static inline int64_t astro_sdiv64_round(int64_t num, int64_t den)
{
    if (den == 0) return 0;
    int neg = ((num < 0) ^ (den < 0));
    uint64_t un = (num < 0) ? ((uint64_t)(-(num + 1)) + 1u) : (uint64_t)num;
    uint64_t ud = (den < 0) ? ((uint64_t)(-(den + 1)) + 1u) : (uint64_t)den;
    uint64_t q = astro_udiv64(un + (ud >> 1), ud);
    return neg ? -(int64_t)q : (int64_t)q;
}

/* Convert signed APEX Q8 Tv (0x08CC57BE) to exposure duration in ms.
 * T = 2^(-Tv / 256) * 1000 ms. Returns 0 for Bulb (0x4000).
 * Verified on DC-S5D: Tv=-597 -> ~5036 ms (5"), Tv=-1280 -> 32000 ms (30"), Tv=-1536 -> 64000 ms (60").
 */
static inline uint32_t astro_tv_to_ms(int16_t tv_q8)
{
    static const uint32_t k_exp2_q16[16] = {
        65536u,  68438u,  71469u,  74634u,
        77939u,  81390u,  84995u,  88759u,
        92690u,  96795u, 101082u, 105558u,
       110233u, 115115u, 120213u, 125537u
    };
    if (tv_q8 == (int16_t)ASTRO_TV_BULB)
        return 0u;
    int32_t neg = -(int32_t)tv_q8;
    int32_t whole = neg >> 8;
    uint32_t frac = (uint32_t)(neg & 0xFF);
    uint32_t idx = frac >> 4;
    uint32_t sub = frac & 0xFu;
    uint32_t f0  = k_exp2_q16[idx];
    uint32_t f1  = (idx < 15u) ? k_exp2_q16[idx + 1u] : 131072u;
    uint32_t mul_q16 = f0 + (((f1 - f0) * sub) >> 4);
    uint64_t ms = ((uint64_t)1000u * (uint64_t)mul_q16) >> 16;
    if (whole >= 0) {
        if (whole > 9) whole = 9;
        ms <<= (uint32_t)whole;
    } else {
        uint32_t sh = (uint32_t)(-whole);
        if (sh > 16u) return 1u;
        ms >>= sh;
    }
    return (ms == 0u) ? 1u : (uint32_t)ms;
}

/* Extract up to max_stars compact star centroids from a Y-plane.
 * Improvements:
 *   - Uses 2x2 local check at stride `step` (recommended step=2) so narrow sigma=0.8px
 *     focused stars are never skipped between grid lines.
 *   - Computes local 7x7 outer-ring background (24 border pixels) around every peak:
 *     rejects bright plateaus/squares/Moon/clouds (where outer ring is also bright)
 *     and eliminates urban/moonlight gradient bias in the 5x5 Q4 centroid.
 *   - Rejects single-pixel hot pixels (requires >= 2 bright neighbors in 3x3).
 */
static inline uint32_t astro_extract_stars(const uint8_t *y_plane, uint32_t w, uint32_t h,
                                           uint32_t stride, uint32_t step,
                                           AstroStar *out, uint32_t max_stars)
{
    if (!y_plane || w < 64u || h < 64u || stride < w || max_stars == 0u)
        return 0u;
    if (step == 0u) step = 2u;

    /* 1. Fast global noise-floor estimate over 16x16 grid (for coarse pre-filter) */
    uint32_t bg_sum = 0u, bg_cnt = 0u;
    uint32_t gx_step = w / 18u;
    uint32_t gy_step = h / 18u;
    if (gx_step < 1u) gx_step = 1u;
    if (gy_step < 1u) gy_step = 1u;
    for (uint32_t gy = 1u; gy <= 16u; gy++) {
        const uint8_t *row = y_plane + (gy * gy_step) * stride;
        for (uint32_t gx = 1u; gx <= 16u; gx++) {
            bg_sum += row[gx * gx_step];
            bg_cnt++;
        }
    }
    uint32_t g_bg = (bg_cnt > 0u) ? (bg_sum / bg_cnt) : 0u;
    uint32_t mad_sum = 0u;
    for (uint32_t gy = 1u; gy <= 16u; gy++) {
        const uint8_t *row = y_plane + (gy * gy_step) * stride;
        for (uint32_t gx = 1u; gx <= 16u; gx++) {
            int32_t d = (int32_t)row[gx * gx_step] - (int32_t)g_bg;
            mad_sum += (uint32_t)astro_abs32(d);
        }
    }
    uint32_t mad = (bg_cnt > 0u) ? (mad_sum / bg_cnt) : 4u;
    uint32_t contrast_min = (mad * 5u > 20u) ? (mad * 5u) : 20u;
    uint32_t nb_margin    = (mad * 2u > 8u)  ? (mad * 2u) : 8u;
    uint32_t pre_thresh   = (g_bg > 16u ? g_bg - 16u : 0u) + contrast_min;
    if (pre_thresh > 235u) pre_thresh = 235u;

    /* 2. Scan central 84% of frame with stride `step` */
    uint32_t x0 = w / 12u;
    uint32_t x1 = w - x0;
    uint32_t y0 = h / 12u;
    uint32_t y1 = h - y0;
    if (x0 < 8u) x0 = 8u;
    if (y0 < 8u) y0 = 8u;
    if (x1 > w - 8u) x1 = w - 8u;
    if (y1 > h - 8u) y1 = h - 8u;

    uint32_t n = 0u;
    uint32_t min_sep_q4 = 32u * 16u; /* 32 px minimum separation */

    for (uint32_t y = y0; y < y1; y += step) {
        const uint8_t *row = y_plane + y * stride;
        const uint8_t *row1 = row + stride;
        for (uint32_t x = x0; x < x1; x += step) {
            /* Check 2x2 cell when step >= 2 so sharp sigma=0.8px stars never slip between samples */
            uint32_t v = row[x];
            uint32_t sx0 = x, sy0 = y;
            if (step >= 2u) {
                uint32_t v1 = row[x + 1u];
                uint32_t v2 = row1[x];
                uint32_t v3 = row1[x + 1u];
                if (v1 > v) { v = v1; sx0 = x + 1u; sy0 = y; }
                if (v2 > v) { v = v2; sx0 = x;      sy0 = y + 1u; }
                if (v3 > v) { v = v3; sx0 = x + 1u; sy0 = y + 1u; }
            }
            if (v <= pre_thresh) continue;

            /* Refine to exact local peak in 3x3 around (sx0, sy0) */
            uint32_t px = sx0, py = sy0, pv = v;
            for (int32_t dy = -1; dy <= 1; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)sy0 + dy) * stride;
                for (int32_t dx = -1; dx <= 1; dx++) {
                    uint32_t nv = r2[(uint32_t)((int32_t)sx0 + dx)];
                    if (nv > pv) {
                        pv = nv;
                        px = (uint32_t)((int32_t)sx0 + dx);
                        py = (uint32_t)((int32_t)sy0 + dy);
                    }
                }
            }
            if (px < 4u || py < 4u || px + 4u >= w || py + 4u >= h) continue;

            /* Local 7x7 outer-ring background (24 border pixels at max(|dx|,|dy|) == 3) */
            uint32_t ring_sum = 0u;
            for (int32_t dy = -3; dy <= 3; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)py + dy) * stride;
                if (dy == -3 || dy == 3) {
                    for (int32_t dx = -3; dx <= 3; dx++)
                        ring_sum += r2[(uint32_t)((int32_t)px + dx)];
                } else {
                    ring_sum += r2[px - 3u] + r2[px + 3u];
                }
            }
            uint32_t local_bg = ring_sum / 24u;
            if (pv <= local_bg + contrast_min) continue;

            /* Reject extended objects / bright plateaus / flat squares / Moon:
             * peak must stand clearly above local_bg AND at most 4 of 24 ring pixels
             * may exceed local_bg + (pv - local_bg)/2 */
            uint32_t half_hi = local_bg + ((pv - local_bg) >> 1);
            uint32_t ring_hi = 0u;
            for (int32_t dy = -3; dy <= 3; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)py + dy) * stride;
                if (dy == -3 || dy == 3) {
                    for (int32_t dx = -3; dx <= 3; dx++)
                        if (r2[(uint32_t)((int32_t)px + dx)] > half_hi) ring_hi++;
                } else {
                    if (r2[px - 3u] > half_hi) ring_hi++;
                    if (r2[px + 3u] > half_hi) ring_hi++;
                }
            }
            if (ring_hi > 4u) continue;

            /* Hot-pixel rejection: require >= 2 neighbors in 3x3 above local_bg + nb_margin */
            uint32_t nb_ok = 0u;
            uint32_t nb_th = local_bg + nb_margin;
            for (int32_t dy = -1; dy <= 1; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)py + dy) * stride;
                for (int32_t dx = -1; dx <= 1; dx++) {
                    if (dx == 0 && dy == 0) continue;
                    if (r2[(uint32_t)((int32_t)px + dx)] > nb_th) nb_ok++;
                }
            }
            if (nb_ok < 2u) continue;

            /* 5x5 local-background-subtracted sub-pixel centroid in Q4 */
            int32_t sx = 0, sy = 0;
            uint32_t flux = 0u;
            for (int32_t dy = -2; dy <= 2; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)py + dy) * stride;
                for (int32_t dx = -2; dx <= 2; dx++) {
                    int32_t d = (int32_t)r2[(uint32_t)((int32_t)px + dx)] - (int32_t)local_bg;
                    if (d > 0) {
                        sx += dx * d;
                        sy += dy * d;
                        flux += (uint32_t)d;
                    }
                }
            }
            if (flux == 0u) continue;
            int32_t cx_q4 = (int32_t)(px << 4) + (int32_t)astro_sdiv64_round((int64_t)sx * 16, (int64_t)flux);
            int32_t cy_q4 = (int32_t)(py << 4) + (int32_t)astro_sdiv64_round((int64_t)sy * 16, (int64_t)flux);

            /* Merge with existing nearby star or insert into top-K list */
            int merged = 0;
            for (uint32_t k = 0u; k < n; k++) {
                if ((uint32_t)astro_abs32(out[k].x_q4 - cx_q4) < min_sep_q4 &&
                    (uint32_t)astro_abs32(out[k].y_q4 - cy_q4) < min_sep_q4) {
                    if (flux > out[k].flux) {
                        out[k].x_q4 = cx_q4;
                        out[k].y_q4 = cy_q4;
                        out[k].flux = flux;
                    }
                    merged = 1;
                    break;
                }
            }
            if (merged) continue;

            if (n < max_stars) {
                out[n].x_q4 = cx_q4;
                out[n].y_q4 = cy_q4;
                out[n].flux = flux;
                n++;
            } else {
                uint32_t min_i = 0u;
                for (uint32_t k = 1u; k < n; k++) {
                    if (out[k].flux < out[min_i].flux) min_i = k;
                }
                if (flux > out[min_i].flux) {
                    out[min_i].x_q4 = cx_q4;
                    out[min_i].y_q4 = cy_q4;
                    out[min_i].flux = flux;
                }
            }
        }
    }
    return n;
}

/* Solve 2D rigid motion (dx, dy, dtheta) from two star lists separated by dt_ms.
 * Outputs high-precision physical drift (vx_nm_s, vy_nm_s, omega_udeg_s).
 * Strict acceptance gates reject stationary scenes, contradictory pairs, and high residuals.
 */
static inline int astro_solve_rigid_2d(const AstroStar *f1, uint32_t n1,
                                       const AstroStar *f2, uint32_t n2,
                                       uint32_t w, uint32_t h, uint32_t dt_ms,
                                       AstroCalResult *out)
{
    out->vx_nm_s = 0;
    out->vy_nm_s = 0;
    out->omega_udeg_s = 0;
    out->inliers = 0u;
    out->residual_q4 = 0u;
    out->valid = 0u;
    out->has_roll = 0u;

    if (!f1 || !f2 || n1 < 2u || n2 < 2u || dt_ms < 200u || dt_ms > 180000u || w == 0u || h == 0u)
        return -1;
    if (n1 > ASTRO_MAX_STARS) n1 = ASTRO_MAX_STARS;
    if (n2 > ASTRO_MAX_STARS) n2 = ASTRO_MAX_STARS;

    /* Step 1: Consensus translation vote (radius <= 300 px, cluster tol ±16 px) */
    const int32_t max_d_q4 = 300 * 16;
    const int32_t tol_q4   = 16 * 16;
    int32_t best_dx = 0, best_dy = 0;
    uint32_t best_votes = 0u;

    for (uint32_t i = 0u; i < n1; i++) {
        for (uint32_t j = 0u; j < n2; j++) {
            int32_t dx = f2[j].x_q4 - f1[i].x_q4;
            int32_t dy = f2[j].y_q4 - f1[i].y_q4;
            if (astro_abs32(dx) > max_d_q4 || astro_abs32(dy) > max_d_q4)
                continue;
            uint32_t votes = 0u;
            for (uint32_t a = 0u; a < n1; a++) {
                int32_t ex = f1[a].x_q4 + dx;
                int32_t ey = f1[a].y_q4 + dy;
                for (uint32_t b = 0u; b < n2; b++) {
                    if (astro_abs32(f2[b].x_q4 - ex) <= tol_q4 &&
                        astro_abs32(f2[b].y_q4 - ey) <= tol_q4) {
                        votes++;
                        break;
                    }
                }
            }
            if (votes > best_votes) {
                best_votes = votes;
                best_dx = dx;
                best_dy = dy;
            }
        }
    }
    if (best_votes < 2u)
        return -2;

    /* Step 2: Build matched pairs (one-to-one nearest within tol_q4) */
    int32_t p1x[ASTRO_MAX_STARS], p1y[ASTRO_MAX_STARS];
    int32_t p2x[ASTRO_MAX_STARS], p2y[ASTRO_MAX_STARS];
    uint8_t used2[ASTRO_MAX_STARS];
    for (uint32_t j = 0u; j < n2; j++) used2[j] = 0u;

    uint32_t m = 0u;
    for (uint32_t i = 0u; i < n1 && m < ASTRO_MAX_STARS; i++) {
        int32_t ex = f1[i].x_q4 + best_dx;
        int32_t ey = f1[i].y_q4 + best_dy;
        int32_t best_dist = tol_q4 * 2 + 1;
        int32_t best_j = -1;
        for (uint32_t j = 0u; j < n2; j++) {
            if (used2[j]) continue;
            int32_t dist = astro_abs32(f2[j].x_q4 - ex) + astro_abs32(f2[j].y_q4 - ey);
            if (dist < best_dist &&
                astro_abs32(f2[j].x_q4 - ex) <= tol_q4 &&
                astro_abs32(f2[j].y_q4 - ey) <= tol_q4) {
                best_dist = dist;
                best_j = (int32_t)j;
            }
        }
        if (best_j >= 0) {
            used2[best_j] = 1u;
            p1x[m] = f1[i].x_q4;
            p1y[m] = f1[i].y_q4;
            p2x[m] = f2[best_j].x_q4;
            p2y[m] = f2[best_j].y_q4;
            m++;
        }
    }
    if (m < 2u)
        return -3;

    /* Step 3: 2-pass trimmed 2D rigid small-angle Procrustes around image center (cx, cy).
     * Uses microdegree precision (1 rad = 57,295,780 udeg).
     */
    int32_t cx_q4 = (int32_t)(w << 3);
    int32_t cy_q4 = (int32_t)(h << 3);
    uint8_t keep[ASTRO_MAX_STARS];
    for (uint32_t k = 0u; k < m; k++) keep[k] = 1u;

    int64_t dtheta_udeg = 0;
    int64_t dx_c_q4 = 0, dy_c_q4 = 0;
    uint32_t active_m = m;
    uint64_t res_sum = 0u;

    for (int pass = 0; pass < 2; pass++) {
        int64_t m1x = 0, m1y = 0, m2x = 0, m2y = 0;
        uint32_t cnt = 0u;
        for (uint32_t k = 0u; k < m; k++) {
            if (!keep[k]) continue;
            m1x += p1x[k]; m1y += p1y[k];
            m2x += p2x[k]; m2y += p2y[k];
            cnt++;
        }
        if (cnt < 2u) return -4;
        active_m = cnt;
        /* Keep centroids in Q8 (4x finer than Q4) to avoid rounding noise */
        int64_t m1x_q8 = astro_sdiv64_round(m1x * 16, (int64_t)cnt);
        int64_t m1y_q8 = astro_sdiv64_round(m1y * 16, (int64_t)cnt);
        int64_t m2x_q8 = astro_sdiv64_round(m2x * 16, (int64_t)cnt);
        int64_t m2y_q8 = astro_sdiv64_round(m2y * 16, (int64_t)cnt);

        int64_t s_cross = 0, s_dot = 0;
        for (uint32_t k = 0u; k < m; k++) {
            if (!keep[k]) continue;
            int64_t u1 = ((int64_t)p1x[k] << 4) - m1x_q8;
            int64_t v1 = ((int64_t)p1y[k] << 4) - m1y_q8;
            int64_t u2 = ((int64_t)p2x[k] << 4) - m2x_q8;
            int64_t v2 = ((int64_t)p2y[k] << 4) - m2y_q8;
            s_cross += (u1 * v2 - v1 * u2) >> 8;
            s_dot   += (u1 * u2 + v1 * v2) >> 8;
        }

        dtheta_udeg = 0;
        out->has_roll = 0u;
        if (cnt >= 3u && s_dot > 10000) {
            dtheta_udeg = astro_sdiv64_round(s_cross * 57295780ll, s_dot);
            out->has_roll = 1u;
        }

        /* Compute optical-center shift in Q8 then convert to Q4 for residuals, keep Q8 for velocity */
        int64_t dx_c_q8 = (m2x_q8 - m1x_q8) - astro_sdiv64_round(dtheta_udeg * (((int64_t)cy_q4 << 4) - m1y_q8), 57295780ll);
        int64_t dy_c_q8 = (m2y_q8 - m1y_q8) + astro_sdiv64_round(dtheta_udeg * (((int64_t)cx_q4 << 4) - m1x_q8), 57295780ll);
        dx_c_q4 = dx_c_q8; /* actually Q8! named dx_c_q4 below -> keep exact Q8 */
        dy_c_q4 = dy_c_q8;

        res_sum = 0u;
        uint32_t kept_next = 0u;
        for (uint32_t k = 0u; k < m; k++) {
            if (!keep[k]) continue;
            int64_t rx_q8 = ((int64_t)p1x[k] - cx_q4) * 16;
            int64_t ry_q8 = ((int64_t)p1y[k] - cy_q4) * 16;
            int64_t pred_x_q8 = ((int64_t)p1x[k] << 4) + dx_c_q8 - astro_sdiv64_round(dtheta_udeg * ry_q8, 57295780ll);
            int64_t pred_y_q8 = ((int64_t)p1y[k] << 4) + dy_c_q8 + astro_sdiv64_round(dtheta_udeg * rx_q8, 57295780ll);
            int32_t err_q4 = (int32_t)(astro_abs32((int32_t)((((int64_t)p2x[k] << 4) - pred_x_q8) >> 4)) +
                                       astro_abs32((int32_t)((((int64_t)p2y[k] << 4) - pred_y_q8) >> 4)));
            res_sum += (uint64_t)err_q4;
            if (pass == 0 && err_q4 <= 32) kept_next++; /* <= 2.0 px */
        }
        if (pass == 0 && kept_next < cnt) {
            if (kept_next < 2u || kept_next * 2u < m)
                return -5; /* Too many outliers: reject contaminated fit instead of keeping it! */
            for (uint32_t k = 0u; k < m; k++) {
                if (!keep[k]) continue;
                int64_t rx_q8 = ((int64_t)p1x[k] - cx_q4) * 16;
                int64_t ry_q8 = ((int64_t)p1y[k] - cy_q4) * 16;
                int64_t pred_x_q8 = ((int64_t)p1x[k] << 4) + dx_c_q8 - astro_sdiv64_round(dtheta_udeg * ry_q8, 57295780ll);
                int64_t pred_y_q8 = ((int64_t)p1y[k] << 4) + dy_c_q8 + astro_sdiv64_round(dtheta_udeg * rx_q8, 57295780ll);
                int32_t err_q4 = (int32_t)(astro_abs32((int32_t)((((int64_t)p2x[k] << 4) - pred_x_q8) >> 4)) +
                                           astro_abs32((int32_t)((((int64_t)p2y[k] << 4) - pred_y_q8) >> 4)));
                if (err_q4 > 32) keep[k] = 0u;
            }
        } else {
            break;
        }
    }

    /* Step 4: Strict confidence gates */
    uint32_t mean_res_q4 = (uint32_t)astro_udiv64(res_sum, (uint64_t)active_m);
    if (mean_res_q4 > 24u) /* > 1.5 px mean residual -> reject! */
        return -6;

    /* Non-stationary gate: require >= 1.5 px translation (384 in Q8) OR >= 0.015 deg rotation (15000 udeg) */
    int64_t abs_dx_q8 = (dx_c_q4 < 0) ? -dx_c_q4 : dx_c_q4;
    int64_t abs_dy_q8 = (dy_c_q4 < 0) ? -dy_c_q4 : dy_c_q4;
    int64_t abs_th    = (dtheta_udeg < 0) ? -dtheta_udeg : dtheta_udeg;
    if ((abs_dx_q8 + abs_dy_q8) < 384ll && abs_th < 15000ll)
        return -7; /* Stationary scene / foreground */

    /* Convert Q8 pixels to nanometers:
     * 1 px at width w = (5940 * 6000 / w) nm = 35,640,000 / w nm
     * dx_nm = (dx_c_q8 * 35,640,000) / (w * 256) = (dx_c_q8 * 139218.75) / w
     * Exact integer: (dx_c_q8 * 556875) / (w * 4)
     */
    int64_t dx_nm = astro_sdiv64_round(dx_c_q4 * 556875ll, (int64_t)w * 4ll);
    int64_t dy_nm = astro_sdiv64_round(dy_c_q4 * 556875ll, (int64_t)w * 4ll);

    int64_t vx_nm_s = astro_sdiv64_round(dx_nm * 1000ll, (int64_t)dt_ms);
    int64_t vy_nm_s = astro_sdiv64_round(dy_nm * 1000ll, (int64_t)dt_ms);
    int64_t om_udeg = astro_sdiv64_round(dtheta_udeg * 1000ll, (int64_t)dt_ms);

    /* Plausible angular velocity gate: <= 0.10 deg/s (100,000 udeg/s) */
    if (om_udeg > 100000ll || om_udeg < -100000ll)
        return -8;

    out->vx_nm_s      = (int32_t)vx_nm_s;
    out->vy_nm_s      = (int32_t)vy_nm_s;
    out->omega_udeg_s = (int32_t)om_udeg;
    out->inliers      = active_m;
    out->residual_q4  = mean_res_q4;
    out->valid        = 1u;
    return 0;
}

/* Bottleneck axis codes returned by astro_compute_tmax_detail */
enum {
    ASTRO_LIM_CAP  = 0u, /* Unified 30 min cap */
    ASTRO_LIM_X    = 1u,
    ASTRO_LIM_Y    = 2u,
    ASTRO_LIM_ROLL = 3u,
};

/* Maximum safe centered (-R -> +R) tracking duration in ms + bottleneck axis.
 * lim_x_0p1um / lim_y_0p1um in 0.1 um (= 100 nm); lim_r_mdeg in 0.001 deg (= 1000 udeg).
 */
static inline uint32_t astro_stroke_duration(int32_t vx_nm_s, int32_t vy_nm_s,
                                                 int32_t omega_udeg_s,
                                                 int32_t lim_x_0p1um, int32_t lim_y_0p1um,
                                                 int32_t lim_r_mdeg,
                                                 uint8_t *out_axis)
{
    /* Preserve the physical limiting axis even if the 30-minute policy wins. */
    uint32_t tmax = UINT32_MAX;
    uint8_t  axis = ASTRO_LIM_CAP;
    uint64_t ax = (uint64_t)(uint32_t)astro_abs32(vx_nm_s);
    uint64_t ay = (uint64_t)(uint32_t)astro_abs32(vy_nm_s);
    uint64_t ar = (uint64_t)(uint32_t)astro_abs32(omega_udeg_s);
    if (ax > 0u) {
        /* 2 * lim_x_0p1um * 100 nm * 1000 ms/s / vx_nm_s */
        uint64_t tx = astro_udiv64((uint64_t)(uint32_t)(2 * lim_x_0p1um) * 100000ull, ax);
        if (tx < tmax) { tmax = (uint32_t)tx; axis = ASTRO_LIM_X; }
    }
    if (ay > 0u) {
        uint64_t ty = astro_udiv64((uint64_t)(uint32_t)(2 * lim_y_0p1um) * 100000ull, ay);
        if (ty < tmax) { tmax = (uint32_t)ty; axis = ASTRO_LIM_Y; }
    }
    if (ar > 0u) {
        /* 2 * lim_r_mdeg * 1000 udeg * 1000 ms/s / omega_udeg_s */
        uint64_t tr = astro_udiv64((uint64_t)(uint32_t)(2 * lim_r_mdeg) * 1000000ull, ar);
        if (tr < tmax) { tmax = (uint32_t)tr; axis = ASTRO_LIM_ROLL; }
    }
    if (out_axis) *out_axis = axis;
    return tmax;
}

static inline uint32_t astro_compute_tmax_detail(int32_t vx_nm_s, int32_t vy_nm_s,
                                                 int32_t omega_udeg_s,
                                                 int32_t lx, int32_t ly, int32_t lr,
                                                 uint8_t *out_axis)
{
    uint32_t ms = astro_stroke_duration(vx_nm_s, vy_nm_s, omega_udeg_s, lx, ly, lr, out_axis);
    if (ms < ASTRO_MAX_TRACK_MS) return ms;
    if (out_axis) *out_axis = ASTRO_LIM_CAP;
    return ASTRO_MAX_TRACK_MS;
}

/* A centered exposure starts half a planned span before the middle of the rail.
 * The time to the forward stop therefore differs from both the shutter timer
 * and the full end-to-end duration. A completed ramp holds its last pose. */
static inline uint32_t astro_travel_left_ms(uint32_t stroke, uint32_t span, uint32_t dt)
{
    if (span > stroke) span = stroke;
    if (dt >= span || dt >= ASTRO_MAX_TRACK_MS) return 0u;
    uint32_t end = stroke / 2u + span / 2u;
    if (end > ASTRO_MAX_TRACK_MS) end = ASTRO_MAX_TRACK_MS;
    return end > dt ? end - dt : 0u;
}

/* Signed position in thousandths of the safe half-stroke, from the last
 * actuator command. The command already includes polarity and Q8 scaling. */
static inline int32_t astro_travel_position(int32_t cmd, int32_t limit, int32_t scale_q8)
{
    int32_t full = (limit * scale_q8 + 128) / 256;
    if (full <= 0) return 0;
    return astro_clamp32(cmd * 1000 / full, -1000, 1000);
}

static inline uint32_t astro_compute_tmax_ms(int32_t vx_nm_s, int32_t vy_nm_s,
                                             int32_t omega_udeg_s,
                                             int32_t lim_x_0p1um, int32_t lim_y_0p1um,
                                             int32_t lim_r_mdeg)
{
    return astro_compute_tmax_detail(vx_nm_s, vy_nm_s, omega_udeg_s,
                                     lim_x_0p1um, lim_y_0p1um, lim_r_mdeg, 0);
}

/* Evaluate centered clamped 3-axis pose at elapsed time dt_ms in [0, span_ms]
 * Uses rounded 64-bit fixed-point scaling: < 0.05 px numerical drift over 30 min.
 */
static inline AstroPose astro_eval_pose(uint32_t dt_ms, uint32_t span_ms,
                                        int32_t vx_nm_s, int32_t vy_nm_s,
                                        int32_t omega_udeg_s,
                                        int32_t lim_x_0p1um, int32_t lim_y_0p1um,
                                        int32_t lim_r_mdeg)
{
    AstroPose p;
    if (dt_ms > span_ms) dt_ms = span_ms;
    int64_t t_rel_ms = (int64_t)dt_ms - (int64_t)(span_ms / 2u);
    /* nm/s * ms / 100,000 = 0.1 um; udeg/s * ms / 1,000,000 = mdeg */
    int32_t x = (int32_t)astro_sdiv64_round((int64_t)vx_nm_s * t_rel_ms, 100000ll);
    int32_t y = (int32_t)astro_sdiv64_round((int64_t)vy_nm_s * t_rel_ms, 100000ll);
    int32_t r = (int32_t)astro_sdiv64_round((int64_t)omega_udeg_s * t_rel_ms, 1000000ll);
    p.x_0p1um   = astro_clamp32(x, -lim_x_0p1um, lim_x_0p1um);
    p.y_0p1um   = astro_clamp32(y, -lim_y_0p1um, lim_y_0p1um);
    p.roll_mdeg = astro_clamp32(r, -lim_r_mdeg,  lim_r_mdeg);
    return p;
}

/* Causal expanding-window OLS accumulator through the origin (zero-FPU 64-bit).
 * Refines (vx_nm_s, vy_nm_s, omega_udeg_s) as each new frame arrives after the anchor frame. */
typedef struct {
    int64_t  sum_t2;   /* sum(tau_ms^2) */
    int64_t  sum_tx;   /* sum(tau_ms * dx_nm) */
    int64_t  sum_ty;   /* sum(tau_ms * dy_nm) */
    int64_t  sum_tr;   /* sum(tau_ms * dtheta_udeg) */
    uint32_t samples;  /* number of frames accumulated after anchor */
} AstroDynOls;

static inline void astro_dyn_ols_reset(AstroDynOls *ols)
{
    if (!ols) return;
    ols->sum_t2  = 0;
    ols->sum_tx  = 0;
    ols->sum_ty  = 0;
    ols->sum_tr  = 0;
    ols->samples = 0u;
}

static inline int astro_dyn_ols_add(AstroDynOls *ols, uint32_t tau_ms,
                                    int64_t dx_nm, int64_t dy_nm, int64_t dtheta_udeg,
                                    int32_t *out_vx, int32_t *out_vy, int32_t *out_omega)
{
    if (!ols || tau_ms < 200u || tau_ms > 180000u) return -1;
    int64_t t = (int64_t)tau_ms;
    ols->sum_t2 += t * t;
    ols->sum_tx += t * dx_nm;
    ols->sum_ty += t * dy_nm;
    ols->sum_tr += t * dtheta_udeg;
    ols->samples++;
    if (ols->sum_t2 <= 0) return -2;
    if (out_vx)    *out_vx    = (int32_t)astro_sdiv64_round(ols->sum_tx * 1000ll, ols->sum_t2);
    if (out_vy)    *out_vy    = (int32_t)astro_sdiv64_round(ols->sum_ty * 1000ll, ols->sum_t2);
    if (out_omega) *out_omega = (int32_t)astro_sdiv64_round(ols->sum_tr * 1000ll, ols->sum_t2);
    return 0;
}

#endif /* S5_ASTRO_MATH_H */
