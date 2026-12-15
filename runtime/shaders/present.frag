#version 450
/* Scale the decoded 640x400 frame into the window viewport. Modes: 0 nearest, 1 sharp bilinear (integer prescale,
 * then bilinear only at the texel edges), 2 sharp bilinear with scanlines, and the F10 filter cycle modes
 * 3 xBRZ-style, 4 hqx-style, 5 Super Eagle-style, 6 CRT, 7 ScaleFX-style. Modes 3-7 mirror the clean-room
 * CPU filters in runtime/filters.c (see filters.h for the licensing note): each output pixel is treated as
 * one quadrant of its source texel, chosen by which half of the texel it falls in, so the result matches
 * the CPU 2x output at a 2x viewport and generalises to other viewport sizes. */

layout(location = 0) out vec4 out_color;

layout(set = 2, binding = 0) uniform sampler2D source;

layout(std140, set = 3, binding = 0) uniform Params
{
    vec4 viewport; /* x, y, width, height in window pixels */
    vec4 settings; /* x, y: source size, z: mode, w: host pause overlay on/off */
    vec4 crt;      /* x: scanline 0-1, y: curvature 0-1, z: phosphor mask, w: glow */
    vec4 crt_toggles; /* x: vignette on/off */
};

vec3 fetch_texel(ivec2 pos, vec2 size)
{
    return texelFetch(source, clamp(pos, ivec2(0), ivec2(size) - 1), 0).rgb;
}

/* Same similarity test as filters.c, in 0..1 colour units. */
bool similar(vec3 a, vec3 b)
{
    vec3 d = (a - b) * 255.0;
    return 3.0 * d.r * d.r + 4.0 * d.g * d.g + 2.0 * d.b * d.b < 9.0 * 44.0 * 44.0;
}

/* One quadrant of centre c towards horizontal neighbour h and vertical neighbour v, diagonal d;
 * h2/v2 are two steps away along the axes (xBRZ-style rules only). Weights match filters.c. */
vec3 corner(int mode, vec3 c, vec3 h, vec3 v, vec3 d, vec3 h2, vec3 v2)
{
    if (mode == 3) { /* xBRZ-style */
        if (similar(h, v) && !similar(h, c) && similar(d, h)) {
            return mix(h, c, (similar(h2, h) || similar(v2, v)) ? 0.25 : 0.5);
        }
        if (similar(d, c) && similar(h, v) && !similar(h, c)) return c;
        if (similar(h, c) && similar(v, c)) return (12.0 * c + 2.0 * h + 2.0 * v) / 16.0;
        if (similar(h, d) && !similar(h, c) && !similar(v, c) && !similar(v, h)) return mix(h, c, 0.75);
        if (similar(v, d) && !similar(v, c) && !similar(h, c) && !similar(h, v)) return mix(v, c, 0.75);
        return c;
    }
    if (mode == 4) { /* hqx-style */
        if (similar(h, c) && similar(v, c)) return (8.0 * c + 4.0 * h + 4.0 * v) / 16.0;
        if (similar(h, v) && similar(d, h) && !similar(h, c)) return mix(h, c, 0.375);
        if (similar(h, c)) return (10.0 * c + 4.0 * h + 2.0 * v) / 16.0;
        if (similar(v, c)) return (10.0 * c + 4.0 * v + 2.0 * h) / 16.0;
        return (12.0 * c + 2.0 * h + 2.0 * v) / 16.0;
    }
    if (mode == 5) { /* Super Eagle-style */
        if (similar(h, d) && similar(v, d) && !similar(d, c)) return mix(d, c, 5.0 / 16.0);
        return (9.0 * c + 3.0 * h + 3.0 * v + d) / 16.0;
    }
    /* ScaleFX-style: exact source colours only. */
    if (h == v && d == h && h != c) return h;
    return c;
}

/* The host pause overlay (P key): a dark box with PAUSE in a 5x7 bitmap font, centred in source
 * texel coordinates so it scales with the picture. Rows are 5 bits each, P A U S E. */
vec3 pause_overlay(vec3 rgb, vec2 texel)
{
    if (texel.x < 276.0 || texel.x >= 364.0 || texel.y < 188.0 || texel.y >= 212.0) return rgb;
    rgb = mix(rgb, vec3(0.0), 0.78);
    const int glyphs[35] = int[](30, 17, 17, 30, 16, 16, 16, /* P */
                                 14, 17, 17, 31, 17, 17, 17, /* A */
                                 17, 17, 17, 17, 17, 17, 14, /* U */
                                 15, 16, 16, 14, 1, 1, 30,   /* S */
                                 31, 16, 16, 30, 16, 16, 31); /* E */
    vec2 pos = texel - vec2(287.0, 193.0); /* 5 letters of 10x14, 4 px apart: 66x14, centred */
    if (pos.x < 0.0 || pos.x >= 66.0 || pos.y < 0.0 || pos.y >= 14.0) return rgb;
    int letter = int(pos.x) / 14;
    int column = (int(pos.x) % 14) / 2;
    if (column > 4) return rgb;
    int row = glyphs[letter * 7 + int(pos.y) / 2];
    if (((row >> (4 - column)) & 1) == 1) rgb = vec3(1.0, 1.0, 0.63);
    return rgb;
}

void main()
{
    vec2 size = settings.xy;
    vec2 texel = (gl_FragCoord.xy - viewport.xy) / viewport.zw * size;
    int mode = int(settings.z);
    vec3 rgb;
    if (mode == 0) {
        rgb = texelFetch(source, ivec2(clamp(texel, vec2(0.0), size - 1.0)), 0).rgb;
    } else if (mode == 1 || mode == 2) {
        vec2 prescale = max(floor(viewport.zw / size), vec2(1.0));
        vec2 region = 0.5 - 0.5 / prescale;
        vec2 distance = fract(texel) - 0.5;
        vec2 blend = (distance - clamp(distance, -region, region)) * prescale + 0.5;
        rgb = texture(source, (floor(texel) + blend) / size).rgb;
        if (mode == 2) {
            float edge = abs(fract(texel.y) - 0.5) * 2.0;
            rgb *= 1.0 - (0.35 / 0.6 * crt.x) * edge * edge; /* scan 60% = old 0.35 */
        }
    } else if (mode == 6) { /* CRT, parameterised SSF2T-style (crt_params) */
        /* Barrel curvature: inverse-map the viewport position; black where
         * the curved screen ends. Same mapping as filters.c. The old
         * k = curve * 0.08 (30% -> 0.024) only displaced straight edges by
         * about 1% and read as a plain black border, not a curved tube
         * (Chang's Rusty screenshot, 2026-12-15). Normalising by (1 + k)
         * keeps the edge midpoints touching the viewport while the corners
         * round off, like SSF2T at the same 30%: k = 0.054 there. */
        vec2 uv = (gl_FragCoord.xy - viewport.xy) / viewport.zw;
        vec2 centred = uv * 2.0 - 1.0;
        float k = crt.y * 0.18;
        float scale = (1.0 + k * dot(centred, centred)) / (1.0 + k);
        vec2 curved = centred * scale;
        if (abs(curved.x) > 1.0 || abs(curved.y) > 1.0) {
            rgb = vec3(0.0);
        } else {
            vec2 ctexel = (curved * 0.5 + 0.5) * size;
            ivec2 base = ivec2(clamp(floor(ctexel), vec2(0.0), size - 1.0));
            vec3 c = fetch_texel(base, size);
            vec3 l = fetch_texel(base + ivec2(-1, 0), size);
            vec3 r = fetch_texel(base + ivec2(1, 0), size);
            /* Phosphor bleed; glow widens it and adds a bloom lift below. */
            rgb = crt.w > 0.5 ? (10.0 * c + 3.0 * l + 3.0 * r) / 16.0
                              : (12.0 * c + 2.0 * l + 2.0 * r) / 16.0;
            float beam = fract(ctexel.y) < 0.5 ? 1.0 + crt.x * 0.4167
                                               : 1.0 - crt.x * 0.4167;
            /* scan 60%: beam 1.25 / gap 0.75, matching filters.c 320/192 */
            float vignette = crt_toggles.x > 0.5
                                 ? (1.0 - 0.2 * centred.x * centred.x) *
                                       (1.0 - 0.2 * centred.y * centred.y)
                                 : 1.0;
            int mask_channel = int(mod(gl_FragCoord.x, 3.0));
            vec3 mask = crt.z > 0.5
                            ? vec3(mask_channel == 0 ? 1.0 : 0.78,
                                   mask_channel == 1 ? 1.0 : 0.78,
                                   mask_channel == 2 ? 1.0 : 0.78)
                            : vec3(1.0);
            rgb = rgb * beam * vignette * mask;
            if (crt.w > 0.5) rgb += rgb * rgb * (255.0 / 2048.0); /* bloom */
            rgb = clamp(rgb, 0.0, 1.0);
        }
    } else { /* modes 3, 4, 5, 7: quadrant rules over the 3x3 neighbourhood */
        ivec2 base = ivec2(clamp(floor(texel), vec2(0.0), size - 1.0));
        ivec2 step = ivec2(fract(texel.x) < 0.5 ? -1 : 1, fract(texel.y) < 0.5 ? -1 : 1);
        vec3 c = fetch_texel(base, size);
        vec3 h = fetch_texel(base + ivec2(step.x, 0), size);
        vec3 v = fetch_texel(base + ivec2(0, step.y), size);
        vec3 d = fetch_texel(base + step, size);
        vec3 h2 = fetch_texel(base + ivec2(2 * step.x, 0), size);
        vec3 v2 = fetch_texel(base + ivec2(0, 2 * step.y), size);
        rgb = corner(mode, c, h, v, d, h2, v2);
    }
    if (settings.w > 0.5) rgb = pause_overlay(rgb, texel);
    out_color = vec4(rgb, 1.0);
}
