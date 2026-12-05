// Copyright (c) Meta Platforms, Inc. and affiliates.

/*
 * Avatar: a little white-and-gold phoenix ("Phoenix"; rename freely). A
 * chibi bird standing upright: a round white head on a pear-shaped cream
 * body with scalloped chest feathers, big wings raised in a V (peach-orange
 * coverts, long cream primaries with feathered trailing edges), a fan of
 * orange-gold tail plumes behind thin golden legs and talons, a gold-tipped
 * feather crest curling up from the crown, and a glowing golden halo floating
 * above it. It wears cream-and-gold over-ear headphones. White face panel,
 * black bead eyes with a shine, a small orange beak that opens to talk, peach
 * cheeks. Personality: serene, warm and kind, a gentle music-loving guardian
 * that listens closely (wing to the headphone) and lights up when petted.
 */

#include "muse_pixel.h"
#include "muse_speaking.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define W MUSE_PX_W
#define H MUSE_PX_H
#define TAU 6.2831853f

/* ---------------------------------------------------------------------------
 * Palette
 * ------------------------------------------------------------------------- */

enum {
    C_BG = 0,
    C_OUT,       /* outline */
    C_BD,        /* plumage dark */
    C_BM,        /* plumage mid */
    C_BL,        /* plumage light */
    C_BH,        /* plumage highlight */
    C_RIM,       /* state-tinted rim light */
    C_SKIND,     /* face panel shade */
    C_SKIN,
    C_SKINL,
    C_IRIS,      /* bead eyes */
    C_BLUSH,
    C_MOUTH,
    C_TONGUE,
    C_WINGD,     /* orange feathers and beak, dark ... */
    C_WING,
    C_WINGL,     /* ... light */
    C_GOLDD,     /* headphones, halo, legs */
    C_GOLD,
    C_GOLDL,
    C_G0,        /* state glow ramp, bright ... */
    C_G1,
    C_G2,
    C_G3,        /* ... deep */
    C_AURA1,
    C_AURA2,
    C_SPK,
    C_ACC,
    C_SHADOW,
    C_HEART,
    C_WHITE,
    C_COUNT,
};

typedef struct {
    float r, g, b;
} rgb_t;

/* Per-mode glow ramp (bright -> deep) and accent. */
typedef struct {
    uint32_t f[4];
    uint32_t acc;
} scheme_t;

static const scheme_t SCHEMES[MUSE_MODE_COUNT] = {
    [MUSE_MODE_BOOT]      = { { 0xffffff, 0xcfe0ff, 0x8fa8ff, 0x5a5fe0 }, 0xa9c0ff },
    [MUSE_MODE_IDLE]      = { { 0xf4e8ff, 0xc7a4ff, 0x9a6bff, 0x5b3fd9 }, 0xa77dff },
    [MUSE_MODE_LISTENING] = { { 0xe8faff, 0x8fdcff, 0x3fa2ff, 0x2a5bd7 }, 0x5cb8ff },
    [MUSE_MODE_THINKING]  = { { 0xffe6ff, 0xff9cf0, 0xd35bff, 0x7a2bd9 }, 0xe07bff },
    [MUSE_MODE_SPEAKING]  = { { 0xeafff4, 0x9ff5cf, 0x3fd9a0, 0x1f9a7a }, 0x6ff0bf },
    [MUSE_MODE_ERROR]     = { { 0xffd6d6, 0xff6b6b, 0xc7304a, 0x6b1a3a }, 0xff5c5c },
    [MUSE_MODE_OFF]       = { { 0xd8d4ff, 0x8f86d9, 0x5a4fb0, 0x2e2870 }, 0x7c72d0 },
};

/* THINKING while Muse works on a call (pose->working): warm and busy. */
static const scheme_t WORKING_SCHEME = { { 0xfff4dc, 0xffcf7a, 0xffa23f, 0xc9651f }, 0xffb54d };

/* White-cream plumage, peach-orange wing coverts and beak, gold metal. */
static const uint32_t FIXED[C_COUNT] = {
    [C_BG] = 0x000000,
    [C_OUT] = 0x4a2c18,
    [C_BD] = 0xdcbf96,
    [C_BM] = 0xf1e2c6,
    [C_BL] = 0xf8ecd6,
    [C_BH] = 0xfffcf4,
    [C_SKIND] = 0xeadbc6,
    [C_SKIN] = 0xfdf6ec,
    [C_SKINL] = 0xffffff,
    [C_IRIS] = 0x140c07,
    [C_BLUSH] = 0xffae8c,
    [C_MOUTH] = 0x5a2212,
    [C_TONGUE] = 0xf06e78,
    [C_WINGD] = 0xc9822e,
    [C_WING] = 0xf2b450,
    [C_WINGL] = 0xffd390,
    [C_GOLDD] = 0xa8772a,
    [C_GOLD] = 0xeebc48,
    [C_GOLDL] = 0xfff0b4,
    [C_SHADOW] = 0x16101f,
    [C_HEART] = 0xff4f8b,
    [C_WHITE] = 0xffffff,
};

static rgb_t s_scheme[5];      /* live, blended: f0..f3, acc */
static bool s_scheme_init;
static uint32_t s_background;
void muse_pixel_set_background(uint32_t rgb) {s_background=rgb&0xffffff;}
static uint16_t s_pal[C_COUNT];
static uint16_t s_pal_dim[C_COUNT];

static uint8_t s_fb[W * H];
static uint8_t s_mask[W * H];

static const uint8_t BAYER4[4][4] = {
    { 0, 8, 2, 10 },
    { 12, 4, 14, 6 },
    { 3, 11, 1, 9 },
    { 15, 7, 13, 5 },
};

/*
 * The per-pixel work is fixed point (Q12: ONE = 1.0), with tables for the
 * powers and roots: chips without an FPU (ESP32-C6) emulate float in
 * software. At 64 px the quantisation is invisible.
 */
#define Q 12
#define ONE (1 << Q)
#define QF(v) ((int32_t)((v) * ONE))
#define POW_LUT_N 256
#define POW_LUT_MAX_Q QF(1.2f)          /* the fields bail out beyond this */
#define SQRT_LUT_N 1024                 /* indexed by x >> 2 */
#define CIRCLE_N 64                     /* unit circle for the halo */
static int16_t s_pow_dome[POW_LUT_N + 1];   /* |u|^2.7 */
static int16_t s_sqrt[SQRT_LUT_N + 1];
static float s_circ_c[CIRCLE_N], s_circ_s[CIRCLE_N];

static void init_luts(void)
{
    for (int i = 0; i <= POW_LUT_N; i++) {
        float u = (float)i * POW_LUT_MAX_Q / POW_LUT_N / ONE;
        s_pow_dome[i] = (int16_t)(powf(u, 2.7f) * ONE);
    }
    for (int i = 0; i <= SQRT_LUT_N; i++) {
        s_sqrt[i] = (int16_t)(sqrtf((float)i / SQRT_LUT_N) * ONE);
    }
    for (int i = 0; i < CIRCLE_N; i++) {
        s_circ_c[i] = cosf(i * TAU / CIRCLE_N);
        s_circ_s[i] = sinf(i * TAU / CIRCLE_N);
    }
}

/* a in [0, POW_LUT_MAX_Q] */
static inline int32_t pow_q(const int16_t *lut, int32_t a)
{
    return lut[(a * (POW_LUT_N * 65536 / POW_LUT_MAX_Q)) >> 16];
}

/* sqrt of x in [0, ONE] */
static inline int32_t sqrt_q(int32_t x)
{
    return s_sqrt[x >> 2];
}

static inline int32_t bayer_q(int x, int y)
{
    return BAYER4[y & 3][x & 3] * (ONE / 16) + ONE / 32;
}

static inline float bayer(int x, int y)
{
    /* Exact dyadic values of (BAYER4 + 0.5f) / 16. */
    static const float VALUES[4][4] = {
        { 0.03125f, 0.53125f, 0.15625f, 0.65625f },
        { 0.78125f, 0.28125f, 0.90625f, 0.40625f },
        { 0.21875f, 0.71875f, 0.09375f, 0.59375f },
        { 0.96875f, 0.46875f, 0.84375f, 0.34375f },
    };
    return VALUES[y & 3][x & 3];
}

static inline rgb_t hex_rgb(uint32_t c)
{
    return (rgb_t){ (float)((c >> 16) & 0xff), (float)((c >> 8) & 0xff), (float)(c & 0xff) };
}

static inline rgb_t mix(rgb_t a, rgb_t b, float t)
{
    return (rgb_t){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t };
}

static inline rgb_t scale_rgb(rgb_t a, float k)
{
    return (rgb_t){ a.r * k, a.g * k, a.b * k };
}

static inline uint16_t to565(rgb_t c)
{
    int r = (int)(c.r + 0.5f), g = (int)(c.g + 0.5f), b = (int)(c.b + 0.5f);
    r = r < 0 ? 0 : (r > 255 ? 255 : r);
    g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b);
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

uint32_t muse_pixel_accent(muse_mode_t mode)
{
    return SCHEMES[mode < MUSE_MODE_COUNT ? mode : MUSE_MODE_IDLE].acc;
}

uint32_t muse_pixel_working_accent(void)
{
    return WORKING_SCHEME.acc;
}

static void update_palette(const scheme_t *target, float dt)
{
    rgb_t tgt[5];
    for (int i = 0; i < 4; i++) {
        tgt[i] = hex_rgb(target->f[i]);
    }
    tgt[4] = hex_rgb(target->acc);

    float k = s_scheme_init ? 1.0f - expf(-dt * 7.0f) : 1.0f;
    for (int i = 0; i < 5; i++) {
        s_scheme[i] = mix(s_scheme[i], tgt[i], k);
    }
    rgb_t pal[C_COUNT];
    if (!s_scheme_init) {
        for (int i = 0; i < C_COUNT; i++) {
            pal[i] = hex_rgb(FIXED[i]);
        }
    } else {
        /* Only these fixed colours participate in the live palette blends. */
        pal[C_BL] = hex_rgb(FIXED[C_BL]);
        pal[C_WHITE] = hex_rgb(FIXED[C_WHITE]);
    }
    pal[C_BG] = hex_rgb(s_background);
    rgb_t acc = s_scheme[4];
    pal[C_G0] = s_scheme[0];
    pal[C_G1] = s_scheme[1];
    pal[C_G2] = s_scheme[2];
    pal[C_G3] = s_scheme[3];
    pal[C_ACC] = acc;
    pal[C_RIM] = mix(pal[C_BL], acc, 0.45f);
    pal[C_AURA1] = mix(pal[C_BG], acc, 0.16f);
    pal[C_AURA2] = mix(pal[C_BG], acc, 0.34f);
    pal[C_SPK] = mix(acc, pal[C_WHITE], 0.45f);

    /* Fixed colours (including their float-rounded dim variants) only need
     * conversion on the first frame. Keep the live blend arithmetic exact. */
    if (!s_scheme_init) {
        for (int i = 0; i < C_COUNT; i++) {
            s_pal[i] = to565(pal[i]);
            s_pal_dim[i] = to565(scale_rgb(pal[i], 0.72f));
        }
    }
    /* The background is live too: the appearance can change it. */
    static const uint8_t LIVE[] = {
        C_BG, C_G0, C_G1, C_G2, C_G3, C_ACC, C_RIM, C_AURA1, C_AURA2, C_SPK,
    };
    for (unsigned i = 0; i < sizeof(LIVE); i++) {
        uint8_t c = LIVE[i];
        s_pal[c] = to565(pal[c]);
        /* The block edge shade gives the enlarged pixels a faint grid texture. */
        s_pal_dim[c] = c == C_BG ? s_pal[c] : to565(scale_rgb(pal[c], 0.72f));
    }
    s_scheme_init = true;
}

/* ---------------------------------------------------------------------------
 * Primitive helpers
 * ------------------------------------------------------------------------- */

static inline void px(int x, int y, uint8_t c)
{
    if ((unsigned)x < W && (unsigned)y < H) {
        s_fb[y * W + x] = c;
    }
}

static inline uint8_t get_px(int x, int y)
{
    if ((unsigned)x < W && (unsigned)y < H) {
        return s_fb[y * W + x];
    }
    return C_BG;
}

uint16_t muse_pixel_cell_rgb565(int x, int y)
{
    return s_pal[get_px(x, y)];
}

static inline int iround(float v)
{
    return (int)floorf(v + 0.5f);
}

static inline float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float fracf(float v)
{
    return v - floorf(v);
}

/* Cheap deterministic pseudo-random for idle behaviour. */
static uint32_t s_rng = 0x9e3779b9u;
static float frand(void)
{
    s_rng ^= s_rng << 13;
    s_rng ^= s_rng >> 17;
    s_rng ^= s_rng << 5;
    return (float)(s_rng & 0xffffff) / (float)0x1000000;
}

/* Draw a small bitmap given as rows of '.'/'#'/'o' characters. */
static void stamp(const char *const *rows, int nrows, int x0, int y0, uint8_t fill, uint8_t alt)
{
    for (int r = 0; r < nrows; r++) {
        for (int c = 0; rows[r][c]; c++) {
            char ch = rows[r][c];
            if (ch == '#') {
                px(x0 + c, y0 + r, fill);
            } else if (ch == 'o') {
                px(x0 + c, y0 + r, alt);
            }
        }
    }
}

/* A small bitmap in several colours: one letter per palette role, '.' is clear. */
static void stamp_pal(const char *const *rows, int nrows, int x0, int y0)
{
    for (int r = 0; r < nrows; r++) {
        for (int c = 0; rows[r][c]; c++) {
            uint8_t col;
            switch (rows[r][c]) {
            case 'k': col = C_OUT; break;
            case 'h': col = C_BH; break;
            case 'l': col = C_BL; break;
            case 'm': col = C_BM; break;
            case 'w': col = C_WINGL; break;
            case 'b': col = C_WING; break;
            case 'd': col = C_WINGD; break;
            case 'G': col = C_GOLDL; break;
            case 'g': col = C_GOLD; break;
            case 'n': col = C_MOUTH; break;
            case 't': col = C_TONGUE; break;
            default: continue;
            }
            px(x0 + c, y0 + r, col);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Idle behaviour: blinking and gaze
 * ------------------------------------------------------------------------- */

typedef struct {
    float next_blink;
    float blink_start;
    float next_gaze;
    float gx, gy;          /* current gaze, -1..1 */
    float tgx, tgy;        /* target gaze */
    float last_t;
} eyes_t;

static eyes_t s_eyes = { .next_blink = 1.5f, .blink_start = -10, .next_gaze = 1.0f };

static float eyes_update(const muse_pose_t *p, float dt)
{
    eyes_t *e = &s_eyes;

    if (p->t >= e->next_blink) {
        e->blink_start = p->t;
        /* Occasionally double-blink. */
        e->next_blink = p->t + (frand() < 0.2f ? 0.28f : 2.2f + frand() * 3.0f);
    }

    if (p->t >= e->next_gaze) {
        e->next_gaze = p->t + 1.2f + frand() * 2.4f;
        if (frand() < 0.35f) {
            e->tgx = 0;
            e->tgy = 0;
        } else {
            e->tgx = frand() * 2 - 1;
            e->tgy = (frand() * 2 - 1) * 0.6f;
        }
    }

    float tgx = e->tgx, tgy = e->tgy;
    if (p->mode == MUSE_MODE_THINKING && p->working > 0.5f) {
        /* Eyes down on the busy wings, scanning along. */
        tgx = 0.35f * sinf(p->mode_t * 2.1f);
        tgy = 0.45f;
    } else switch (p->mode) {
    case MUSE_MODE_LISTENING:
        tgx = 0;
        tgy = 0.1f;
        break;
    case MUSE_MODE_THINKING:
        tgx = 0.75f * sinf(p->mode_t * 1.3f) + 0.25f;
        tgy = -0.85f;
        break;
    case MUSE_MODE_SPEAKING:
        tgx *= 0.55f;
        tgy = 0;
        break;
    default:
        break;
    }
    float k = 1.0f - expf(-dt * 14.0f);
    e->gx += (tgx - e->gx) * k;
    e->gy += (tgy - e->gy) * k;

    /* Blink curve: 0 = open, 1 = shut. */
    float bt = (p->t - e->blink_start) / 0.16f;
    if (bt < 0 || bt > 1) {
        return 0;
    }
    return 1.0f - fabsf(bt * 2 - 1);
}

/* ---------------------------------------------------------------------------
 * Scene layers
 * ------------------------------------------------------------------------- */

static void draw_aura(float cx, float cy, float radius, float strength)
{
    int x0 = (int)(cx - radius - 1), x1 = (int)(cx + radius + 1);
    int y0 = (int)(cy - radius - 1), y1 = (int)(cy + radius + 1);
    /* Distances in 1/16 px; the root of d2 / r2 comes from the table. */
    int32_t cx16 = (int32_t)(cx * 16), r2 = (int32_t)(radius * radius * 256);
    int32_t to_idx = (int32_t)((float)SQRT_LUT_N * 65536 / r2);
    int32_t str = QF(strength);
    for (int y = y0; y <= y1; y++) {
        int32_t dy = (int32_t)((y + 0.5f - cy) * 1.1f * 16);
        int32_t dy2 = dy * dy;
        if (dy2 >= r2) {
            continue;
        }
        for (int x = x0; x <= x1; x++) {
            int32_t dx = x * 16 + 8 - cx16;
            int32_t d2 = dx * dx + dy2;
            if (d2 >= r2) {
                continue;
            }
            int32_t i = ((ONE - s_sqrt[(d2 * to_idx) >> 16]) * str) >> Q;
            int32_t b = bayer_q(x, y);
            if (i > QF(0.55f) + ((b * QF(0.35f)) >> Q)) {
                px(x, y, C_AURA2);
            } else if (i > (b * QF(0.9f)) >> Q) {
                px(x, y, C_AURA1);
            }
        }
    }
}

/* Expanding dotted rings (listening / speaking). The angles depend only on
 * the integer dot count, so two bounded slots cache them. */
#define RING_N_MAX 68                   /* (int)(31 * 2.2f), level in [0, 1] */
#ifndef MUSE_PIXEL_RING_CACHE
#define MUSE_PIXEL_RING_CACHE 1
#endif
#if MUSE_PIXEL_RING_CACHE
typedef struct {
    int n;
    float c[RING_N_MAX], s[RING_N_MAX];
} ring_angles_t;
static ring_angles_t s_ring_angles[2];
#endif

static void draw_rings(float cx, float cy, float t, float level, float speed)
{
    for (int k = 0; k < 2; k++) {
        float ph = fracf(t * speed + k * 0.5f);
        float r = 20 + ph * 11;
        float fade = (1 - ph) * (0.35f + level);
        int n = (int)(r * 2.2f);
#if MUSE_PIXEL_RING_CACHE
        ring_angles_t *angles = n > 0 && n <= RING_N_MAX ? &s_ring_angles[k] : NULL;
        if (angles && angles->n != n) {
            for (int i = 0; i < n; i++) {
                float a = i * TAU / n;
                angles->c[i] = cosf(a);
                angles->s[i] = sinf(a);
            }
            angles->n = n;
        }
#endif
        for (int i = 0; i < n; i++) {
            float c, s;
#if MUSE_PIXEL_RING_CACHE
            if (angles) {
                c = angles->c[i];
                s = angles->s[i];
            } else
#endif
            {
                float a = i * TAU / n;
                c = cosf(a);
                s = sinf(a);
            }
            int x = iround(cx + c * r);
            int y = iround(cy + s * r * 0.92f);
            if (get_px(x, y) == C_BG || get_px(x, y) == C_AURA1) {
                if (bayer(x, y) < fade) {
                    px(x, y, fade > 0.6f ? C_ACC : C_AURA2);
                }
            }
        }
    }
}

static void draw_shadow(float cx, float y, float half_w)
{
    for (int row = 0; row < 3; row++) {
        float hw = half_w * (row == 1 ? 1.0f : 0.72f);
        for (int x = iround(cx - hw); x <= iround(cx + hw); x++) {
            float edge = fabsf(x + 0.5f - cx) / hw;
            if (bayer(x, (int)y + row) > edge * 0.8f) {
                px(x, (int)y + row, C_SHADOW);
            }
        }
    }
}

/* Stable per-position hash (0..65535) so feathers don't shimmer as the avatar moves. */
static inline int32_t hash16(int x, int y)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (int32_t)((h ^ (h >> 16)) & 0xffff);
}

/*
 * The avatar: a round head on a pear-shaped body (two superellipses), a white
 * face panel, two big feathered wings, headphones, thin legs and a tail fan.
 */
typedef struct {
    float cx;       /* centre line */
    float bx, by;   /* body centre */
    float ba, bb;   /* body half width, half height */
    float hx, hy;   /* head centre */
    float ha, hb;   /* head half extents */
    float fx, fy;   /* face panel centre */
    float fa, fb;   /* face panel half extents */
} bird_t;

/* Superellipse field |u|^2.7 + |v|^2.7 with the table; 2 * ONE when outside it. */
static inline int32_t field_q(int32_t u, int32_t v_pow)
{
    if (abs(u) > POW_LUT_MAX_Q) {
        return 2 * ONE;
    }
    return pow_q(s_pow_dome, abs(u)) + v_pow;
}

/* Plumage tone from a surface normal, lit from the top left. The chest gets
 * small overlapping feather scallops, the head soft down. */
static uint8_t plumage(int32_t nx, int32_t ny, int x, int y, int ox, int oy, bool chest)
{
    int32_t r2 = (nx * nx + ny * ny) >> Q;
    int32_t nz = r2 >= ONE ? 0 : sqrt_q(ONE - r2);
    int32_t l = (-QF(0.40f) * nx - QF(0.50f) * ny + QF(0.76f) * nz) >> Q;
    int32_t b = bayer_q(x, y);
    int32_t lv = l + (((b - ONE / 2) * QF(0.2f)) >> Q);
    if (chest) {
        int rx = x - ox + 64, ry = y - oy + 64;
        int row = ry / 3, cy = ry - row * 3, cx = (rx + (row & 1) * 2) & 3;
        if ((cy == 1 && cx == 0) || (cy == 2 && (cx == 1 || cx == 2))) {
            lv -= QF(0.24f);
        }
    } else {
        int32_t down = (hash16(x - ox, y - oy) >> 4) - ONE / 2;
        lv += (down * QF(0.12f)) >> Q;
    }
    if (r2 > QF(0.86f) && ((nx * QF(0.6f) + ny * QF(0.8f)) >> Q) > QF(0.72f) && b < QF(0.4f)) {
        return C_RIM;
    }
    return lv > QF(0.86f) ? C_BH : lv > QF(0.48f) ? C_BL : lv > QF(0.2f) ? C_BM : C_BD;
}

typedef struct {
    float x, y;
    float angle;    /* radians; positive tips the bottom outward to the right */
} limb_t;

/* A limb ellipse, set up for Q12 hit tests. */
typedef struct {
    int32_t x, y, c, s, inv_rx, inv_ry, r;
} limb_q_t;

static void limb_setup(const limb_t *l, float rx, float ry, limb_q_t *q)
{
    q->x = QF(l->x);
    q->y = QF(l->y);
    q->c = QF(cosf(l->angle));
    q->s = QF(sinf(l->angle));
    q->inv_rx = QF(1.0f / rx);
    q->inv_ry = QF(1.0f / ry);
    q->r = QF(rx > ry ? rx : ry);
}

static inline bool in_limb(const limb_q_t *l, int32_t x, int32_t y, int32_t *lx, int32_t *ly)
{
    int32_t dx = x - l->x, dy = y - l->y;
    if (abs(dx) > l->r || abs(dy) > l->r) {
        return false;
    }
    int32_t u = ((((dx * l->c) >> Q) + ((dy * l->s) >> Q)) * l->inv_rx) >> Q;
    int32_t v = ((((dy * l->c) >> Q) - ((dx * l->s) >> Q)) * l->inv_ry) >> Q;
    *lx = u;
    *ly = v;
    return u * u + v * v <= ONE * ONE;
}

/*
 * A wing: from the shoulder along a direction, its half width read from a
 * table along its length. The trailing (outer / lower) edge is cut into
 * feather tips; the leading edge is smooth.
 */
#define WING_LEN 22.0f
#define WING_W 6.0f
#define WING_N 32

typedef struct {
    float sx, sy;   /* shoulder */
    float ang;      /* 0 = straight up, + = outward, pi = straight down */
    float len;      /* 1 = fully spread */
} wing_t;

typedef struct {
    int32_t sx, sy, dx, dy, nx, ny;   /* shoulder; unit direction; unit normal to the trailing edge */
    int32_t len, k;                   /* length; v -> table index, << 20 */
    int x0, x1, y0, y1;               /* cell box */
    bool lit;                         /* the wing on the light's side */
    int32_t out[WING_N + 1], in[WING_N + 1];
} wing_q_t;

static void wing_setup(const wing_t *w, int side, wing_q_t *q)
{
    float dx = side * sinf(w->ang), dy = -cosf(w->ang);
    float len = WING_LEN * w->len, width = WING_W * (0.55f + 0.45f * w->len);
    q->sx = QF(w->sx);
    q->sy = QF(w->sy);
    q->dx = QF(dx);
    q->dy = QF(dy);
    q->nx = QF(side > 0 ? -dy : dy);
    q->ny = QF(side > 0 ? dx : -dx);
    q->len = QF(len);
    q->k = (int32_t)((float)WING_N * 256.0f / len);
    q->lit = side < 0;
    for (int i = 0; i <= WING_N; i++) {
        float v = (float)i / WING_N;
        float base = width * sinf(3.1416f * (0.15f + 0.8f * v));
        float cut = v > 0.32f ? 0.78f + 0.5f * fracf(v * 6.5f) : 1.0f;
        q->out[i] = QF(base * cut);
        q->in[i] = QF(base * 0.7f);
    }
    float tx = w->sx + dx * len, ty = w->sy + dy * len, r = width * 1.3f + 1.0f;
    q->x0 = (int)floorf(fminf(w->sx, tx) - r);
    q->x1 = (int)ceilf(fmaxf(w->sx, tx) + r);
    q->y0 = (int)floorf(fminf(w->sy, ty) - r);
    q->y1 = (int)ceilf(fmaxf(w->sy, ty) + r);
}

static inline bool in_wing(const wing_q_t *w, int x, int y, int32_t fx, int32_t fy, int32_t *pu, int32_t *pv, int *pi)
{
    if (x < w->x0 || x > w->x1 || y < w->y0 || y > w->y1) {
        return false;
    }
    int32_t ddx = fx - w->sx, ddy = fy - w->sy;
    int32_t v = ((ddx * w->dx) >> Q) + ((ddy * w->dy) >> Q);
    if (v > w->len) {
        return false;
    }
    int32_t u = ((ddx * w->nx) >> Q) + ((ddy * w->ny) >> Q);
    int i;
    if (v < 0) {
        /* A round cap at the shoulder. */
        int32_t r = w->in[0];
        if (v < -r || abs(u) > r || ((u * u) >> Q) + ((v * v) >> Q) > ((r * r) >> Q)) {
            return false;
        }
        i = 0;
    } else {
        i = (v * w->k) >> 20;
        i = i > WING_N ? WING_N : i;
        if (u >= 0 ? u > w->out[i] : -u > w->in[i]) {
            return false;
        }
    }
    *pu = u;
    *pv = v;
    *pi = i;
    return true;
}

/* Orange coverts in scalloped rows near the shoulder, long cream primaries
 * with feather lines toward the tip. */
static uint8_t wing_tone(const wing_q_t *w, int32_t u, int32_t v, int i, int x, int y)
{
    static const uint8_t COVERT[4] = { C_WINGD, C_WING, C_WINGL, C_GOLDL };
    static const uint8_t PRIMARY[4] = { C_BD, C_BM, C_BL, C_BH };
    int32_t b = bayer_q(x, y);
    int32_t lv = QF(1.75f) + (w->lit ? QF(0.6f) : 0) + (((b - ONE / 2) * QF(0.8f)) >> Q) - ((u * QF(0.06f)) >> Q);
    if (i < WING_N * 15 / 32) {
        int32_t tq = (v * QF(0.42f)) >> Q;
        int row = tq >> Q;
        int32_t fr = tq & (ONE - 1);
        int32_t uu = u + ((row & 1) ? QF(1.2f) : 0) + QF(16);
        int32_t fu = ((uu * QF(0.42f)) >> Q) & (ONE - 1);
        if (fr > QF(0.74f) - ((abs(fu - ONE / 2) * QF(0.7f)) >> Q)) {
            lv -= ONE;
        }
        int tone = lv >> Q;
        return COVERT[tone < 0 ? 0 : tone > 3 ? 3 : tone];
    }
    int32_t fu = (((u + QF(16)) * QF(0.5f)) >> Q) & (ONE - 1);
    if (fu < QF(0.3f)) {
        lv -= ONE;
    }
    int tone = lv >> Q;
    tone = tone < 0 ? 0 : tone > 3 ? 3 : tone;
    return i < WING_N * 18 / 32 ? COVERT[tone > 2 ? 2 : tone] : PRIMARY[tone];
}

enum { M_NONE, M_BODY, M_WING, M_FOOT, M_FACE, M_PHONE, M_TAIL, M_BAND, M_COUNT };

#define TAIL_N 4

static void draw_bird(const bird_t *j, const wing_t wings[2], const limb_t legs[2], const limb_t feet[2],
                      const limb_t tail[TAIL_N])
{
    memset(s_mask, 0, sizeof(s_mask));
    wing_q_t wing_q[2];
    limb_q_t leg_q[2], foot_q[2], cup_q[2], tail_q[TAIL_N];
    for (int i = 0; i < 2; i++) {
        wing_setup(&wings[i], i ? 1 : -1, &wing_q[i]);
        limb_setup(&legs[i], 1.15f, 2.8f, &leg_q[i]);
        limb_setup(&feet[i], 3.0f, 1.35f, &foot_q[i]);
        limb_t cup = { j->hx + (i ? 1 : -1) * (j->ha + 0.2f), j->hy + 1.0f, 0 };
        limb_setup(&cup, 2.6f, 3.6f, &cup_q[i]);
    }
    for (int i = 0; i < TAIL_N; i++) {
        limb_setup(&tail[i], 2.0f, 7.5f, &tail_q[i]);
    }

    /* Only the box the parts can reach is shaded. */
    int x0 = (int)(j->cx - 16), x1 = (int)(j->cx + 16) + 1;
    int y0 = (int)(j->hy - j->hb - 4), y1 = H - 1;
    for (int i = 0; i < 2; i++) {
        x0 = wing_q[i].x0 < x0 ? wing_q[i].x0 : x0;
        x1 = wing_q[i].x1 > x1 ? wing_q[i].x1 : x1;
        y0 = wing_q[i].y0 < y0 ? wing_q[i].y0 : y0;
    }
    x0 = x0 < 0 ? 0 : x0;
    y0 = y0 < 0 ? 0 : y0;
    x1 = x1 >= W ? W - 1 : x1;

    int ox = iround(j->bx), oy = iround(j->by);
    int hox = iround(j->hx), hoy = iround(j->hy);
    int32_t bcx = QF(j->bx), hcx = QF(j->hx), fcx = QF(j->fx);
    int32_t inv_ha = QF(1.0f / j->ha), inv_hb = QF(1.0f / j->hb), inv_fa = QF(1.0f / j->fa);
    /* The headphone band: an arc a little outside the head, above the cups. */
    float band_a = j->ha + 1.8f, band_b = j->hb + 1.9f;
    int32_t inv_band_a = QF(1.0f / band_a);
    int32_t band_in = QF(((band_a - 2.5f) / band_a) * ((band_a - 2.5f) / band_a));
    int32_t band_mid = (band_in + ONE) / 2;
    int32_t band_y = QF(j->hy - 1.5f);

    /* Per-column parts of the head, face and band fields. */
    int32_t head_u[W], face_u2[W], band_u2[W];
    for (int x = x0; x <= x1; x++) {
        int32_t fxq = x * ONE + ONE / 2;
        head_u[x] = ((fxq - hcx) * inv_ha) >> Q;
        int32_t fu = ((fxq - fcx) * inv_fa) >> Q;
        fu = fu > 3 * ONE ? 3 * ONE : fu < -3 * ONE ? -3 * ONE : fu;
        face_u2[x] = (fu * fu) >> Q;
        int32_t bu = ((fxq - hcx) * inv_band_a) >> Q;
        bu = bu > 2 * ONE ? 2 * ONE : bu < -2 * ONE ? -2 * ONE : bu;
        band_u2[x] = (bu * bu) >> Q;
    }

    for (int y = y0; y <= y1; y++) {
        int32_t fy = y * ONE + ONE / 2;
        /* Body row: pear-shaped, narrower at the top. */
        float bv = (y + 0.5f - j->by) / j->bb;
        float ba = j->ba * (1 + 0.24f * clampf(bv, -1, 1));
        int32_t body_v = QF(bv), inv_ba = QF(1.0f / ba);
        bool body_row = abs(body_v) <= POW_LUT_MAX_Q;
        int32_t body_vp = body_row ? pow_q(s_pow_dome, abs(body_v)) : 0;
        /* Head row. */
        int32_t head_v = ((fy - QF(j->hy)) * inv_hb) >> Q;
        bool head_row = abs(head_v) <= POW_LUT_MAX_Q;
        int32_t head_vp = head_row ? pow_q(s_pow_dome, abs(head_v)) : 0;
        float fvf = clampf((y + 0.5f - j->fy) / j->fb, -3, 3);
        int32_t face_v = QF(fvf), face_v2 = QF(fvf * fvf);
        float bvf = clampf((y + 0.5f - j->hy) / band_b, -2, 2);
        int32_t band_v2 = QF(bvf * bvf);
        bool band_row = fy < band_y;

        for (int x = x0; x <= x1; x++) {
            int32_t fx = x * ONE + ONE / 2;
            int32_t lx = 0, ly = 0, wu = 0, wv = 0;
            int wi = 0;
            uint8_t *m = &s_mask[y * W + x];

            /* Wings sit in front of everything. */
            bool hit = false;
            for (int a = 0; a < 2 && !hit; a++) {
                if (in_wing(&wing_q[a], x, y, fx, fy, &wu, &wv, &wi)) {
                    *m = M_WING;
                    px(x, y, wing_tone(&wing_q[a], wu, wv, wi, x, y));
                    hit = true;
                }
            }
            if (hit) {
                continue;
            }

            /* Headphones: gold cups with cream cushions, and the band. */
            for (int a = 0; a < 2 && !hit; a++) {
                if (in_limb(&cup_q[a], fx, fy, &lx, &ly)) {
                    *m = M_PHONE;
                    int32_t outward = a ? lx : -lx;
                    uint8_t c = outward < -QF(0.3f) ? (ly > QF(0.3f) ? C_BM : C_BH)
                              : ly < -QF(0.35f) || (lx < -QF(0.1f) && ly < QF(0.1f)) ? C_GOLDL
                              : ly > QF(0.45f) ? C_GOLDD : C_GOLD;
                    px(x, y, c);
                    hit = true;
                }
            }
            if (hit) {
                continue;
            }
            if (band_row) {
                int32_t e = band_u2[x] + band_v2;
                if (e <= ONE && e >= band_in) {
                    *m = M_BAND;
                    px(x, y, e > band_mid ? ((x < hox && bayer_q(x, y) < QF(0.6f)) ? C_GOLDL : C_GOLD) : C_BH);
                    continue;
                }
            }

            /* Head, with the face panel. */
            int32_t hf = head_row ? field_q(head_u[x], head_vp) : 2 * ONE;
            int32_t b = bayer_q(x, y);
            if (hf <= ONE) {
                int32_t ff = face_u2[x] + face_v2;
                if (ff <= ONE) {
                    *m = M_FACE;
                    uint8_t c = C_SKIN;
                    int32_t fv1 = face_v + QF(0.35f);
                    if (((face_u2[x] * QF(1.3f)) >> Q) + ((fv1 * fv1) >> Q) < QF(0.3f) && b < QF(0.55f)) {
                        c = C_SKINL;
                    } else if (face_v > QF(0.6f) && b < ((face_v - QF(0.5f)) * QF(1.4f)) >> Q) {
                        c = C_SKIND;
                    }
                    px(x, y, c);
                } else {
                    *m = M_BODY;
                    px(x, y, plumage((head_u[x] * QF(0.95f)) >> Q, (head_v * QF(0.95f)) >> Q, x, y, hox, hoy, false));
                }
                continue;
            }

            /* Body, with fluffy edges. */
            if (body_row) {
                int32_t bu = ((fx - bcx) * inv_ba) >> Q;
                int32_t v = field_q(bu, body_vp);
                int32_t tuft_amp = QF(0.16f);
                bool body = v <= ONE - (tuft_amp + 1) / 2;
                if (!body && v <= ONE + tuft_amp / 2) {
                    int32_t tuft = ((hash16(x - ox, y - oy) - 32768) * tuft_amp) >> 16;
                    body = v <= ONE + tuft;
                }
                if (body) {
                    *m = M_BODY;
                    if (head_v > 0 && hf < QF(1.5f) && (hf < QF(1.2f) || b < QF(0.5f))) {
                        px(x, y, hf < QF(1.2f) ? C_BD : C_BM);   /* shade under the chin */
                    } else {
                        px(x, y, plumage((bu * QF(0.95f)) >> Q, (body_v * QF(0.95f)) >> Q, x, y, ox, oy, true));
                    }
                    continue;
                }
            }

            /* Golden legs and talons. */
            for (int f = 0; f < 2 && !hit; f++) {
                if (in_limb(&foot_q[f], fx, fy, &lx, &ly) || in_limb(&leg_q[f], fx, fy, &lx, &ly)) {
                    *m = M_FOOT;
                    px(x, y, ly < -QF(0.3f) ? C_GOLD : (lx < 0 ? C_GOLD : C_GOLDD));
                    hit = true;
                }
            }
            if (hit) {
                continue;
            }

            /* Tail plumes behind it all. */
            for (int f = 0; f < TAIL_N; f++) {
                if (in_limb(&tail_q[f], fx, fy, &lx, &ly)) {
                    *m = M_TAIL;
                    uint8_t c = ly < -QF(0.3f) ? C_WING : ly < QF(0.15f) ? C_WINGL : ly < QF(0.55f) ? C_GOLDL : C_BH;
                    if (abs(lx) < QF(0.3f) && ly > -QF(0.6f) && ly < QF(0.6f) && b < QF(0.6f)) {
                        c = C_WINGD;   /* the shaft */
                    }
                    px(x, y, c);
                    break;
                }
            }
        }
    }

    /* Hard outline on the silhouette, and seams where parts overlap. Each
     * part's neighbours that make an edge, as bits by mask value; off the
     * panel counts as nothing. */
    static const uint8_t EDGE[M_COUNT] = {
        [M_BODY] = 1 << M_NONE | 1 << M_FOOT | 1 << M_TAIL,
        [M_WING] = 1 << M_NONE | 1 << M_BODY | 1 << M_FACE | 1 << M_PHONE | 1 << M_FOOT | 1 << M_TAIL | 1 << M_BAND,
        [M_FOOT] = 1 << M_NONE | 1 << M_TAIL,
        [M_PHONE] = 1 << M_NONE | 1 << M_BODY | 1 << M_FACE,
        [M_TAIL] = 1 << M_NONE,
        [M_BAND] = 1 << M_NONE,
    };
    for (int y = y0; y <= y1; y++) {
        const uint8_t *row = &s_mask[y * W];
        for (int x = x0; x <= x1; x++) {
            unsigned e = EDGE[row[x]];
            if (!e) {
                continue;   /* nothing, or the face */
            }
            unsigned nr = x + 1 < W ? row[x + 1] : M_NONE, nl = x > 0 ? row[x - 1] : M_NONE;
            unsigned nd = y + 1 < H ? row[x + W] : M_NONE, nu = y > 0 ? row[x - W] : M_NONE;
            if ((e >> nr | e >> nl | e >> nd | e >> nu) & 1) {
                px(x, y, C_OUT);
            }
        }
    }
}

/* The halo: a gold ring of dots, back half behind the crest, front half in
 * front, with a soft glow and a glint running round it. */
static void draw_halo(float cx, float cy, float tilt, float t, float amount, bool front)
{
    const float rx = 7.0f, ry = 2.0f;
    int glint = (int)(fracf(t * 0.35f) * CIRCLE_N);
    for (int i = 0; i < CIRCLE_N; i++) {
        float s = s_circ_s[i], c = s_circ_c[i];
        if ((s > 0) != front) {
            continue;
        }
        int x = iround(cx + c * rx - 0.5f);
        int y = iround(cy + s * ry + tilt * c * rx - 0.5f);
        if (bayer(x, y) >= amount) {
            continue;
        }
        int g = abs(i - glint);
        g = g > CIRCLE_N / 2 ? CIRCLE_N - g : g;
        px(x, y, g < 2 ? C_WHITE : front ? C_GOLDL : C_GOLD);
        int gy = y + (front ? 1 : -1);
        uint8_t under = get_px(x, gy);
        if ((under == C_BG || under == C_AURA1) && bayer(x, gy) < 0.55f * amount) {
            px(x, gy, C_AURA2);
        }
    }
}

/* A feather crest curling up from the crown, gold toward its tip. */
static void draw_crest(int x, int y)
{
    static const char *const CREST[] = {
        "....kk.",
        "...kGGk",
        "..kGwk.",
        ".kGwbk.",
        ".khwbk.",
        "khlwk..",
        "khlk...",
    };
    stamp_pal(CREST, 7, x - 3, y - 6);
}

typedef enum {
    EYES_NORMAL,
    EYES_WIDE,
    EYES_HAPPY,
    EYES_X,
} eye_style_t;

/* The eyes are small glossy black beads. */
static void draw_eye(float ex, float ey, float openness, eye_style_t style, float gx, float gy)
{
    int cx = iround(ex + gx * 0.8f), cy = iround(ey + gy * 0.7f);

    if (style == EYES_HAPPY) {
        static const char *const HAPPY[] = { ".##.", "#..#" };
        stamp(HAPPY, 2, iround(ex) - 2, iround(ey), C_IRIS, C_IRIS);
        return;
    }
    if (style == EYES_X) {
        static const char *const XS[] = { "#..#", ".##.", ".##.", "#..#" };
        stamp(XS, 4, iround(ex) - 2, iround(ey) - 1, C_IRIS, C_IRIS);
        return;
    }
    if (openness < 0.3f) {
        static const char *const SHUT[] = { "#..#", ".##." };
        stamp(SHUT, 2, iround(ex) - 2, iround(ey) + 1, C_IRIS, C_IRIS);
        return;
    }

    static const char *const BEAD[] = { ".##.", "#o##", "####", ".##." };
    static const char *const BIG[] = { ".##.", "#o##", "#o##", "####", ".##." };
    const char *const *rows = style == EYES_WIDE ? BIG : BEAD;
    int n = style == EYES_WIDE ? 5 : 4;
    /* Lids close from the top: skip the upper rows as openness drops. */
    int skip = iround((1 - openness) * (n - 1));
    stamp(rows + skip, n - skip, cx - 2, cy - 2 + skip, C_IRIS, skip ? C_IRIS : C_WHITE);
}

/* Peach cheeks, only on the face panel (never over the headphones). */
static void draw_blush(int x, int y, float strength)
{
    static const char *const CHEEK[] = { ".##.", "####", ".##." };
    for (int j = 0; j < 3; j++) {
        for (int i = 0; i < 4; i++) {
            int bx = x - 2 + i, by = y + j;
            if (CHEEK[j][i] != '#' || (unsigned)bx >= W || (unsigned)by >= H || s_mask[by * W + bx] != M_FACE) {
                continue;
            }
            if (bayer(x + i, by) < strength) {
                px(bx, by, C_BLUSH);
            }
        }
    }
}

typedef enum {
    BEAK_SHUT,
    BEAK_O,
    BEAK_HMM,
    BEAK_TALK,
    BEAK_GRIN,
    BEAK_FLAT,
} beak_t;

/* The beak is the mouth: an orange wedge whose lower half drops to talk. */
static void draw_beak(int x, int y, beak_t m, float open)
{
    static const char *const UPPER[] = { ".wbb.", "wbbbd" };
    static const char *const LOWER[] = { ".bbd.", "..d.." };
    switch (m) {
    case BEAK_SHUT: {
        static const char *const S[] = { ".wbb.", "wbbbd", ".bbd.", "..d.." };
        stamp_pal(S, 4, x - 2, y);
        break;
    }
    case BEAK_FLAT: {
        static const char *const S[] = { ".wbb.", "dbbbd", ".ddd." };
        stamp_pal(S, 3, x - 2, y);
        break;
    }
    case BEAK_HMM: {
        static const char *const S[] = { ".wbb.", "wbbbd", "..bbd", "...d." };
        stamp_pal(S, 4, x - 2, y);
        break;
    }
    case BEAK_O: {
        static const char *const GAP[] = { ".ntn." };
        stamp_pal(UPPER, 2, x - 2, y);
        stamp_pal(GAP, 1, x - 2, y + 2);
        stamp_pal(LOWER, 2, x - 2, y + 3);
        break;
    }
    case BEAK_TALK: {
        static const char *const GAP[] = { ".nnn.", ".ntn." };
        int h = iround(clampf(open, 0, .45f) * 4.5f);
        stamp_pal(UPPER, 2, x - 2, y);
        for (int j = 0; j < h; j++) {
            stamp_pal(&GAP[j == h - 1 && h > 1 ? 1 : 0], 1, x - 2, y + 2 + j);
        }
        stamp_pal(LOWER, 2, x - 2, y + 2 + h);
        break;
    }
    case BEAK_GRIN: {
        static const char *const S[] = { ".wbb.", "wbbbd", "ntttn", ".nnn.", ".bbd." };
        stamp_pal(S, 5, x - 2, y);
        break;
    }
    }
}

static void draw_sparkle(int x, int y, float twinkle, bool front)
{
    uint8_t arm = front ? C_ACC : C_AURA2;
    uint8_t core = front ? C_WHITE : C_SPK;
    if (twinkle > 0.8f) {
        px(x, y, core);
        for (int k = 1; k <= 2; k++) {
            uint8_t c = k == 1 ? (front ? C_SPK : arm) : arm;
            px(x + k, y, c);
            px(x - k, y, c);
            px(x, y + k, c);
            px(x, y - k, c);
        }
    } else if (twinkle > 0.45f) {
        px(x, y, front ? C_SPK : arm);
        px(x + 1, y, arm);
        px(x - 1, y, arm);
        px(x, y + 1, arm);
        px(x, y - 1, arm);
    } else if (twinkle > 0.15f) {
        px(x, y, arm);
    }
}

static void draw_sparkles(const muse_pose_t *p, float cx, float cy, bool front, float speed, int count)
{
    for (int i = 0; i < count; i++) {
        float a = p->t * speed + i * TAU / count;
        float s = sinf(a);
        if ((s > 0) != front) {
            continue;
        }
        float rr = 25.0f + 2.0f * sinf(i * 1.9f + p->t * 0.7f);
        int x = iround(cx + cosf(a) * rr);
        int y = iround(cy - 3 + s * rr * 0.42f);
        float tw = 0.5f + 0.5f * sinf(p->t * 5.0f + i * 1.7f);
        draw_sparkle(x, y, tw, front);
    }
}

/* Sound waves either side of the head. */
static void draw_waves(float cx, float cy, float body_rx, float level, float t)
{
    int n = 1 + (int)(clampf(level, 0, 1) * 3.2f);
    if (n > 3) {
        n = 3;
    }
    for (int k = 0; k < n; k++) {
        float r = body_rx + 5.0f + k * 3.0f;
        int span = 2 + k;
        float flick = 0.5f + 0.5f * sinf(t * 12.0f - k * 1.4f);
        for (int side = -1; side <= 1; side += 2) {
            for (int j = -span; j <= span; j++) {
                float xo = r - (float)(j * j) / (2.0f * r) * 3.0f;
                int x = iround(cx + side * xo);
                int y = iround(cy - 2 + j);
                if (k == 0 || bayer(x, y) < 0.35f + flick * 0.65f) {
                    px(x, y, k == 0 ? C_ACC : (k == 1 ? C_G1 : C_G2));
                }
            }
        }
    }
}

static void draw_thought_dots(float x, float y, float t)
{
    int active = (int)(fracf(t * 1.6f) * 3.0f);
    for (int i = 0; i < 3; i++) {
        int bx = iround(x + i * 4);
        int by = iround(y - i * 3) - (i == active ? 1 : 0);
        uint8_t c = i == active ? C_G0 : C_ACC;
        px(bx, by, c);
        px(bx + 1, by, c);
        px(bx, by + 1, c);
        px(bx + 1, by + 1, i == active ? C_G1 : C_G2);
    }
}

/* A loading spinner: eight dots round a centre, one bright with a short tail. */
static void draw_spinner(float x, float y, float t)
{
    static const int8_t RING[8][2] = { { 0, -3 }, { 2, -2 }, { 3, 0 }, { 2, 2 }, { 0, 3 }, { -2, 2 }, { -3, 0 }, { -2, -2 } };
    int head = (int)(fracf(t * 1.25f) * 8.0f);
    int cx = iround(x), cy = iround(y);
    for (int i = 0; i < 8; i++) {
        int behind = (head - i + 8) % 8;
        uint8_t c = behind == 0 ? C_G0 : behind == 1 ? C_G1 : behind == 2 ? C_G2 : C_G3;
        px(cx + RING[i][0], cy + RING[i][1], c);
    }
}

/* A little keyboard under the wing tips; the key under the tapping wing lights up. */
static void draw_keys(float cx, float y, float t)
{
    int x0 = iround(cx) - 7, y0 = iround(y);
    for (int c = 0; c < 15; c++) {
        px(x0 + c, y0, C_G1);
        px(x0 + c, y0 + 1, C_G3);
    }
    int lit = sinf(t * 11.0f) > 0 ? 4 : 10;
    lit += (int)(fracf(t * 0.9f) * 2.0f);
    px(x0 + lit, y0, C_WHITE);
}

static void draw_hearts(float cx, float top, float t, float amount)
{
    static const char *const HEART[] = { ".#.#.", "#o###", "#####", ".###.", "..#.." };
    for (int i = 0; i < 2; i++) {
        float ph = fracf(t * 0.9f + i * 0.5f);
        if (ph > amount) {
            continue;
        }
        int hx = iround(cx + (i ? 13 : -18) + sinf(ph * TAU + i) * 2);
        int hy = iround(top - ph * 10);
        stamp(HEART, 5, hx, hy, C_HEART, C_WHITE);
    }
}

static void draw_alert(int x, int y)
{
    static const char *const BANG[] = { ".##.", ".##.", ".##.", ".##.", "....", ".##." };
    stamp(BANG, 6, x - 2, y, C_ACC, C_ACC);
}

/* ---------------------------------------------------------------------------
 * Frame
 * ------------------------------------------------------------------------- */

/*
 * Screen pixel -> grid cell, with 0x80 set on a cell's last screen pixel. When
 * cells are 3+ pixels, that edge is drawn dimmer so the pixel grid shows.
 */
#define MAP_MAX 512
static uint8_t s_map[MAP_MAX];
static int s_size;

void muse_pixel_set_size(int px)
{
    s_size = px < MAP_MAX ? px : MAP_MAX;
    bool grid = s_size >= 3 * W;
    for (int i = 0; i < s_size; i++) {
        int cell = i * W / s_size;
        bool edge = grid && (i + 1) * W / s_size != cell;
        s_map[i] = (uint8_t)(cell | (edge ? 0x80 : 0));
    }
}

void muse_pixel_scale(uint16_t *dst, int stride_px, int x0, int x1, int y0, int y1)
{
    int n = x1 - x0 + 1;
    const uint8_t *xmap = &s_map[x0];
    const uint16_t *prev = NULL;
    uint8_t prev_m = 0;
    for (int y = y0; y <= y1; y++, dst += stride_px) {
        uint8_t m = s_map[y];
        if (prev && m == prev_m) {
            memcpy(dst, prev, n * sizeof(uint16_t));
            continue;
        }
        const uint8_t *row = &s_fb[(m & 0x7f) * W];
        if (m & 0x80) {
            for (int i = 0; i < n; i++) {
                dst[i] = s_pal_dim[row[xmap[i] & 0x7f]];
            }
        } else {
            for (int i = 0; i < n; i++) {
                uint8_t xm = xmap[i];
                uint8_t c = row[xm & 0x7f];
                dst[i] = xm & 0x80 ? s_pal_dim[c] : s_pal[c];
            }
        }
        prev = dst;
        prev_m = m;
    }
}

void muse_pixel_render(const muse_pose_t *p)
{
    static muse_speaking_t speech;
    static bool s_luts;
    if (!s_luts) {
        init_luts();
        s_luts = true;
    }
    float dt = s_eyes.last_t > 0 ? clampf(p->t - s_eyes.last_t, 0, 0.2f) : 0.04f;
    s_eyes.last_t = p->t;

    muse_mode_t mode = p->mode;
    /* Powering down: the phoenix waves, then nods off as the glow fades. */
    float fade = mode == MUSE_MODE_OFF ? clampf(1.0f - p->mode_t / 1.3f, 0, 1) : 1.0f;
    float happy = mode == MUSE_MODE_ERROR ? 0 : p->happy;
    float level = p->level;
    float t = p->t;
    bool working = mode == MUSE_MODE_THINKING && p->working > 0.5f;
    muse_speaking_update(&speech, mode == MUSE_MODE_SPEAKING, dt, p->mode_t, level);

    update_palette(working ? &WORKING_SCHEME : &SCHEMES[mode], dt);
    float blink = eyes_update(p, dt);

    memset(s_fb, C_BG, sizeof(s_fb));

    /* ---- body motion ---- */
    float bob, breathe_rate = 2.0f, lean = 0, hop = 0;
    switch (mode) {
    case MUSE_MODE_LISTENING:
        bob = sinf(t * 3.0f) * 0.6f;
        break;
    case MUSE_MODE_THINKING:
        if (working) {
            bob = sinf(t * 4.2f) * 0.5f;
        } else {
            bob = sinf(t * 2.4f) * 0.8f;
            lean = sinf(t * 1.3f) * 1.2f;
        }
        break;
    case MUSE_MODE_SPEAKING:
        bob = sinf(t * 2.5f) * 0.25f - speech.energy * 0.65f;
        lean = (speech.lift[1] - speech.lift[0]) * .65f;
        break;
    case MUSE_MODE_ERROR:
        bob = 1.0f;
        lean = sinf(t * 18.0f) * (p->mode_t < 0.6f ? 1.0f : 0.0f);
        break;
    default:
        bob = sinf(t * 1.8f) * 1.0f;
        break;
    }
    if (happy > 0) {
        hop = fabsf(sinf(t * 9.0f)) * 3.0f * happy;
    }

    /* Boot: pops up from a squash, then opens its eyes and spreads its wings. */
    float boot = mode == MUSE_MODE_BOOT ? clampf(p->mode_t / 1.4f, 0, 1) : 1.0f;
    float pop = mode == MUSE_MODE_BOOT ? clampf(p->mode_t / 0.6f, 0, 1) : 1.0f;
    float squash = 1.0f - (1.0f - pop) * 0.35f + sinf(pop * 3.1416f) * 0.06f;

    float breathe = sinf(t * breathe_rate + 1.0f) * 0.03f;
    float ground = 56.5f - hop;
    bird_t j;
    j.cx = 32.0f + lean;
    j.ba = 9.5f * (1 + breathe) * (2.0f - squash) + level * 0.6f;
    j.bb = 11.5f * (1 - breathe) * squash;
    j.bx = j.cx;
    j.by = ground - 4.5f * squash - j.bb + bob * 0.5f;
    j.ha = 8.6f * (1 + (1 - squash) * 0.3f);
    j.hb = 8.0f * (0.55f + 0.45f * squash);
    j.hx = j.cx + lean * 0.3f;
    j.hy = j.by - j.bb - j.hb + 2.0f + bob * 0.3f;
    if (mode == MUSE_MODE_SPEAKING) j.hy += speech.nod * .8f;
    j.fa = j.ha * 0.74f;
    j.fb = j.hb * 0.72f;
    j.fx = j.hx;
    j.fy = j.hy + 1.2f;
    float top = j.hy - j.hb;
    float mid = (j.hy + j.by) * 0.5f;

    /* ---- background layers ---- */
    float aura_r = 29.0f + level * 4.0f + sinf(t * 1.5f) * 1.0f;
    float aura_s = (0.75f * boot + level * 0.4f) * fade;
    draw_aura(j.cx, mid, aura_r, aura_s);
    if (mode == MUSE_MODE_LISTENING) {
        draw_rings(j.cx, j.fy + 2, t, level, 0.9f);
    } else if (mode == MUSE_MODE_SPEAKING) {
        draw_rings(j.cx, j.fy + 2, t, level, 0.6f);
    }
    draw_shadow(j.cx, 58.5f, 13.0f - hop * 0.8f);

    float spk_speed = working ? 1.8f : mode == MUSE_MODE_THINKING ? 2.8f : mode == MUSE_MODE_LISTENING ? 1.2f
                    : mode == MUSE_MODE_SPEAKING ? 1.5f : 0.6f;
    int spk_count = mode == MUSE_MODE_BOOT ? (int)(boot * 6) : working ? 3 : (int)(6 * fade);
    draw_sparkles(p, j.cx, mid, false, spk_speed, spk_count);

    /* ---- legs, tail ---- */
    limb_t legs[2], feet[2], tail[TAIL_N];
    for (int i = 0; i < 2; i++) {
        float side = i ? 1 : -1;
        legs[i] = (limb_t){ j.cx + side * 3.2f, ground - 2.8f, 0 };
        feet[i] = (limb_t){ j.cx + side * 3.8f, ground - 0.4f, side * -0.1f };
    }
    static const float TAIL_ANGLE[TAIL_N] = { -1.35f, -0.95f, 0.95f, 1.35f };
    float tail_sway = sinf(t * 1.6f) * 0.06f - lean * 0.04f;
    for (int i = 0; i < TAIL_N; i++) {
        float a = TAIL_ANGLE[i] * (0.85f + 0.15f * squash) + tail_sway;
        float bx = j.cx, by = j.by + j.bb * 0.7f;
        tail[i] = (limb_t){ bx + sinf(a) * 9.5f, by + cosf(a) * 9.5f, -a };
    }

    /* ---- wings ---- */
    wing_t wings[2];
    float sx = 6.5f, sy = j.by - j.bb + 6.0f;
    for (int i = 0; i < 2; i++) {
        wings[i] = (wing_t){ j.cx + (i ? sx : -sx), sy, 0.8f, 1.0f };
    }
    switch (mode) {
    case MUSE_MODE_BOOT: {
        /* Folded at first, spreading as it wakes. */
        float k = muse_speak_ease((p->mode_t - 0.3f) / 0.9f);
        for (int i = 0; i < 2; i++) {
            wings[i].ang = 2.75f + (0.8f - 2.75f) * k;
            wings[i].len = 0.6f + 0.4f * k;
        }
        break;
    }
    case MUSE_MODE_LISTENING:
        /* Wing tips up to the headphone cups, listening closely. */
        for (int i = 0; i < 2; i++) {
            wings[i].ang = 0.45f;
            wings[i].len = 0.75f;
        }
        break;
    case MUSE_MODE_THINKING:
        if (working) {
            /* Both wing tips in front, tapping away in turn. */
            float tap_l = fmaxf(0, sinf(t * 11.0f)) * 1.6f;
            float tap_r = fmaxf(0, -sinf(t * 11.0f)) * 1.6f;
            for (int i = 0; i < 2; i++) {
                wings[i].ang = 3.55f;
                wings[i].len = 0.5f;
                wings[i].sy -= i ? tap_r : tap_l;
            }
        } else {
            /* One wing tip up to the chin, the other lowered. */
            wings[0].ang = 2.5f;
            wings[0].len = 0.8f;
            wings[1].ang = -1.25f;
            wings[1].len = 0.42f;
        }
        break;
    case MUSE_MODE_OFF: {
        float w = sinf(t * 12.0f) * 0.35f * fade;
        wings[0].ang = 2.5f;
        wings[0].len = 0.8f;
        wings[1].ang = 0.25f + w;
        wings[1].len = 0.9f;
        break;
    }
    case MUSE_MODE_SPEAKING:
        for (int i = 0; i < 2; i++) {
            float side = i ? 1 : -1;
            wings[i].ang = 2.45f - speech.lift[i] * 1.95f - speech.extend[i] * 0.35f + speech.inward[i] * 1.1f
                         + speech.wrist[i] * side * 0.2f;
            wings[i].len = 0.85f + speech.extend[i] * 0.15f - speech.inward[i] * 0.3f;
        }
        break;
    case MUSE_MODE_ERROR:
        for (int i = 0; i < 2; i++) {
            wings[i].ang = 2.75f;
            wings[i].len = 0.8f;
        }
        break;
    default: {
        float sway = sinf(t * 1.8f + 0.6f) * 0.08f;
        wings[0].ang += sway;
        wings[1].ang -= sway;
        break;
    }
    }
    if (happy > 0 && mode != MUSE_MODE_ERROR) {
        /* Wings up high, flapping. */
        float flap = fabsf(sinf(t * 14.0f)) * 0.35f;
        for (int i = 0; i < 2; i++) {
            float up = 0.3f + flap;
            wings[i].ang += (up - wings[i].ang) * clampf(happy * 1.5f, 0, 1);
            wings[i].len += (1.0f - wings[i].len) * clampf(happy * 1.5f, 0, 1);
        }
    }
    /* Blend from the last visible wing positions when entering or leaving
     * speaking, including a cut-off short reply. Other states retain their poses. */
    static wing_t previous_wings[2], from_wings[2];
    static muse_mode_t previous_mode;
    static float previous_t, wing_transition = 1;
    if (previous_t > 0 && p->t - previous_t < .25f && mode != previous_mode &&
        (mode == MUSE_MODE_SPEAKING || previous_mode == MUSE_MODE_SPEAKING)) {
        memcpy(from_wings, previous_wings, sizeof(from_wings));
        wing_transition = 0;
    }
    if (p->t - previous_t > .25f) wing_transition = 1;
    if (wing_transition < 1) {
        wing_transition = clampf(wing_transition + dt / .28f, 0, 1);
        float blend = muse_speak_ease(wing_transition);
        for (int i = 0; i < 2; i++) {
            wings[i].sx = from_wings[i].sx + (wings[i].sx - from_wings[i].sx) * blend;
            wings[i].sy = from_wings[i].sy + (wings[i].sy - from_wings[i].sy) * blend;
            wings[i].ang = from_wings[i].ang + (wings[i].ang - from_wings[i].ang) * blend;
            wings[i].len = from_wings[i].len + (wings[i].len - from_wings[i].len) * blend;
        }
    }
    memcpy(previous_wings, wings, sizeof(wings));
    previous_mode = mode;
    previous_t = p->t;

    /* ---- halo (back), bird, crest, halo (front) ---- */
    float halo_amount = fade;
    float halo_y = top - 5.0f + sinf(t * 2.2f) * 0.5f;
    float halo_tilt = 0;
    if (mode == MUSE_MODE_BOOT) {
        float k = clampf((p->mode_t - 0.9f) / 0.5f, 0, 1);
        halo_amount = k;
        halo_y -= (1 - k) * 4.0f;
    } else if (mode == MUSE_MODE_ERROR) {
        halo_tilt = 0.18f;
        halo_y += 1.0f;
        halo_amount = p->mode_t < 0.6f && fracf(t * 8.0f) < 0.4f ? 0.3f : 0.75f;
    }
    float halo_x = j.hx + lean * 0.2f;
    draw_halo(halo_x, halo_y, halo_tilt, t * (happy > 0 ? 3.0f : 1.0f), halo_amount, false);
    draw_bird(&j, wings, legs, feet, tail);
    draw_crest(iround(j.hx), iround(top));
    draw_halo(halo_x, halo_y, halo_tilt, t * (happy > 0 ? 3.0f : 1.0f), halo_amount, true);

    /* ---- face ---- */
    float eye_y = j.hy - 0.4f;
    float eye_dx = 3.6f;
    eye_style_t style = EYES_NORMAL;
    float open = 1.0f - blink;
    beak_t beak = BEAK_SHUT;
    float beak_open = 0;

    switch (mode) {
    case MUSE_MODE_BOOT:
        open = p->mode_t < 0.9f ? 0.0f : clampf((p->mode_t - 0.9f) / 0.3f, 0, 1);
        break;
    case MUSE_MODE_LISTENING:
        style = EYES_WIDE;
        beak = BEAK_O;
        break;
    case MUSE_MODE_THINKING:
        open *= working ? 1.0f : 0.85f;
        beak = working ? BEAK_SHUT : BEAK_HMM;
        break;
    case MUSE_MODE_SPEAKING:
        beak = BEAK_TALK;
        /* Real audio drives the beak; caption-only replies keep a visual
         * speaking rhythm. */
        beak_open = clampf(speech.mouth * (speech.heard_voice ? 2.0f / 3.0f : .5f), 0, .45f);
        if (speech.heard_voice && speech.quiet > .52f) {
            /* A small closed-eye smile softens a genuine pause in speech. */
            style = EYES_HAPPY;
            beak = BEAK_SHUT;
            beak_open = 0;
        } else if (beak_open > .16f &&
            (!speech.heard_voice || level < speech.energy * .8f)) beak = BEAK_O;
        if (speech.eye_wide > .4f) style = EYES_WIDE;
        break;
    case MUSE_MODE_ERROR:
        style = EYES_X;
        beak = BEAK_FLAT;
        break;
    case MUSE_MODE_OFF:
        open = clampf((1.0f - p->mode_t / 1.0f) * 1.5f, 0, 1);
        break;
    default:
        break;
    }
    if (happy > 0.2f) {
        style = EYES_HAPPY;
        beak = BEAK_GRIN;
    }

    float gaze_x = s_eyes.gx;
    if (mode == MUSE_MODE_SPEAKING) gaze_x = clampf(gaze_x + speech.gaze, -1, 1);
    draw_eye(j.fx - eye_dx, eye_y, open, style, gaze_x, s_eyes.gy);
    draw_eye(j.fx + eye_dx, eye_y, open, style, gaze_x, s_eyes.gy);

    /* Tiny brows for the expressive states. */
    int bl = iround(j.fx - eye_dx), br = iround(j.fx + eye_dx), by = iround(eye_y) - 4;
    if (working) {
        /* Busy, not puzzled: brows up a touch. */
        px(bl - 1, by - 1, C_WINGD); px(bl, by - 1, C_WINGD);
        px(br - 1, by - 1, C_WINGD); px(br, by - 1, C_WINGD);
    } else if (mode == MUSE_MODE_THINKING) {
        px(bl - 1, by + 1, C_WINGD); px(bl, by + 1, C_WINGD);
        px(br - 1, by, C_WINGD); px(br, by - 1, C_WINGD);
    } else if (mode == MUSE_MODE_LISTENING) {
        px(bl - 1, by - 1, C_WINGD); px(bl, by - 1, C_WINGD);
        px(br - 1, by - 1, C_WINGD); px(br, by - 1, C_WINGD);
    } else if (mode == MUSE_MODE_SPEAKING) {
        int raise = iround(speech.brow * 2);
        px(bl - 1, by - raise, C_WINGD); px(bl, by - raise, C_WINGD);
        px(br - 1, by - raise, C_WINGD); px(br, by - raise, C_WINGD);
    }

    float blush = 0.5f + happy * 0.45f + (mode == MUSE_MODE_SPEAKING ? 0.2f : 0.0f);
    draw_blush(iround(j.fx - 5.0f), iround(eye_y + 2), blush);
    draw_blush(iround(j.fx + 5.0f), iround(eye_y + 2), blush);

    draw_beak(iround(j.fx), iround(eye_y) + 2, beak, beak_open);

    /* ---- foreground ---- */
    draw_sparkles(p, j.cx, mid, true, spk_speed, spk_count);

    if (mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_SPEAKING) {
        draw_waves(j.hx, j.hy + 2, j.ha + 3.0f, level, t);
    }
    if (working) {
        draw_keys(j.cx, sy + 11.0f, t);
        draw_spinner(j.cx + 16, top + 3, t);
    } else if (mode == MUSE_MODE_THINKING) {
        draw_thought_dots(j.cx + 14, top + 2, t);
    }
    if (happy > 0) {
        draw_hearts(j.cx, top + 1, t, happy);
    }
    if (mode == MUSE_MODE_ERROR) {
        draw_alert(iround(j.cx + 18), iround(top - 1));
    }
}
