/* Display filters (filters.c): 2x upscaling of the 640x400 RGB24 CPU frame for the F10 filter cycle.
 *
 * Licensing: the reference implementations of xBRZ (Zenju, GPL-3.0), hqx (Maxim Stepin, LGPL-2.1),
 * 2xSaI/Super Eagle (Derek Liauw Kie Fa, GPL; some assembler parts non-commercial only) and the
 * CRT-Royale (TroggleMonkey, GPL-2.0-or-later) / CRT-Geom (cgwg et al., GPL-2.0-or-later) shaders
 * cannot be copied into this MIT project. ScaleFX (Sp00kyFox) is MIT, but its reference form is a
 * multi-pass shader. Every mode here is therefore an original clean-room implementation written
 * from the published principles of those algorithms (pattern rules over the 3x3 neighbourhood,
 * YUV-style colour distance, corner cutting, scanline/aperture-mask modelling); no upstream code,
 * rule tables or constants were copied, and the output is not bit-identical to any of them. The
 * mode names are the names the user cycles through, i.e. what each mode approximates.
 *
 * filter_apply always writes a 2x image: dst must hold (2*w) * (2*h) * 3 bytes, tightly packed
 * RGB24 rows of 2*w*3 bytes. FILTER_NONE is a plain 2x nearest-neighbour replication into that
 * same 2x buffer (so the caller can use one texture size for every mode); a caller that wants the
 * untouched 1x frame for FILTER_NONE can skip filter_apply entirely and upload src as before.
 * src rows are tightly packed RGB24 (w*3 bytes), as returned by video_render(). */
#ifndef RUSTY_FILTERS_H
#define RUSTY_FILTERS_H

#include <stdint.h>

enum {
    FILTER_NONE = 0,      /* original pixels, 2x nearest */
    FILTER_XBRZ,          /* xBRZ-style rule-based edge interpolation, small features preserved */
    FILTER_HQX,           /* hq2x-style pattern blending, softer than xBRZ */
    FILTER_SUPEREAGLE,    /* Super Eagle-style heavy blending */
    FILTER_CRT,           /* CRT: scanlines, aperture grille, slight horizontal blur, vignette */
    FILTER_SCALEFX,       /* ScaleFX-style edge interpolation using only source colours, no blending */
    FILTER_COUNT
};

/* CRT parameters, SSF2T-style (Chang's defaults: Scanline 60%, Curvature 30%,
 * Phosphor mask / Glow / Vignette on). Read once from the environment the
 * launcher sets from its F2 settings: RETRO_CRT_SCAN / RETRO_CRT_CURVE are
 * 0-100, RETRO_CRT_MASK / RETRO_CRT_GLOW / RETRO_CRT_VIGNETTE are 0/1.
 * Shared by the CPU filter (filters.c) and the GPU present shader (gpu.c). */
typedef struct {
    int scan;     /* scanline strength 0-100, default 60 */
    int curve;    /* screen curvature 0-100, default 30 */
    int mask;     /* aperture-grille phosphor mask on/off, default 1 */
    int glow;     /* phosphor glow (neighbour bleed + bright lift) on/off, default 1 */
    int vignette; /* edge darkening on/off, default 1 */
} CrtParams;
const CrtParams *crt_params(void);

/* Display name of a mode ("Original", "xBRZ", ...); "Original" for out-of-range modes. */
const char *filter_name(int mode);

/* Next mode in the F10 cycle, wrapping from FILTER_SCALEFX back to FILTER_NONE. */
int filter_cycle(int mode);

/* Scale src (w x h RGB24) by 2 into dst (2w x 2h RGB24) with the given mode.
 * Out-of-range modes behave as FILTER_NONE. */
void filter_apply(int mode, const uint8_t *src, int w, int h, uint8_t *dst);

/* The same, for source rows [y0, y1) only, writing dst rows of dst_stride bytes (a locked texture's
 * pitch). Rows are independent (each reads its neighbours from src), so disjoint row bands can run
 * on several threads at once; display.c splits the frame that way. */
void filter_apply_rows(int mode, const uint8_t *src, int w, int h, uint8_t *dst, int dst_stride, int y0, int y1);

#endif
