// Text: FreeType renders each glyph once per pixel size into an atlas (one per size, glyphs
// 2px apart on transparent black) drawn 1:1 at integer positions with point filtering.
// vita2d_font's bilinear-sampled shared atlas left faint boxes around large digits.
#include "common.h"
#include <ft2build.h>
#include FT_FREETYPE_H

#define GLYPH_FIRST 32
#define GLYPH_LAST 126
#define MAX_SIZES 10

typedef struct { short x, y, w, h, left, top, adv; } glyph_t;
typedef struct { int size; vita2d_texture *atlas; glyph_t g[GLYPH_LAST - GLYPH_FIRST + 1]; } face_t;

static FT_Library ft;
static FT_Face ft_face;
static face_t faces[MAX_SIZES];
static int n_faces;

static face_t *face_for(int size) {
    for (int i = 0; i < n_faces; i++) if (faces[i].size == size) return &faces[i];
    if (n_faces == MAX_SIZES || FT_Set_Pixel_Sizes(ft_face, 0, size)) return NULL;
    int cell = size + 4, aw = 16 * cell, ah = 6 * cell;  // 16 x 6 grid fits ASCII 32..126
    vita2d_texture *tex = vita2d_create_empty_texture(aw, ah);
    if (!tex) return NULL;
    vita2d_texture_set_filters(tex, SCE_GXM_TEXTURE_FILTER_POINT, SCE_GXM_TEXTURE_FILTER_POINT);
    unsigned *px = vita2d_texture_get_datap(tex);
    unsigned stride = vita2d_texture_get_stride(tex) / 4;
    memset(px, 0, stride * 4 * ah);
    face_t *f = &faces[n_faces++];
    f->size = size;
    f->atlas = tex;
    for (int c = GLYPH_FIRST; c <= GLYPH_LAST; c++) {
        glyph_t *gl = &f->g[c - GLYPH_FIRST];
        memset(gl, 0, sizeof(*gl));
        if (FT_Load_Char(ft_face, c, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL)) continue;
        FT_GlyphSlot sl = ft_face->glyph;
        gl->adv = (short)(sl->advance.x >> 6);
        gl->left = (short)sl->bitmap_left;
        gl->top = (short)sl->bitmap_top;
        int w = sl->bitmap.width, h = sl->bitmap.rows;
        if (w > cell - 2) w = cell - 2;
        if (h > cell - 2) h = cell - 2;
        int i = c - GLYPH_FIRST;
        gl->x = (short)((i % 16) * cell + 1);
        gl->y = (short)((i / 16) * cell + 1);
        gl->w = (short)w; gl->h = (short)h;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                unsigned a = sl->bitmap.buffer[y * sl->bitmap.pitch + x];
                px[(gl->y + y) * stride + gl->x + x] = (a << 24) | 0x00FFFFFF;
            }
    }
    return f;
}

int font_init(const char *path) {
    if (FT_Init_FreeType(&ft)) return -1;
    if (FT_New_Face(ft, path, 0, &ft_face)) { FT_Done_FreeType(ft); return -1; }
    static const int sizes[] = { 14, 16, 18, 20, 28, 44, 46 };  // pre-render what the UI uses
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) face_for(sizes[i]);
    return 0;
}

void font_fini(void) {
    vita2d_wait_rendering_done();
    for (int i = 0; i < n_faces; i++) vita2d_free_texture(faces[i].atlas);
    FT_Done_Face(ft_face);
    FT_Done_FreeType(ft);
}

int text_width(int size, const char *s) {
    face_t *f = face_for(size);
    int w = 0;
    if (!f) return 0;
    for (; *s; s++) if (*s >= GLYPH_FIRST && *s <= GLYPH_LAST) w += f->g[*s - GLYPH_FIRST].adv;
    return w;
}

// y is the baseline
void text(int x, int y, unsigned col, int size, const char *s) {
    face_t *f = face_for(size);
    if (!f) return;
    for (; *s; s++) {
        if (*s < GLYPH_FIRST || *s > GLYPH_LAST) continue;
        glyph_t *gl = &f->g[*s - GLYPH_FIRST];
        if (gl->w) vita2d_draw_texture_tint_part(f->atlas, x + gl->left, y - gl->top, gl->x, gl->y, gl->w, gl->h, col);
        x += gl->adv;
    }
}

void text_c(int cx, int y, unsigned col, int size, const char *s) {
    text(cx - text_width(size, s) / 2, y, col, size, s);
}

void text_r(int rx, int y, unsigned col, int size, const char *s) {
    text(rx - text_width(size, s), y, col, size, s);
}
