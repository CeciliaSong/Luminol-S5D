/* Zero-FPU integer math core for Pentax-style 3-Axis IBIS Astrotracer (astro.s5p).
 *
 * Host-testable (included by both plugins/astro.c and host/QEMU unit tests):
 *   1. APEX Q8 Tv -> exposure duration (ms)
 *   2. Sub-pixel 5x5 star-centroid extraction from Y-plane (NV12/NV16)
 *   3. Robust pairwise-consensus + 2D rigid Procrustes (dx, dy, dtheta) solver
 *   4. Sensor-plane velocity (0.1 um/s, mdeg/s) & max safe tracking duration T_max
 *   5. Centered (-T/2 -> +T/2) clamped 3-axis trajectory evaluator
 */
#ifndef S5_ASTRO_MATH_H
#define S5_ASTRO_MATH_H

#include <stdint.h>

#define ASTRO_MAX_STARS       24u
#define ASTRO_TV_BULB         0x4000  /* Firmware Bulb sentinel at 0x08CC57BE */
#define ASTRO_S5_PITCH_NM     5940u   /* DC-S5 full-frame 24MP pitch = 5.94 um/px */
#define ASTRO_S5_FULL_W       6000u

typedef struct {
    int32_t  x_q4;   /* Sub-pixel X in 1/16 px (Q4) */
    int32_t  y_q4;   /* Sub-pixel Y in 1/16 px (Q4) */
    uint32_t flux;   /* Background-subtracted 5x5 integrated flux */
} AstroStar;

typedef struct {
    int32_t  vx_0p1um_s;   /* X drift velocity in 0.1 um/s */
    int32_t  vy_0p1um_s;   /* Y drift velocity in 0.1 um/s */
    int32_t  omega_mdeg_s; /* Roll angular velocity in 0.001 deg/s */
    uint32_t inliers;      /* Matched inlier star count */
    uint32_t residual_q4;  /* Mean residual error in 1/16 px */
    uint8_t  valid;        /* 1 = valid calibration */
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

/* Convert signed APEX Q8 Tv (0x08CC57BE) to exposure duration in ms.
 * T = 2^(-Tv / 256) * 1000 ms. Returns 0 for Bulb (0x4000).
 * Verified on DC-S5D: Tv=-597 -> ~5035 ms (5"), Tv=-1280 -> 32000 ms (30"), Tv=-1536 -> 64000 ms (60").
 */
static inline uint32_t astro_tv_to_ms(int16_t tv_q8)
{
    /* 2^(k/16) * 65536 for k = 0..15 */
    static const uint32_t k_exp2_q16[16] = {
        65536u,  68438u,  71469u,  74634u,
        77939u,  81390u,  84995u,  88759u,
        92690u,  96795u, 101082u, 105558u,
       110233u, 115115u, 120213u, 125537u
    };
    if (tv_q8 == (int16_t)ASTRO_TV_BULB)
        return 0u;
    int32_t neg = -(int32_t)tv_q8; /* positive for >= 1s */
    /* Split neg = whole * 256 + frac (0 <= frac < 256) */
    int32_t whole = neg >> 8;
    uint32_t frac = (uint32_t)(neg & 0xFF);
    /* Linear interpolation inside 16-entry table */
    uint32_t idx = frac >> 4;
    uint32_t sub = frac & 0xFu;
    uint32_t f0  = k_exp2_q16[idx];
    uint32_t f1  = (idx < 15u) ? k_exp2_q16[idx + 1u] : 131072u;
    uint32_t mul_q16 = f0 + (((f1 - f0) * sub) >> 4);
    /* Base value at whole=0 is 1000 ms * mul_q16 / 65536 */
    uint64_t ms = ((uint64_t)1000u * (uint64_t)mul_q16) >> 16;
    if (whole >= 0) {
        if (whole > 9) whole = 9; /* cap at ~512s */
        ms <<= (uint32_t)whole;
    } else {
        uint32_t sh = (uint32_t)(-whole);
        if (sh > 16u) return 1u;
        ms >>= sh;
    }
    return (ms == 0u) ? 1u : (uint32_t)ms;
}

/* Extract up to max_stars bright local-maximum star centroids from a Y-plane.
 * Rejects single-pixel hot pixels by requiring >= 3 bright neighbors in 3x3.
 * Computes Q4 (1/16 px) intensity-weighted centroid in a 5x5 window.
 */
static inline uint32_t astro_extract_stars(const uint8_t *y_plane, uint32_t w, uint32_t h,
                                           uint32_t stride, uint32_t step,
                                           AstroStar *out, uint32_t max_stars)
{
    if (!y_plane || w < 64u || h < 64u || stride < w || max_stars == 0u)
        return 0u;
    if (step == 0u) step = 2u;

    /* 1. Fast background mean & MAD estimate over 16x16 grid */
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
    uint32_t bg = (bg_cnt > 0u) ? (bg_sum / bg_cnt) : 0u;
    uint32_t mad_sum = 0u;
    for (uint32_t gy = 1u; gy <= 16u; gy++) {
        const uint8_t *row = y_plane + (gy * gy_step) * stride;
        for (uint32_t gx = 1u; gx <= 16u; gx++) {
            int32_t d = (int32_t)row[gx * gx_step] - (int32_t)bg;
            mad_sum += (uint32_t)astro_abs32(d);
        }
    }
    uint32_t mad = (bg_cnt > 0u) ? (mad_sum / bg_cnt) : 4u;
    uint32_t thresh = bg + ((mad * 5u > 20u) ? (mad * 5u) : 20u);
    if (thresh > 240u) thresh = 240u;
    uint32_t nb_thresh = bg + ((mad * 2u > 10u) ? (mad * 2u) : 10u);

    /* 2. Scan central 84% of frame with stride `step` */
    uint32_t x0 = w / 12u;
    uint32_t x1 = w - x0;
    uint32_t y0 = h / 12u;
    uint32_t y1 = h - y0;
    if (x0 < 6u) x0 = 6u;
    if (y0 < 6u) y0 = 6u;
    if (x1 > w - 6u) x1 = w - 6u;
    if (y1 > h - 6u) y1 = h - 6u;

    uint32_t n = 0u;
    uint32_t min_sep_q4 = 32u * 16u; /* 32 px minimum separation */

    for (uint32_t y = y0; y < y1; y += step) {
        const uint8_t *row = y_plane + y * stride;
        for (uint32_t x = x0; x < x1; x += step) {
            uint32_t v = row[x];
            if (v <= thresh) continue;

            /* Refine to exact local peak in 3x3 around (x, y) */
            uint32_t px = x, py = y, pv = v;
            for (int32_t dy = -1; dy <= 1; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)y + dy) * stride;
                for (int32_t dx = -1; dx <= 1; dx++) {
                    uint32_t nv = r2[(uint32_t)((int32_t)x + dx)];
                    if (nv > pv) { pv = nv; px = (uint32_t)((int32_t)x + dx); py = (uint32_t)((int32_t)y + dy); }
                }
            }

            /* Hot-pixel rejection: require >= 3 neighbors in 3x3 above nb_thresh */
            uint32_t nb_ok = 0u;
            for (int32_t dy = -1; dy <= 1; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)py + dy) * stride;
                for (int32_t dx = -1; dx <= 1; dx++) {
                    if (dx == 0 && dy == 0) continue;
                    if (r2[(uint32_t)((int32_t)px + dx)] > nb_thresh) nb_ok++;
                }
            }
            if (nb_ok < 3u) continue;

            /* 5x5 sub-pixel weighted centroid in Q4 */
            int32_t sx = 0, sy = 0;
            uint32_t flux = 0u;
            for (int32_t dy = -2; dy <= 2; dy++) {
                const uint8_t *r2 = y_plane + (uint32_t)((int32_t)py + dy) * stride;
                for (int32_t dx = -2; dx <= 2; dx++) {
                    int32_t d = (int32_t)r2[(uint32_t)((int32_t)px + dx)] - (int32_t)bg;
                    if (d > 0) {
                        sx += dx * d;
                        sy += dy * d;
                        flux += (uint32_t)d;
                    }
                }
            }
            if (flux == 0u) continue;
            int32_t cx_q4 = (int32_t)(px << 4) + ((sx * 16) / (int32_t)flux);
            int32_t cy_q4 = (int32_t)(py << 4) + ((sy * 16) / (int32_t)flux);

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
                /* Replace weakest star if brighter */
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
 * Converts to physical sensor drift (vx_0p1um_s, vy_0p1um_s, omega_mdeg_s).
 */
static inline int astro_solve_rigid_2d(const AstroStar *f1, uint32_t n1,
                                       const AstroStar *f2, uint32_t n2,
                                       uint32_t w, uint32_t h, uint32_t dt_ms,
                                       AstroCalResult *out)
{
    out->vx_0p1um_s = 0;
    out->vy_0p1um_s = 0;
    out->omega_mdeg_s = 0;
    out->inliers = 0u;
    out->residual_q4 = 0u;
    out->valid = 0u;
    out->has_roll = 0u;

    if (!f1 || !f2 || n1 == 0u || n2 == 0u || dt_ms < 200u || w == 0u || h == 0u)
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
     * Pass 2 rejects outlier pairs (airplanes/satellites/branches) with residual > 3.0 px (48 Q4).
     */
    int32_t cx_q4 = (int32_t)(w << 3); /* (w/2) * 16 */
    int32_t cy_q4 = (int32_t)(h << 3);
    uint8_t keep[ASTRO_MAX_STARS];
    for (uint32_t k = 0u; k < m; k++) keep[k] = 1u;

    int32_t dtheta_mdeg = 0;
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
        if (cnt < 2u) break;
        active_m = cnt;
        m1x = astro_sdiv64(m1x, (int64_t)cnt);
        m1y = astro_sdiv64(m1y, (int64_t)cnt);
        m2x = astro_sdiv64(m2x, (int64_t)cnt);
        m2y = astro_sdiv64(m2y, (int64_t)cnt);

        int64_t s_cross = 0, s_dot = 0;
        for (uint32_t k = 0u; k < m; k++) {
            if (!keep[k]) continue;
            int64_t u1 = p1x[k] - m1x;
            int64_t v1 = p1y[k] - m1y;
            int64_t u2 = p2x[k] - m2x;
            int64_t v2 = p2y[k] - m2y;
            s_cross += u1 * v2 - v1 * u2;
            s_dot   += u1 * u2 + v1 * v2;
        }

        dtheta_mdeg = 0;
        out->has_roll = 0u;
        if (cnt >= 3u && s_dot > 10000) {
            /* 1 rad = 57295.78 mdeg */
            dtheta_mdeg = (int32_t)astro_sdiv64(s_cross * 57296, s_dot);
            out->has_roll = 1u;
        }

        dx_c_q4 = (m2x - m1x) - astro_sdiv64((int64_t)dtheta_mdeg * (cy_q4 - m1y), 57296);
        dy_c_q4 = (m2y - m1y) + astro_sdiv64((int64_t)dtheta_mdeg * (cx_q4 - m1x), 57296);

        res_sum = 0u;
        uint32_t kept_next = 0u;
        for (uint32_t k = 0u; k < m; k++) {
            if (!keep[k]) continue;
            int64_t rx = p1x[k] - cx_q4;
            int64_t ry = p1y[k] - cy_q4;
            int64_t pred_x = p1x[k] + dx_c_q4 - astro_sdiv64((int64_t)dtheta_mdeg * ry, 57296);
            int64_t pred_y = p1y[k] + dy_c_q4 + astro_sdiv64((int64_t)dtheta_mdeg * rx, 57296);
            int32_t err = astro_abs32((int32_t)(p2x[k] - pred_x)) + astro_abs32((int32_t)(p2y[k] - pred_y));
            res_sum += (uint64_t)err;
            if (pass == 0 && err <= 48) kept_next++;
        }
        /* Only trim on pass 0 if >= 3 clean inliers survive */
        if (pass == 0 && kept_next >= 3u && kept_next < cnt) {
            for (uint32_t k = 0u; k < m; k++) {
                if (!keep[k]) continue;
                int64_t rx = p1x[k] - cx_q4;
                int64_t ry = p1y[k] - cy_q4;
                int64_t pred_x = p1x[k] + dx_c_q4 - astro_sdiv64((int64_t)dtheta_mdeg * ry, 57296);
                int64_t pred_y = p1y[k] + dy_c_q4 + astro_sdiv64((int64_t)dtheta_mdeg * rx, 57296);
                int32_t err = astro_abs32((int32_t)(p2x[k] - pred_x)) + astro_abs32((int32_t)(p2y[k] - pred_y));
                if (err > 48) keep[k] = 0u;
            }
        } else {
            break;
        }
    }

    /* Convert Q4 pixels to 0.1 um:
     * 1 px at width w = (5940 * 6000 / w) nm = (5940 * 6000 / (w * 100)) [0.1 um]
     * dx_0p1um = (dx_c_q4 * 5940 * 6000) / (w * 100 * 16) = (dx_c_q4 * 22275) / w
     * vx_0p1um_s = (dx_0p1um * 1000) / dt_ms
     */
    int64_t dx_0p1um = astro_sdiv64(dx_c_q4 * 22275, (int64_t)w);
    int64_t dy_0p1um = astro_sdiv64(dy_c_q4 * 22275, (int64_t)w);

    out->vx_0p1um_s   = (int32_t)astro_sdiv64(dx_0p1um * 1000, (int64_t)dt_ms);
    out->vy_0p1um_s   = (int32_t)astro_sdiv64(dy_0p1um * 1000, (int64_t)dt_ms);
    out->omega_mdeg_s = (int32_t)astro_sdiv64((int64_t)dtheta_mdeg * 1000, (int64_t)dt_ms);
    out->inliers      = active_m;
    out->residual_q4  = (uint32_t)astro_udiv64(res_sum, (uint64_t)active_m);
    out->valid        = 1u;
    return 0;
}

/* Bottleneck axis codes returned by astro_compute_tmax_detail */
enum {
    ASTRO_LIM_CAP  = 0u, /* 6 min cap */
    ASTRO_LIM_X    = 1u,
    ASTRO_LIM_Y    = 2u,
    ASTRO_LIM_ROLL = 3u,
};

/* Maximum safe centered (-R -> +R) tracking duration in ms + bottleneck axis */
static inline uint32_t astro_compute_tmax_detail(int32_t vx_0p1um_s, int32_t vy_0p1um_s,
                                                 int32_t omega_mdeg_s,
                                                 int32_t lim_x_0p1um, int32_t lim_y_0p1um,
                                                 int32_t lim_r_mdeg,
                                                 uint8_t *out_axis)
{
    uint32_t tmax = 360000u; /* 6 min cap */
    uint8_t  axis = ASTRO_LIM_CAP;
    int32_t ax = astro_abs32(vx_0p1um_s);
    int32_t ay = astro_abs32(vy_0p1um_s);
    int32_t ar = astro_abs32(omega_mdeg_s);
    if (ax > 0) {
        uint32_t tx = (uint32_t)astro_udiv64((uint64_t)(2 * lim_x_0p1um) * 1000u, (uint64_t)(uint32_t)ax);
        if (tx < tmax) { tmax = tx; axis = ASTRO_LIM_X; }
    }
    if (ay > 0) {
        uint32_t ty = (uint32_t)astro_udiv64((uint64_t)(2 * lim_y_0p1um) * 1000u, (uint64_t)(uint32_t)ay);
        if (ty < tmax) { tmax = ty; axis = ASTRO_LIM_Y; }
    }
    if (ar > 0) {
        uint32_t tr = (uint32_t)astro_udiv64((uint64_t)(2 * lim_r_mdeg) * 1000u, (uint64_t)(uint32_t)ar);
        if (tr < tmax) { tmax = tr; axis = ASTRO_LIM_ROLL; }
    }
    if (out_axis) *out_axis = axis;
    return tmax;
}

static inline uint32_t astro_compute_tmax_ms(int32_t vx_0p1um_s, int32_t vy_0p1um_s,
                                             int32_t omega_mdeg_s,
                                             int32_t lim_x_0p1um, int32_t lim_y_0p1um,
                                             int32_t lim_r_mdeg)
{
    return astro_compute_tmax_detail(vx_0p1um_s, vy_0p1um_s, omega_mdeg_s,
                                     lim_x_0p1um, lim_y_0p1um, lim_r_mdeg, 0);
}

/* Evaluate centered clamped 3-axis pose at elapsed time dt_ms in [0, span_ms] */
static inline AstroPose astro_eval_pose(uint32_t dt_ms, uint32_t span_ms,
                                        int32_t vx_0p1um_s, int32_t vy_0p1um_s,
                                        int32_t omega_mdeg_s,
                                        int32_t lim_x_0p1um, int32_t lim_y_0p1um,
                                        int32_t lim_r_mdeg)
{
    AstroPose p;
    if (dt_ms > span_ms) dt_ms = span_ms;
    int32_t t_rel_ms = (int32_t)dt_ms - (int32_t)(span_ms / 2u);
    int32_t x = (int32_t)astro_sdiv64((int64_t)vx_0p1um_s * (int64_t)t_rel_ms, 1000);
    int32_t y = (int32_t)astro_sdiv64((int64_t)vy_0p1um_s * (int64_t)t_rel_ms, 1000);
    int32_t r = (int32_t)astro_sdiv64((int64_t)omega_mdeg_s * (int64_t)t_rel_ms, 1000);
    p.x_0p1um   = astro_clamp32(x, -lim_x_0p1um, lim_x_0p1um);
    p.y_0p1um   = astro_clamp32(y, -lim_y_0p1um, lim_y_0p1um);
    p.roll_mdeg = astro_clamp32(r, -lim_r_mdeg,  lim_r_mdeg);
    return p;
}

#endif /* S5_ASTRO_MATH_H */
