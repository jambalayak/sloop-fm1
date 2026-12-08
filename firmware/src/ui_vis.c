/* SPDX-License-Identifier: GPL-3.0-only */
/* HORATIO-1 visualisers: the four existing styles plus the boot-splash scene.
 * The fifth style reuses the exact generated splash pixels and adds audio-reactive
 * water, rigging, stars and note events. Rendering stays in the UI loop, not the audio ISR. */
#define VIS_N 5u
extern void vis_event_reset(void);
static void splash_visualizer_art(uint32_t screen_y);
static const char *const VIS_NAME[VIS_N] = {"SPIDERBITE", "ALCHEMY MIX", "FIREWORKS", "BARS", "HORATIO"};
/* vis_on, vis_shown_last, vis_name_t: ui_draw.c; vis_style: panel.c (kept with the settings) */
#define VIS_FFT 512u
#define VIS_SG_W 48u                                /* spectrogram: 48 columns of 5 px, 72 rows of 3 px */
#define VIS_SG_H 72u
static int16_t vis_re[VIS_FFT] __attribute__((section(".pool"))), vis_im[VIS_FFT] __attribute__((section(".pool")));
#include "scratch.h"                                /* sloop-lab: this frame's scope snapshot, in the shared scratch */
#define vis_l (main_scratch.vis[0])
#define vis_r (main_scratch.vis[1])
_Static_assert(sizeof main_scratch.vis[0] == VIS_FFT * sizeof(int16_t), "the scratch holds the snapshot");
static uint8_t vis_sg[VIS_SG_H][VIS_SG_W] __attribute__((section(".pool")));
/* Bars: 24 recent spectra, oldest at the horizon. */
static uint8_t vis_bars_hist[24][32] __attribute__((section(".pool")));
static uint8_t vis_lj[3][256][2];                   /* Lissajous: the last three frames' points */
static struct {
    int32_t scale, ljscale, peak;                   /* auto-scales (smoothed peaks), this frame's peak */
    int16_t bar[32], cap[32], capv[32];             /* spectrum: bars, caps and their fall speed (0..1000) */
    int16_t vu[5], pk[5], pkt[5];                   /* VU: tracks + master, peak holds */
    int16_t lvl[5];                                 /* the tracks' levels (0..1000) this frame, the master */
    int16_t bh[4], bv[4];                           /* BOUNCE: height and speed (1/256 units) */
    uint8_t flash[4];                              /* frames since a note started (0 = none) */
    int16_t wamp[4];                                /* WIRES: each string's swing (0..1000) */
    uint8_t wn[4];                                  /* its wave count (from the note) */
    uint32_t free_q8, last_ms, wph;                 /* beats (1/256) when stopped; the wires' phase */
    uint32_t alchemy_phase, alchemy_beat;          /* accumulated phase and held transport beat */
    int16_t alchemy_motion;                        /* smoothed note energy: 0 still, 1000 full motion */
    uint8_t spider_t;                              /* loud-sound spider visibility / fade */
    uint32_t spider_phase;                         /* spider crawl around the web */
    uint8_t lj_n;
} vs;
/* the spectrum's 32 bands: bins of the 512-point FFT at 22 050 Hz (43 Hz each), 40 Hz .. 10 kHz */
static const uint8_t VIS_EDGE[33] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21, 25, 29, 35,
                                     41, 49, 58, 69, 82, 98, 116, 138, 164, 195, 232};

static int vis_shown(void) { return vis_on && !ui.home && !ui.menu && cur_page()->scope == SC_TRK; }
static void vis_open(void)
{
    vis_on = 1;
    fm1_irq_off();
    vis_event_reset();
    fm1_irq_on();
    vis_name_t = 30;
    ui.force = 1;
}
static int32_t isin(uint32_t a) { return SINE[a & 1023u]; }          /* a: 1024 a turn; Q15 */
static int32_t icos(uint32_t a) { return SINE[(a + 256u) & 1023u]; }
static uint16_t mix565(uint16_t a, uint16_t b, int32_t k)              /* a -> b, k 0..256 */
{
    int32_t r = (a >> 11) + ((((b >> 11) - (a >> 11)) * k) >> 8);
    int32_t g = ((a >> 5) & 63) + (((((b >> 5) & 63) - ((a >> 5) & 63)) * k) >> 8);
    int32_t bl = (a & 31) + ((((b & 31) - (a & 31)) * k) >> 8);
    return (uint16_t)(r << 11 | g << 5 | bl);
}
/* |x| (Q15) -> 0..1000 over 48 dB (8 log2: 6 dB a step of 8) */
static int32_t vis_lvl(int32_t a)
{
    int32_t lg = 0, v;
    if (a < 0)
        a = -a;
    if (a < 16)
        return 0;
    while ((a >> lg) > 1)
        lg++;
    v = lg * 8 + (((a << 3) >> lg) & 7);           /* 120 = 0 dB */
    return clamp((v - 56) * 1000 / 64, 0, 1000);
}

/* ---- drawing helpers (canvas coordinates; cv_oy picks the band) ---- */
static void vis_ellipse(int32_t cx, int32_t cy, int32_t rx, int32_t ry, uint16_t c)
{
    int32_t y;
    if (rx < 1 || ry < 1)
        return;
    for (y = -ry; y <= ry; y++) {
        int32_t w = 0;
        while (w <= rx && (w * w) * (ry * ry) + (y * y) * (rx * rx) <= (rx * rx) * (ry * ry))
            w++;
        if (w)
            cv_rect(cx - w + 1, cy + y, 2 * w - 1, 1, c);
    }
}
static void vis_circle(int32_t cx, int32_t cy, int32_t r, uint16_t c)  /* an outline */
{
    int32_t x = r, y = 0, e = 1 - r;
    while (x >= y) {
        cv_pset(cx + x, cy + y, c), cv_pset(cx - x, cy + y, c), cv_pset(cx + x, cy - y, c), cv_pset(cx - x, cy - y, c);
        cv_pset(cx + y, cy + x, c), cv_pset(cx - y, cy + x, c), cv_pset(cx + y, cy - x, c), cv_pset(cx - y, cy - x, c);
        y++;
        if (e < 0)
            e += 2 * y + 1;
        else
            e += 2 * (y - --x) + 1;
    }
}
static void vis_thick(int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint16_t c)   /* 2 px */
{
    cv_line(x0, y0, x1, y1, c);
    cv_line(x0, y0 + 1, x1, y1 + 1, c);
}
/* a polygon, points in 1/16 px (n <= 8), filled by scan lines (even-odd) inside the band */
static void vis_poly(const int32_t *px, const int32_t *py, uint32_t n, uint16_t c)
{
    int32_t y0 = 0x7FFFFFFF, y1 = -0x7FFFFFFF, y;
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (py[i] < y0) y0 = py[i];
        if (py[i] > y1) y1 = py[i];
    }
    y0 = y0 >> 4;
    y1 = (y1 + 15) >> 4;
    if (y0 < -cv_oy) y0 = -cv_oy;
    if (y1 > (int32_t)cv_h - cv_oy) y1 = (int32_t)cv_h - cv_oy;
    for (y = y0; y < y1; y++) {
        int32_t xs[8], m = 0, sy = y * 16 + 8, a, b;
        for (i = 0; i < n && m < 8; i++) {
            uint32_t j = (i + 1u) % n;
            if ((py[i] <= sy && py[j] > sy) || (py[j] <= sy && py[i] > sy))
                xs[m++] = px[i] + (sy - py[i]) * (px[j] - px[i]) / (py[j] - py[i]);
        }
        for (a = 1; a < m; a++)                     /* (a few points: insertion sort) */
            for (b = a; b > 0 && xs[b - 1] > xs[b]; b--) {
                int32_t t = xs[b]; xs[b] = xs[b - 1]; xs[b - 1] = t;
            }
        for (a = 0; a + 1 < m; a += 2)
            cv_rect((xs[a] + 8) >> 4, y, ((xs[a + 1] + 8) >> 4) - ((xs[a] + 8) >> 4), 1, c);
    }
}
/* a seven-segment digit, the unlit segments faintly there (an LCD) */
static void vis_seg(int32_t x, int32_t y, int32_t w, int32_t h, int32_t t, int ch, uint16_t c)
{
    static const uint8_t SEG[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};   /* gfedcba */
    uint32_t m = ch >= 0 && ch <= 9 ? SEG[ch] : 0u;
    int32_t hh = h / 2;
    uint16_t off = te_gray(RGB(18, 18, 21));
    cv_rect(x + t, y, w - 2 * t, t, m & 0x01 ? c : off);
    cv_rect(x + w - t, y + t, t, hh - t, m & 0x02 ? c : off);
    cv_rect(x + w - t, y + hh, t, hh - t, m & 0x04 ? c : off);
    cv_rect(x + t, y + h - t, w - 2 * t, t, m & 0x08 ? c : off);
    cv_rect(x, y + hh, t, hh - t, m & 0x10 ? c : off);
    cv_rect(x, y + t, t, hh - t, m & 0x20 ? c : off);
    cv_rect(x + t, y + hh - t / 2, w - 2 * t, t, m & 0x40 ? c : off);
}

/* ---- the frame's data ---- */
extern uint8_t vis_event_pop(uint8_t *track, uint8_t *note, uint8_t *velocity);
extern void vis_event_reset(void);
static void vis_firework_enqueue(uint8_t track, uint8_t note, uint8_t velocity);
/* beats since PLAY in 1/256 (stopped: a free count at the tempo, for what moves anyway) */
static uint32_t vis_beat_q8(void)
{
    if (song.playing)
        return clk_beat * 256u + clk_pos / (BEAT_U / 256u);
    return vs.free_q8;
}
static void vis_fft(void)
{
    uint32_t i, j = 0, bit, len;
    for (i = 0; i < VIS_FFT; i++) {                 /* Hann window */
        int32_t w = (32768 - icos(i * 2u)) >> 1;
        vis_re[i] = (int16_t)((vis_l[i] * w) >> 15);
        vis_im[i] = 0;
    }
    for (i = 1; i < VIS_FFT; i++) {                 /* bit reversal */
        for (bit = VIS_FFT >> 1; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            int16_t t = vis_re[i]; vis_re[i] = vis_re[j]; vis_re[j] = t;
        }
    }
    for (len = 2; len <= VIS_FFT; len <<= 1) {      /* radix 2, halved each stage (no overflow) */
        uint32_t half = len >> 1, k;
        for (i = 0; i < VIS_FFT; i += len)
            for (k = 0; k < half; k++) {
                uint32_t a = i + k, b = a + half, ix = k * (1024u / len);
                int32_t wr = icos(ix), wi = -isin(ix);
                int32_t tr = (vis_re[b] * wr - vis_im[b] * wi) >> 15, ti = (vis_re[b] * wi + vis_im[b] * wr) >> 15;
                int32_t ar = vis_re[a], ai = vis_im[a];
                vis_re[b] = (int16_t)((ar - tr) >> 1);
                vis_im[b] = (int16_t)((ai - ti) >> 1);
                vis_re[a] = (int16_t)((ar + tr) >> 1);
                vis_im[a] = (int16_t)((ai + ti) >> 1);
            }
    }
}
/* the 32 bands of the last FFT, 0..1000 (60 dB under a full-scale sine) */
static void vis_bands(int16_t *out)
{
    uint32_t k, i;
    for (k = 0; k < 32u; k++) {
        int32_t m = 0, lg = 0, v;
        for (i = VIS_EDGE[k]; i < VIS_EDGE[k + 1] && i < VIS_FFT / 2u; i++) {
            int32_t a = vis_re[i] < 0 ? -vis_re[i] : vis_re[i], b = vis_im[i] < 0 ? -vis_im[i] : vis_im[i];
            int32_t mag = a > b ? a + b / 2 : b + a / 2;
            if (mag > m)
                m = mag;
        }
        if (m < 2) {
            out[k] = 0;
            continue;
        }
        while ((m >> lg) > 1)
            lg++;
        v = lg * 8 + (((m << 3) >> lg) & 7);        /* a full-scale sine: ~104 */
        out[k] = (int16_t)clamp((v - 24) * 1000 / 80, 0, 1000);
    }
}

static void vis_update(void)
{
    uint32_t i, w, hit, now = fm1_ms;
    int32_t pk[4], mpk = 0;
    uint8_t events[16][3], nevent = 0, et, en, ev;
    /* the scope: the last 512 frames (left, right) */
    w = scope_w;
    for (i = 0; i < VIS_FFT; i++) {
        vis_l[i] = scope_buf[(w + i) & (SCOPE_N - 1u)];
        vis_r[i] = scope_bufr[(w + i) & (SCOPE_N - 1u)];
        if (vis_l[i] > mpk) mpk = vis_l[i];
        if (-vis_l[i] > mpk) mpk = -vis_l[i];
    }
    /* the tracks' peaks since the last look (as the TRACKS meters take them) and the notes that started */
    fm1_irq_off();
    for (i = 0; i < NPART; i++) {
        pk[i] = trk[i].peak;
        trk[i].peak = 0;
    }
    pk[3] = 0;                         /* HORATIO has no drum meter or drum voices. */
    hit = vis_hit;
    vis_hit = 0;
    while (nevent < 16u && vis_event_pop(&et, &en, &ev)) {
        events[nevent][0] = et;
        events[nevent][1] = en;
        events[nevent][2] = ev;
        nevent++;
    }
    fm1_irq_on();
    /* Every style receives the same note-on stream: one event per actual note,
       including each member of a chord. The style only changes how it is drawn. */
    for (i = 0; i < nevent; ++i)
        vis_firework_enqueue(events[i][0], events[i][1], events[i][2]);
    for (i = 0; i < 4u; i++) {
        int32_t v = trk_level(i) && !trk[i].p[P_MUTE] ? vis_lvl(pk[i]) : 0;   /* (as the TRACKS meters) */
        vs.lvl[i] = (int16_t)v;
        if ((hit >> i) & 1u) {
            vs.flash[i] = 8;
            vs.wn[i] = (uint8_t)(2u + vis_note[i] % 12u / 2u);
            if (vs.wamp[i] < 1000) vs.wamp[i] = 1000;
            if (vs.bh[i] < 8 * 256)                 /* BOUNCE: a kick, unless already high up */
                vs.bv[i] = (int16_t)(3 * 256 + 51 * (int32_t)i);
        } else if (vs.flash[i]) {
            vs.flash[i]--;
        }
        vs.wamp[i] = (int16_t)(vs.wamp[i] > v ? vs.wamp[i] - (vs.wamp[i] - v) / 6 - 4 : v);
        if (vs.wamp[i] < 0) vs.wamp[i] = 0;
        /* BOUNCE physics: gravity, a bounce off the floor */
        vs.bv[i] = (int16_t)(vs.bv[i] - 56);
        vs.bh[i] = (int16_t)clamp(vs.bh[i] + vs.bv[i], 0, 34 * 256);
        if (!vs.bh[i] && vs.bv[i] < 0)
            vs.bv[i] = (int16_t)(vs.bv[i] < -256 ? -vs.bv[i] * 35 / 100 : 0);
    }
    vs.lvl[4] = (int16_t)vis_lvl(mpk);
    /* the free beat count (stopped) */
    {
        uint32_t dt = now - vs.last_ms;
        vs.last_ms = now;
        if (dt > 200u) dt = 200u;
        vs.free_q8 += dt * (uint32_t)song.g[G_BPM] * 256u / 60000u;
    }
    vs.wph += 37u;
    vs.peak = mpk;
    {                                               /* the wave's scale follows the peak */
        int32_t target = mpk < 1600 ? 1600 : mpk;
        vs.scale += (target - vs.scale) / 5;
    }
    switch (vis_style) {
    case 0: case 1: case 2: case 3: case 4: {
        int16_t b[32];
        vis_fft();
        vis_bands(b);
        if (vis_style == 1 || vis_style == 3) {    /* ALCHEMY MIX / BARS: held spectral peaks */
            for (i = 0; i < 32u; i++) {
                int32_t bar = vs.bar[i] - vs.bar[i] * 18 / 100;
                vs.bar[i] = (int16_t)(b[i] > bar ? b[i] : bar);
                if (vs.bar[i] >= vs.cap[i]) {
                    vs.cap[i] = vs.bar[i];
                    vs.capv[i] = 0;
                } else {
                    vs.capv[i] = (int16_t)(vs.capv[i] + 4);
                    vs.cap[i] = (int16_t)(vs.cap[i] > vs.capv[i] ? vs.cap[i] - vs.capv[i] : 0);
                }
            }
        } else {                                      /* SPIDERBITE / FIREWORKS: smoothed FFT bands */
            for (i = 0; i < 32u; i++)
                vs.bar[i] = (int16_t)((vs.bar[i] * 2 + b[i]) / 3);
        }
        if (vis_style == 3) {
            /* Shift the 24 x 32-byte history back-to-front. Avoid libc memmove:
               this firmware links without that routine. */
            for (i = 24u * 32u; i > 32u; --i)
                vis_bars_hist[0][i - 1u] = vis_bars_hist[0][i - 33u];
            for (i = 0; i < 32u; i++) vis_bars_hist[0][i] = (uint8_t)(vs.bar[i] >> 2);
        }
        break;
    }
    case 13: {                                      /* retained legacy Lissajous path (not selectable) */
        int32_t m = 1;
        uint8_t (*p)[2];
        for (i = 0; i < VIS_FFT; i += 2u) {
            int32_t s = vis_l[i] + vis_r[i];
            if (s < 0) s = -s;
            if (s > m) m = s;
        }
        if (m < 3000) m = 3000;
        vs.ljscale += (m - vs.ljscale) / 5;
        if (vs.ljscale < 1) vs.ljscale = 1;
        vs.lj_n = (uint8_t)((vs.lj_n + 1u) % 3u);
        p = vis_lj[vs.lj_n];
        for (i = 0; i < 256u; i++) {
            int32_t l = vis_l[i * 2u], r = vis_r[i * 2u];
            p[i][0] = (uint8_t)clamp(120 + (l - r) * 170 / vs.ljscale, 0, 239);
            p[i][1] = (uint8_t)clamp(120 - (l + r) * 95 / vs.ljscale, 0, 239);
        }
        break;
    }
    case 5:                                         /* VU: fall 3 % a frame, peaks held a second */
        for (i = 0; i < 5u; i++) {
            int32_t v = vs.lvl[i];
            vs.vu[i] = (int16_t)(v > vs.vu[i] - 30 ? v : vs.vu[i] - 30);
            if (v >= vs.pk[i]) {
                vs.pk[i] = (int16_t)v;
                vs.pkt[i] = 0;
            } else if (++vs.pkt[i] > 30) {
                vs.pk[i] = (int16_t)(vs.pk[i] > 20 ? vs.pk[i] - 20 : 0);
            }
        }
        break;
    case 12:                                        /* SLOOP: the sail's bands and the dial fall slowly */
        for (i = 0; i < 5u; i++)
            vs.vu[i] = (int16_t)(vs.lvl[i] > vs.vu[i] - 30 ? vs.lvl[i] : vs.vu[i] - 30);
        break;
    default:
        break;
    }
}

/* ---- the styles (each draws the whole screen; called once per band) ---- */
static void vis_scope(void)
{
    uint32_t i0 = 0, i;
    int32_t py = 0;
    for (i = 1; i + 240u < VIS_FFT; i++)            /* a rising zero crossing: the wave stands still */
        if (vis_l[i - 1u] < 0 && vis_l[i] >= 0) {
            i0 = i;
            break;
        }
    cv_rect(0, 120, 240, 1, C_LINE);
    for (i = 0; i < 240u; i += 40u)
        cv_rect((int32_t)i, 116, 1, 9, C_LINE);
    for (i = 0; i < 240u; i++) {
        int32_t y = 120 - vis_l[i0 + i] * 100 / (vs.scale ? vs.scale : 1);
        y = clamp(y, 2, 237);
        if (i) {
            cv_line((int32_t)i - 1, py - 1, (int32_t)i, y - 1, TE_DIM[0]);
            cv_line((int32_t)i - 1, py + 2, (int32_t)i, y + 2, TE_DIM[0]);
            vis_thick((int32_t)i - 1, py, (int32_t)i, y, TE_COL[0]);
        }
        py = y;
    }
}
static void vis_spectrum(void)
{
    uint32_t k;
    for (k = 0; k < 32u; k++) {
        int32_t x0 = 4 + (int32_t)k * 7, h = vs.bar[k] * 210 / 1000, y, cy = 232 - vs.cap[k] * 210 / 1000;
        for (y = 232; y > 232 - h; y -= 4)          /* LED segments */
            cv_rect(x0, y - 2, 5, 3, TE_COL[k / 8u]);
        cv_rect(x0, cy - 1, 5, 2, C_WHITE);
    }
}
static uint16_t vis_heat(uint32_t v)               /* 0..255: black, blue, green, yellow, white */
{
    static const uint16_t ST[5] = {RGB(0, 0, 0), RGB(40, 124, 255), RGB(30, 204, 112), RGB(255, 198, 24), RGB(255, 255, 255)};
    static const uint8_t AT[5] = {0, 77, 140, 204, 255};
    uint32_t k;
    v = (v + ((v * v) >> 8)) >> 1;                  /* (quiet parts a little darker: about v^1.4) */
    for (k = 1; k < 5u && v > AT[k]; k++)
        ;
    if (k >= 5u)
        return ST[4];
    return mix565(ST[k - 1u], ST[k], (int32_t)((v - AT[k - 1u]) * 256u / (AT[k] - AT[k - 1u])));
}
static void vis_spectrogram(void)
{
    uint32_t r, c;
    for (r = 0; r < VIS_SG_H; r++) {
        int32_t y = 24 + (int32_t)r * 3;
        if (y + 3 <= -cv_oy || y >= (int32_t)cv_h - cv_oy)
            continue;
        for (c = 0; c < VIS_SG_W; c++)
            if (vis_sg[r][c] > 8u)
                cv_rect((int32_t)c * 5, y, 5, 3, vis_heat(vis_sg[r][c]));
    }
    cv_text(2, 2, &FONT_S, "40", C_DIM);
    cv_text(30, 2, &FONT_S, "200", C_DIM);
    cv_text(132, 2, &FONT_S, "1k", C_DIM);
    cv_text(196, 2, &FONT_S, "4k", C_DIM);
}
static void vis_lissajous(void)
{
    uint32_t f, i;
    static const uint16_t COLS[3] = {RGB(10, 66, 38), RGB(20, 136, 76), RGB(30, 204, 112)};
    cv_rect(120, 30, 1, 180, C_LINE);
    cv_rect(30, 120, 180, 1, C_LINE);
    for (f = 0; f < 3u; f++) {                      /* the oldest first, dimmest */
        const uint8_t (*p)[2] = vis_lj[(vs.lj_n + 1u + f) % 3u];
        for (i = 0; i < 256u; i++)
            cv_pset(p[i][0], p[i][1], COLS[f]);
    }
    cv_text(116, 4, &FONT_S, "M", C_DIM);
    cv_text(6, 112, &FONT_S, "L", C_DIM);
    cv_text(226, 112, &FONT_S, "R", C_DIM);
}
static void vis_meters(void)
{
    uint32_t i, k;
    for (i = 0; i < 5u; i++) {
        int32_t x0 = 10 + (int32_t)i * 46, on = vs.vu[i] * 24 / 1000, pk = vs.pk[i] * 24 / 1000;
        uint16_t c = i < 4u ? TE_COL[i] : C_WHITE;
        char lab[2] = {(char)(i < 4u ? '1' + i : 'M'), 0};
        for (k = 0; k < 24u; k++) {
            int32_t y = 206 - (int32_t)k * 8;
            uint16_t col = (int32_t)k < on ? (k < 18u ? c : k < 22u ? TE_COL[2] : RGB(255, 44, 52)) : TE_G1;
            if ((int32_t)k == pk && pk > 0)
                col = C_WHITE;
            cv_rect(x0, y - 5, 35, 6, col);
        }
        cv_text(x0 + 13, 216, &FONT_S, lab, c);
    }
}
static void vis_ring(void)
{
    int32_t k = 0, r0 = 52, rc = r0 * 6 / 10, sc = vs.peak > vs.scale ? vs.peak : vs.scale;
    int32_t px = 0, py = 0, i;
    vis_ellipse(120, 120, rc, rc, RGB(40 + 140 * k / 255, 14 + 50 * k / 255, 4));
    for (i = 0; i <= 180; i++) {                    /* the wave round the ring, 2 degrees a point */
        uint32_t a = (uint32_t)(i % 180) * 1024u / 180u, j = 20u + (uint32_t)(i % 180) * 2u;
        int32_t s = (vis_l[j - 2u] + vis_l[j - 1u] + vis_l[j] + vis_l[j + 1u] + vis_l[j + 2u]) / 5;
        int32_t rr = r0 + s * 20 / (sc > 1600 ? sc : 1600), x = 120 + ((icos(a) * rr) >> 15), y = 120 + ((isin(a) * rr) >> 15);        if (i) {
            cv_line(px, py - 1, x, y - 1, RGB(120, 40, 10));
            cv_line(px, py + 2, x, y + 2, RGB(120, 40, 10));
            vis_thick(px, py, x, y, TE_COL[3]);
        }
        px = x, py = y;
    }
}
static void vis_tape(void)
{
    uint32_t bq = vis_beat_q8(), s;
    int32_t prog = (int32_t)((song.playing ? clk_beat * 256u + clk_pos / (BEAT_U / 256u) : 0u) % (118u * 256u)) * 1000 /
                   (118 * 256);                     /* the tape runs one reel to the other in a minute or so */
    char b[12];
    for (s = 0; s < 2u; s++) {
        int32_t cx = s ? 176 : 64, fill = s ? prog : 1000 - prog, rr = 26 + fill * 22 / 1000, k;
        vis_ellipse(cx, 110, rr, rr, te_gray(RGB(40, 40, 46)));
        vis_circle(cx, 110, 22, C_WHITE);
        vis_circle(cx, 110, 21, C_WHITE);
        for (k = 0; k < 3; k++) {                   /* three spokes, a quarter turn a beat (playing) */
            uint32_t a = (song.playing ? bq : 0u) + (uint32_t)k * 341u;
            vis_thick(cx, 110, cx + ((icos(a) * 20) >> 15), 110 + ((isin(a) * 20) >> 15), C_WHITE);
        }
        vis_ellipse(cx, 110, 5, 5, TE_COL[3]);
    }
    cv_line(60, 158, 120, 196, C_DIM);
    cv_line(120, 196, 180, 158, C_DIM);
    cv_rect(104, 190, 33, 17, TE_COL[3]);           /* the head, the level passing it */
    for (s = 0; s < 9u; s++) {
        int32_t d = (int32_t)s - 4, h = vs.lvl[4] * 30 * (5 - (d < 0 ? -d : d)) / 5000;
        cv_rect(84 + (int32_t)s * 8, 186 - h, 5, h, s == 4u ? TE_COL[3] : C_HI);
    }
    s = song.playing ? clk_beat : 0u;
    b[0] = (char)('0' + (s / 4u + 1u) / 100u % 10u);
    b[1] = (char)('0' + (s / 4u + 1u) / 10u % 10u);
    b[2] = (char)('0' + (s / 4u + 1u) % 10u);
    b[3] = '.';
    b[4] = (char)('1' + s % 4u);
    b[5] = 0;
    cv_text(8, 24, &FONT_S, b, C_WHITE);
    fmt_int(b, song.g[G_BPM]);
    cv_text(232 - text_w(&FONT_S, b), 24, &FONT_S, b, TE_COL[3]);
    cv_text(8, 220, &FONT_S, "tape", C_DIM);
}
static void vis_lcd(void)
{
    uint32_t bpm = (uint32_t)song.g[G_BPM], beat = song.playing ? clk_beat : 0u, bar = beat / 4u + 1u, k, i;
    vis_seg(18, 30, 44, 76, 7, bpm >= 100u ? (int)(bpm / 100u) : -1, C_WHITE);
    vis_seg(74, 30, 44, 76, 7, (int)(bpm / 10u % 10u), C_WHITE);
    vis_seg(130, 30, 44, 76, 7, (int)(bpm % 10u), C_WHITE);
    cv_text(190, 90, &FONT_S, "bpm", C_DIM);
    vis_seg(18, 124, 26, 46, 5, bar >= 10u ? (int)(bar / 10u % 10u) : -1, TE_COL[3]);
    vis_seg(52, 124, 26, 46, 5, (int)(bar % 10u), TE_COL[3]);
    cv_rect(88, 164, 5, 6, TE_COL[3]);
    vis_seg(100, 124, 26, 46, 5, (int)(beat % 4u + 1u), TE_COL[3]);
    for (k = 0; k < 4u; k++)
        vis_ellipse(154 + (int32_t)k * 22, 144, 8, 8, song.playing && beat % 4u == k ? TE_COL[3] : te_gray(RGB(40, 40, 46)));
    for (i = 0; i < 4u; i++)
        for (k = 0; k < 14u; k++)
            cv_rect(18 + (int32_t)k * 15, 186 + (int32_t)i * 12, 13, 9,
                    (int32_t)k < vs.lvl[i] * 14 / 1000 + (vs.lvl[i] > 0) ? TE_COL[i] : te_gray(RGB(30, 30, 34)));
}
static void vis_bounce(void)
{
    uint32_t i;
    for (i = 0; i < 4u; i++) {
        int32_t x = 36 + (int32_t)i * 56, h = vs.bh[i], y = 196 - h * 45 / 2560, sh = 16 - h / 512;
        int32_t sq = h < 512 && vs.bv[i] < 0 ? 4 : 0;   /* squashed as it lands */
        vis_ellipse(x, 205, sh < 4 ? 4 : sh, 3, te_gray(RGB(30, 30, 34)));
        vis_ellipse(x, y, 16 + sq, 16 - sq, TE_COL[i]);
        {
            char lab[2] = {(char)('1' + i), 0};
            cv_text(x - 4, 220, &FONT_S, lab, TE_COL[i]);
        }
    }
    cv_rect(8, 212, 224, 2, C_LINE);
}
static void vis_orbit(void)
{
    static const uint8_t RAD[4] = {42, 62, 82, 102}, PER[4] = {1, 2, 4, 8};
    uint32_t bq = vis_beat_q8(), i, k;
    int32_t rs = 14 + vs.lvl[4] * 22 / 1000;
    for (i = 0; i < 4u; i++) {
        uint32_t a = (bq * 4u / PER[i]) - 256u;     /* a turn = 1024: per beats, from the top */
        int32_t pr = 4 + vs.lvl[i] * 8 / 1000;
        vis_circle(120, 120, RAD[i], te_gray(RGB(36, 36, 42)));
        for (k = 1; k < 7u; k++) {                  /* its trail */
            uint32_t ak = a - k * 13u;
            vis_ellipse(120 + ((icos(ak) * RAD[i]) >> 15), 120 + ((isin(ak) * RAD[i]) >> 15), 2, 2,
                        mix565(TE_COL[i], 0, (int32_t)(60u + k * 196u / 7u)));
        }
        vis_ellipse(120 + ((icos(a) * RAD[i]) >> 15), 120 + ((isin(a) * RAD[i]) >> 15), pr, pr, TE_COL[i]);
    }
    vis_ellipse(120, 120, rs, rs, C_WHITE);
}
static void vis_wires(void)
{
    uint32_t i, x;
    for (i = 0; i < 4u; i++) {
        int32_t y0 = 40 + (int32_t)i * 52, amp = vs.wamp[i] * 22 / 1000, py = y0;
        char lab[2] = {(char)('1' + i), 0};
        for (x = 0; x < 240u; x += 2u) {           /* a standing wave: the string's shape x its swing */
            uint32_t a = x * 512u / 240u, cyc = i == 3u ? 8u : vs.wn[i] ? vs.wn[i] : 2u;   /* sin(pi x / L) */
            int32_t env = isin(a), wv = isin(x * cyc * 1024u / 240u + vs.wph * (3u + i));
            int32_t y = y0 - (((env * wv) >> 15) * amp >> 15);
            if (x)
                vis_thick((int32_t)x - 2, py, (int32_t)x, y, TE_COL[i]);
            py = y;
        }
        vis_ellipse(4, y0, 4, 4, C_WHITE);
        vis_ellipse(236, y0, 4, 4, C_WHITE);
        cv_text(10, y0 - 22, &FONT_S, lab, TE_COL[i]);
    }
}
/* the logo (tools/gen_logo.py at 0.86, centred on 120, 112), alive: the dial is the master, the sail's four
 * bands the tracks (growing with their level, flashing on a note), the boat rocks on the master's wave */
static void vis_sloop(void)
{
    static const int16_t BAND[4][4] = {{691, 1035, 1659, 1938}, {1118, 1462, 2006, 2285}, {1544, 1888, 2353, 2632},
                                       {1971, 2315, 2700, 2980}};   /* y0, y1, x right at y0, at y1 (1/16 px) */
    static const uint16_t DIMC[4] = {RGB(9, 27, 56), RGB(7, 45, 25), RGB(56, 44, 5), RGB(56, 22, 6)};
    uint32_t bq = vis_beat_q8(), i;
    int32_t ang = (isin(bq) * 11) >> 15;            /* +-4 degrees (1024 a turn), a sway every four beats */
    int32_t sn = isin((uint32_t)ang), cs = icos((uint32_t)ang);
    int32_t px[4], py[4], x, sc = vs.scale > 1600 ? vs.scale : 1600, end;
#define ROT(X, Y, I) do { int32_t dx_ = (X) - 120 * 16, dy_ = (Y) - 170 * 16;                       \
        px[I] = 120 * 16 + ((dx_ * cs - dy_ * sn) >> 15); py[I] = 170 * 16 + ((dx_ * sn + dy_ * cs) >> 15); } while (0)
    /* the dial: 270 degrees, lit to the master's level */
    end = vs.vu[4] * 768 / 1000;
    for (x = 0; x <= 768; x += 6) {
        uint32_t a = (uint32_t)(384 + x) & 1023u;
        vis_ellipse(120 + ((icos(a) * 99) >> 15), 112 + ((isin(a) * 99) >> 15), 5, 5, x <= end && vs.vu[4] ? C_WHITE : te_gray(RGB(40, 40, 46)));
    }
    /* the mast */
    ROT(1443, 627, 0); ROT(1571, 627, 1); ROT(1571, 2507, 2); ROT(1443, 2507, 3);
    vis_poly(px, py, 4, C_WHITE);
    /* the sail: each band dim, then lit to its track's level */
    for (i = 0; i < 4u; i++) {
        int32_t g = 256 * (250 + 750 * vs.vu[i] / 1000) / 1000, xr0 = 1659 + (BAND[i][2] - 1659) * g / 256,
                xr1 = 1659 + (BAND[i][3] - 1659) * g / 256;
        uint16_t col = vs.flash[i] ? mix565(TE_COL[i], C_WHITE, vs.flash[i] * 13) : TE_COL[i];
        ROT(1659, BAND[i][0], 0); ROT(BAND[i][2], BAND[i][0], 1); ROT(BAND[i][3], BAND[i][1], 2); ROT(1659, BAND[i][1], 3);
        vis_poly(px, py, 4, DIMC[i]);
        ROT(1659, BAND[i][0], 0); ROT(xr0, BAND[i][0], 1); ROT(xr1, BAND[i][1], 2); ROT(1659, BAND[i][1], 3);
        vis_poly(px, py, 4, col);
    }
    /* the hull */
    ROT(62 * 16, 2635, 0); ROT(178 * 16, 2635, 1); ROT(170 * 16, 2811, 2); ROT(70 * 16, 2811, 3);
    vis_poly(px, py, 4, C_WHITE);
#undef ROT
    /* the sea: the master's wave */
    for (x = 0; x < 240; x++) {
        int32_t s = x ? (vis_l[x - 1] + 2 * vis_l[x] + vis_l[x + 1]) / 4 : vis_l[0];   /* (smoothed: a sea, not a hiss) */
        int32_t y = 182 + s * 5 / sc + ((isin((uint32_t)(x * 9) + bq) * 3) >> 15);
        cv_rect(x, y, 1, 240 - y, RGB(12, 34, 76));
        cv_rect(x, y, 1, 2, TE_COL[0]);
    }
}

/* A new vaporwave horizon: a striped sunset, perspective grid and audio-reactive neon bars.
 * Original artwork; deliberately light enough for the FM-1's small display and UI frame budget. */
static void vis_vaporwave(void)
{
    static const uint16_t NEON[4] = {
        RGB(255, 48, 174), RGB(164, 76, 255), RGB(48, 220, 255), RGB(255, 130, 224)
    };
    static const uint8_t GRID_Y[8] = {1, 4, 9, 16, 26, 39, 56, 78};
    uint32_t i, k, bq = vis_beat_q8();
    int32_t sc = vs.scale > 1600 ? vs.scale : 1600;

    /* Distant stars and the sunset sit above the horizon. */
    for (i = 0; i < 18u; i++) {
        int32_t x = (int32_t)((i * 67u + 19u) % 236u) + 2;
        int32_t y = 12 + (int32_t)((i * 29u + 7u) % 82u);
        if (((i * 13u + bq / 32u) & 7u) < 3u)
            cv_rect(x, y, 2, 2, i & 1u ? RGB(84, 166, 255) : RGB(255, 126, 220));
    }
    vis_ellipse(120, 91, 49, 49, RGB(244, 48, 174));
    vis_ellipse(120, 91, 45, 45, RGB(255, 104, 190));
    vis_ellipse(120, 91, 39, 39, RGB(255, 164, 188));
    /* Dark horizontal cuts make the sun read as a retro-futurist striped disc. */
    for (i = 0; i < 7u; i++) {
        int32_t y = 91 + (int32_t)i * 8 - 2;
        if (i >= 2u)
            cv_rect(69 + (int32_t)i * 2, y, 102 - (int32_t)i * 4, 3, RGB(34, 12, 52));
    }
    cv_line(0, 140, 239, 140, RGB(255, 70, 190));

    /* Perspective floor: all rails converge at the horizon. */
    for (i = 0; i < 13u; i++) {
        int32_t x = (int32_t)i * 20;
        cv_line(120, 139, x, 239, i & 1u ? RGB(42, 104, 214) : RGB(32, 190, 220));
    }
    for (i = 0; i < 8u; i++) {
        int32_t y = 140 + GRID_Y[i];
        cv_line(0, y, 239, y, i & 1u ? RGB(76, 36, 150) : RGB(26, 112, 184));
    }

    /* The spectrum rises from the horizon; note flashes brighten their own band. */
    for (k = 0; k < 32u; k++) {
        int32_t x = 3 + (int32_t)k * 7, h = vs.bar[k] * 52 / 1000;
        uint16_t col = NEON[k & 3u];
        if (h > 0) {
            cv_rect(x, 137 - h, 4, h, col);
            cv_rect(x, 136 - h, 4, 2, C_WHITE);
        }
    }
    /* A fine master waveform floats across the horizon. */
    for (i = 1; i < 239u; i += 2u) {
        int32_t a = vis_l[i - 1u] * 22 / sc, b = vis_l[i] * 22 / sc;
        cv_line((int32_t)i - 1, 137 - a, (int32_t)i, 137 - b,
                (i / 12u) & 1u ? RGB(48, 220, 255) : RGB(255, 72, 198));
    }
    if (vs.flash[0] || vs.flash[1] || vs.flash[2] || vs.flash[3])
        cv_line(0, 139, 239, 139, C_WHITE);
}

/* Three replacement visualisers. All artwork is drawn procedurally for the 240x240 LCD. */
/* One visual firework is created for each note-on event. Each group is
 * drawn as one radial spray of sparks, not a cluster of separate launches. */
#define VIS_FIREWORKS 8u
#define VIS_SPARKS 96u
typedef struct { int16_t x, y, vx, vy; uint16_t age, life; uint8_t colour, group, live; } vis_spark_t;
typedef struct {
    int16_t x, y;
    uint16_t age, life, held_frames;
    uint8_t track, note, velocity, live;
    uint8_t model, harmonics, tone, morph, decay, lpg, aux;
    uint8_t attack, amp_decay, release, preset, envelope, stage;
    uint8_t spectral, modulation, held, released;
} vis_firework_t;
static vis_spark_t vis_sparks[VIS_SPARKS];
static vis_firework_t vis_fw_groups[VIS_FIREWORKS];
static uint32_t vis_rng = 0x6D2B79F5u;
static uint32_t vis_rand(void) { vis_rng ^= vis_rng << 13; vis_rng ^= vis_rng >> 17; vis_rng ^= vis_rng << 5; return vis_rng; }
static int32_t vis_band_energy(uint32_t first, uint32_t last)
{
    uint32_t i;
    int32_t sum = 0;
    if (last > 32u) last = 32u;
    for (i = first; i < last; ++i) sum += vs.bar[i];
    return last > first ? sum / (int32_t)(last - first) : 0;
}

/* The FFT is the summed output, so estimate each note's own spectral envelope
 * from its fundamental and harmonic bands rather than using three global
 * bass/mid/treble triggers. Harmonic bands make neighbouring chord notes less
 * likely to drive every explosion identically. */
static int32_t vis_note_timbre(uint8_t note)
{
    uint32_t h, i;
    int32_t sum = 0, weight = 0;
    uint32_t bin, diff;
    /* Avoid floating point in the frame loop: semitone pitch is approximated
       by a compact equal-temperament lookup around A4. */
    static const uint16_t semitone[12] = {1000,1059,1122,1189,1259,1335,1414,1498,1587,1682,1782,1888};
    diff = note >= 69u ? (uint32_t)note - 69u : 69u - (uint32_t)note;
    {
        uint32_t oct = diff / 12u, st = diff % 12u;
        bin = note >= 69u ? 10u * semitone[st] / 1000u :
                            10u * 1000u / semitone[st];
        if (note >= 69u) bin <<= oct;
        else bin = oct < 16u ? bin >> oct : 1u;
        if (!bin) bin = 1u;
    }
    for (h = 1u; h <= 4u; ++h) {
        uint32_t target = bin * h, band = 31u;
        for (i = 0; i < 32u; ++i)
            if (target < VIS_EDGE[i + 1u]) { band = i; break; }
        sum += (int32_t)vs.bar[band] / (int32_t)h;
        weight += (int32_t)(100u / h);
    }
    return weight ? sum * 100 / weight : 0;
}

static void vis_firework_enqueue(uint8_t track, uint8_t note, uint8_t velocity)
{
    uint32_t i, g = VIS_FIREWORKS, oldest = 0;
    track_t *t;
    vis_firework_t *f;
    for (i = 0; i < VIS_FIREWORKS; ++i) {
        if (!vis_fw_groups[i].live) { g = i; break; }
        if (vis_fw_groups[i].age > vis_fw_groups[oldest].age) oldest = i;
    }
    if (g == VIS_FIREWORKS) g = oldest;               /* replace only the oldest visual, never the sound */
    f = &vis_fw_groups[g];
    f->track = (uint8_t)(track % NPART);
    f->note = note;
    f->velocity = velocity;
    f->age = 0;
    f->life = 1u;
    f->live = 1;
    f->held_frames = 0;
    f->held = 0;
    f->released = 0;
    /* Snapshot the Plaits recipe at note-on. The live LFO and voice envelope
       are sampled separately below, so modulation keeps moving during a note. */
    fm1_irq_off();
    t = &trk[f->track];
    f->model = (uint8_t)clamp(t->p[P_E0], 0, 22);
    f->harmonics = (uint8_t)clamp(t->p[P_E1], 0, 127);
    f->tone = (uint8_t)clamp(t->p[P_E2], 0, 127);
    f->morph = (uint8_t)clamp(t->p[P_E3], 0, 127);
    f->decay = (uint8_t)clamp(t->p[P_E4], 0, 127);
    f->lpg = (uint8_t)clamp(t->p[P_E5], 0, 127);
    f->aux = (uint8_t)clamp(t->p[P_E6], 0, 127);
    f->attack = (uint8_t)clamp(t->p[P_ATK], 0, 127);
    f->amp_decay = (uint8_t)clamp(t->p[P_DEC], 0, 127);
    f->release = (uint8_t)clamp(t->p[P_REL], 0, 127);
    f->preset = (uint8_t)(t->preset & 255u);
    fm1_irq_on();
    /* Lifetime is driven by the real gate and release stages below, not by
       a preset-derived minimum that makes short notes linger. */
    f->envelope = 0;
    f->stage = 1;
    f->spectral = f->modulation = 0;
    /* Map the useful musical range across the whole screen. MIDI 24 is
       hard left; MIDI 84 is hard right. This puts ordinary bass notes in
       the previously empty left third instead of crowding them near centre. */
    f->x = (int16_t)(8 + clamp((int32_t)note - 24, 0, 60) * 224 / 60);
    f->y = (int16_t)clamp(132 - ((int32_t)note - 24) * 78 / 60, 42, 132);

    /* Only FIREWORKS allocates spark particles. SPIDERBITE and ALCHEMY MIX
       use this same note record for their own per-note geometry and colour. */
    if (vis_style % VIS_N == 2u) {
      /* One radial spray per note-on; chords get one spray per note. */
      {
        uint32_t made = 0, slot;
        for (slot = 0; slot < VIS_SPARKS && made < 12u; ++slot) {
            vis_spark_t *p = &vis_sparks[slot];
            uint32_t angle, speed;
            if (p->live && p->group != g) continue;
            angle = made * 1024u / 12u + (vis_rand() & (19u + f->morph / 5u)) +
                    (uint32_t)f->model * 11u + (uint32_t)f->preset * 37u;
            speed = 1u + velocity * 2u / 127u + vis_rand() % 2u +
                    f->harmonics / 80u + f->tone / 100u + (f->preset % 2u);
            p->x = (int16_t)(f->x * 16);
            p->y = (int16_t)(f->y * 16);
            p->vx = (int16_t)((icos(angle) * (int32_t)speed) >> 11);
            p->vy = (int16_t)((isin(angle) * (int32_t)speed) >> 11);
            p->age = 0;
            p->life = 2u;
            p->colour = (uint8_t)(note % 12u);
            p->group = (uint8_t)g;
            p->live = 1;
            made++;
        }
      }
    }
}

static void vis_fireworks_update(void)
{
    uint32_t i;
    for (i = 0; i < VIS_FIREWORKS; ++i) {
        vis_firework_t *f = &vis_fw_groups[i];
        if (f->live) {
            track_t *t;
            int32_t lfo, depth, envdepth, gate = 0, active = 0, env = 0, stage = 0;
            uint32_t v;
            fm1_irq_off();
            t = &trk[f->track % NPART];
            lfo = (int32_t)(((int64_t)t->lfo_val * t->lfo_fade) >> 15);
            depth = (t->p[P_LD_PIT] < 0 ? -t->p[P_LD_PIT] : t->p[P_LD_PIT]) +
                    (t->p[P_LD_FLT] < 0 ? -t->p[P_LD_FLT] : t->p[P_LD_FLT]) +
                    (t->p[P_LD_SHP] < 0 ? -t->p[P_LD_SHP] : t->p[P_LD_SHP]) +
                    (t->p[P_LD_AMP] < 0 ? -t->p[P_LD_AMP] : t->p[P_LD_AMP]);
            envdepth = (t->p[P_ED_FLT] < 0 ? -t->p[P_ED_FLT] : t->p[P_ED_FLT]) +
                       (t->p[P_ED_PIT] < 0 ? -t->p[P_ED_PIT] : t->p[P_ED_PIT]) +
                       (t->p[P_ED_SHP] < 0 ? -t->p[P_ED_SHP] : t->p[P_ED_SHP]);
            for (v = 0; v < NVOICE; ++v) {
                voice_t *voice = &t->v[v];
                if (voice->active && voice->note == f->note) {
                    gate |= voice->gate;
                    active |= voice->active;
                    if (voice->env_out > env) env = voice->env_out;
                    if (voice->stage > stage) stage = voice->stage;
                }
            }
            fm1_irq_on();
            f->envelope = (uint8_t)clamp(env >> 7, 0, 255);
            f->stage = (uint8_t)stage;
            if (gate && active) {
                if (f->held_frames < 65535u) f->held_frames++;
                f->held = 1;
                f->released = 0;
                f->life = f->age + 2u;
            } else if (active && stage == 3) {
                /* Stage 3 is the real ADSR release; keep the sparks alive
                   until the voice envelope has actually finished. */
                f->held = 1;
                f->life = f->age + 2u;
            } else if (!f->released) {
                uint32_t k;
                uint32_t tail = 7u + f->release / 6u;
                f->held = 0;
                f->released = 1;
                /* Keep the group metadata alive until the last staggered spark
                   has faded, rather than ending every part on one frame. */
                f->life = f->age + tail + 9u;
                for (k = 0; k < VIS_SPARKS; ++k)
                    if (vis_sparks[k].live && vis_sparks[k].group == i) {
                        uint32_t stagger = vis_rand() % 9u;
                        vis_sparks[k].life = vis_sparks[k].age + tail + stagger;
                    }
            }
            {
                int32_t la = lfo < 0 ? -lfo : lfo;
                f->modulation = (uint8_t)clamp((la * depth + env * envdepth) / (32767 * 2), 0, 255);
            }
            /* The summed FFT provides the evolving acoustic colour; Plaits
               HARM/TIMBRE/MORPH and the live envelope/LFO make each recipe
               visibly distinct even when two notes share a pitch class. */
            f->spectral = (uint8_t)clamp((vis_note_timbre(f->note) / 4 +
                f->harmonics / 2 + f->tone + f->morph / 2 +
                f->lpg / 3 + f->aux / 4 + f->modulation / 2 + env / 512) / 3, 0, 255);
            if (++f->age >= f->life) f->live = 0;
        }
    }
    if (vis_style % VIS_N != 2u) {
        for (i = 0; i < VIS_SPARKS; ++i) vis_sparks[i].live = 0;
        return; /* note envelopes still update for the other styles */
    }
    for (i = 0; i < VIS_SPARKS; ++i) {
        vis_spark_t *p = &vis_sparks[i];
        vis_firework_t *f;
        int32_t spectral, bend;
        if (!p->live) continue;
        f = &vis_fw_groups[p->group];
        spectral = f->spectral;
        bend = ((int32_t)(f->model % 5u) - 2) * f->morph / 96;
        /* Harmonics/timbre change expansion; model and MORPH bend the burst;
           live LFO/envelope modulation adds movement instead of a fixed preset. */
        {
            /* Attack controls the launch envelope: slow ADSR attacks make the
               sparks gather speed gradually instead of exploding instantly. */
            int32_t launch = f->attack ? 8 + (int32_t)f->envelope * 247 / 255 : 255;
            int32_t preset_curve = (int32_t)(f->preset % 5u) - 2;
            int32_t dx = p->vx * launch / 255;
            int32_t dy = p->vy * launch / 255;
            p->x = (int16_t)(p->x + dx + dx * spectral / 1800 +
                             dy * bend / 24 + dx * f->modulation / 2400);
            p->y = (int16_t)(p->y + dy);
            /* Different presets/models get distinct lift, drift and spread. */
            p->vy = (int16_t)(p->vy + 2 - spectral / 160 + f->modulation / 96 +
                              ((int32_t)(f->model % 3u) - 1) + preset_curve);
        }
        if (f->held) p->life = p->age + 2u;
        if (++p->age >= p->life) p->live = 0;
    }}
/* Note strength follows the actual voice envelope while held, then the real
 * release tail. */
static int32_t vis_note_strength(const vis_firework_t *f)
{
    int32_t level = (int32_t)f->velocity * (76 + (int32_t)f->envelope * 180 / 255) / 127;
    if (f->released) {
        uint32_t remain = f->life > f->age ? f->life - f->age : 0u;
        uint32_t total = 16u + f->release / 6u;
        level = level * (int32_t)(remain > total ? total : remain) / (int32_t)total;
    }
    return clamp(level, 0, 255);
}

/* Notes influence the existing visualiser geometry rather than adding
 * independent markers. Pitch selects a frequency band; velocity and the live
 * voice envelope determine the amount of energy contributed. */
static int32_t vis_note_band_energy(uint8_t first, uint8_t last)
{
    uint32_t i;
    int32_t energy = 0;
    for (i = 0; i < VIS_FIREWORKS; ++i) {
        const vis_firework_t *f = &vis_fw_groups[i];
        int32_t strength;
        if (!f->live || f->note < first || f->note >= last) continue;
        strength = vis_note_strength(f);
        if (strength > energy) energy = strength;
    }
    return energy * 1000 / 255;
}

/* BATTERY : SPIDERBITE — an original low-resolution adaptation of the
 * trembling frequency web concept: ten radial strands and six polygonal
 * rings, with each strand driven by its own FFT band. No GPU feedback,
 * heap allocation or external assets; motion and colour stay audio-reactive. */
static void vis_spiderbite(void)
{
    static const uint16_t low_col[4] = {
        RGB(70, 115, 255), RGB(90, 155, 255), RGB(120, 185, 255), RGB(145, 205, 255)
    };
    static const uint16_t mid_col[4] = {
        RGB(65, 220, 205), RGB(90, 245, 175), RGB(155, 255, 145), RGB(195, 245, 125)
    };
    static const uint16_t high_col[4] = {
        RGB(255, 205, 115), RGB(255, 165, 120), RGB(255, 140, 180), RGB(220, 155, 255)
    };
    uint32_t spoke, seg, ring;
    uint32_t phase = vs.wph;
    int32_t overall = (int32_t)vs.lvl[4];
    int32_t bass = vis_band_energy(0u, 8u);
    int32_t low_mid = vis_band_energy(8u, 16u);
    int32_t high_mid = vis_band_energy(16u, 24u);
    int32_t treble = vis_band_energy(24u, 32u);
    int32_t bass_pulse = bass / 32;
    int32_t mid_tension = low_mid / 90;
    int32_t high_shimmer = treble / 110;

    /* Update the spider once per frame (the display is rendered in two halves).
       It appears only on a genuinely loud passage, then crawls briefly as the
       sound falls away. The crawl rate follows upper-mid / treble activity. */
    if (cv_oy == 0) {
        if (overall > 790)
            vs.spider_t = 90u;
        else if (vs.spider_t)
            vs.spider_t--;
        vs.spider_phase += 3u + (uint32_t)(high_mid / 90 + treble / 65);
    }

    cv_rect(0, 0, 240, 240, RGB(2, 4, 14));

    /* A true radial web: twelve taut spokes meet at a small central hub.
       Each spoke has its own frequency lane, so different notes light up
       different directions instead of making the whole web breathe together. */
    for (spoke = 0; spoke < 12u; ++spoke) {
        uint32_t a = spoke * 1024u / 12u;
        uint32_t band = spoke * 32u / 12u;
        int32_t level = vs.bar[band];
        int32_t length = 91 + level / 24 + bass_pulse / 3;
        int32_t px = 120, py = 120;
        for (seg = 1; seg <= 18u; ++seg) {
            int32_t r = length * (int32_t)seg / 18;
            int32_t ripple = (int32_t)(isin(phase * 2u + spoke * 61u + seg * 19u) *
                              (1 + mid_tension + level / 260) >> 15);
            int32_t x = 120 + (icos(a) * (r + ripple) >> 15);
            int32_t y = 120 + (isin(a) * (r + ripple) >> 15);
            uint16_t base = band < 8u ? low_col[(band / 2u) & 3u] :
                            band < 20u ? mid_col[(band / 3u) & 3u] :
                            high_col[(band / 3u) & 3u];
            uint16_t c = mix565(RGB(5, 9, 20), base, 46 + level * 174 / 1000);
            cv_line(px, py, x, y, c);
            if (seg == 18u && level > 95)
                cv_pset(x, y, mix565(c, C_WHITE, level / 7));
            px = x; py = y;
        }
    }

    /* Eight concentric capture spirals. Each ring is woven from twelve
       curved bays; the thread sags between spokes, as on a real orb web.
       Bass moves the inner rings, low mids pull the middle, and high
       frequencies make the outer silk shimmer and flash. */
    for (ring = 0; ring < 8u; ++ring) {
        uint32_t band0 = ring < 2u ? ring * 4u :
                         ring < 5u ? 8u + (ring - 2u) * 4u :
                         20u + (ring - 5u) * 4u;
        int32_t px = 0, py = 0;
        for (seg = 0; seg <= 72u; ++seg) {
            uint32_t sector = seg / 6u;
            uint32_t sub = seg % 6u;
            uint32_t band = band0 + (sector * 2u) % 4u;
            int32_t level = vs.bar[band];
            uint32_t a = seg * 1024u / 72u;
            int32_t radius = 15 + (int32_t)ring * 12;
            int32_t sag = (int32_t)(isin(sub * 85u + phase / 7u + sector * 23u) *
                          (2 + level / 190 + (ring >= 5u ? high_shimmer : mid_tension)) >> 15);
            int32_t pulse = ring < 2u ? bass_pulse / (ring + 2u) :
                            ring < 5u ? mid_tension : high_shimmer;
            int32_t wobble = (int32_t)(isin(phase / (2u + ring) + sector * 47u + ring * 31u) *
                             (1 + pulse) >> 15);
            int32_t r = radius + sag + wobble + level * (ring < 2u ? 2 : 1) / 260;
            int32_t x = 120 + (icos(a) * r >> 15);
            int32_t y = 120 + (isin(a) * r >> 15);
            uint16_t base = ring < 2u ? low_col[(band / 2u) & 3u] :
                            ring < 5u ? mid_col[(band / 2u) & 3u] :
                            high_col[(band / 2u) & 3u];
            uint16_t c = mix565(RGB(5, 9, 20), base, 58 + level * 166 / 1000);
            if (seg) {
                cv_line(px, py, x, y, c);
                if (sub == 0u && level > 125)
                    cv_pset(x, y, mix565(c, C_WHITE, 90 + level / 8));
            }
            px = x; py = y;
        }
    }

    /* Fine bridge threads between adjacent capture spirals make the woven
       structure read as silk, not a stack of independent polygons. */
    for (ring = 0; ring < 7u; ++ring) {
        uint32_t band = ring < 2u ? 3u + ring * 2u :
                        ring < 5u ? 11u + (ring - 2u) * 2u : 23u + (ring - 5u) * 2u;
        int32_t level = vs.bar[band];
        uint16_t c = mix565(RGB(4, 8, 18), ring < 2u ? low_col[1] :
                            ring < 5u ? mid_col[1] : high_col[1], 24 + level / 7);
        for (spoke = 0; spoke < 12u; ++spoke) {
            uint32_t a = spoke * 1024u / 12u;
            int32_t r0 = 15 + (int32_t)ring * 12;
            int32_t r1 = r0 + 12;
            int32_t x0 = 120 + (icos(a) * r0 >> 15);
            int32_t y0 = 120 + (isin(a) * r0 >> 15);
            int32_t x1 = 120 + (icos(a + 1024u / 24u) * (r0 + 6) >> 15);
            int32_t y1 = 120 + (isin(a + 1024u / 24u) * (r0 + 6) >> 15);
            int32_t x2 = 120 + (icos(a) * r1 >> 15);
            int32_t y2 = 120 + (isin(a) * r1 >> 15);
            cv_line(x0, y0, x1, y1, c);
            cv_line(x1, y1, x2, y2, c);
        }
    }

    /* The central attachment point pulses with bass; a separate outer halo
       responds to the treble so the frequency ranges remain visually distinct. */
    {
        int32_t glow = clamp(28 + bass / 5, 28, 220);
        int32_t halo = clamp(18 + treble / 4, 18, 190);
        vis_circle(120, 120, 4 + bass / 210, mix565(RGB(7, 13, 28), low_col[1], glow));
        vis_ellipse(120, 120, 2 + bass / 300, 2 + bass / 300,
                    mix565(RGB(8, 14, 28), C_WHITE, glow / 2));
        vis_circle(120, 120, 8 + high_mid / 90, mix565(RGB(4, 8, 18), high_col[2], halo / 2));
    }

    /* A small, recognisable eight-legged spider appears only after a loud
       hit. Its position crawls around the web; its legs are drawn separately
       so it reads as an animal silhouette rather than another bright node. */
    if (vs.spider_t) {
        uint32_t a = vs.spider_phase / 2u;
        int32_t radius = 48 + (int32_t)((vs.spider_phase / 29u) % 25u);
        int32_t sx = 120 + (icos(a) * radius >> 15);
        int32_t sy = 120 + (isin(a) * radius >> 15);
        int32_t dx = icos(a + 256u);
        int32_t dy = isin(a + 256u);
        int32_t tx = -dy, ty = dx;
        int32_t leg = 7 + (int32_t)(vs.spider_t > 60u ? 2u : vs.spider_t / 30u);
        uint16_t body = mix565(RGB(25, 12, 35), C_WHITE, vs.spider_t * 2);
        uint16_t eye = mix565(RGB(80, 30, 70), RGB(255, 225, 185), vs.spider_t * 2);
        int32_t side;
        /* Four evenly spaced pairs fan out from the thorax on both sides.
           Each pair gets its own longitudinal sweep, so all eight legs stay
           visibly separated even at the small 240-pixel display size. */
        for (side = -1; side <= 1; side += 2) {
            int32_t k;
            for (k = 0; k < 4; ++k) {
                static const int8_t root_along[4] = {-3, -1, 1, 3};
                static const int8_t elbow_sweep[4] = {-5, -2, 2, 5};
                static const int8_t foot_sweep[4] = {-9, -4, 4, 9};
                int32_t along = root_along[k];
                int32_t lx = sx + (dx * along >> 15);
                int32_t ly = sy + (dy * along >> 15);
                int32_t elbow_x = lx + (tx * side * (leg + 3 + k) >> 15) +
                                  (dx * elbow_sweep[k] >> 15);
                int32_t elbow_y = ly + (ty * side * (leg + 3 + k) >> 15) +
                                  (dy * elbow_sweep[k] >> 15);
                int32_t foot_x = lx + (tx * side * (leg + 10 + k) >> 15) +
                                 (dx * foot_sweep[k] >> 15);
                int32_t foot_y = ly + (ty * side * (leg + 10 + k) >> 15) +
                                 (dy * foot_sweep[k] >> 15);
                cv_line(lx, ly, elbow_x, elbow_y, body);
                cv_line(elbow_x, elbow_y, foot_x, foot_y, body);
            }
        }
        /* Distinct abdomen behind the thorax and a small head in front.
           The legs attach around sx (the thorax), not either body end. */
        cv_line(sx - (dx * 4 >> 15), sy - (dy * 4 >> 15),
                sx + (dx * 5 >> 15), sy + (dy * 5 >> 15), body);
        vis_ellipse(sx + (dx * 5 >> 15), sy + (dy * 5 >> 15), 4, 3, body);
        vis_ellipse(sx, sy, 3, 3, body);
        vis_ellipse(sx - (dx * 4 >> 15), sy - (dy * 4 >> 15), 2, 2, eye);
        cv_pset(sx - (dx * 4 >> 15), sy - (dy * 4 >> 15), C_WHITE);
    }
}

/* ALCHEMY : MIX — two procedural scenes composed in the FM-1's native
 * 240 x 240 renderer. The scene pair and blend treatment change every four
 * bars. This is an original, fixed-point design inspired by layered desktop
 * music visualisers; it uses no GPU, heap allocation or external assets. */
static uint16_t alchemy_colour(uint32_t index, int32_t gain, uint32_t mode)
{
    static const uint16_t palette[8] = {
        RGB(255, 70, 112), RGB(255, 160, 72), RGB(255, 224, 112), RGB(96, 255, 190),
        RGB(64, 210, 255), RGB(100, 132, 255), RGB(190, 112, 255), RGB(255, 112, 220)
    };
    uint16_t c = palette[index & 7u];
    if (mode == 1u)
        c = mix565(c, C_WHITE, 54);
    else if (mode == 2u)
        c = mix565(c, palette[(index + 3u) & 7u], 88);
    /* Keep silence subdued, but let active notes push the palette toward
       luminous pastel highlights instead of merely increasing object count. */
    {
        int32_t level = clamp(gain, 0, 256);
        int32_t highlight = clamp((level - 72) * 72 / 184, 0, 72);
        uint16_t out = mix565(RGB(2, 4, 14), c, level);
        return mix565(out, C_WHITE, highlight);
    }
}

static void vis_alchemy_scene(uint32_t scene, uint32_t phase, int32_t gain,
                              uint32_t mode, int32_t bass, int32_t mids, int32_t treble)
{
    uint32_t i, j;
    int32_t activity = vs.alchemy_motion;
    uint32_t ribbons = 1u + (uint32_t)activity * 6u / 1000u;
    uint32_t beads = 2u + (uint32_t)activity * 20u / 1000u;
    uint32_t rings = 2u + (uint32_t)activity * 7u / 1000u;
    uint32_t spokes = 4u + (uint32_t)activity * 28u / 1000u;
    uint32_t orbiters = 1u + (uint32_t)activity * 11u / 1000u;
    uint32_t verticals = 4u + (uint32_t)activity * 13u / 1000u;
    uint32_t horizontals = 3u + (uint32_t)activity * 9u / 1000u;
    uint32_t diamonds = 2u + (uint32_t)activity * 8u / 1000u;
    uint32_t fans = 4u + (uint32_t)activity * 26u / 1000u;
    uint32_t waves = 2u + (uint32_t)activity * 11u / 1000u;
    if (gain < 5) return;
    if (scene == 0u) {                         /* liquid ribbons: sparse at rest, layered silk as sound grows */
        for (i = 0; i < ribbons; ++i) {
            int32_t px = 0, py = 0;
            for (j = 0; j <= 60u; ++j) {
                int32_t x = (int32_t)j * 4;
                uint32_t a = phase * (1u + i) + j * (9u + i * 3u);
                int32_t amp = 8 + mids / 78 + (int32_t)i * 2;
                int32_t y = 120 + ((int32_t)i * 2 - (int32_t)(ribbons - 1u)) * 12
                    + (int32_t)(isin(a) * amp >> 15)
                    + (int32_t)(icos(a * 2u) * (5 + treble / 145) >> 15)
                    + (int32_t)(isin(a * 3u + phase / 3u) * (2 + treble / 220) >> 15);
                if (j) {
                    cv_line(px, py + 2, x, y + 2, alchemy_colour(i + 1u, gain * 2 / 3, mode));
                    cv_line(px, py, x, y, alchemy_colour(i + 1u, gain, mode));
                    cv_line(px, py - 2, x, y - 2, alchemy_colour(i + 5u, gain / 2, (mode + 1u) % 3u));
                }
                if ((j % 5u) == 0u)
                    cv_pset(x, y - 3 - (int32_t)(icos(a * 2u) * 3 >> 15),
                            alchemy_colour(i + 4u, gain * 3 / 4, mode));
                px = x; py = y;
            }
        }
        /* Floating beads and short connecting glints give the ribbons depth. */
        for (i = 0; i < beads; ++i) {
            uint32_t a = phase * 2u + i * 47u;
            int32_t x = (int32_t)((i * 37u + (phase >> 3)) % 232u) + 4;
            int32_t y = 120 + ((int32_t)(i % ribbons) * 2 - (int32_t)(ribbons - 1u)) * 12
                + (int32_t)(isin(a) * (5 + bass / 180) >> 15);
            cv_line(x - 2, y, x + 2, y, alchemy_colour(i + 2u, gain * 2 / 3, mode));
            cv_pset(x, y, C_WHITE);
        }
    } else if (scene == 1u) {                  /* orbital mandala: nested rings, petals, spokes and orbiting nodes */
        for (i = 0; i < rings; ++i) {
            int32_t px = 120, py = 120;
            int32_t radius = 12 + (int32_t)i * 10 + bass / 105;
            for (j = 0; j <= 72u; ++j) {
                uint32_t a = phase * (1u + (i & 1u)) + j * 1024u / 72u + i * 29u;
                int32_t r = radius + (int32_t)(isin(a * (2u + (i % 3u))) * (3 + mids / 190) >> 15)
                    + (int32_t)(icos(a * 5u + phase) * (2 + treble / 260) >> 15);
                int32_t x = 120 + (icos(a) * r >> 15);
                int32_t y = 120 + (isin(a) * r >> 15);
                if (j) cv_line(px, py, x, y, alchemy_colour(i + 2u, gain, mode));
                if ((j % 6u) == 0u)
                    cv_pset(x, y, alchemy_colour(i + 5u, gain, (mode + 1u) % 3u));
                px = x; py = y;
            }
        }
        for (i = 0; i < spokes; ++i) {
            uint32_t a = phase + i * 1024u / spokes;
            int32_t r0 = 22 + bass / 80, r1 = 105 + mids / 35;
            int32_t x0 = 120 + (icos(a) * r0 >> 15), y0 = 120 + (isin(a) * r0 >> 15);
            int32_t x1 = 120 + (icos(a + (uint32_t)(treble / 8)) * r1 >> 15);
            int32_t y1 = 120 + (isin(a + (uint32_t)(treble / 8)) * r1 >> 15);
            cv_line(x0, y0, x1, y1, alchemy_colour(i, gain / 2, mode));
            cv_pset(x1, y1, alchemy_colour(i + 3u, gain, mode));
        }
        for (i = 0; i < orbiters; ++i) {
            uint32_t a = phase * (i + 2u) + i * 173u;
            int32_t r = 36 + (int32_t)i * 19 + mids / 80;
            int32_t x = 120 + (icos(a) * r >> 15), y = 120 + (isin(a) * r >> 15);
            vis_circle(x, y, 3 + (int32_t)(i & 1u), alchemy_colour(i + 4u, gain, mode));
            cv_pset(x, y, C_WHITE);
        }
    } else if (scene == 2u) {                  /* perspective lattice: woven diagonals, cross-braces and nodes */
        for (i = 0; i < verticals; ++i) {
            int32_t x0 = (int32_t)i * 239 / (int32_t)(verticals - 1u);
            int32_t px = x0, py = 27;
            for (j = 1; j <= 11u; ++j) {
                int32_t y = 27 + (int32_t)j * 19;
                int32_t x = 120 + (x0 - 120) * (int32_t)(j + 3u) / 9
                    + (int32_t)(isin(phase + i * 31u + j * 17u) * (4 + bass / 155) >> 15);
                if (j) {
                    cv_line(px, py, x, y, alchemy_colour(i + j, gain, mode));
                    if ((i & 1u) == 0u)
                        cv_line(px + 1, py, x + 1, y, alchemy_colour(i + j + 3u, gain / 3, (mode + 1u) % 3u));
                }
                if ((j & 1u) == 0u && (i & 1u) == 0u)
                    cv_pset(x, y, C_WHITE);
                px = x; py = y;
            }
        }
        for (j = 0; j < horizontals; ++j) {
            int32_t y = 31 + (int32_t)j * 178 / (int32_t)(horizontals - 1u);
            cv_line(0, y, 239, y, alchemy_colour(j + 4u, gain * 3 / 4, mode));
            if (j + 1u < horizontals) {
                int32_t next_y = 31 + (int32_t)(j + 1u) * 178 / (int32_t)(horizontals - 1u);
                cv_line(0, y + (next_y - y) / 2, 239, next_y, alchemy_colour(j + 1u, gain / 3, (mode + 2u) % 3u));
            }
        }
        /* Perspective diamonds sit over the mesh as a second, finer structure. */
        for (i = 0; i < diamonds; ++i) {
            int32_t x = 12 + (int32_t)i * 216 / (int32_t)(diamonds - 1u);
            int32_t y = 55 + (int32_t)(isin(phase + i * 83u) * (12 + treble / 55) >> 15);
            cv_line(x - 5, y, x, y - 5, alchemy_colour(i, gain, mode));
            cv_line(x, y - 5, x + 5, y, alchemy_colour(i + 2u, gain, mode));
            cv_line(x + 5, y, x, y + 5, alchemy_colour(i + 4u, gain, mode));
            cv_line(x, y + 5, x - 5, y, alchemy_colour(i + 6u, gain, mode));
            cv_pset(x, y, C_WHITE);
        }
    } else {                                   /* crossing wave fans: interference curves and luminous intersections */
        for (i = 0; i < fans; ++i) {
            uint32_t a = phase + i * 1024u / fans;
            int32_t x0 = 120 + (icos(a) * 116 >> 15);
            int32_t y0 = 120 + (isin(a) * 108 >> 15);
            int32_t x1 = 120 - (icos(a + 170u) * (66 + treble / 22) >> 15);
            int32_t y1 = 120 - (isin(a + 170u) * (66 + mids / 22) >> 15);
            int32_t mx = (x0 + x1) / 2, my = (y0 + y1) / 2;
            cv_line(x0, y0, x1, y1, alchemy_colour(i, gain, mode));
            cv_line(120 - (x0 - 120) / 2, 120 - (y0 - 120) / 2,
                    x1, y1, alchemy_colour(i + 4u, gain * 2 / 3, mode));
            cv_pset(mx, my, alchemy_colour(i + 2u, gain, (mode + 1u) % 3u));
        }
        for (i = 0; i < waves; ++i) {
            int32_t px = 0, py = 0;
            for (j = 0; j <= 32u; ++j) {
                int32_t x = (int32_t)j * 7 + 8;
                uint32_t a = phase + i * 71u + j * 23u;
                int32_t y = 120 + (int32_t)(isin(a * (1u + (i & 3u))) * (18 + mids / 38) >> 15)
                    + (int32_t)(icos(a * 3u) * (7 + treble / 45) >> 15);
                if (j) cv_line(px, py, x, y, alchemy_colour(i + 5u, gain / 2, (mode + 2u) % 3u));
                if ((j % 8u) == 0u) cv_pset(x, y, C_WHITE);
                px = x; py = y;
            }
        }
        for (i = 0; i < orbiters; ++i) {
            uint32_t a = phase * 2u + i * 83u;
            int32_t x = 120 + (icos(a) * (35 + treble / 12) >> 15);
            int32_t y = 120 + (isin(a * 2u) * (35 + mids / 12) >> 15);
            vis_circle(x, y, 2, alchemy_colour(i + 1u, gain, mode));
            cv_pset(x, y, C_WHITE);
        }
    }
}
static void vis_alchemy(void)
{
    uint32_t i, beat, cycle, in_cycle;
    int32_t bass = vis_band_energy(0u, 8u);
    int32_t mids = vis_band_energy(8u, 21u);
    int32_t treble = vis_band_energy(21u, 32u);
    int32_t note_bass = vis_note_band_energy(24u, 48u);
    int32_t note_mids = vis_note_band_energy(48u, 67u);
    int32_t note_treble = vis_note_band_energy(67u, 128u);
    int32_t energy = note_bass;
    int32_t motion, fade;
    uint32_t phase, current, previous, layer, blend;
    if (note_mids > energy) energy = note_mids;
    if (note_treble > energy) energy = note_treble;
    if (energy > 20) {
        if (note_bass > bass) bass = note_bass;
        if (note_mids > mids) mids = note_mids;
        if (note_treble > treble) treble = note_treble;
    } else {
        bass = mids = treble = energy = 0;
    }
    if (cv_oy == 0) {
        motion = vs.alchemy_motion;
        if (energy > motion) {
            int32_t step = (energy - motion) / 8;
            motion += step > 0 ? step : 1;
        } else if (energy < motion) {
            int32_t step = (motion - energy) / 18;
            motion -= step > 0 ? step : 1;
        }
        vs.alchemy_motion = (int16_t)clamp(motion, 0, 1000);
        /* Keep a barely moving idle scene; audio progressively accelerates it. */
        vs.alchemy_phase += 1u + (uint32_t)(vs.alchemy_motion * 3 / 100);
        if (vs.alchemy_motion > 20 && song.playing)
            vs.alchemy_beat = vis_beat_q8();
    }
    beat = vs.alchemy_beat;
    cycle = beat / 4096u;
    in_cycle = beat % 4096u;
    phase = vs.alchemy_phase;
    bass = bass * vs.alchemy_motion / 1000;
    mids = mids * vs.alchemy_motion / 1000;
    treble = treble * vs.alchemy_motion / 1000;
    cv_rect(0, 0, 240, 240, RGB(3, 5, 18));
    for (i = 0; i < 20u; ++i)
        cv_rect(0, (int32_t)i * 12, 240, 12,
                mix565(RGB(3, 5, 18), RGB(22, 9, 42), (int32_t)i * 170 / 19));
    for (i = 0; i < 240u; i += 4u)
        cv_line(0, (int32_t)i, 239, (int32_t)i, RGB(10, 16, 35));

    current = cycle & 3u;
    previous = (current + 3u) & 3u;
    layer = (cycle * 3u + 1u) & 3u;
    blend = cycle % 3u;                       /* normal, luminous, colour-shift */
    fade = (int32_t)(in_cycle < 1024u ? in_cycle * 256u / 1024u : 256u);
    /* The previous and incoming scene overlap for one bar; the second scene
       remains present throughout, so this is always a genuine two-layer mix. */
    {
        /* Density, brightness and motion all ease in with the note envelope. */
        int32_t presence = 20 + vs.alchemy_motion * 236 / 1000;
        vis_alchemy_scene(previous, phase, (256 - fade) * presence / 256, blend, bass, mids, treble);
        vis_alchemy_scene(current, phase + 37u, fade * presence / 256, blend, bass, mids, treble);
        vis_alchemy_scene(layer, phase + 113u, 118 * presence / 256, (blend + 1u) % 3u,
                          bass * 3 / 4, mids, treble * 4 / 5);
    }
    cv_rect(0, 0, 240, 16, RGB(5, 8, 24));
    cv_text(7, 2, &FONT_S, "ALCHEMY  /  MIX", C_WHITE);
    cv_text(202, 2, &FONT_S, "FM-1", RGB(112, 202, 232));
}
static void vis_fireworks(void)
{
    static const uint16_t col[12][3] = {
        {RGB(255,72,42),RGB(255,160,54),RGB(255,232,126)},
        {RGB(255,70,112),RGB(255,130,174),RGB(255,210,220)},
        {RGB(255,130,40),RGB(255,180,70),RGB(255,238,160)},
        {RGB(255,70,210),RGB(255,140,230),RGB(255,220,250)},
        {RGB(180,90,255),RGB(205,160,255),RGB(238,220,255)},
        {RGB(110,100,255),RGB(155,170,255),RGB(220,228,255)},
        {RGB(48,170,255),RGB(105,205,255),RGB(210,238,255)},
        {RGB(48,220,210),RGB(120,245,230),RGB(220,255,250)},
        {RGB(80,220,140),RGB(150,255,180),RGB(230,255,230)},
        {RGB(190,240,60),RGB(225,255,130),RGB(255,255,220)},
        {RGB(255,190,50),RGB(255,220,120),RGB(255,250,210)},
        {RGB(255,110,50),RGB(255,180,100),RGB(255,235,200)}
    };
    static const uint8_t bx[13] = {0, 15, 34, 53, 72, 91, 111, 132, 151, 171, 191, 211, 229};
    static const uint8_t bw[13] = {17, 15, 18, 14, 18, 17, 20, 17, 18, 18, 17, 18, 11};
    static const uint8_t bh[13] = {45, 29, 37, 58, 33, 47, 27, 39, 60, 34, 48, 31, 54};
    uint32_t i, j, beat = vis_beat_q8();
    cv_rect(0, 0, 240, 240, RGB(8, 17, 43));
    for (i = 0; i < 42u; ++i) {
        int32_t x = (int32_t)((i * 67u + 19u) % 237u) + 1, y = (int32_t)((i * 43u + 11u) % 145u) + 3;
        if (((i * 13u + beat / 24u) & 7u) < 5u) { uint16_t sc = i % 5u == 0u ? RGB(255, 220, 170) : RGB(150, 202, 245); cv_pset(x, y, sc); if (i % 9u == 0u) cv_line(x - 2, y, x + 2, y, sc); }
    }
    for (i = 0; i < VIS_FIREWORKS; ++i) if (vis_fw_groups[i].live) {
        vis_firework_t *f = &vis_fw_groups[i];
        uint32_t palette = (f->note % 12u + f->model + f->preset + f->spectral / 48u) % 12u;
        uint16_t halo = col[palette][f->age < 10u ? 2u : f->age < 26u ? 1u : 0u];
        /* A brief hot ignition flash, then the individual sparks define the burst.
           No expanding circles: the firework is made from its flying stars. */
        if (f->age < 3u) {
            int32_t flash = 2 + (int32_t)(2u - f->age);
            cv_line(f->x - flash, f->y, f->x + flash, f->y, C_WHITE);
            cv_line(f->x, f->y - flash, f->x, f->y + flash, C_WHITE);
            cv_line(f->x - flash, f->y - flash, f->x + flash, f->y + flash, halo);
            cv_line(f->x - flash, f->y + flash, f->x + flash, f->y - flash, halo);
            cv_pset(f->x, f->y, C_WHITE);
        }
    }
    for (i = 0; i < VIS_SPARKS; ++i) if (vis_sparks[i].live) {
        vis_spark_t *p = &vis_sparks[i];
        vis_firework_t *f = &vis_fw_groups[p->group];
        uint32_t palette = (p->colour + f->model + f->preset + f->spectral / 48u) % 12u;
        uint32_t shade = (p->age / (6u + f->velocity / 32u)) % 3u;
        uint32_t remaining = p->life > p->age ? p->life - p->age : 0u;
        int32_t fade = f->held || remaining >= 8u ? 256 : (int32_t)(remaining * 32u);
        uint16_t c = col[palette][shade];
        uint16_t trail = mix565(RGB(0, 0, 0), col[palette][0], fade);
        uint16_t head = mix565(RGB(0, 0, 0), p->age < 5u ? C_WHITE : col[palette][2], fade);
        int32_t x = p->x / 16, y = p->y / 16;
        /* Shorter independent lifetimes and a complete head/body/tail fade
           stop the post-explosion drift from lingering on screen. */
        c = mix565(RGB(0, 0, 0), c, fade);
        int32_t mx = x - p->vx / 7, my = y - p->vy / 7;
        int32_t tx = x - p->vx / 3, ty = y - p->vy / 3;
        /* Bright moving head, luminous body and a dimmer tapered tail.
           All twelve trails belong to this note's single radial firework. */
        cv_line(tx, ty, mx, my, trail);
        cv_line(mx, my, x, y, c);
        if (p->age < 5u || (p->age & 2u) == 0u) cv_pset(x, y, head);
    }
    for (i = 0; i < 13u; ++i) {
        int32_t x = bx[i], y = 224 - bh[i], w = bw[i];
        cv_rect(x, y, w, bh[i], i & 1u ? RGB(16, 25, 52) : RGB(12, 21, 46));
        cv_rect(x + 2, y - 3, w - 4, 3, RGB(18, 29, 57));
        for (j = 0; j < 4u; ++j) {
            int32_t wy = y + 7 + (int32_t)j * 9;
            if (wy < 219) {
                cv_rect(x + 3 + (int32_t)(j & 1u) * 2, wy, 3, 4, ((i + j + beat / 180u) & 3u) ? RGB(255, 205, 91) : RGB(126, 151, 187));
                if (w > 13) cv_rect(x + w - 6, wy, 3, 4, RGB(255, 190, 76));
            }
        }
    }
    cv_rect(0, 224, 240, 5, RGB(10, 17, 37));
    for (i = 0; i < 240u; i += 8u) { int32_t h = 3 + (int32_t)((i * 7u + 11u) % 7u); cv_rect((int32_t)i, 229, 7, h, RGB(9, 15, 31)); cv_pset((int32_t)i + 2, 231, RGB(255, 155, 82)); }
    cv_rect(0, 238, 240, 2, RGB(5, 10, 23));
}

/* BARS: a perspective spectrum wall with falling peak caps and scrolling history. */
static uint16_t vis_bar_colour(uint32_t band, uint32_t depth)
{
    static const uint16_t C[6] = {
        RGB(28, 80, 255), RGB(0, 190, 255), RGB(0, 235, 180),
        RGB(130, 245, 70), RGB(255, 205, 40), RGB(255, 90, 45)
    };
    uint16_t c = C[band * 6u / 32u];
    return mix565(C_BLACK, c, (int32_t)(depth ? 70u + (24u - depth) * 7u : 256u));
}
static void vis_bars3d(void)
{
    uint32_t z, k;
    cv_rect(0, 0, 240, 240, RGB(2, 4, 18));
    /* Receding floor grid. */
    for (z = 0; z < 8u; z++) {
        int32_t y = 70 + (int32_t)z * (int32_t)z * 2;
        cv_line(0, y, 239, y, RGB(9, 19, 43));
    }
    for (k = 0; k <= 32u; k++) {
        int32_t x = 120 + ((int32_t)k - 16) * 7;
        cv_line(120, 62, x, 232, RGB(8, 17, 39));
    }
    /* Older spectral frames shrink and dim as they travel towards the horizon. */
    for (z = 23u; z > 0u; z--) {
        int32_t base = 218 - (int32_t)z * 6;
        int32_t step = 6 + (int32_t)(23u - z) / 5;
        for (k = 0; k < 32u; k++) {
            int32_t h = (int32_t)vis_bars_hist[z][k] * (24 - (int32_t)z) / 255 / 2;
            int32_t x = 120 + ((int32_t)k - 16) * step;
            int32_t w = step > 3 ? step - 2 : 2;
            uint16_t c = vis_bar_colour(k, z);
            if (h > 0) {
                cv_rect(x, base - h, w, h, c);
                cv_line(x, base - h, x + w, base - h, mix565(c, C_WHITE, 72));
            }
        }
    }
    /* Live bars in the foreground, with shaded sides and smoothly falling white caps. */
    for (k = 0; k < 32u; k++) {
        int32_t x = 8 + (int32_t)k * 7;
        int32_t h = vs.bar[k] * 142 / 1000;
        int32_t cap = vs.cap[k] * 142 / 1000;
        uint16_t c = vis_bar_colour(k, 0);
        if (h > 0) {
            cv_rect(x, 218 - h, 5, h, c);
            cv_line(x, 218 - h, x + 4, 218 - h, C_WHITE);
            cv_line(x + 5, 218 - h + 2, x + 5, 217, mix565(c, C_BLACK, 110));
        }
        if (cap > h) {
            cv_rect(x, 218 - cap - 1, 5, 2, C_WHITE);
            cv_rect(x + 1, 218 - cap + 1, 3, 1, RGB(100, 210, 255));
        }
    }
    cv_line(0, 72, 239, 72, RGB(20, 65, 110));
    cv_line(0, 219, 239, 219, RGB(24, 64, 100));
}


/* HORATIO: the actual generated boot-splash image is the background.
 * Bass moves the reflected water, mids light the three masts and sail yards,
 * treble wakes the stars, and note envelopes/LFO/timbre animate local glints. */
static void vis_horatio(void)
{
    static const uint8_t stars[14][2] = {
        {12,13},{31,29},{51,9},{198,18},{222,38},{17,68},{215,78},
        {37,91},{194,96},{229,12},{83,18},{165,28},{8,104},{232,106}
    };
    static const uint8_t mast_x[3] = {78,118,158};
    static const uint8_t mast_top[3] = {21,5,17};
    static const uint8_t yard_y[4] = {49,70,91,112};
    static const uint16_t tone[4] = {
        RGB(34,224,255), RGB(255,86,202), RGB(255,188,72), RGB(238,245,255)
    };
    uint32_t i, k, beat = vis_beat_q8();
    int32_t bass = vis_band_energy(0u, 7u);
    int32_t low_mid = vis_band_energy(7u, 14u);
    int32_t high_mid = vis_band_energy(14u, 23u);
    int32_t treble = vis_band_energy(23u, 32u);
    int32_t sc = vs.scale > 1600 ? vs.scale : 1600;
    int32_t prev_y = 151;

    /* Low frequencies drive the water reflection. The source waveform bends
       the surface while the LFO phase gives it a slow, continuously moving ripple. */
    for (i = 2u; i < 240u; i += 2u) {
        int32_t sample = vis_l[(i * 2u) & (VIS_FFT - 1u)];
        int32_t wave = sample * (2 + bass / 180) / sc;
        int32_t lfo = (isin(vs.wph * 2u + i * 9u) * (1 + low_mid / 280) >> 15);
        int32_t y = clamp(151 + wave + lfo, 146, 156);
        int32_t amount = clamp(22 + bass / 5 + (wave < 0 ? -wave : wave) * 12, 0, 230);
        uint16_t c = mix565(RGB(5,18,48), RGB(28,224,245), amount);
        cv_line((int32_t)i - 2, prev_y, (int32_t)i, y, c);
        if ((i & 7u) == 0u)
            cv_pset((int32_t)i, y - 1, mix565(c, C_WHITE, amount / 2));
        prev_y = y;
    }

    /* Mids illuminate the real mast and yard positions in the splash artwork.
       Each mast has its own lane; track activity and note triggers add emphasis. */
    for (i = 0; i < 3u; ++i) {
        int32_t lane = i == 0u ? low_mid : i == 1u ? high_mid : (low_mid + high_mid) / 2;
        int32_t level = clamp(18 + lane / 5 + vs.lvl[i] / 5 + (int32_t)vs.flash[i] * 18, 0, 230);
        uint16_t c = mix565(RGB(17,25,54), tone[i], level);
        cv_line(mast_x[i], mast_top[i], mast_x[i], 128, c);
        for (k = 0; k < 4u; ++k) {
            int32_t y = yard_y[k] + (int32_t)((isin(vs.wph * (2u + i) + k * 97u) * (1 + lane / 350)) >> 15);
            int32_t left = mast_x[i] - (i == 1u ? 28 : 20) + (int32_t)k * 2;
            int32_t right = mast_x[i] + (i == 1u ? 34 : 24) + (int32_t)k * 3;
            cv_line(left, y, right, y + 1, mix565(c, C_WHITE, level / 3));
        }
        if (vs.flash[i])
            vis_ellipse(mast_x[i], mast_top[i] + 3, 2 + vs.flash[i] / 4, 2 + vs.flash[i] / 4, C_WHITE);
    }

    /* Treble and upper harmonics make the original star field scintillate. */
    for (i = 0; i < 14u; ++i) {
        int32_t x = stars[i][0], y = stars[i][1];
        uint32_t phase = beat / 8u + i * 13u + vs.wph / 5u;
        int32_t level = clamp(12 + treble / 4 + high_mid / 9, 0, 220);
        if (((phase + (i * 7u)) & 15u) < (uint32_t)(2 + level / 32)) {
            uint16_t c = mix565(RGB(30,45,80), tone[(i + treble / 180u) & 3u], level);
            cv_pset(x, y, c);
            cv_line(x - 2, y, x + 2, y, mix565(c, C_WHITE, level / 2));
            if (treble > 250)
                cv_line(x, y - 2, x, y + 2, c);
        }
    }

    /* Each note is a local event in the ship scene, not a generic global flash.
       Pitch selects its position, envelope its size/fade, LFO its drift and
       the captured Plaits timbre its colour. */
    for (i = 0; i < VIS_FIREWORKS; ++i) {
        const vis_firework_t *f = &vis_fw_groups[i];
        if (f->live) {
            int32_t strength = vis_note_strength(f);
            int32_t drift = (int32_t)((isin(vs.wph * 3u + f->age * 23u) * f->modulation) >> 15);
            int32_t x = clamp((int32_t)f->x + drift / 18, 4, 235);
            int32_t y = clamp((int32_t)f->y + drift / 24, 18, 150);
            int32_t radius = 2 + f->envelope / 58u;
            uint32_t colour = ((uint32_t)f->spectral + f->model * 19u) >> 6;
            uint16_t c = mix565(RGB(12,20,48), tone[colour & 3u], clamp(strength, 0, 255));
            if (strength > 8) {
                vis_circle(x, y, radius, c);
                if (f->age < 4u) {
                    cv_line(x - radius - 2, y, x + radius + 2, y, C_WHITE);
                    cv_line(x, y - radius - 2, x, y + radius + 2, c);
                }
                cv_pset(x, y, mix565(c, C_WHITE, f->envelope));
            }
        }
    }

    /* A low-frequency hull reflection and a small master pulse tie the scene
       together without covering the ship or its HORATIO wordmark. */
    if (bass > 30) {
        int32_t glow = clamp(18 + bass / 5, 18, 180);
        cv_line(42, 151, 198, 151, mix565(RGB(4,18,45), RGB(22,190,235), glow));
    }
    if (vs.lvl[4] > 40) {
        int32_t glow = clamp(vs.lvl[4] / 8, 8, 110);
        vis_ellipse(120, 184, 12 + glow / 18, 1, mix565(RGB(8,20,48), tone[0], glow));
    }
}

/* the visualiser, every other frame: the update, then both bands */
static void vis_draw(void)
{
    uint32_t pass;
    if (!vis_shown_last || ui.force) {
        vis_shown_last = 1;
        lcd_fill(0, 0, 240, 240, C_BLACK);
    } else if (ui.frame & 1u) {
        return;
    }
    vis_update();                                  /* one FFT per frame feeds all three visualisers */
    vis_fireworks_update(); /* shared per-note envelope/modulation state; sparks only in FIREWORKS */
    for (pass = 0; pass < 2u; pass++) {
        cv_begin(240, 120, C_BLACK);
        cv_oy = -(int32_t)(pass * 120u);
        switch (vis_style % VIS_N) {
        case 0: vis_spiderbite(); break;
        case 1: vis_alchemy(); break;
        case 2: vis_fireworks(); break;
        case 3: vis_bars3d(); break;
        case 4: splash_visualizer_art(pass * 120u); vis_horatio(); break;
        default: vis_spiderbite(); break;
        }
        if (!pass && (vis_name_t || ui.msg_t) && vis_style % VIS_N != 4u) {    /* the style's name a second (or a message) */
            char n[8];
            const char *s = ui.msg_t ? ui.msg : VIS_NAME[vis_style % VIS_N];
            cv_rect(0, 0, 240, 20, C_BLACK);
            cv_text(120 - text_w(&FONT_S, s) / 2, 2, &FONT_S, s, C_WHITE);
            if (!ui.msg_t) {
                fmt_int(n, (int32_t)(vis_style % VIS_N) + 1);
                str_cpy(n + str_len(n), "/5", 3);
                cv_text(4, 2, &FONT_S, n, C_DIM);
            }
        }
        cv_oy = 0;
        cv_blit(0, pass * 120u);
    }
    if (vis_name_t)
        vis_name_t--;
}
/* SELECT on the visualiser: the next / previous style (round) */
static void vis_select(int32_t s)
{
    vis_style = (uint8_t)((vis_style + (s > 0 ? 1u : VIS_N - 1u)) % VIS_N);
    vis_name_t = 30;
    ui.force = 1;
    settings_later = 1;                                 /* kept with the settings, once stopped */
}