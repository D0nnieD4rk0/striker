#include "native.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* EGL, GL and font rendering run on the Goose render worker. The Wayland
   owner only sees completed, explicitly released/reusable buffer slots. */
enum { ATLAS = 1024, TILE = 2*MAX_CW, TILES_PER_ROW = ATLAS/TILE,
       FIRST = 33, LAST = 126, ASCII_SLOTS = LAST-FIRST+1,
       SETS = 128, WAYS = 4, GLYPH_SLOTS = 1+ASCII_SLOTS+SETS*WAYS,
       FACE_SLOTS = 8, BATCH_QUADS = 2048 };
_Static_assert(CH == 2*CW && TILE%4 == 0 && GLYPH_SLOTS <= TILES_PER_ROW*TILES_PER_ROW, "atlas layout");
struct Glyph { uint64_t used; uint32_t key; int result; }; // -1 missing, 0 empty, 1 ink
struct RasterFace { FT_Face face; int cw; };
struct Face { struct RasterFace raster; char *file; int index; uint64_t used; };
struct Fonts {
    FT_Library ft;
    FcConfig *config;
    struct RasterFace primary[FONT_STYLES];
    struct Face fallback[FACE_SLOTS];
    FT_F26Dot6 points;
    int base_width;
};
struct Vertex { float x, y, u, v; uint8_t rgba[4]; };
struct Target { GLuint texture, fbo; EGLImageKHR image; struct Size size; int exported; };
struct Gpu {
    EGLDisplay dpy;
    EGLContext ctx;
    EGLSurface surface;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNEGLEXPORTDMABUFIMAGEQUERYMESAPROC query_image;
    PFNEGLEXPORTDMABUFIMAGEMESAPROC export_image;
    struct Target targets[SLOTS];
    GLuint program, atlas, vbo;
    struct Fonts *fonts;
    struct Glyph glyphs[GLYPH_SLOTS];
    uint64_t tick, submitted;
    struct Vertex vertices[6*BATCH_QUADS];
    unsigned n;
    struct Size size;
};

static GLuint shader(GLenum kind, const char *source)
{
    GLuint id = glCreateShader(kind);
    glShaderSource(id, 1, &source, NULL);
    glCompileShader(id);
    GLint ok;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (ok) return id;
    char log[512];
    glGetShaderInfoLog(id, sizeof log, NULL, log);
    fprintf(stderr, "Striker shader: %s\n", log);
    glDeleteShader(id);
    return 0;
}

static int program(struct Gpu *g)
{
    GLuint vs = shader(GL_VERTEX_SHADER,
        "attribute vec2 pos, uv; attribute vec4 color; varying vec2 loc;"
        "varying vec4 tint; void main(){gl_Position=vec4(pos,0.,1.); loc=uv; tint=color;}");
    GLuint fs = shader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec2 loc; varying vec4 tint; uniform sampler2D mask;"
        "void main(){float a=tint.a*texture2D(mask,loc).a; gl_FragColor=vec4(tint.rgb*a,a);}");
    if (vs && fs) {
        g->program = glCreateProgram();
        glAttachShader(g->program, vs); glAttachShader(g->program, fs);
        glBindAttribLocation(g->program, 0, "pos");
        glBindAttribLocation(g->program, 1, "uv");
        glBindAttribLocation(g->program, 2, "color");
        glLinkProgram(g->program);
    }
    if (vs) glDeleteShader(vs);
    if (fs) glDeleteShader(fs);
    if (!g->program) return 0;
    GLint ok;
    glGetProgramiv(g->program, GL_LINK_STATUS, &ok);
    if (!ok) return 0;
    glUseProgram(g->program);
    glUniform1i(glGetUniformLocation(g->program, "mask"), 0);
    return 1;
}

static void nearest(void)
{
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static void atlas(struct Gpu *g)
{
    glGenTextures(1, &g->atlas);
    glBindTexture(GL_TEXTURE_2D, g->atlas);
    nearest();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_ALPHA, ATLAS, ATLAS, 0, GL_ALPHA, GL_UNSIGNED_BYTE, NULL);
    const uint8_t solid[4] = {255};
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_ALPHA, GL_UNSIGNED_BYTE, solid);
}

static int raster_size(const struct Fonts *fonts, struct RasterFace *raster, int cw)
{
    if (raster->cw == cw) return 1;
    if (fonts->points == FONT_DEFAULT_POINTS*64) {
        FT_UInt pixels = ((FONT_DEFAULT_POINTS*96/72)*cw+fonts->base_width/2)/fonts->base_width;
        if (FT_Set_Pixel_Sizes(raster->face, 0, pixels)) return 0;
    } else {
        FT_F26Dot6 points = (fonts->points*cw+fonts->base_width/2)/fonts->base_width;
        if (FT_Set_Char_Size(raster->face, 0, points, 96, 96)) return 0;
    }
    raster->cw = cw;
    return 1;
}

static struct RasterFace open_face(const struct Fonts *fonts, const char *file, int index)
{
    struct RasterFace raster = {0};
    struct stat info;
    if (!fonts->ft || stat(file, &info) || !S_ISREG(info.st_mode) || FT_New_Face(fonts->ft, file, index, &raster.face))
        return (struct RasterFace){0};
    if (!FT_IS_SCALABLE(raster.face) || FT_Select_Charmap(raster.face, FT_ENCODING_UNICODE) ||
        !raster_size(fonts, &raster, fonts->base_width)) {
        FT_Done_Face(raster.face);
        return (struct RasterFace){0};
    }
    return raster;
}

static int named(FcPattern *p, const char *property, const char *name)
{
    FcChar8 *value;
    for (int i = 0; FcPatternGetString(p, property, i, &value) == FcResultMatch; ++i)
        if (!FcStrCmpIgnoreCase(value, (const FcChar8 *)name)) return 1;
    return 0;
}

static void style_hint(FcPattern *p, unsigned style)
{
    FcPatternAddInteger(p, FC_WEIGHT, style & FONT_BOLD ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(p, FC_SLANT, style & FONT_ITALIC ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
}

static int has_style(FcPattern *p, unsigned style)
{
    int weight, slant;
    return FcPatternGetInteger(p, FC_WEIGHT, 0, &weight) == FcResultMatch &&
           FcPatternGetInteger(p, FC_SLANT, 0, &slant) == FcResultMatch &&
           (weight >= FC_WEIGHT_DEMIBOLD) == !!(style & FONT_BOLD) &&
           (slant != FC_SLANT_ROMAN) == !!(style & FONT_ITALIC);
}

static void substitute(FcConfig *config, FcPattern *pattern)
{
    FcConfigSubstitute(config, pattern, FcMatchPattern);
#if FC_VERSION >= 21700
    FcConfigSetDefaultSubstitute(config, pattern);
#else
    FcDefaultSubstitute(pattern);
#endif
}

static struct RasterFace installed_face(const struct Fonts *fonts, const char *family, const char *name, unsigned style)
{
    struct RasterFace raster = {0};
    if (!fonts->config || !family || !*family) return raster;
    FcFontSet *eligible = FcFontSetCreate();
    FcPattern *query = FcPatternCreate();
    if (!eligible || !query) goto done;
    for (int kind = FcSetSystem; kind <= FcSetApplication; ++kind) {
        FcFontSet *set = FcConfigGetFonts(fonts->config, kind);
        if (!set) continue;
        for (int i = 0; i < set->nfont; ++i) {
            FcPattern *p = set->fonts[i];
            FcBool scalable;
            if (!named(p, FC_FAMILY, family) ||
                FcPatternGetBool(p, FC_SCALABLE, 0, &scalable) != FcResultMatch || !scalable ||
                !(name ? named(p, FC_STYLE, name) : has_style(p, style))) continue;
            FcPatternReference(p);
            if (!FcFontSetAdd(eligible, p)) FcPatternDestroy(p);
        }
    }
    if (!eligible->nfont) goto done;
    FcPatternAddString(query, FC_FAMILY, (const FcChar8 *)family);
    if (name) FcPatternAddString(query, FC_STYLE, (const FcChar8 *)name);
    else style_hint(query, style);
    substitute(fonts->config, query);
    FcResult status;
    FcFontSet *sorted = FcFontSetSort(fonts->config, &eligible, 1, query, FcFalse, NULL, &status);
    if (sorted) {
        for (int i = 0; i < sorted->nfont && !raster.face; ++i) {
            FcChar8 *file;
            int index;
            if (FcPatternGetString(sorted->fonts[i], FC_FILE, 0, &file) == FcResultMatch &&
                FcPatternGetInteger(sorted->fonts[i], FC_INDEX, 0, &index) == FcResultMatch)
                raster = open_face(fonts, (const char *)file, index);
        }
        FcFontSetSortDestroy(sorted);
    }
done:
    if (query) FcPatternDestroy(query);
    if (eligible) FcFontSetDestroy(eligible);
    return raster;
}

static FcPattern *coverage_match(const struct Fonts *fonts, uint32_t cp, unsigned style)
{
    if (!fonts->config) return NULL;
    FcPattern *p = FcPatternCreate();
    if (!p) return NULL;
    FcPatternAddString(p, FC_FAMILY, (const FcChar8 *)"Noto Sans Mono");
    FcPatternAddString(p, FC_FAMILY, (const FcChar8 *)"monospace");
    FcPatternAddBool(p, FC_SCALABLE, FcTrue);
    FcPatternAddBool(p, FC_COLOR, FcFalse);
    if (style != FONT_NORMAL) style_hint(p, style);
    FcCharSet *set = FcCharSetCreate();
    if (!set) { FcPatternDestroy(p); return NULL; }
    FcCharSetAddChar(set, cp);
    FcPatternAddCharSet(p, FC_CHARSET, set);
    FcCharSetDestroy(set);
    substitute(fonts->config, p);
    FcResult status;
    FcPattern *match = FcFontMatch(fonts->config, p, &status);
    FcPatternDestroy(p);
    return match;
}

static int coverage_file(FcPattern *match, uint32_t cp, FcChar8 **file, int *index)
{
    FcCharSet *coverage;
    return FcPatternGetCharSet(match, FC_CHARSET, 0, &coverage) == FcResultMatch && FcCharSetHasChar(coverage, cp) &&
           FcPatternGetString(match, FC_FILE, 0, file) == FcResultMatch &&
           FcPatternGetInteger(match, FC_INDEX, 0, index) == FcResultMatch;
}

static void close_fonts(struct Fonts *fonts)
{
    if (!fonts) return;
    for (int i = 0; i < FONT_STYLES; ++i)
        if (fonts->primary[i].face) FT_Done_Face(fonts->primary[i].face);
    for (int i = 0; i < FACE_SLOTS; ++i) {
        if (fonts->fallback[i].raster.face) FT_Done_Face(fonts->fallback[i].raster.face);
        FcStrFree((FcChar8 *)fonts->fallback[i].file);
    }
    if (fonts->config) FcConfigDestroy(fonts->config);
    if (fonts->ft) FT_Done_FreeType(fonts->ft);
    free(fonts);
}

uintptr_t st_fonts_prepare(const struct FontSettings *settings, const char *path, int strict_path, int base_width,
                           struct FontError *error)
{
    *error = (struct FontError){.slot = -1};
    struct Fonts *fonts = calloc(1, sizeof *fonts);
    if (!fonts) {
        snprintf(error->message, sizeof error->message, "could not allocate font resources");
        return 0;
    }
    fonts->points = (FT_F26Dot6)(settings->size*64.f+.5f);
    fonts->base_width = base_width;
    if (FT_Init_FreeType(&fonts->ft)) fonts->ft = NULL;
    if (*path) {
        fonts->primary[FONT_NORMAL] = open_face(fonts, path, 0);
        if (!fonts->primary[FONT_NORMAL].face && strict_path) {
            error->slot = FONT_STYLES;
            snprintf(error->message, sizeof error->message, "font.path: could not load a scalable Unicode font from %.640s", path);
            goto fail;
        }
    }
    if (fonts->ft) fonts->config = FcInitLoadConfigAndFonts();
    static const char *keys[] = {"normal", "bold", "italic", "bold_italic"};
    const char *family = NULL;
    for (unsigned i = 0; i < FONT_STYLES; ++i) {
        const struct FontFace *spec = &settings->faces[i];
        struct RasterFace *primary = &fonts->primary[i];
        if (*spec->family) {
            *primary = installed_face(fonts, spec->family, spec->style, i);
            if (!primary->face) {
                error->slot = (int32_t)i;
                snprintf(error->message, sizeof error->message, "font.%s: could not load a scalable Unicode face for family '%s', style '%s'",
                         keys[i], spec->family, spec->style);
                goto fail;
            }
        } else if (i == FONT_NORMAL && !primary->face) {
            FcPattern *match = coverage_match(fonts, 'M', FONT_NORMAL);
            if (match) {
                FcChar8 *file;
                int index;
                if (coverage_file(match, 'M', &file, &index)) *primary = open_face(fonts, (const char *)file, index);
                FcPatternDestroy(match);
            }
        } else if (i != FONT_NORMAL) {
            *primary = installed_face(fonts, family, NULL, i);
        }
        if (i == FONT_NORMAL && primary->face) family = *spec->family ? spec->family : primary->face->family_name;
    }
    return (uintptr_t)fonts;
fail:
    close_fonts(fonts);
    return 0;
}

void st_fonts_discard(uintptr_t fonts) { close_fonts((struct Fonts *)fonts); }

void st_gpu_install_fonts(uintptr_t gpu, uintptr_t fonts)
{
    struct Gpu *g = (void *)gpu;
    struct Fonts *old = g->fonts;
    g->fonts = (void *)fonts;
    memset(g->glyphs, 0, sizeof g->glyphs);
    close_fonts(old);
}

static struct RasterFace *fallback_face(struct Gpu *g, uint32_t cp, unsigned style)
{
    struct Fonts *fonts = g->fonts;
    FcPattern *match = coverage_match(fonts, cp, style);
    if (!match) return NULL;
    FcChar8 *file;
    int index;
    struct RasterFace *result = NULL;
    if (coverage_file(match, cp, &file, &index)) {
        struct Face *e = fonts->fallback;
        for (int i = 0; i < FACE_SLOTS; ++i) {
            struct Face *f = &fonts->fallback[i];
            if (f->file && f->index == index && !strcmp(f->file, (const char *)file)) { e = f; break; }
            if (f->used < e->used) e = f;
        }
        if (!e->file || e->index != index || strcmp(e->file, (const char *)file)) {
            char *name = (char *)FcStrCopy(file);
            if (!name) goto done;
            if (e->raster.face) FT_Done_Face(e->raster.face);
            FcStrFree((FcChar8 *)e->file);
            *e = (struct Face){.raster = open_face(fonts, name, index), .file = name, .index = index};
        }
        e->used = g->tick;
        result = &e->raster;
    }
done:
    FcPatternDestroy(match);
    return result;
}

static int font_mask(struct Gpu *g, uint8_t *mask, uint32_t cp, int span, int ch, int mark, unsigned style)
{
    if (mark && (cp == 0x200c || cp == 0x200d || (cp >= 0xfe00 && cp <= 0xfe0f) ||
                 (cp >= 0xe0100 && cp <= 0xe01ef))) return 0;
    struct Fonts *fonts = g->fonts;
    struct RasterFace *raster = &fonts->primary[style];
    if (!raster->face) raster = &fonts->primary[FONT_NORMAL];
    FT_UInt index = raster->face ? FT_Get_Char_Index(raster->face, cp) : 0;
    if (!index) {
        raster = fallback_face(g, cp, style);
        index = raster && raster->face ? FT_Get_Char_Index(raster->face, cp) : 0;
    }
    if (!index || !raster_size(fonts, raster, ch/2) ||
        FT_Load_Glyph(raster->face, index, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP)) return -1;
    FT_Face face = raster->face;
    FT_GlyphSlot f = face->glyph;
    FT_Bitmap *b = &f->bitmap;
    int w = (int)b->width, h = (int)b->rows;
    if (!w || !h) return 0;
    if (b->pixel_mode != FT_PIXEL_MODE_GRAY) return -1;
    /* No layout engine: one baseline, with zero-advance marks centered on
       the base's cell span. Clip bearings to that span, not the next cell. */
    int left = mark ? (span-w)/2 : (span-(int)(f->advance.x/64))/2+f->bitmap_left;
    if (w <= span) {
        if (left < 0) left = 0;
        if (left+w > span) left = span-w;
    } else left = (span-w)/2;
    int top = (15*ch+CH/2)/CH-f->bitmap_top;
    for (int y = 0; y < ch; ++y) if (y >= top && y-top < h) {
        const uint8_t *row = b->buffer+(y-top)*b->pitch;
        for (int x = 0; x < span; ++x) if (x >= left && x-left < w) mask[y*TILE+x] = row[x-left];
    }
    return 1;
}

/* Procedural masks use cell-edge coordinates, not font bearings. The
   direction nibbles below are L/R/U/D, with light=1, heavy=2, double=3. */
static const uint16_t strokes[] = {
    /* 2500 */ 0x1100, 0x2200, 0x0011, 0x0022, 0, 0, 0, 0,
    /* 2508 */ 0, 0, 0, 0, 0x0101, 0x0201, 0x0102, 0x0202,
    /* 2510 */ 0x1001, 0x2001, 0x1002, 0x2002, 0x0110, 0x0210, 0x0120, 0x0220,
    /* 2518 */ 0x1010, 0x2010, 0x1020, 0x2020, 0x0111, 0x0211, 0x0121, 0x0112,
    /* 2520 */ 0x0122, 0x0221, 0x0212, 0x0222, 0x1011, 0x2011, 0x1021, 0x1012,
    /* 2528 */ 0x1022, 0x2021, 0x2012, 0x2022, 0x1101, 0x2101, 0x1201, 0x2201,
    /* 2530 */ 0x1102, 0x2102, 0x1202, 0x2202, 0x1110, 0x2110, 0x1210, 0x2210,
    /* 2538 */ 0x1120, 0x2120, 0x1220, 0x2220, 0x1111, 0x2111, 0x1211, 0x2211,
    /* 2540 */ 0x1121, 0x1112, 0x1122, 0x2121, 0x1221, 0x2112, 0x1212, 0x2221,
    /* 2548 */ 0x2212, 0x2122, 0x1222, 0x2222, 0, 0, 0, 0,
    /* 2550 */ 0x3300, 0x0033, 0x0301, 0x0103, 0x0303, 0x3001, 0x1003, 0x3003,
    /* 2558 */ 0x0310, 0x0130, 0x0330, 0x3010, 0x1030, 0x3030, 0x0311, 0x0133,
    /* 2560 */ 0x0333, 0x3011, 0x1033, 0x3033, 0x3301, 0x1103, 0x3303, 0x3310,
    /* 2568 */ 0x1130, 0x3330, 0x3311, 0x1133, 0x3333, 0, 0, 0,
    /* 2570 */ 0, 0, 0, 0, 0x1000, 0x0010, 0x0100, 0x0001,
    /* 2578 */ 0x2000, 0x0020, 0x0200, 0x0002, 0x1200, 0x0012, 0x2100, 0x0021,
};

static void rect(uint8_t *m, int x, int y, int w, int h, uint8_t alpha)
{
    for (int j = y; j < y+h; ++j) memset(m+j*TILE+x, alpha, (size_t)w);
}

static void stroke(uint8_t *m, int cw, int ch, int axis, int forward, int off, int end)
{
    int w = axis ? ch : cw, center = w/2, cross = (axis ? cw : ch)/2+off;
    int first = forward ? center+end : 0, past = forward ? w : center+end+1;
    if (axis) rect(m, cross, first, 1, past-first, 255);
    else rect(m, first, cross, past-first, 1, 255);
}

static void box_arms(uint8_t *m, int cw, int ch, unsigned arms)
{
    int a[] = {arms>>12, (arms>>8)&15, (arms>>4)&15, arms&15};
    for (int d = 0; d < 4; ++d) {
        int axis = d/2, dir = d%2, n = a[2-2*axis], p = a[3-2*axis];
        int straight = a[d^1] == a[d], near = dir ? 2 : -2;
        if (a[d] == 3) {
            // Join each rail on its own; don't fill the hole of a double corner.
            int lo = n == 3 ? near : p == 3 ? -near : 0;
            int hi = p == 3 ? near : n == 3 ? -near : 0;
            if (straight && !n) lo = -near;
            if (straight && !p) hi = -near;
            stroke(m, cw, ch, axis, dir, -2, lo);
            stroke(m, cw, ch, axis, dir, 2, hi);
        } else if (a[d]) {
            int end = 0;
            if (n == 3 || p == 3) {
                if ((!n || n == 3) && (!p || p == 3)) end = straight || (n && p) ? near : -near;
            } else if (a[d] == 2 && (n == 2 || p == 2)) end = dir ? -1 : 1;
            stroke(m, cw, ch, axis, dir, 0, end);
            if (a[d] == 2) {
                stroke(m, cw, ch, axis, dir, -1, end);
                stroke(m, cw, ch, axis, dir, 1, end);
            }
        }
    }
}

static int tui_mask(uint8_t *m, int cw, int ch, uint32_t cp)
{
    if (cp >= 0x2500 && cp <= 0x257f) {
        unsigned arms = strokes[cp-0x2500];
        if (arms) box_arms(m, cw, ch, arms);
        else if (cp >= 0x256d && cp <= 0x2570) {
            // Quarter-circle joining the exact same center pixels as ─ and │.
            int right = cp == 0x256d || cp == 0x2570, down = cp <= 0x256e;
            for (int y = 0; y < ch; ++y) for (int x = 0; x < cw; ++x) {
                int dx = right ? x-cw/2 : cw/2-x, dy = down ? y-ch/2 : ch/2-y;
                int xx = 3-dx, yy = 3-dy, rr = xx*xx+yy*yy;
                if ((dx >= 3 && dy == 0) || (dy >= 3 && dx == 0) ||
                    (dx >= 0 && dy >= 0 && dx < 3 && dy < 3 && rr >= 5 && rr <= 13)) m[y*TILE+x] = 255;
            }
        } else if (cp >= 0x2571) {
            for (int y = 0; y < ch; ++y) {
                int x = y*cw/ch;
                if (cp != 0x2571) m[y*TILE+x] = 255;
                if (cp != 0x2572) m[y*TILE+cw-1-x] = 255;
            }
        } else {
            // Dashes have intentional internal gaps; retain ink at cell edges.
            int n = cp >= 0x254c ? 2 : cp >= 0x2508 ? 4 : 3;
            int heavy = cp&1, vertical = (cp&2) != 0;
            int w = vertical ? ch : cw, h = vertical ? cw : ch;
            for (int i = 0; i < w; ++i) if (!i || i == w-1 || (i*(2*n-1)/w)%2 == 0) {
                if (vertical) rect(m, h/2-heavy, i, 1+2*heavy, 1, 255);
                else rect(m, i, h/2-heavy, 1, 1+2*heavy, 255);
            }
        }
    } else if (cp == 0x2580) rect(m, 0, 0, cw, ch/2, 255);
    else if (cp >= 0x2581 && cp <= 0x2588) {
        int h = ((int)(cp-0x2580)*ch+4)/8;
        rect(m, 0, ch-h, cw, h, 255);
    } else if (cp >= 0x2589 && cp <= 0x258f) rect(m, 0, 0, ((int)(0x2590-cp)*cw+4)/8, ch, 255);
    else if (cp == 0x2590) rect(m, (cw+1)/2, 0, cw/2, ch, 255);
    else if (cp >= 0x2591 && cp <= 0x2593) rect(m, 0, 0, cw, ch, (uint8_t)((cp-0x2590)*64));
    else if (cp == 0x2594) rect(m, 0, 0, cw, (ch+4)/8, 255);
    else if (cp == 0x2595) rect(m, cw-(cw+4)/8, 0, (cw+4)/8, ch, 255);
    else if (cp >= 0x2596 && cp <= 0x259f) {
        static const uint8_t quadrants[] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};
        int half = (cw+1)/2;
        for (int i = 0; i < 4; ++i) if (quadrants[cp-0x2596] & (1<<i))
            rect(m, i%2*half, i/2*ch/2, i%2 ? cw-half : half, ch/2, 255);
    } else if (cp >= 0x2800 && cp <= 0x28ff) {
        static const uint8_t dots[2][4] = {{1, 2, 4, 64}, {8, 16, 32, 128}};
        for (int x = 0; x < 2; ++x) for (int y = 0; y < 4; ++y)
            if ((cp-0x2800) & dots[x][y]) rect(m, (2*x+1)*cw/4-1, (2*y+1)*ch/8-1, 2, 2, 255);
    } else return 0;
    return 1;
}

static void drop_target(struct Gpu *g, struct Target *t)
{
    if (t->image != EGL_NO_IMAGE_KHR) g->destroy_image(g->dpy, t->image);
    if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
    if (t->texture) glDeleteTextures(1, &t->texture);
    *t = (struct Target){0};
}

void st_gpu_reset(uintptr_t gpu)
{
    struct Gpu *g = (void *)gpu;
    for (int i = 0; i < SLOTS; ++i) drop_target(g, g->targets+i);
}

/* The owner only queues slots the compositor has released (or never saw). */
static int target(struct Gpu *g, struct Target *t, struct Size size)
{
    if (t->size.width == size.width && t->size.height == size.height) return 1;
    drop_target(g, t);
    t->size = size;
    glGenTextures(1, &t->texture);
    glBindTexture(GL_TEXTURE_2D, t->texture);
    nearest();
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, size.width, size.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glGenFramebuffers(1, &t->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->texture, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 0;
    const EGLint attr[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
    t->image = g->create_image(g->dpy, g->ctx, EGL_GL_TEXTURE_2D_KHR,
                               (EGLClientBuffer)(uintptr_t)t->texture, attr);
    return t->image != EGL_NO_IMAGE_KHR;
}

uintptr_t st_gpu_open(uintptr_t fonts)
{
    if (!fonts) return 0;
    struct Gpu *g = calloc(1, sizeof *g);
    if (!g) { st_fonts_discard(fonts); return 0; }
    g->fonts = (void *)fonts;
    PFNEGLGETPLATFORMDISPLAYEXTPROC platform = (void *)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (!platform) goto fail;
    g->dpy = platform(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
    if (g->dpy == EGL_NO_DISPLAY || !eglInitialize(g->dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API)) goto fail;
    const char *ext = eglQueryString(g->dpy, EGL_EXTENSIONS);
    if (!ext || !strstr(ext, "EGL_MESA_image_dma_buf_export")) goto fail;
    g->create_image = (void *)eglGetProcAddress("eglCreateImageKHR");
    g->destroy_image = (void *)eglGetProcAddress("eglDestroyImageKHR");
    g->query_image = (void *)eglGetProcAddress("eglExportDMABUFImageQueryMESA");
    g->export_image = (void *)eglGetProcAddress("eglExportDMABUFImageMESA");
    if (!g->create_image || !g->destroy_image || !g->query_image || !g->export_image) goto fail;
    const EGLint cfg[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                          EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    const EGLint ctx[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    const EGLint pbuf[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    EGLConfig config;
    EGLint count;
    if (!eglChooseConfig(g->dpy, cfg, &config, 1, &count) || count < 1) goto fail;
    g->ctx = eglCreateContext(g->dpy, config, EGL_NO_CONTEXT, ctx);
    g->surface = eglCreatePbufferSurface(g->dpy, config, pbuf);
    if (g->ctx == EGL_NO_CONTEXT || g->surface == EGL_NO_SURFACE ||
        !eglMakeCurrent(g->dpy, g->surface, g->surface, g->ctx)) goto fail;
    if (!program(g)) goto fail;
    atlas(g);
    glGenBuffers(1, &g->vbo);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(struct Vertex), (void *)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(struct Vertex), (void *)8);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct Vertex), (void *)16);
    glDisable(GL_DITHER);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    if (glGetError() != GL_NO_ERROR) goto fail;
    return (uintptr_t)g;
fail:
    fprintf(stderr, "Striker: surfaceless EGL/GLES2 init failed (EGL %#x)\n", eglGetError());
    st_gpu_close((uintptr_t)g);
    return 0;
}

void st_gpu_close(uintptr_t gpu)
{
    struct Gpu *g = (void *)gpu;
    if (g->dpy != EGL_NO_DISPLAY) {
        for (int i = 0; i < SLOTS; ++i) drop_target(g, g->targets+i);
        eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (g->surface != EGL_NO_SURFACE) eglDestroySurface(g->dpy, g->surface);
        if (g->ctx != EGL_NO_CONTEXT) eglDestroyContext(g->dpy, g->ctx);
        eglTerminate(g->dpy);
    }
    eglReleaseThread();
    close_fonts(g->fonts);
    free(g);
}

static void submit(struct Gpu *g)
{
    if (g->n) {
        glBufferData(GL_ARRAY_BUFFER, g->n*sizeof *g->vertices, g->vertices, GL_STREAM_DRAW);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)g->n);
        g->n = 0;
    }
    g->submitted = g->tick;
}

static void quad(struct Gpu *g, float x, float y, float w, float h,
                 float u, float v, float s, float t, uint32_t c)
{
    if (g->n == 6*BATCH_QUADS) submit(g);
    /* Logical y=0 is dma-buf row zero; no compositor y-invert flag needed. */
    float l = 2*x/g->size.width-1, r = 2*(x+w)/g->size.width-1;
    float a = 2*y/g->size.height-1, b = 2*(y+h)/g->size.height-1;
    struct Vertex stamp = {.rgba = {c>>16, c>>8, c, c>>24}};
    const float xyuv[6][4] = {{l,a,u,v},{l,b,u,t},{r,a,s,v},{r,a,s,v},{l,b,u,t},{r,b,s,t}};
    for (int i = 0; i < 6; ++i) {
        memcpy(&stamp, xyuv[i], sizeof xyuv[i]);
        g->vertices[g->n++] = stamp;
    }
}

static void cursor_tail(struct Gpu *g, const float xy[8], uint8_t alpha)
{
    if (g->n == 6*BATCH_QUADS) submit(g);
    const float uv = .5f/ATLAS;
    struct Vertex v = {.u = uv, .v = uv, .rgba = {208, 208, 208, alpha}};
    const int order[] = {0,2,4,4,2,6};
    for (int i = 0; i < 6; ++i) {
        v.x = 2*xy[order[i]]/g->size.width-1;
        v.y = 2*xy[order[i]+1]/g->size.height-1;
        g->vertices[g->n++] = v;
    }
}

static void solid(struct Gpu *g, float x, float y, float w, float h, uint32_t c)
{
    const float uv = .5f/ATLAS;
    quad(g, x, y, w, h, uv, uv, uv, uv, c);
}

static int glyph_slot(struct Gpu *g, uint32_t cp, int cw, int span, int mark, unsigned style)
{
    uint32_t size_key = cw == CW ? 0 : (uint32_t)cw;
    uint32_t key = (style<<28) | (size_key<<23) | (cp<<2) | (span != cw ? 2u : 0u) | (uint32_t)mark;
    struct Glyph *e;
    if (cp >= FIRST && cp <= LAST && cw == CW && span == CW && !mark && style == FONT_NORMAL) e = &g->glyphs[1+cp-FIRST];
    else {
        unsigned hash = (key*0x9e3779b9u) >> 25;
        struct Glyph *set = &g->glyphs[1+ASCII_SLOTS+hash*WAYS];
        e = set;
        for (int i = 0; i < WAYS; ++i) {
            if (set[i].key == key) { e = set+i; break; }
            if (set[i].used < e->used) e = set+i;
        }
    }
    int slot = (int)(e-g->glyphs);
    if (e->key != key) {
        uint8_t mask[TILE*TILE] = {0};
        int ch = 2*cw;
        int result = !mark && span == cw && tui_mask(mask, cw, ch, cp) ? 1 : font_mask(g, mask, cp, span, ch, mark, style);
        if (result == 1) {
            // Submit any geometry still referencing the victim before rewriting it.
            if (e->used > g->submitted) submit(g);
            glTexSubImage2D(GL_TEXTURE_2D, 0, slot%TILES_PER_ROW*TILE, slot/TILES_PER_ROW*TILE,
                            TILE, ch, GL_ALPHA, GL_UNSIGNED_BYTE, mask);
        }
        e->key = key;
        e->result = result;
    }
    e->used = ++g->tick;
    return e->result == 1 ? slot : e->result;
}

static void glyph(struct Gpu *g, int x, int y, int cw, const struct Paint *cell, uint32_t cp, int mark)
{
    if (g->n == 6*BATCH_QUADS) submit(g); // before reserving a slot for the next quad
    int span = cell->width*cw, ch = 2*cw;
    int slot = glyph_slot(g, cp, cw, span, mark, cell->style);
    float scale = cell->scale, rise = cell->rise*ch/CH;
    if (slot > 0) {
        float u = slot%TILES_PER_ROW*TILE, v = slot/TILES_PER_ROW*TILE;
        if (scale != 1.f) {
            float fit = scale < 1.f ? scale : 1.f;
            float crop = (1.f-fit/scale)*.5f;
            quad(g, x+span*(1.f-fit)*.5f, y+ch*(1.f-fit)*.5f, span*fit, ch*fit,
                 (u+span*crop)/ATLAS, (v+ch*crop)/ATLAS,
                 (u+span*(1.f-crop))/ATLAS, (v+ch*(1.f-crop))/ATLAS, cell->ink);
            return;
        }
        // Clip samples/geometry to their row so the moving ink and any
        // overhanging marks or bearings cannot touch neighboring rows.
        quad(g, x, y, span, ch-rise, u/ATLAS, (v+rise)/ATLAS,
             (u+span)/ATLAS, (v+ch)/ATLAS, cell->ink);
    } else if (slot < 0 && !mark) {
        int inset_x = (2*cw+CW/2)/CW, inset_y = (4*ch+CH/2)/CH;
        float left = x+span*(1.f-scale)*.5f+inset_x*scale;
        float top = y+ch*(1.f-scale)*.5f+inset_y*scale-(int)(rise+.5f);
        float w = (span-2*inset_x)*scale, h = (ch-2*inset_y)*scale;
        float stroke = scale < 1.f ? 1.f : scale;
        solid(g, left, top, w, stroke, cell->ink);
        solid(g, left, top+h-stroke, w, stroke, cell->ink);
        solid(g, left, top+stroke, stroke, h-2*stroke, cell->ink);
        solid(g, left+w-stroke, top+stroke, stroke, h-2*stroke, cell->ink);
    }
}

static void cell_ink(struct Gpu *g, int x, int y, int cw, const struct Paint *cell)
{
    if (cell->glyph != ' ') glyph(g, x, y, cw, cell, cell->glyph, 0);
    for (int j = 0; j < MARKS && cell->marks[j]; ++j) glyph(g, x, y, cw, cell, cell->marks[j], 1);
}

/* Keep modal actions readable even when the terminal has no usable font.
   Five bits per row, for the ASCII letters and punctuation used by UI copy. */
static void overlay_bitmap(struct Gpu *g, const struct Overlay *item)
{
    static const uint8_t letters[26][7] = {
        {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14},
        {30,17,17,17,17,17,30}, {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
        {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
        {7,2,2,2,18,18,12},    {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
        {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14},
        {30,17,17,30,16,16,16}, {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
        {15,16,16,14,1,1,30},   {31,4,4,4,4,4,4},       {17,17,17,17,17,17,14},
        {17,17,17,17,17,10,4},  {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
        {17,17,10,4,4,4,4},    {31,1,2,4,8,16,31}
    };
    static const uint8_t digits[10][7] = {
        {14,17,17,17,17,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
        {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
        {14,17,17,15,1,1,14}
    };
    static const uint8_t question[] = {14,17,2,4,4,0,4}, dot[] = {0,0,0,0,0,4,4},
        colon[] = {0,4,4,0,4,4,0}, slash[] = {1,1,2,4,8,16,16}, plus[] = {0,4,4,31,4,4,0},
        ellipsis[] = {0,0,0,0,0,21,21};
    uint32_t c = item->glyph;
    if (c >= 'a' && c <= 'z') c -= 'a'-'A';
    const uint8_t *rows = c >= 'A' && c <= 'Z' ? letters[c-'A'] : c >= '0' && c <= '9' ? digits[c-'0'] : c == '?' ? question :
        c == '.' ? dot : c == ':' ? colon : c == '/' ? slash : c == '+' ? plus : c == 0x2026 ? ellipsis : NULL;
    if (!rows) return;
    for (int row = 0; row < 7; ++row) for (int col = 0; col < 5; ++col) {
        if (!(rows[row] & (16 >> col))) continue;
        int x = (2+col)*item->w/10, y = (3+row*2)*item->h/20;
        int w = (3+col)*item->w/10-x, h = (5+row*2)*item->h/20-y;
        if (w && h) solid(g, item->x+x, item->y+y, w, h, item->color);
    }
}

/* Draw UI commands after the terminal, with their own surface-space geometry. */
static void overlay_item(struct Gpu *g, const struct Overlay *item)
{
    if (!item->glyph) {
        solid(g, item->x, item->y, item->w, item->h, item->color);
        return;
    }
    int span = abs(item->cells) == 2 ? 2*CW : CW;
    int slot = glyph_slot(g, item->glyph, CW, span, item->cells < 0, FONT_NORMAL);
    if (slot > 0) {
        int u = slot%TILES_PER_ROW*TILE, v = slot/TILES_PER_ROW*TILE;
        quad(g, item->x, item->y, item->w, item->h, (float)u/ATLAS, (float)v/ATLAS,
             (float)(u+span)/ATLAS, (float)(v+CH)/ATLAS, item->color);
    } else if (item->cells >= 0) overlay_bitmap(g, item);
}

#ifndef STRIKER_RELEASE
static uint32_t argb(const uint8_t *p)
{
    return ((uint32_t)p[3]<<24) | ((uint32_t)p[0]<<16) | ((uint32_t)p[1]<<8) | p[2];
}

static uint32_t pixel(int x, int y)
{
    uint8_t p[4];
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return argb(p);
}

static uint32_t cell_pixel(int x, int y, int col, int row)
{
    return pixel(x+col*CW+CW/2, y+row*CH+CH/2);
}

static uint32_t opaque_ink(int x, int y, int col, int row)
{
    uint8_t pixels[CW*CH*4];
    glReadPixels(x+col*CW, y+row*CH, CW, CH, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    for (size_t i = 0; i < sizeof pixels; i += 4)
        if (pixels[i+3] == 255) return argb(pixels+i);
    return 0;
}

static void read_probe(struct Probe *p, const struct Grid *grid)
{
    uint8_t pixels[CW*6*CH*4];
    int x = grid->inset.x, y = grid->inset.y;
    p->clear = pixel(grid->size.width-2, grid->size.height-2);
    p->default_bg = cell_pixel(x, y, 1, 3);
    p->ansi_bg = cell_pixel(x, y, 0, 3);
    p->truecolor_bg = cell_pixel(x, y, 0, 2);
    p->reverse_bg = cell_pixel(x, y, 2, 3);
    p->truecolor_ink = opaque_ink(x, y, 1, 2);
    p->reverse_ink = opaque_ink(x, y, 3, 3);
    glReadPixels(x+4*CW, y+3*CH, CW, CH, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    for (int i = 0; i < CW*CH*4; i += 4) p->concealed_diff += argb(pixels+i) != p->reverse_bg;
    for (int ack = 0; ack <= 1; ++ack) {
        int row = ack ? 4 : 0;
        glReadPixels(x, y+row*CH, CW*6, CH, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        for (size_t i = 0; i < sizeof pixels; i += 4) {
            if (ack) p->ack_ink += pixels[i+3] == 255 && argb(pixels+i) != p->clear;
            else {
                p->ink += pixels[i+3] == 255;
                p->edges += pixels[i+3] > (p->clear >> 24) && pixels[i+3] < 255;
            }
        }
    }
    glReadPixels(x, y+8*CH, CW, CH, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    for (int y = 0; y < CH; ++y) for (int x = 0; x < CW; ++x) {
        uint32_t ink = argb(pixels+(y*CW+x)*4);
        if (ink == p->clear) continue;
        ++p->echo_pixels;
        uint32_t alpha = ink >> 24;
        if (alpha > p->echo_alpha) p->echo_alpha = alpha;
        if (!p->echo_y && alpha == 255) p->echo_y = (uint32_t)y+1;
    }
}

#endif

int st_gpu_draw(uintptr_t gpu, int slot, const struct Grid *grid, const struct Paint *cells,
                uint32_t clear, const struct Cursor *cursor, int reexport, const struct Overlay *overlay, int overlay_count,
                struct Dma *dma)
{
    struct Gpu *g = (void *)gpu;
    struct Target *t = g->targets+slot;
    *dma = (struct Dma){.fd = -1};
    int cw = grid->cell.width, ch = grid->cell.height;
    int px = grid->inset.x, py = grid->inset.y;
    if (cw < MIN_CW || cw > MAX_CW || ch != 2*cw) return 0;
    int cols = grid->cols, count = cols*grid->rows;
    g->size = grid->size;
    if (!target(g, t, g->size)) { fprintf(stderr, "Striker: could not allocate GLES target\n"); return 0; }
    glBindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    glViewport(0, 0, g->size.width, g->size.height);
    float a = (clear>>24)/255.f;
    glClearColor(((clear>>16)&255)*a/255.f, ((clear>>8)&255)*a/255.f, (clear&255)*a/255.f, a);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, g->atlas);
    glDisable(GL_BLEND);
    for (int i = 0; i < count; ++i) if (cells[i].paper)
        solid(g, px+(i%cols)*cw, py+(i/cols)*ch, cw, ch, cells[i].paper);
    submit(g);
    glEnable(GL_BLEND);
    const uint32_t cursor_paper = 0xffd0d0d0, cursor_ink = 0xff203044;
    int block = -1;
    if (cursor->trail_alpha) cursor_tail(g, cursor->corners, cursor->trail_alpha);
    if (cursor->filled) {
        block = (cursor->y-py)/ch*cols + (cursor->x-px)/cw;
        solid(g, cursor->x, cursor->y, cursor->w, cursor->h, cursor_paper);
    }
    for (int i = 0; i < count; ++i) {
        const struct Paint *cell = cells+i;
        int col = i%cols;
        if (!cell->width || cell->width > 2 || !cell->glyph || (cell->width == 2 && col == cols-1)) continue;
        int x = px+col*cw, y = py+(i/cols)*ch;
        if (i == block) {
            struct Paint ink = *cell;
            ink.ink = (cell->ink & 0xff000000) | (cursor_ink & 0x00ffffff);
            cell_ink(g, x, y, cw, &ink);
        } else cell_ink(g, x, y, cw, cell);
    }
    if (block > 0 && block < count && block%cols && !cells[block].width && cells[block-1].width == 2 && cells[block-1].glyph) {
        struct Paint ink = cells[block-1];
        ink.ink = (ink.ink & 0xff000000) | (cursor_ink & 0x00ffffff);
        submit(g);
        glEnable(GL_SCISSOR_TEST);
        glScissor(cursor->x, cursor->y, cursor->w, cursor->h);
        solid(g, cursor->x, cursor->y, cursor->w, cursor->h, cursor_paper);
        cell_ink(g, cursor->x-cw, cursor->y, cw, &ink);
        submit(g);
        glDisable(GL_SCISSOR_TEST);
    }
    if (!cursor->filled && cursor->w > 0)
        solid(g, cursor->x, cursor->y, cursor->w, cursor->h, cursor_paper);
    for (int i = 0; i < overlay_count; ++i) overlay_item(g, overlay+i);
    submit(g);
    /* No GPU fences or GL locks on the Wayland/PTY thread. */
    glFinish();
    GLenum error = glGetError();
    if (error != GL_NO_ERROR) { fprintf(stderr, "Striker: GLES error %#x\n", error); return 0; }
    if (!t->exported || reexport) {
        EGLuint64KHR modifier;
        int format, planes, stride, offset, fd = -1;
        if (!g->query_image(g->dpy, t->image, &format, &planes, &modifier) || planes != 1 ||
            !g->export_image(g->dpy, t->image, &fd, &stride, &offset) || fd < 0) {
            fprintf(stderr, "Striker: single-plane dma-buf export failed (EGL %#x)\n", eglGetError());
            st_close_fd(fd);
            return 0;
        }
        *dma = (struct Dma){fd, (uint32_t)format, (uint32_t)stride, (uint32_t)offset,
                           (uint32_t)(modifier>>32), (uint32_t)modifier};
        t->exported = 1;
    }
    return 1;
}

#ifndef STRIKER_RELEASE
uintptr_t st_gpu_open_probe(uintptr_t fonts)
{
    struct Gpu *g = (void *)st_gpu_open(fonts);
    if (g) fprintf(stderr, "EGL: %s | GPU: %s | %s\n", eglQueryString(g->dpy, EGL_VENDOR),
                   (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION));
    return (uintptr_t)g;
}

int st_gpu_draw_probe(uintptr_t gpu, int slot, const struct Grid *grid, const struct Paint *cells,
                      uint32_t clear, const struct Cursor *cursor, int reexport, const struct Overlay *overlay, int overlay_count,
                      struct Dma *dma, struct Probe *probe, uint32_t *sample)
{
    if (!st_gpu_draw(gpu, slot, grid, cells, clear, cursor, reexport, overlay, overlay_count, dma)) return 0;
    *probe = (struct Probe){0};
    int native = grid->cell.width == CW && grid->cols == COLS && grid->rows == ROWS;
    if (native) read_probe(probe, grid);
    int x = native ? grid->inset.x+SAMPLE_X*CW : 0, y = native ? grid->inset.y+SAMPLE_Y*CH : 0;
    if (x+SAMPLE_W <= grid->size.width && y+SAMPLE_H <= grid->size.height) {
        uint8_t rgba[SAMPLE_W*SAMPLE_H*4];
        glReadPixels(x, y, SAMPLE_W, SAMPLE_H, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        for (int i = 0; i < SAMPLE_W*SAMPLE_H; ++i) sample[i] = argb(rgba+4*i);
    }
    GLenum error = glGetError();
    if (error == GL_NO_ERROR) return 1;
    fprintf(stderr, "Striker: GLES readback error %#x\n", error);
    st_close_fd(dma->fd);
    dma->fd = -1;
    return 0;
}
#endif
