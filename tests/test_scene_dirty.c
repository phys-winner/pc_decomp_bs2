/* android/render10/r10_scene_dirty.c on a small software renderer: random pictures of draws, copies, clears, uploads and changed
 * resources. After every whole copy the game asks for, the copy must equal the scene in every pixel, in every mode.
 * Usage: test_scene_dirty <mode 0..15> <seed> <pictures>   (tests/test_scene_dirty.py builds and runs it) */
#include <stdarg.h>
#ifndef TRACKER
#define TRACKER "r10_scene_dirty.c"
#endif
#include TRACKER

enum { W = 112, H = 80, TEXTURES = 5, BUFFERS = 9, VERTICES = 48, STRIDE = 32, BYTES = 4 + VERTICES * STRIDE + 16 };   /* buffers 5..8 are dynamic */
typedef struct { uint32_t px[H][W]; } picture;

static uint64_t rng;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)((rng >> 11) % n); }
static float frnd(float lo, float hi) { return lo + (hi - lo) * (float)rnd(1u << 20) / (float)(1u << 20); }
static int test_mode, noisy, differences_logged;
static uint64_t asked, wrong, partial_calls, whole_calls;

void void_log(const char *format, ...)
{
    if (strstr(format, "DIFFERENT picture")) ++differences_logged;
    if (!noisy) return;
    va_list a; va_start(a, format); vprintf(format, a); va_end(a); puts("");
}
int r10_env_int(const char *name, int fallback, int lo, int hi) { return strcmp(name, "BIOSHOCK_SCENE_DIRTY") ? fallback : test_mode; }
r10_backend r10_gles_backend;
r10_scene_area_t r10_area;

static const r10_format texel = { .name = "R11G11B10", .bytes = 4, .block = 1 };
static r10_resource texture[TEXTURES], buffers[BUFFERS], constants;       /* texture 0 = scene, 1 = its copy, 2 = another target, 3 = a texture, 4 = the back buffer */
static r10_view view[TEXTURES];
static uint8_t *home[BUFFERS];
uint8_t *test_memory;
r10_claim r10_claims[R10_CLAIMS];
static struct { int buffer; uint8_t bytes[BYTES]; } late_write = { -1 };   /* what a worker has not written yet when the tracker looks */
static float cb[64][4], cb_seen[64][4];                  /* what the GPU reads; what the tracker is shown */
static r10_shader vs, ps, gs;
static r10_layout layout;
static r10_state_object raster;
static uint16_t indices[256];
static r10_resource ib;
static uint64_t next_id = 1;
static float moved[3];                                   /* what a shader that is not in the list adds to the vertex */
static picture *pic(const r10_resource *r) { return (picture *)r->be; }

static uint32_t paint = 1, shader_row;                   /* 0: the shader moves the vertex */
static int shader_wave, shader_fog;                      /* the shader is the water's, the fog plane's */
static const particle_vs *shader_particle;

/* ------------------------------------------------------------------ the renderer */
static float shake(float v) { return v * (1.0f + ((float)rnd(3) - 1.0f) * 0x1p-23f); }
static float before[4];                                  /* the last vertex before the matrix */
static void vertex(r10_device *d, uint32_t index, uint32_t row, int rigid, double out[3])
{
    const r10_element *e = &layout.el[0];
    const uint8_t *p = home[d->st.vb[e->slot].buf - buffers] + d->st.vb[e->slot].offset + e->offset + (size_t)index * d->st.vb[e->slot].stride;
    float v[4] = { 0, 0, 0, 1 };
    if (e->format == 10) { uint16_t h[4]; memcpy(h, p, 8); for (int k = 0; k < 4; ++k) v[k] = half_float(h[k]); }
    else memcpy(v, p, e->format == 6 ? 12 : 16);
    if (!rigid) for (int k = 0; k < 3; ++k) v[k] += moved[k];
    if (shader_wave) {
        float s[2];
        for (int k = 0; k < 2; ++k) s[k] = (sinf(shake(shake(v[k] * cb[44][0]) * cb[45][k])) + ((float)rnd(3) - 1.0f) * 0x1p-11f) * cb[45][2 + k];
        v[2] = shake(shake(shake(s[1]) + shake(s[0])) + v[2]);
    }
    if (shader_fog) {
        float side = rnd(2) ? 20.0f : -20.0f;
        const float n[3] = { cb[17][3], cb[18][0], cb[18][1] };
        for (int k = 0; k < 3; ++k) v[k] = shake(shake(n[k] * side) + v[k]);
    }
    if (shader_particle) {
        const particle_vs *s = shader_particle;
        if (0 < cb[s->gate / 4][s->gate & 3]) {
            float u = rnd(3) ? (float)rnd(2) : frnd(0, 1);
            for (int k = 0; k < 3; ++k) v[k] = shake(shake(u * cb[s->push][k]) + v[k]);
        }
        if (s->across) {
            const uint8_t *at[2];
            for (int j = 0; j < 2; ++j) { const r10_element *x = &layout.el[1 + j]; at[j] = home[d->st.vb[x->slot].buf - buffers] + d->st.vb[x->slot].offset + x->offset + (size_t)index * d->st.vb[x->slot].stride; }
            float size[2], corner[4];
            int16_t raw[4];
            memcpy(size, at[0], 8); memcpy(raw, at[1], 8);
            for (int k = 0; k < 4; ++k) corner[k] = raw[k] == -32768 ? -1 : raw[k] / 32767.0f;
            float a = shake((1 - 2 * corner[3]) * size[1]), b = shake((2 * corner[2] - 1) * size[0]), t = shake((corner[0] + 1) * 3.14159f);
            float sine = sinf(t) + ((float)rnd(3) - 1.0f) * 0x1p-11f, cosine = cosf(t) + ((float)rnd(3) - 1.0f) * 0x1p-11f;
            for (int k = 0; k < 3; ++k) {
                float p = shake(shake(cosine * cb[s->across + 1][k]) + shake(sine * cb[s->across][k])), q = shake(shake(cosine * cb[s->across][k]) - shake(sine * cb[s->across + 1][k]));
                v[k] = shake(shake(a * q) + v[k]);
                v[k] = shake(shake(b * p) + v[k]);
            }
        }
    }
    memcpy(before, v, sizeof before);
    float c[4];
    for (int i = 0; i < 4; ++i) { float s = 0; for (int k = 0; k < 4; ++k) s = shake(s + shake(cb[row + (uint32_t)i][k] * v[k])); c[i] = s; }
    const r10_viewport *vp = &d->st.viewport[0];
    double grid = c[3] > 0 ? c[3] / 256.0 : 0;           /* the sub-pixel grid of the rasterizer */
    out[0] = (double)c[0] * vp->w / 2 + (double)c[3] * (vp->x + vp->w / 2.0) + grid * ((double)rnd(3) - 1);
    out[1] = -(double)c[1] * vp->h / 2 + (double)c[3] * (vp->y + vp->h / 2.0) + grid * ((double)rnd(3) - 1);
    out[2] = c[3];
}
static void triangle(r10_device *d, double v[3][3])
{
    double e[3][3];                                      /* p = sum of e[i] * vertex i for the pixel p = (x, y, 1): inside if all e >= 0 */
    for (int i = 0; i < 3; ++i) {
        const double *a = v[(i + 1) % 3], *b = v[(i + 2) % 3];
        e[i][0] = a[1] * b[2] - a[2] * b[1]; e[i][1] = a[2] * b[0] - a[0] * b[2]; e[i][2] = a[0] * b[1] - a[1] * b[0];
    }
    double det = v[0][0] * e[0][0] + v[0][1] * e[0][1] + v[0][2] * e[0][2];
    if (det == 0) return;
    const r10_viewport *vp = &d->st.viewport[0];
    for (int y = vp->y < 0 ? 0 : vp->y; y < H && y < vp->y + (int)vp->h; ++y) for (int x = vp->x < 0 ? 0 : vp->x; x < W && x < vp->x + (int)vp->w; ++x) {
        int in = 1;
        for (int i = 0; i < 3 && in; ++i) in = (e[i][0] * (x + 0.5) + e[i][1] * (y + 0.5) + e[i][2]) / det >= 0;
        if (in) for (uint32_t t = 0; t < d->st.rtv_count; ++t) if (d->st.rtv[t]) pic(d->st.rtv[t]->res)->px[y][x] = paint;
    }
}
static void m_draw(r10_device *d, const r10_draw *dr)
{
    ++paint;
    if (late_write.buffer >= 0) { memcpy(home[late_write.buffer], late_write.bytes, BYTES); late_write.buffer = -1; }
    uint32_t row = shader_row;
    double v[256][3];
    int broken = 0;
    for (uint32_t n = 0; n < dr->instances; ++n) {
        for (uint32_t i = 0; i < dr->count; ++i) {
            vertex(d, dr->indexed ? (uint32_t)(indices[dr->first + i] + dr->base_vertex) : dr->first + i, row ? row : 11, row != 0, v[i]);
            v[i][0] += n * 9.0 * v[i][2];
            broken |= !isfinite(v[i][0]) || !isfinite(v[i][1]) || !isfinite(v[i][2]);
        }
        if (broken) {                                    /* no number: the GPU may draw anything */
            for (uint32_t t = 0; t < d->st.rtv_count; ++t) if (d->st.rtv[t]) for (int i = 0; i < 40; ++i) pic(d->st.rtv[t]->res)->px[rnd(H)][rnd(W)] = paint;
            return;
        }
        if (d->st.topology == 4) for (uint32_t i = 0; i + 2 < dr->count; i += 3) triangle(d, v + i);
        else if (d->st.topology == 5) for (uint32_t i = 0; i + 2 < dr->count; ++i) triangle(d, v + i);
        else for (uint32_t i = 0; i < dr->count; ++i) if (v[i][2] > 0) { /* points of 9 pixels */
            int x = (int)(v[i][0] / v[i][2]), y = (int)(v[i][1] / v[i][2]);
            for (int b = y - 4; b <= y + 4; ++b) for (int a = x - 4; a <= x + 4; ++a) if (a >= 0 && a < W && b >= 0 && b < H)
                for (uint32_t t = 0; t < d->st.rtv_count; ++t) if (d->st.rtv[t]) pic(d->st.rtv[t]->res)->px[b][a] = paint;
        }
    }
}
static void m_copy(r10_device *d, r10_resource *dst, uint32_t ds, uint32_t x, uint32_t y, uint32_t z, r10_resource *src, uint32_t ss, const uint32_t *b)
{
    uint32_t l = b ? b[0] : 0, t = b ? b[1] : 0, r = b ? b[3] : W, bottom = b ? b[4] : H;
    if (l >= r || t >= bottom || r > W || bottom > H || x + (r - l) > W || y + (bottom - t) > H) { printf("copy outside the picture\n"); exit(2); }
    if (b) ++partial_calls; else ++whole_calls;
    for (uint32_t i = t; i < bottom; ++i) memmove(&pic(dst)->px[y + i - t][x], &pic(src)->px[i][l], 4 * (r - l));
}
static void fill(r10_resource *r, uint32_t v) { for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) pic(r)->px[y][x] = v; }
static void m_update(r10_device *d, r10_resource *r, uint32_t s, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t row, uint32_t slice)
{
    if (r->desc.dim == R10_DIM_BUFFER) { memcpy(home[r - buffers] + x, data, w); return; }
    for (uint32_t i = 0; i < h; ++i) memcpy(&pic(r)->px[y + i][x], (const uint8_t *)data + i * row, 4 * w);
}
static void m_resolve(r10_device *d, r10_resource *dst, uint32_t a, r10_resource *src, uint32_t b) { m_copy(d, dst, 0, 0, 0, 0, src, 0, NULL); }
static void m_mips(r10_device *d, r10_view *v) { pic(v->res)->px[3][3] = ++paint; }
static void m_clear(r10_device *d, r10_view *v, const float c[4]) { fill(v->res, ++paint); }
static void m_clear_dsv(r10_device *d, r10_view *v, uint32_t f, float z, uint8_t s) { }
static void m_destroy(r10_device *d, r10_resource *r) { }
static int m_store(r10_device *d, r10_resource *r) { fill(r, ++paint); return 1; }
static int m_upscale(r10_device *d, int mode, r10_resource *bb, uint32_t w, uint32_t h, float s) { fill(bb, ++paint); return 1; }
static uint32_t m_present(r10_device *d, r10_resource *bb, uint32_t i) { ++d->frame; return 0; }
r10_backend r10_vulkan_backend = { .name = "test", .draw = m_draw, .copy = m_copy, .resource_update = m_update, .resolve = m_resolve, .generate_mips = m_mips,
    .clear_rtv = m_clear, .clear_dsv = m_clear_dsv, .resource_destroy = m_destroy, .resource_store = m_store, .upscale = m_upscale, .present = m_present };

const uint8_t *r10_vk_constants(r10_resource *r) { memcpy(cb_seen, cb, sizeof cb); memset((uint8_t *)cb_seen + r->desc.width, 0, sizeof cb - r->desc.width); return (const uint8_t *)cb_seen; }
const uint8_t *r10_vk_static_bytes(r10_resource *r) { return home[r - buffers]; }
static struct { picture two[2]; int busy, wait; } reads[R10_VK_PAIR_READS];
int r10_vk_pair_read(r10_resource *a, r10_resource *b)
{
    for (int i = 0; i < R10_VK_PAIR_READS; ++i) if (!reads[i].busy) { reads[i].busy = 1; reads[i].wait = (int)rnd(3); reads[i].two[0] = *pic(a); reads[i].two[1] = *pic(b); return i; }
    return -1;
}
const uint8_t *r10_vk_pair_ready(int t) { return reads[t].wait-- > 0 ? NULL : (const uint8_t *)reads[t].two; }
void r10_vk_pair_free(int t) { reads[t].busy = 0; }
/* The OpenGL ES side is not run here. */
r10_backend r10_gles_backend;
int r10_gles_mali(void) { return 0; }
const uint8_t *r10_gles_constants(r10_resource *r) { return NULL; }
const uint8_t *r10_gles_static_bytes(r10_resource *r) { return NULL; }
int r10_gles_pair_read(r10_resource *a, r10_resource *b) { return -1; }
const uint8_t *r10_gles_pair_ready(int t) { return NULL; }
void r10_gles_pair_free(int t) { }

/* ------------------------------------------------------------------ the game */
static void make_texture(int i)
{
    r10_resource *r = &texture[i];
    void *be = r->be ? r->be : calloc(1, sizeof(picture));
    *r = (r10_resource){ .desc = { R10_DIM_TEXTURE2D, W, H, 1, 1, 1, 26, 1, 0, D3D10_USAGE_DEFAULT, i == 3 ? D3D10_BIND_SHADER_RESOURCE : D3D10_BIND_SHADER_RESOURCE | D3D10_BIND_RENDER_TARGET, 0, 0 },
                         .fmt = &texel, .store = &texel, .subresources = 1, .be = be, .is_backbuffer = i == 4 };
    r->obj.id = next_id++;
    fill(r, ++paint);
    view[i].res = r;
}
static uint16_t to_half(float f)
{
    uint32_t b; memcpy(&b, &f, 4);
    int e = (int)(b >> 23 & 255) - 127 + 15;
    return (uint16_t)((b >> 16 & 0x8000) | (e <= 0 ? 0 : e >= 31 ? 0x7BFF : (uint32_t)e << 10 | (b >> 13 & 1023)));
}
static float origin[BUFFERS][3];
static void mesh(int i, uint8_t *out)
{
    static const uint32_t formats[3] = { 10, 6, 2 };
    uint32_t format = i > 5 ? 6 : formats[i % 3];
    float size = frnd(0.1f, 2.5f), flat = rnd(2) ? 1.0f : 0.01f, w = i == 2 && rnd(2) ? 2.0f : 1.0f;
    for (int k = 0; k < 3; ++k) origin[i][k] = format == 10 ? 0 : rnd(3) ? 0 : rnd(2) ? frnd(-60000, 60000) : frnd(-2e6f, 2e6f);   /* some meshes lie far from their zero point */
    for (uint32_t v = 0; v < VERTICES; ++v) {
        float p[4] = { origin[i][0] + frnd(-size, size), origin[i][1] + frnd(-size, size), origin[i][2] + frnd(-size, size) * flat, i == 2 ? w * (rnd(2) ? 1.0f : 1.5f) : 1.0f };
        uint8_t *at = out + 4 + v * STRIDE;
        float half[2] = { rnd(3) ? frnd(-2, 2) : 0.3f, rnd(3) ? frnd(-2, 2) : 0.3f };    /* v4 and v5 of the sprites */
        int16_t corner[4] = { (int16_t)(rnd(65536) - 32768), 0, (int16_t)(rnd(8) ? 32767 * rnd(2) : rnd(65536) - 32768), (int16_t)(rnd(8) ? 32767 * rnd(2) : rnd(65536) - 32768) };
        if (!rnd(3000)) half[rnd(2)] = rnd(2) ? NAN : INFINITY;
        memcpy(at + 16, half, 8); memcpy(at + 24, corner, 8);
        if (format == 10) { uint16_t h[4]; for (int k = 0; k < 4; ++k) h[k] = to_half(p[k]); memcpy(at, h, 8); }
        else memcpy(at, p, format == 6 ? 12 : 16);
    }
}
static void camera(uint32_t row, int vb)
{
    float a = frnd(0, 6.3f), s = sinf(a), c = cosf(a), zoom = frnd(0.8f, 2.0f), z = rnd(4) ? frnd(2, 25) : frnd(-3, 3), x = frnd(-1, 1) * z, y = frnd(-1, 1) * z;
    float turn[3][3] = { { c, 0, s }, { s * s, c, -s * c }, { -s * c, s, c * c } }, at[3] = { x, y, z };
    for (int i = 0; i < 3; ++i) {
        float t = at[i];
        for (int k = 0; k < 3; ++k) t -= turn[i][k] * origin[vb][k];
        float line[4] = { turn[i][0], turn[i][1], turn[i][2], t };
        for (int k = 0; k < 4; ++k) {
            if (i < 2) cb[row + (uint32_t)i][k] = line[k] * zoom;
            else { cb[row + 2][k] = line[k] * 0.9f - (k == 3 ? 0.2f : 0); cb[row + 3][k] = line[k]; }
        }
    }
}
/* draw_box() alone: every vertex, as the shader moves it, lies in the box. reach: how often one comes close to the box's end */
static uint64_t box_checks, reached[3], box_wrong;
static void box_alone(r10_device *d, const r10_draw *dr)
{
    float m[4][4], mn[4], mx[4];
    int late = 0, kind = shader_fog ? 0 : shader_particle && shader_particle->across ? 1 : 2;
    if (late_write.buffer >= 0 || draw_box(d, dr, m, mn, mx, &late)) return;
    ++box_checks;
    for (int i = 0; i < 60; ++i) {
        double out[3];
        uint32_t n = rnd(dr->count);
        vertex(d, dr->indexed ? (uint32_t)(indices[dr->first + n] + dr->base_vertex) : dr->first + n, shader_row, 1, out);
        for (int k = 0; k < 4; ++k) {
            if (!(before[k] >= mn[k] && before[k] <= mx[k]) && box_wrong++ < 3) printf("  vertex shader %016llx: %c = %g is outside of %g..%g\n", (unsigned long long)vs.hash, "xyzw"[k], before[k], mn[k], mx[k]);
            float slack = (mx[k] - mn[k]) * 0.02f;
            reached[kind] += k < 3 && mx[k] - mn[k] > 0.1f && (before[k] < mn[k] + slack || before[k] > mx[k] - slack);
        }
    }
}
static void one_draw(r10_device *d)
{
    r10_state *st = &d->st;
    uint32_t row = rnd(5) ? 11 : 10;
    vs.hash = row == 11 ? rigid_vs_11[rnd(sizeof rigid_vs_11 / 8)] : rigid_vs_10[rnd(sizeof rigid_vs_10 / 8)];
    shader_row = row;
    if (!rnd(12)) { vs.hash ^= 1; row = 11; shader_row = 0; for (int k = 0; k < 3; ++k) moved[k] = frnd(-3, 3); }
    shader_wave = shader_fog = 0;
    shader_particle = NULL;
    if (!rnd(5)) {
        vs.hash = water_vs_11[rnd(sizeof water_vs_11 / 8)];
        row = shader_row = 11;
        shader_wave = 1;
    }
    else if (!rnd(4)) {
        row = shader_row = 11;
        if (!rnd(6)) { shader_fog = 1; vs.hash = fog_vs_11[0]; }
        else { shader_particle = &particle_vs_11[rnd(sizeof particle_vs_11 / sizeof particle_vs_11[0])]; vs.hash = shader_particle->hash; }
    }
    for (int k = 16; k < 64; ++k) for (int i = 0; i < 4; ++i) cb[k][i] = frnd(-2, 2);
    if (shader_fog) { cb[17][3] = frnd(-0.1f, 0.1f); cb[18][0] = frnd(-0.1f, 0.1f); cb[18][1] = frnd(-0.1f, 0.1f); if (!rnd(25)) cb[18][rnd(2)] = NAN; }
    if (shader_particle && !rnd(20)) cb[rnd(2) ? shader_particle->push : shader_particle->across ? shader_particle->across + rnd(2) : shader_particle->push][rnd(3)] = rnd(2) ? NAN : INFINITY;
    if (shader_particle && !rnd(20)) cb[shader_particle->gate / 4][shader_particle->gate & 3] = rnd(2) ? NAN : 0;
    if (shader_wave) for (int k = 0; k < 64; ++k) if (k != 45) cb[k][0] = frnd(-9, 9); /* the other registers hold something else in every draw */
    if (shader_wave) { cb[45][0] = frnd(-9, 9); cb[45][1] = frnd(-9, 9); cb[45][2] = rnd(4) ? frnd(-3, 3) : 0; cb[45][3] = rnd(4) ? frnd(-3, 3) : 0; }
    if (shader_wave && !rnd(25)) { static const float none[3] = { NAN, INFINITY, -INFINITY }; if (rnd(5)) cb[45][rnd(4)] = none[rnd(3)]; else cb[44][0] = none[rnd(3)]; }
    constants.desc.width = rnd(30) ? sizeof cb : 16 * 45;
    if (shader_particle && !rnd(10)) constants.desc.width = 16 * (shader_particle->across ? shader_particle->across + 1 : shader_particle->push);
    if (shader_fog && !rnd(10)) constants.desc.width = 16 * 18;
    for (uint32_t k = constants.desc.width / 16; k < 64; ++k) for (int i = 0; i < 4; ++i) if (shader_particle || shader_fog) cb[k][i] = frnd(-3, 3);   /* not shown to the tracker */
    int b = shader_particle || shader_fog ? 5 + (int)rnd(4) : (int)rnd(BUFFERS);
    if (shader_particle && !rnd(12)) b = (int)rnd(5);
    static const uint32_t formats[3] = { 10, 6, 2 };
    layout.count = 1;
    layout.el[0] = (r10_element){ 0, b > 5 ? 6 : formats[b % 3], (uint32_t)b, 0, 0, 0 };
    layout.count = 3;
    layout.el[1] = (r10_element){ 4, 16, (uint32_t)b, 16, 0, 0 };
    layout.el[2] = (r10_element){ 5, 13, (uint32_t)b, 24, 0, 0 };
    if (!rnd(12)) layout.el[1 + rnd(2)].slot = 5 + rnd(4);
    for (int i = 0; i < BUFFERS; ++i) { st->vb[i].buf = &buffers[i]; st->vb[i].stride = STRIDE; st->vb[i].offset = 4; }
    camera(row, b);
    ++constants.version;
    st->topology = rnd(4) ? 4 : rnd(12) ? 5 : 1;
    raster.d.raster.fill = 3;
    st->viewports = 1;
    st->viewport[0] = (r10_viewport){ 0, 0, W, H, 0, 1 };
    if (!rnd(8)) st->viewport[0] = (r10_viewport){ (int32_t)rnd(60) - 5, (int32_t)rnd(40) - 5, 20 + rnd(60), 20 + rnd(50), 0, 1 };
    st->rtv_count = 1; st->rtv[0] = &view[0];
    if (!rnd(12)) st->rtv[0] = &view[1 + rnd(2)];
    if (!rnd(12)) { st->rtv_count = 2; st->rtv[1] = &view[1 + rnd(2)]; }
    if (!rnd(20)) { st->rtv_count = 2; st->rtv[1] = st->rtv[0]; st->rtv[0] = &view[2]; }
    r10_draw dr = { .indexed = (int)rnd(2), .count = 3 * (1 + rnd(5)), .instances = rnd(15) ? 1 : 2 };
    if (dr.indexed) {
        dr.first = rnd(256 - 40);
        dr.base_vertex = (int32_t)rnd(9);
        dr.index_lo = ~0u;
        for (uint32_t i = 0; i < dr.count; ++i) { uint32_t v = indices[dr.first + i]; if (v < dr.index_lo) dr.index_lo = v; if (v + 1 > dr.index_hi) dr.index_hi = v + 1; }
        dr.vertex_lo = dr.index_lo + (uint32_t)dr.base_vertex; dr.vertex_hi = dr.index_hi + (uint32_t)dr.base_vertex;
    } else { if (shader_wave) dr.count = 30; dr.first = rnd(VERTICES - dr.count); dr.vertex_lo = dr.first; dr.vertex_hi = dr.first + dr.count; }
    ++d->stats.draws;
    if (b >= 5 && !rnd(10)) {                            /* a worker writes a part of the buffer: this draw's, or another one */
        uint32_t lo = 4 + dr.vertex_lo * STRIDE, hi = 4 + dr.vertex_hi * STRIDE;
        r10_claim *c = &r10_claims[rnd(R10_CLAIMS)];
        buffers[b].pending = 1;
        if (rnd(2)) {
            *c = (r10_claim){ &buffers[b], lo + rnd((hi - lo) / 2), hi + rnd(100) };
            late_write.buffer = b;
            memcpy(late_write.bytes, home[b], BYTES);
            for (uint32_t i = c->lo; i < hi; ++i) home[b][i] = 0;
        } else *c = (r10_claim){ &buffers[b], hi, hi + 1 + rnd(100) };
    }
    if (test_mode & 8 && test_mode & 3 && shader_row && !(shader_wave && !water) && copy_number < copies_before) box_alone(d, &dr);
    d->be->draw(d, &dr);
    if (buffers[b].pending) { buffers[b].pending = 0; memset(r10_claims, 0, sizeof r10_claims); }
}
static void scene_copy(r10_device *d)
{
    d->be->copy(d, &texture[1], 0, 0, 0, 0, &texture[0], 0, NULL);
    ++asked;
    if (memcmp(texture[0].be, texture[1].be, sizeof(picture))) {
        if (wrong++ < 3) for (int y = 0, n = 0; y < H && n < 1; ++y) for (int x = 0; x < W && n < 1; ++x) if (pic(&texture[0])->px[y][x] != pic(&texture[1])->px[y][x])
            { printf("  picture %llu: the copy differs, first at %d,%d\n", (unsigned long long)d->frame, x, y); ++n; }
        memcpy(texture[1].be, texture[0].be, sizeof(picture));
    }
}
static void other(r10_device *d)
{
    static uint32_t data[H * W];
    for (int i = 0; i < 64; ++i) data[rnd(H * W)] = ++paint;
    r10_resource *any = &texture[rnd(4)];
    uint32_t x = rnd(W - 20), y = rnd(H - 20), box[6] = { x, y, 0, x + 1 + rnd(19), y + 1 + rnd(19), 1 };
    float zero[4] = { 0 };
    switch (rnd(12)) {
    case 0: d->be->clear_rtv(d, &view[rnd(3)], zero); break;
    case 1: d->be->resource_update(d, any, 0, x, y, 0, 1 + rnd(19), 1 + rnd(19), 1, data, W * 4, 0); break;
    case 2: d->be->copy(d, any, 0, rnd(W - 20), rnd(H - 20), 0, &texture[3], 0, box); break;
    case 3: d->be->copy(d, any, 0, 0, 0, 0, any == &texture[2] ? &texture[3] : &texture[2], 0, NULL); break;
    case 4: d->be->resolve(d, any, 0, any == &texture[2] ? &texture[3] : &texture[2], 0); break;
    case 5: d->be->generate_mips(d, &view[rnd(4)]); break;
    case 6: { int i = (int)rnd(3); d->be->resource_destroy(d, &texture[i]); make_texture(i); break; }        /* the same address again */
    case 7: d->be->resource_store(d, any); break;
    case 8: r10_area = rnd(2) ? (r10_scene_area_t){ W / 2, H / 2, W, H } : (r10_scene_area_t){ 0 }; break;
    case 9: d->be->clear_dsv(d, &view[2], 1, 1, 0); break;
    default: {                                           /* new vertices in a buffer; a dynamic one gets them without a call of the backend */
        int i = (int)rnd(BUFFERS);
        uint8_t bytes[BYTES];
        memcpy(bytes, home[i], sizeof bytes);
        mesh(i, bytes);
        if (buffers[i].desc.usage == D3D10_USAGE_DYNAMIC) memcpy(home[i], bytes, sizeof bytes);
        else { ++buffers[i].version; d->be->resource_update(d, &buffers[i], 0, 0, 0, 0, sizeof bytes, 1, 1, bytes, 0, 0); }
    } }
}
/* wave_height() alone: angles at which both sines are close to 1 or -1 must stay below it, and come close to it */
static int wave_alone(void)
{
    int close = 0;
    for (int n = 0; n < 200000; ++n) {
        float at[2][4] = { { frnd(-9, 9) }, { frnd(-9, 9), frnd(-9, 9), frnd(-100, 100), frnd(-100, 100) } }, v[2], s[2], z = frnd(-1000, 1000);
        for (int k = 0; k < 2; ++k) {
            float f = at[0][0] * at[1][k];
            v[k] = fabsf(f) < 0.01f ? 0 : (1.5707963f + 3.1415927f * (float)((int)rnd(20) - 10)) / f;
            s[k] = (sinf(shake(shake(v[k] * at[0][0]) * at[1][k])) + ((float)rnd(3) - 1.0f) * 0x1p-11f) * at[1][2 + k];
        }
        double moved_by = fabs((double)shake(shake(shake(s[1]) + shake(s[0])) + z) - z);
        float height = wave_height(at, fabsf(v[0]), fabsf(v[1]), fabsf(z));
        if (!(moved_by <= height)) { printf("wave %g above its bound %g\n", moved_by, height); return 0; }
        close += moved_by > 0.98 * height;
    }
    if (close < 1000) printf("only %d waves close to the bound\n", close);
    return close >= 1000;
}
/* cut_box() alone: every point of the box that can be seen lies between its sides, and they are not much too far away */
static int cut_alone(void)
{
    int cut = 0, empty = 0, tight = 0, camera_in = 0, given_up = 0;
    for (int n = 0; n < 15000; ++n) {
        int vb = (int)rnd(BUFFERS);
        origin[vb][0] = rnd(2) ? 0 : frnd(-60000, 60000); origin[vb][1] = rnd(2) ? 0 : frnd(-60000, 60000); origin[vb][2] = 0;
        camera(11, vb);
        float mn[4], mx[4], m[4][4], at[4], big = rnd(3) ? 3 : 40;
        for (int k = 0; k < 3; ++k) { float a = frnd(-big, big), b = rnd(6) ? frnd(-big, big) : a; mn[k] = origin[vb][k] + fminf(a, b); mx[k] = origin[vb][k] + fmaxf(a, b); }
        mn[3] = mx[3] = 1;
        memcpy(m, cb[11], sizeof m);
        /* the camera: w = x = y = 0; its place comes from the turned matrix, whose lines are orthogonal */
        int in = 1;
        for (int k = 0; k < 3; ++k) {
            double p = 0;
            for (int i = 0; i < 3; ++i) { const float *line = m[i == 2 ? 3 : i]; double len = (double)line[0] * line[0] + (double)line[1] * line[1] + (double)line[2] * line[2]; p -= line[k] * (double)line[3] / len; }
            in &= p >= mn[k] && p <= mx[k];
        }
        int why = cut_box(m, mn, mx, at);
        if (in) { ++camera_in; if (!why) { printf("the camera is in the box, but it was cut\n"); return 0; } continue; }
        if (why) { ++given_up; continue; }
        double seen[4] = { 9, 9, -9, -9 };
        for (int i = 0; i < 400; ++i) {
            double v[3], c[3];
            for (int k = 0; k < 3; ++k) v[k] = mn[k] + (mx[k] - mn[k]) * (rnd(3) ? (double)frnd(0, 1) : (double)rnd(2));
            for (int j = 0; j < 3; ++j) { const float *line = m[j == 2 ? 3 : j]; c[j] = line[0] * v[0] + line[1] * v[1] + line[2] * v[2] + line[3]; }
            if (!(c[2] > 0) || fabs(c[0]) > c[2] || fabs(c[1]) > c[2]) continue;
            double x = c[0] / c[2], y = -c[1] / c[2];
            if (x < at[0] || x > at[2] || y < at[1] || y > at[3]) { printf("a visible point %g,%g is outside of %g,%g..%g,%g\n", x, y, at[0], at[1], at[2], at[3]); return 0; }
            seen[0] = fmin(seen[0], x); seen[1] = fmin(seen[1], y); seen[2] = fmax(seen[2], x); seen[3] = fmax(seen[3], y);
        }
        if (at[0] > at[2]) { ++empty; continue; }
        ++cut;
        tight += (at[2] - at[0]) * (at[3] - at[1]) < 1.5 * (seen[2] - seen[0]) * (seen[3] - seen[1]) + 0.02;
    }
    if (noisy) printf("cut %d, nothing to see %d, close %d, camera in %d, given up %d\n", cut, empty, tight, camera_in, given_up);
    if (cut < 5000 || empty < 1000 || camera_in < 200 || given_up > 200 || tight < cut * 0.75) { printf("cut %d, nothing to see %d, close %d, camera in %d, given up %d\n", cut, empty, tight, camera_in, given_up); return 0; }
    return 1;
}
int main(int argc, char **argv)
{
    test_mode = atoi(argv[1]);
    rng = 0x9E3779B97F4A7C15ull * (uint64_t)(atoi(argv[2]) + 1);
    int pictures = atoi(argv[3]);
    noisy = argc > 4;
    if (test_mode & 4 && !wave_alone()) return 7;
    if (test_mode & 8 && !cut_alone()) return 8;
    test_memory = calloc(1, 64 + BUFFERS * (BYTES + 64));
    static r10_device device;
    r10_device *d = &device;
    d->be = &r10_vulkan_backend;
    d->stream_fix = 1;
    for (int i = 0; i < TEXTURES; ++i) make_texture(i);
    for (int i = 0; i < BUFFERS; ++i) {
        buffers[i] = (r10_resource){ .desc = { R10_DIM_BUFFER, 4 + VERTICES * STRIDE }, .fmt = &texel, .shadow = 64 + (uint32_t)i * (BYTES + 64) };
        home[i] = test_memory + buffers[i].shadow;
        buffers[i].desc.usage = i >= 5 ? D3D10_USAGE_DYNAMIC : D3D10_USAGE_DEFAULT;
        if (i < 5) buffers[i].shadow = 0;
        buffers[i].obj.id = next_id++;
        mesh(i, home[i]);
    }
    for (int i = 0; i < 256; ++i) indices[i] = (uint16_t)rnd(VERTICES - 9);
    ib.desc.width = sizeof indices;
    constants.desc.width = sizeof cb;
    d->st.ib = &ib; d->st.ib_format = 57;
    d->st.vs.shader = &vs; d->st.ps.shader = &ps; d->st.vs.cb[0] = &constants; d->st.layout = &layout; d->st.raster = &raster;
    uint64_t checked_all = 0, different_all = 0, part_all = 0, none_all = 0, pixels = 0, full = 0, waves_all = 0, live_all = 0, cuts_all = 0;
    r10_scene_dirty_install(d);
    for (int f = 0; f < pictures; ++f) {
        int steps = 10 + (int)rnd(60);
        r10_area = (r10_scene_area_t){ 0 };
        for (int i = 0; i < steps; ++i) {
            uint32_t k = rnd(40);
            if (k < 25) one_draw(d);
            else if (k < 39) scene_copy(d);
            else other(d);
        }
        if (!rnd(4)) d->be->upscale(d, 1, &texture[4], W, H, 0);
        if (sum.frames >= 598) { checked_all += sum.checked; different_all += sum.different; part_all += sum.part; none_all += sum.none; pixels += sum.pixels; full += sum.full; waves_all += sum.waves; live_all += sum.live; cuts_all += sum.cuts; memset(&sum, 0, sizeof sum); }
        d->be->present(d, &texture[4], 1);
    }
    checked_all += sum.checked; different_all += sum.different; part_all += sum.part; none_all += sum.none; pixels += sum.pixels; full += sum.full; waves_all += sum.waves; live_all += sum.live; cuts_all += sum.cuts;
    printf("mode %d seed %s: %llu copies asked, %llu rectangles, %llu left out, %.0f %% of the pixels, %llu compared, %llu reported different, %llu water, %llu live, %llu cut, %llu WRONG\n", test_mode, argv[2],
           (unsigned long long)asked, (unsigned long long)part_all, (unsigned long long)none_all, full ? 100.0 * (double)pixels / (double)full : 100.0,
           (unsigned long long)checked_all, (unsigned long long)different_all, (unsigned long long)waves_all, (unsigned long long)live_all, (unsigned long long)cuts_all, (unsigned long long)wrong);
    if (wrong) return 1;
    shape s;
    if (test_mode < 8 && test_mode && (listed(particle_vs_11[0].hash, &s) || listed(fog_vs_11[0], &s))) { printf("the switch is ignored\n"); return 10; }
    if (box_wrong) return 11;
    if (noisy) printf("%llu boxes alone, close to the end: fog %llu, sprites %llu, others %llu\n", (unsigned long long)box_checks, (unsigned long long)reached[0], (unsigned long long)reached[1], (unsigned long long)reached[2]);
    if (test_mode & 8 && test_mode & 3 && pictures >= 1000 && (reached[0] < 200 || reached[1] < 200 || reached[2] < 200)) { printf("the boxes are too large\n"); return 12; }
    if (test_mode & 4 ? waves_all < asked / 40 : waves_all != 0) { printf("water draws\n"); return 6; }
    if (test_mode & 8 && test_mode & 3 ? live_all < asked / 40 || cuts_all < asked / 100 : live_all || cuts_all) { printf("live draws or cut boxes\n"); return 9; }
    if (test_mode & 3 && part_all < asked / 40) { printf("too few rectangles: the test shows nothing\n"); return 3; }
    if ((test_mode & 3) == 2 && (different_all || !checked_all)) return 4;
    if ((test_mode & 3) == 3 && !different_all) return 5;
    return 0;
}
