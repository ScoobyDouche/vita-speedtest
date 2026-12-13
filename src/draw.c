// Drawing primitives: gauge arcs, triangles, background, line and bar charts.
#include "common.h"
#include <math.h>

#define A0 (135.0f * (float)M_PI / 180.0f)
#define A1 (405.0f * (float)M_PI / 180.0f)

static unsigned lerp_col(unsigned a, unsigned b, float t) {
    unsigned r = 0;
    for (int sh = 0; sh < 32; sh += 8) {
        float ca = (a >> sh) & 0xFF, cb = (b >> sh) & 0xFF;
        r |= ((unsigned)(ca + (cb - ca) * t) & 0xFF) << sh;
    }
    return r;
}

// thick arc as a triangle strip over the gauge sweep fraction f0..f1, colour fading c0 -> c1
void arc(float cx, float cy, float r, float w, float f0, float f1, unsigned c0, unsigned c1) {
    if (f1 <= f0) return;
    int segs = 2 + (int)(96 * (f1 - f0));
    vita2d_color_vertex *v = vita2d_pool_memalign((segs + 1) * 2 * sizeof(*v), sizeof(*v));
    if (!v) return;
    for (int i = 0; i <= segs; i++) {
        float t = (float)i / segs, f = f0 + (f1 - f0) * t;
        float a = A0 + (A1 - A0) * f, ca = cosf(a), sa = sinf(a);
        unsigned col = lerp_col(c0, c1, t);
        v[i * 2]     = (vita2d_color_vertex){ cx + (r + w / 2) * ca, cy + (r + w / 2) * sa, 0.5f, col };
        v[i * 2 + 1] = (vita2d_color_vertex){ cx + (r - w / 2) * ca, cy + (r - w / 2) * sa, 0.5f, col };
    }
    vita2d_draw_array(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, v, (segs + 1) * 2);
}

void tri(float x0, float y0, float x1, float y1, float x2, float y2, unsigned col) {
    vita2d_color_vertex *v = vita2d_pool_memalign(3 * sizeof(*v), sizeof(*v));
    if (!v) return;
    v[0] = (vita2d_color_vertex){ x0, y0, 0.5f, col };
    v[1] = (vita2d_color_vertex){ x1, y1, 0.5f, col };
    v[2] = (vita2d_color_vertex){ x2, y2, 0.5f, col };
    vita2d_draw_array(SCE_GXM_PRIMITIVE_TRIANGLES, v, 3);
}

void draw_background(void) {
    for (int x = 0; x < 960; x += 32) vita2d_draw_rectangle(x, 0, 1, 544, C_GRID);
    for (int y = 0; y < 544; y += 32) vita2d_draw_rectangle(0, y, 960, 1, C_GRID);
    vita2d_draw_rectangle(0, 0, 960, 3, C_RED);
}

// round up to 1/2/5 x 10^n so chart scales read cleanly
float nice_max(float v) {
    if (v <= 0) return 1;
    float p = powf(10.0f, floorf(log10f(v)));
    float m = v / p;
    return (m <= 1 ? 1 : m <= 2 ? 2 : m <= 5 ? 5 : 10) * p;
}

// Line chart of v[0..n-1] across `slots` positions (n <= slots fills from the left).
// Negative values are gaps, marked with a red tick on the baseline.
void draw_series(int x, int y, int w, int h, const float *v, int n, int slots, float vmax,
                 unsigned line, unsigned fill) {
    if (n <= 0 || slots < 2 || vmax <= 0) return;
    float dx = (float)w / (slots - 1);
    float base = y + h;
    // fill: one quad per segment between two valid points
    for (int i = 1; i < n; i++) {
        if (v[i - 1] < 0 || v[i] < 0) continue;
        float x0 = x + dx * (i - 1), x1 = x + dx * i;
        float y0 = base - h * fminf(v[i - 1] / vmax, 1), y1 = base - h * fminf(v[i] / vmax, 1);
        vita2d_color_vertex *q = vita2d_pool_memalign(4 * sizeof(*q), sizeof(*q));
        if (!q) return;
        q[0] = (vita2d_color_vertex){ x0, base, 0.5f, fill };
        q[1] = (vita2d_color_vertex){ x0, y0, 0.5f, fill };
        q[2] = (vita2d_color_vertex){ x1, base, 0.5f, fill };
        q[3] = (vita2d_color_vertex){ x1, y1, 0.5f, fill };
        vita2d_draw_array(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, q, 4);
        vita2d_draw_line(x0, y0, x1, y1, line);
        vita2d_draw_line(x0, y0 - 1, x1, y1 - 1, line);
    }
    for (int i = 0; i < n; i++) {
        float px = x + dx * i;
        if (v[i] < 0) vita2d_draw_rectangle(px - 1, base - 6, 3, 6, C_RED);
        else if (n == 1 || ((i == 0 || v[i - 1] < 0) && (i == n - 1 || v[i + 1] < 0)))
            vita2d_draw_fill_circle(px, base - h * fminf(v[i] / vmax, 1), 2, line);  // isolated point
    }
}

// Bar chart, one bar per slot, bars fill from the left.
void draw_bars(int x, int y, int w, int h, const float *v, int n, int slots, float vmax, unsigned col) {
    if (n <= 0 || slots <= 0 || vmax <= 0) return;
    float slot = (float)w / slots;
    float bw = slot * 0.6f < 2 ? 2 : slot * 0.6f;
    for (int i = 0; i < n && i < slots; i++) {
        if (v[i] < 0) { vita2d_draw_rectangle(x + slot * i, y + h - 4, bw, 4, C_RED); continue; }
        float bh = h * fminf(v[i] / vmax, 1);
        if (bh < 1) bh = 1;
        vita2d_draw_rectangle(x + slot * i, y + h - bh, bw, bh, col);
    }
}
