/* SPDX-License-Identifier: GPL-3.0-only */
/* SLOOP boot splash: the logo (tools/gen_logo.py -> sloop_logo.h: 16 colours, RLE runs of
 * (run - 1) << 4 | colour), drawn into the canvas in bands of at most 120 rows. */
#ifndef UI_SMALL                 /* (2.7) compiled for size: not the audio path (gfx.c UI_SMALL); the host tests: nothing */
#define UI_SMALL
#endif
#ifndef FELUCCA_LOGO_TEXT       /* (2.7) 1: the boot logo as text, "S" and "LOOP" in the four track colours (4.6 KB of flash
                                 * less: tools/build.py builds so by itself when the flash is full) */
#define FELUCCA_LOGO_TEXT 0
#endif
#if FELUCCA_LOGO_TEXT
UI_SMALL static void sloop_logo_draw(uint32_t y0)
{
    static const char L[5] = {'S', 'L', 'O', 'O', 'P'};
    uint32_t i, w = text_w(&FONT_L, "SLOOP"), k = w * 3u <= 232u ? 3u : 2u, h = 32u, off, y, x;
    int32_t px = 0;
    char c[2] = {0, 0};
    cv_begin(240, h * k, C_BLACK);
    for (i = 0; i < 5u; i++) {                          /* small, at the top left: S white, L O O P the tracks' colours */
        c[0] = L[i];
        px = cv_text(px, 0, &FONT_L, c, i ? TE_COL_DEF[i - 1u] : C_WHITE);
    }
    off = (240u - w * k) / 2u;
    for (y = h * k; y-- > 0;)                           /* then k times as big, in place (from the end: nothing read is
                                                         * overwritten before) */
        for (x = w * k; x-- > 0;)
            cv_px[y * 240u + off + x] = cv_px[(y / k) * 240u + x / k];
    for (y = 0; y < h * k; y++)                         /* (the small one's left-over columns) */
        for (x = 0; x < off; x++)
            cv_px[y * 240u + x] = swap16(C_BLACK);
    cv_blit(0, y0 + 60u);
}
#else
#include "sloop_logo.h"
UI_SMALL static void sloop_logo_draw(uint32_t y0);
#endif

/* Draw the exact generated HORATIO boot-splash pixels into the current 240x120
 * canvas band. screen_y is 0 or 120; the splash art itself begins at y=10.
 * This shares the one generated RLE/palette with the real boot screen, so the
 * visualiser cannot drift into a redraw or an approximate copy. */
#if FELUCCA_LOGO_TEXT
static void splash_visualizer_art(uint32_t screen_y) { (void)screen_y; }
#else
static void splash_visualizer_art(uint32_t screen_y)
{
    uint32_t first_row = screen_y > 10u ? screen_y - 10u : 0u;
    uint32_t last_row = screen_y + 120u > 10u ? screen_y + 120u - 10u : 0u;
    uint32_t lo, hi, pos = 0, i;
    if (last_row > SLOOP_SPLASH_H) last_row = SLOOP_SPLASH_H;
    if (first_row > last_row) return;
    lo = first_row * SLOOP_SPLASH_W;
    hi = last_row * SLOOP_SPLASH_W;
    for (i = 0; i < sizeof SLOOP_SPLASH_RLE && pos < hi; ++i) {
        uint32_t run = (SLOOP_SPLASH_RLE[i] >> 4) + 1u;
        uint32_t colour = SLOOP_SPLASH_RLE[i] & 15u;
        uint32_t end = pos + run, p;
        if (colour && end > lo) {
            uint32_t begin = pos < lo ? lo : pos;
            if (end > hi) end = hi;
            for (p = begin; p < end; ++p) {
                uint32_t y = p / SLOOP_SPLASH_W + 10u - screen_y;
                uint32_t x = (240u - SLOOP_SPLASH_W) / 2u + p % SLOOP_SPLASH_W;
                cv_px[y * 240u + x] = swap16(SLOOP_SPLASH_PAL[colour]);
            }
        }
        pos += run;
    }
}
#endif


/* Composite the frigate from its own transparent RLE layer. Each source row
 * is decoded independently, so audio motion can move the vessel without
 * sampling or shifting a single background/water pixel. */
#if !FELUCCA_LOGO_TEXT && defined(HORATIO_PLAITS) && HORATIO_PLAITS
void splash_visualizer_boat(uint32_t screen_y, int32_t sin_q15, int32_t cos_q15)
{
    uint16_t row[SLOOP_SPLASH_W];
    uint32_t sy, x;
    if (cv_w != 240u || cv_h != 120u) return;
    for (sy = 0; sy < SLOOP_SPLASH_H; ++sy) {
        uint32_t pos = SLOOP_BOAT_ROW_OFF[sy], end = SLOOP_BOAT_ROW_OFF[sy + 1u];
        uint32_t dx = 0;
        int32_t gy = (int32_t)sy + 10;
        while (pos < end && dx < SLOOP_SPLASH_W) {
            uint8_t v = SLOOP_BOAT_RLE[pos++];
            uint32_t n = (v >> 4) + 1u, c = v & 15u;
            while (n-- && dx < SLOOP_SPLASH_W)
                row[dx++] = c ? swap16(SLOOP_SPLASH_PAL[c]) : 0u;
        }
        for (x = 0; x < SLOOP_SPLASH_W; ++x) if (row[x]) {
            int32_t dx = (int32_t)x - 120;
            int32_t dy = gy - 105;
            int32_t tx = 120 + ((dx * cos_q15 - dy * sin_q15) >> 15);
            int32_t ty = 105 + ((dx * sin_q15 + dy * cos_q15) >> 15);
            /* Forward-mapped pixels are expanded slightly to avoid pinholes
               while preserving one common rigid transform for every ship part. */
            if (tx >= 0 && tx < 240 && ty >= (int32_t)screen_y && ty < (int32_t)(screen_y + 120u)) {
                uint32_t p = ((uint32_t)ty - screen_y) * 240u + (uint32_t)tx;
                cv_px[p] = row[x];
                if (tx + 1 < 240) cv_px[p + 1u] = row[x];
                if (ty + 1 < (int32_t)(screen_y + 120u)) cv_px[p + 240u] = row[x];
            }
        }
    }
}
#else
void splash_visualizer_boat(uint32_t screen_y, int32_t sin_q15, int32_t cos_q15) { (void)screen_y; (void)sin_q15; (void)cos_q15; }
#endif

/* Treble-driven cloth overlay. It receives the same rigid ship transform,
 * then adds a small, local leeward flutter to the sail pixels only. */
void splash_visualizer_sails(uint32_t screen_y, int32_t sin_q15, int32_t cos_q15, int32_t flap)
{
#if !FELUCCA_LOGO_TEXT && defined(HORATIO_PLAITS) && HORATIO_PLAITS
    uint16_t row[SLOOP_SPLASH_W];
    uint32_t sy, x;
    if (cv_w != 240u || cv_h != 120u) return;
    for (sy = 0; sy < SLOOP_SPLASH_H; ++sy) {
        uint32_t pos = SLOOP_SAIL_ROW_OFF[sy], end = SLOOP_SAIL_ROW_OFF[sy + 1u], dx = 0;
        int32_t gy = (int32_t)sy + 10;
        while (pos < end && dx < SLOOP_SPLASH_W) {
            uint8_t v = SLOOP_SAIL_RLE[pos++];
            uint32_t n = (v >> 4) + 1u, col = v & 15u;
            while (n-- && dx < SLOOP_SPLASH_W)
                row[dx++] = col ? swap16(SLOOP_SPLASH_PAL[col]) : 0u;
        }
        for (x = 0; x < SLOOP_SPLASH_W; ++x) if (row[x]) {
            int32_t sail_height = gy - 24;
            int32_t local_x;
            if (sail_height < 0) sail_height = 0;
            if (sail_height > 110) sail_height = 110;
            local_x = (int32_t)x + flap * sail_height / 110;
            int32_t dx0 = local_x - 120, dy0 = gy - 105;
            int32_t tx = 120 + ((dx0 * cos_q15 - dy0 * sin_q15) >> 15);
            int32_t ty = 105 + ((dx0 * sin_q15 + dy0 * cos_q15) >> 15);
            if (tx >= 0 && tx < 240 && ty >= (int32_t)screen_y && ty < (int32_t)(screen_y + 120u)) {
                uint32_t p = ((uint32_t)ty - screen_y) * 240u + (uint32_t)tx;
                cv_px[p] = row[x];
                if (tx + 1 < 240) cv_px[p + 1u] = row[x];
            }
        }
    }
#else
    (void)screen_y; (void)sin_q15; (void)cos_q15; (void)flap;
#endif
}

#if !FELUCCA_LOGO_TEXT
/* Reuse the visualiser's splash decoder for the boot screen too. */
UI_SMALL static void sloop_logo_draw(uint32_t y0)
{
    uint32_t pass;
    for (pass = 0; pass < 2u; ++pass) {
        cv_begin(240, 120, C_BLACK);
        splash_visualizer_art(pass * 120u);
        splash_visualizer_boat(pass * 120u, 0, 32767);
        splash_visualizer_sails(pass * 120u, 0, 32767, 0);
        cv_blit(0, y0 + pass * 120u);
    }
}
#endif

/* the boot screen: the logo, the version, where it comes from */
UI_SMALL static void sloop_splash(void)
{
    lcd_fill(0, 0, 240, 240, C_BLACK);
    sloop_logo_draw(10);
    const char *v = FELUCCA_VERSION;
    if (v[0] == 'S' && v[1] == 'L' && v[5] == ' ')
        v += 6;                                         /* "SLOOP 1.0" -> "1.0" under the wordmark */
    cv_begin(240, 36, C_BLACK);
    cv_text(120 - text_w(&FONT_S, v) / 2, 0, &FONT_S, v, RGB(196, 196, 204));
    #if defined(HORATIO_PLAITS) && HORATIO_PLAITS
    cv_text(120 - text_w(&FONT_S, "FM-1 POLYPHONIC SYNTH") / 2, 18, &FONT_S, "FM-1 POLYPHONIC SYNTH", RGB(96, 96, 104));
#else
    cv_text(120 - text_w(&FONT_S, "based on felucca") / 2, 18, &FONT_S, "based on felucca", RGB(96, 96, 104));
#endif
    cv_blit(0, 202);
}
