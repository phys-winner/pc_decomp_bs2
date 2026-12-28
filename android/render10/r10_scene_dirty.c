/* BIOSHOCK_SCENE_DIRTY: before every refracting object (glass, wet surfaces, heat) the game copies the whole scene colour; one
 * picture has more than 20 of these copies. After a copy the copy and the scene are equal in every pixel, so the next one needs
 * only the pixels written in between, whoever reads the copy later.
 *   0  as the game asks (nothing of this file runs: the backend's functions are not replaced)
 *   1  the next copy takes the rectangle that holds all draws since the last one
 *   2  as 1, then both pictures are read back and compared, and the whole copy follows
 *   3  as 2 with rectangles made too small on purpose: the comparison must report differences
 *   + 4 (5, 6, 7)  also for waving water; without it a water draw makes the next copy whole
 *   + 8 (9..15)  also for particles, fog planes, vertices in dynamic buffers, and boxes that reach behind the camera. Here 3 is another
 *                control: 11 and 15 take such a draw as if it had drawn nothing (all other rectangles are right)
 * The rectangle of a draw is not the game's: it is computed from the draw itself. It is known only if the vertex shader does nothing
 * but multiply the position with a matrix (r10_rigid_vs.h, from the shaders' code), and the vertices lie in a static buffer: the
 * projection of the box around these vertices holds the projection of every triangle, as long as no corner is behind the camera.
 * The water's shader first adds a wave to z; no wave is higher than the two factors of its sines, which stand in the constants of the draw.
 * A particle's shader adds between 0 and 1 times a constant vector, a fog plane's 20 units along its normal, to one side or the other.
 * Any other draw into the scene, a clear, an upload, another copy, a new picture: the next copy is whole.
 * On OpenGL ES BIOSHOCK_SCENE_DIRTY_GLES has the same values, and only copies without any change are left out, the others are whole
 * (a part cost more than the whole on a Mali-G51: 5.3 against 7.3 fps). Default 5 on a Mali, 0 on any other GPU. */
#include "r10.h"
#include "r10_rigid_vs.h"
#include <math.h>
#include <stdlib.h>

enum { WHY_KNOWN, WHY_FIRST, WHY_WRITTEN, WHY_SHADER, WHY_STATE, WHY_BUFFER, WHY_CAMERA, WHY_LATER, WHY_LARGE, WHY_CONSTANT, WHY_COUNT };
static const char *const why_name[WHY_COUNT] = { "known", "first", "written", "shader", "state", "buffer", "camera", "later", "large", "constant" };

typedef struct { int32_t l, t, r, b; } area;             /* empty: l >= r */
typedef struct { uint64_t vs, ps; uint32_t draw, count; area at; int why; } writer;
#define WRITERS 24

static r10_backend real;
static int mode = -1, water, more, gles;
static struct {
    r10_resource *src, *dst;                             /* NULL: nothing is known */
    uint64_t src_id, dst_id, frame;
    int why;                                             /* not WHY_KNOWN: the next copy is whole */
    area dirty;
    writer writers[WRITERS];
    uint32_t written;
} pair;
static struct { uint64_t copies, part, none, why[WHY_COUNT], pixels, full, checked, different, frames, scans, waves, live, cuts; } sum;

/* What a listed vertex shader does: the first constant register of its matrix, and how it moves the vertex before */
enum { STAYS, WAVE, PARTICLE, FOG };
typedef struct { uint32_t row; int moves; const particle_vs *particle; } shape;

static void forget(int why) { if (pair.src && pair.why == WHY_KNOWN) pair.why = why; }
static void touched(const r10_resource *r) { if (r && (r == pair.src || r == pair.dst)) forget(WHY_WRITTEN); }

static int listed(uint64_t hash, shape *s)
{
    static const struct { const uint64_t *hash; uint32_t count, row; int moves; } lists[] = {
        { rigid_vs_11, sizeof rigid_vs_11 / 8, 11, STAYS }, { rigid_vs_10, sizeof rigid_vs_10 / 8, 10, STAYS }, { water_vs_11, sizeof water_vs_11 / 8, 11, WAVE },
        { fog_vs_11, sizeof fog_vs_11 / 8, 11, FOG } };
    for (uint32_t i = 0; i < sizeof lists / sizeof lists[0]; ++i) {
        if (lists[i].moves == WAVE ? !water : lists[i].moves == FOG && !more) continue;
        uint32_t lo = 0, hi = lists[i].count;
        while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (lists[i].hash[mid] < hash) lo = mid + 1; else hi = mid; }
        if (lo < lists[i].count && lists[i].hash[lo] == hash) { *s = (shape){ lists[i].row, lists[i].moves, NULL }; return 1; }
    }
    uint32_t lo = 0, hi = more ? sizeof particle_vs_11 / sizeof particle_vs_11[0] : 0, end = hi;
    while (lo < hi) { uint32_t mid = (lo + hi) / 2; if (particle_vs_11[mid].hash < hash) lo = mid + 1; else hi = mid; }
    if (lo == end || particle_vs_11[lo].hash != hash) return 0;
    *s = (shape){ 11, PARTICLE, &particle_vs_11[lo] };
    return 1;
}

int r10_rigid_position_row(uint64_t hash)
{
    shape s;
    return listed(hash, &s) && s.moves == STAYS ? (int)s.row : 0;
}

static float half_float(uint32_t h)
{
    uint32_t e = h >> 10 & 31, m = h & 1023;
    float v = e == 31 ? (m ? NAN : INFINITY) : e ? ldexpf((float)(m | 1024), (int)e - 25) : ldexpf((float)m, -24);
    return h & 0x8000 ? -v : v;
}

/* The corners of the turned sprites: bytes from the position to v4 (two floats) and v5 (four SNORM16); reach: the length of
 * (U, V) in x, y and z. A corner is a cos + b sin along U and b cos - a sin along V away, so sqrt(a a + b b) * reach at most. */
typedef struct { int32_t size, corner; float reach[3]; } sprite;

/* The smallest and largest x, y, z, w of the vertices lo..hi-1, sp: of the sprites around them; 0 if one of them is no number */
static int scan(const uint8_t *bytes, uint32_t at, uint32_t stride, uint32_t format, uint32_t lo, uint32_t hi, const sprite *sp, float mn[4], float mx[4])
{
    int good = 1;
    uint32_t size = format == 10 ? 8 : format == 6 ? 12 : 16;
    for (int k = 0; k < 4; ++k) { mn[k] = INFINITY; mx[k] = -INFINITY; }
    for (uint32_t i = lo; i < hi; ++i) {
        float v[4] = { 0, 0, 0, 1 };
        if (format == 10) { uint16_t h[4]; memcpy(h, bytes + at + (size_t)i * stride, 8); for (int k = 0; k < 4; ++k) v[k] = half_float(h[k]); }
        else memcpy(v, bytes + at + (size_t)i * stride, size);
        float far[4] = { 0 };
        if (sp) {
            const uint8_t *p = bytes + at + (size_t)i * stride;
            float size[2];
            int16_t corner[4];
            memcpy(size, p + sp->size, sizeof size);
            memcpy(corner, p + sp->corner, sizeof corner);
            float a = (1 - 2 * fmaxf(corner[3] / 32767.0f, -1)) * size[1], b = (2 * fmaxf(corner[2] / 32767.0f, -1) - 1) * size[0];
            float length = sqrtf(a * a + b * b) * 1.01f; /* the GPU's sine and cosine may be off by 2^-11 */
            for (int k = 0; k < 3; ++k) far[k] = length * sp->reach[k];
        }
        for (int k = 0; k < 4; ++k) {
            if (!isfinite(v[k]) || !isfinite(far[k])) good = 0;
            if (v[k] - far[k] < mn[k]) mn[k] = v[k] - far[k];
            if (v[k] + far[k] > mx[k]) mx[k] = v[k] + far[k];
        }
    }
    return good;
}

/* The box around the vertices lo..hi-1 of a static buffer. Scanned once per content; the bytes come from write-combined memory. */
typedef struct { const r10_resource *r; uint64_t id, version, writes, used; uint32_t at, stride, format, lo, hi; int bad; float mn[4], mx[4]; } box;
#define SCAN_VERTICES 4096u                              /* new vertices per picture; more wait for the next one */
#define LARGEST 16384u                                   /* a draw with more vertices is never looked at */
static box boxes[2048];
static uint32_t scanned;
static const box *vertex_box(const r10_resource *r, const uint8_t *bytes, uint32_t at, uint32_t stride, uint32_t format, uint32_t lo, uint32_t hi, uint64_t now, int *why)
{
    uint32_t mix = ((uint32_t)r->obj.id * 2654435761u ^ at * 40503u ^ lo * 97u ^ hi * 2246822519u) * 2654435761u;
    box *b = NULL;
    for (uint32_t i = 0; i < 4; ++i) {
        box *e = &boxes[((mix >> 21) + i) & 2047];
        if (e->r == r && e->id == r->obj.id && e->version == r->version && e->writes == r->write_serial && e->at == at && e->stride == stride &&
            e->format == format && e->lo == lo && e->hi == hi) { e->used = now; *why = e->bad ? WHY_BUFFER : WHY_KNOWN; return e; }
        if (!b || e->used < b->used) b = e;
    }
    if (scanned && scanned + (hi - lo) > SCAN_VERTICES) { *why = WHY_LATER; return NULL; }
    scanned += hi - lo;
    ++sum.scans;
    *b = (box){ r, r->obj.id, r->version, r->write_serial, now, at, stride, format, lo, hi, 0, { 0 }, { 0 } };
    b->bad = !scan(bytes, at, stride, format, lo, hi, NULL, b->mn, b->mx);
    *why = b->bad ? WHY_BUFFER : WHY_KNOWN;
    return b;
}

/* The bytes lo..hi-1 of a dynamic buffer: a draw takes them from the game's memory as they are now (stream_buffer in r10_vulkan.c).
 * NULL: a worker still writes them (r10_claim.c). */
#define LIVE_VERTICES 1024u                              /* read again for every draw, so only small ones: particles, not skinned bodies */
static uint32_t copy_number, copies_before;
static const uint8_t *live_bytes(const r10_resource *vb, uint32_t lo, uint32_t hi)
{
    if (vb->pending) for (uint32_t i = 0; i < R10_CLAIMS; ++i) if (r10_claims[i].r == vb && r10_claims[i].lo < hi && lo < r10_claims[i].hi) return NULL;
    return vb->shadow ? (const uint8_t *)GPTR(vb->shadow) : NULL;
}

/* How far the water's shader can move z: |sin| <= 1, and Vulkan allows an error of 2^-11. at: constant registers 44 and 45; v: the largest |x| and |y|.
 * Less than 0 if a constant or the angle is no number. */
static float wave_height(const float at[2][4], float x, float y, float z)
{
    float a = (fabsf(at[1][2]) + fabsf(at[1][3])) * 1.01f;
    if (!isfinite(a) || !isfinite(x * at[0][0] * at[1][0]) || !isfinite(y * at[0][0] * at[1][1])) return -1.0f;
    return a + (a + z) * 0x1p-20f;                       /* and the rounding of the two sums */
}

/* What of a box (w = v3 for all its points) can be seen, also when parts of it lie beside or behind the camera: at = l, t, r, b of x / w and
 * -y / w. Seen is only what has |x| <= w and |y| <= w; the depth is not used, the game draws without a near plane. This part of the box
 * has its corners on the faces of the box, unless the camera itself is in the box. So: every face, cut at the four sides of the view.
 * WHY_KNOWN with l > r: nothing of it can be seen. */
static int cut_box(const float m[4][4], const float mn[4], const float mx[4], float at[4])
{
    static const uint8_t face[6][4] = { { 0, 1, 3, 2 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 3, 7, 6 }, { 0, 2, 6, 4 }, { 1, 3, 7, 5 } };
    double c[8][3], s = 0, a[3][4], e = INFINITY;
    for (int i = 0; i < 3; ++i) {                        /* x, y, w */
        const float *line = m[i == 2 ? 3 : i];
        double all = 0;
        for (int k = 0; k < 4; ++k) { a[i][k] = line[k]; all += fabs(line[k]) * fmax(fabs(mn[k]), fabs(mx[k])); }
        s = fmax(s, all * 0x1p-20);                      /* the shader's rounding, as above */
        for (int n = 0; n < 8; ++n) c[n][i] = a[i][0] * (n & 1 ? mx[0] : mn[0]) + a[i][1] * (n & 2 ? mx[1] : mn[1]) + a[i][2] * (n & 4 ? mx[2] : mn[2]) + a[i][3] * mn[3];
    }
    if (!isfinite(s)) return WHY_CAMERA;
    /* The camera: the point with x = y = 0 and w = -2 s, the tip of the view made wider by 2 s */
    double q[3] = { -a[0][3] * mn[3], -a[1][3] * mn[3], -a[2][3] * mn[3] - 2 * s }, n0[3], n1[3], n2[3];
    for (int k = 0; k < 3; ++k) {
        int i = (k + 1) % 3, j = (k + 2) % 3;
        n0[k] = a[1][i] * a[2][j] - a[1][j] * a[2][i]; n1[k] = a[2][i] * a[0][j] - a[2][j] * a[0][i]; n2[k] = a[0][i] * a[1][j] - a[0][j] * a[1][i];
    }
    double det = a[0][0] * n0[0] + a[0][1] * n0[1] + a[0][2] * n0[2];
    int inside = 1;
    for (int k = 0; k < 3; ++k) {
        double v = (q[0] * n0[k] + q[1] * n1[k] + q[2] * n2[k]) / det;
        if (!isfinite(v)) return WHY_CAMERA;
        inside &= v >= mn[k] && v <= mx[k];
    }
    if (inside) return WHY_CAMERA;
    double l = e, t = e, r = -e, b = -e;
    for (int f = 0; f < 6; ++f) {
        double p[2][64][3];                              /* at most twice as many corners after every side */
        int count = 4, now = 0;
        for (int i = 0; i < 4; ++i) memcpy(p[0][i], c[face[f][i]], sizeof c[0]);
        for (int side = 0; side < 4 && count; ++side, now ^= 1) {
            int kept = 0;
            for (int i = 0; i < count; ++i) {
                const double *u = p[now][i], *v = p[now][(i + 1) % count];
                double du = u[2] + 2 * s + (side & 1 ? -u[side >> 1] : u[side >> 1]), dv = v[2] + 2 * s + (side & 1 ? -v[side >> 1] : v[side >> 1]);
                if (du >= 0) memcpy(p[now ^ 1][kept++], u, sizeof c[0]);
                if ((du >= 0) != (dv >= 0)) { double z = du / (du - dv); for (int k = 0; k < 3; ++k) p[now ^ 1][kept][k] = u[k] + (v[k] - u[k]) * z; ++kept; }
            }
            count = kept;
        }
        for (int i = 0; i < count; ++i) {
            const double *u = p[now][i];
            if (!(u[2] > 2 * s)) return WHY_CAMERA;      /* a face touches the camera */
            double x0 = u[0] - s, x1 = u[0] + s, y0 = u[1] - s, y1 = u[1] + s, w0 = u[2] - s, w1 = u[2] + s;
            l = fmin(l, x0 / (x0 < 0 ? w0 : w1)); r = fmax(r, x1 / (x1 < 0 ? w1 : w0));
            t = fmin(t, -y1 / (y1 < 0 ? w1 : w0)); b = fmax(b, -y0 / (y0 < 0 ? w0 : w1));
        }
    }
    at[0] = (float)l; at[1] = (float)t; at[2] = (float)r; at[3] = (float)b;
    return WHY_KNOWN;
}

/* The box around everything a draw's vertex shader multiplies with the matrix m; WHY_KNOWN or the reason why it is not known.
 * *late: found only with the rules of + 8. */
static int draw_box(r10_device *d, const r10_draw *dr, float m[4][4], float mn[4], float mx[4], int *late)
{
    const r10_state *st = &d->st;
    const r10_shader *vs = st->vs.shader;
    shape s;
    if (!vs || !listed(vs->hash, &s)) return WHY_SHADER;
    const uint32_t row = s.row, wave = s.moves == WAVE, across = s.particle ? s.particle->across : 0;
    *late = s.moves == PARTICLE || s.moves == FOG;
    const r10_raster_desc *rs = st->raster ? &st->raster->d.raster : NULL;
    if (st->gs.shader || (st->topology != 4 && st->topology != 5) || dr->instances != 1 || !st->layout || st->viewports != 1 || (rs && rs->fill != 3)) return WHY_STATE;
    const r10_element *e = NULL;
    for (uint32_t i = 0; i < st->layout->count; ++i) if (!st->layout->el[i].location) { if (e) return WHY_STATE; e = &st->layout->el[i]; }
    if (!e || e->instanced || e->slot >= R10_VB_SLOTS || (e->format != 10 && e->format != 6 && e->format != 2)) return WHY_STATE;
    r10_resource *vb = st->vb[e->slot].buf;
    uint32_t stride = st->vb[e->slot].stride, size = e->format == 10 ? 8 : e->format == 6 ? 12 : 16;
    uint64_t at = (uint64_t)st->vb[e->slot].offset + e->offset;
    int live = more && vb && vb->desc.usage == D3D10_USAGE_DYNAMIC;
    if (!vb || vb->desc.usage == D3D10_USAGE_STAGING || vb->mapped || stride < size) return WHY_BUFFER;
    if (!live && (vb->desc.usage == D3D10_USAGE_DYNAMIC || vb->pending || vb->discards)) return WHY_BUFFER;
    if (!d->stream_fix) return WHY_BUFFER;               /* without it a copy into a buffer does not count its version */
    if (dr->indexed && ((int64_t)dr->index_lo + dr->base_vertex < 0 || !st->ib || st->ib_offset + ((uint64_t)dr->first + dr->count) * (st->ib_format == 42 ? 4 : 2) > st->ib->desc.width)) return WHY_BUFFER;
    if (dr->vertex_hi - dr->vertex_lo > LARGEST) return WHY_BUFFER;
    if (dr->vertex_lo >= dr->vertex_hi || at + (uint64_t)(dr->vertex_hi - 1) * stride + size > vb->desc.width) return WHY_BUFFER;
    if (live && dr->vertex_hi - dr->vertex_lo > LIVE_VERTICES) return WHY_BUFFER;
    if (live && copy_number >= copies_before) return WHY_LATER;  /* the picture before had no copy after this one: do not read for nothing */
    const uint8_t *bytes = live ? live_bytes(vb, (uint32_t)at + dr->vertex_lo * stride, (uint32_t)at + (dr->vertex_hi - 1) * stride + size) : gles ? r10_gles_static_bytes(vb) : r10_vk_static_bytes(vb);
    if (!bytes) return WHY_BUFFER;
    uint32_t registers = wave ? 46 : s.moves == FOG ? 19 : row + 4;
    if (s.particle) registers = (across > s.particle->push ? across + 1 : s.particle->push > s.particle->gate / 4u ? s.particle->push : s.particle->gate / 4u) + 1;
    r10_resource *cb = st->vs.cb[0];
    const uint8_t *constants = cb && cb->desc.width >= 16 * registers ? (gles ? r10_gles_constants(cb) : r10_vk_constants(cb)) : NULL;
    if (!constants) return WHY_BUFFER;
    memcpy(m, constants + 16 * row, 16 * sizeof m[0][0]);
    int why;
    if (live) {
        sprite sp;
        if (across) {
            const r10_element *size = NULL, *corner = NULL;
            for (uint32_t i = 0; i < st->layout->count; ++i) {
                const r10_element *x = &st->layout->el[i];
                if (x->location == 4) size = x;
                if (x->location == 5) corner = x;
            }
            if (!size || !corner || size->slot != e->slot || corner->slot != e->slot || size->instanced || corner->instanced || size->format != 16 || corner->format != 13) return WHY_STATE;
            uint32_t end = size->offset > corner->offset ? size->offset : corner->offset;
            if ((uint64_t)st->vb[e->slot].offset + end + 8 + (uint64_t)(dr->vertex_hi - 1) * stride > vb->desc.width) return WHY_BUFFER;
            float uv[2][4];
            memcpy(uv, constants + 16 * across, sizeof uv);
            sp = (sprite){ (int32_t)(size->offset - e->offset), (int32_t)(corner->offset - e->offset), { hypotf(uv[0][0], uv[1][0]), hypotf(uv[0][1], uv[1][1]), hypotf(uv[0][2], uv[1][2]) } };
        }
        if (!scan(bytes, (uint32_t)at, stride, e->format, dr->vertex_lo, dr->vertex_hi, across ? &sp : NULL, mn, mx)) return WHY_BUFFER;
        *late = 1;
        ++sum.live;
    } else {
        if (across) return WHY_BUFFER;
        const box *b = vertex_box(vb, bytes, (uint32_t)at, stride, e->format, dr->vertex_lo, dr->vertex_hi, d->frame + 1, &why);
        if (why) return why;
        memcpy(mn, b->mn, sizeof b->mn);
        memcpy(mx, b->mx, sizeof b->mx);
    }
    if (s.moves == PARTICLE || s.moves == FOG) {
        float by[3], on = 1;
        memcpy(by, constants + (s.particle ? 16 * s.particle->push : 16 * 17 + 12), sizeof by);
        if (s.particle) memcpy(&on, constants + 4 * s.particle->gate, sizeof on);
        for (int k = 0; k < 3; ++k) {
            if (!(on <= 0)) {
                if (!isfinite(by[k])) return WHY_CONSTANT;
                mn[k] += s.particle ? fminf(by[k], 0) : -20 * fabsf(by[k]);
                mx[k] += s.particle ? fmaxf(by[k], 0) : 20 * fabsf(by[k]);
            }
            float slack = fmaxf(fabsf(mn[k]), fabsf(mx[k])) * 0x1p-19f;  /* the rounding of these sums */
            if (!isfinite(slack)) return WHY_CONSTANT;
            mn[k] -= slack;
            mx[k] += slack;
        }
    }
    if (wave) {
        float at[2][4];
        memcpy(at, constants + 16 * 44, sizeof at);
        float height = wave_height(at, fmaxf(fabsf(mn[0]), fabsf(mx[0])), fmaxf(fabsf(mn[1]), fabsf(mx[1])), fmaxf(fabsf(mn[2]), fabsf(mx[2])));
        if (!(height >= 0)) return WHY_CONSTANT;
        mn[2] -= height;
        mx[2] += height;
        ++sum.waves;
    }
    return WHY_KNOWN;
}

/* The pixels a draw can write, as a rectangle; WHY_KNOWN or the reason why they are not known. */
static int draw_area(r10_device *d, const r10_draw *dr, area *out, int *late)
{
    const r10_viewport *vp = &d->st.viewport[0];
    if (!vp->w || !vp->h || vp->w > 16384 || vp->h > 16384) return WHY_STATE;
    float m[4][4], mn[4], mx[4];
    int why = draw_box(d, dr, m, mn, mx, late);
    if (why) return why;
    /* Every vertex is a weighted mean of the corners, so its clip position is the same mean of theirs; with w > 0 at all corners
     * x / w and y / w of anything between them stay between the corners' values. slack: far more than the shader's rounding. */
    float l = INFINITY, t = INFINITY, r = -INFINITY, bottom = -INFINITY;
    int behind = 0;
    for (uint32_t c = 0; c < 16 && !behind; ++c) {
        if (c & 8 && mn[3] == mx[3]) break;
        float p[4], slack[4];
        for (uint32_t i = 0; i < 4; ++i) {
            if (i == 2) continue;
            float all = 0;
            p[i] = 0;
            for (uint32_t k = 0; k < 4; ++k) { float q = m[i][k] * (c >> k & 1 ? mx[k] : mn[k]); p[i] += q; all += fabsf(q); }
            slack[i] = all * 0x1p-20f;
        }
        float w0 = p[3] - slack[3], w1 = p[3] + slack[3];
        if (!(w0 > 0x1p-10f) || !isfinite(w1)) { behind = 1; break; }
        float x0 = p[0] - slack[0], x1 = p[0] + slack[0], y0 = p[1] - slack[1], y1 = p[1] + slack[1];
        x0 /= x0 < 0 ? w0 : w1; x1 /= x1 < 0 ? w1 : w0;
        y0 /= y0 < 0 ? w0 : w1; y1 /= y1 < 0 ? w1 : w0;
        l = fminf(l, x0); r = fmaxf(r, x1); t = fminf(t, -y1); bottom = fmaxf(bottom, -y0);
        if (!isfinite(x0) || !isfinite(x1) || !isfinite(y0) || !isfinite(y1)) behind = 1;
    }
    /* Also for a large one: cut at the sides of the view it is often smaller. */
    if (more && mn[3] == mx[3] && (behind || (fminf(r, 1) - fmaxf(l, -1)) * (fminf(bottom, 1) - fmaxf(t, -1)) > 0.5f)) {
        float at[4];
        int cut = cut_box(m, mn, mx, at);
        if (!cut) {
            *late = 1;
            ++sum.cuts;
            if (at[0] > at[2]) { *out = (area){ 0, 0, 0, 0 }; return WHY_KNOWN; }
            l = at[0]; t = at[1]; r = at[2]; bottom = at[3];
            behind = 0;
        }
    }
    if (behind) return WHY_CAMERA;
    /* To pixels; 2 more on every side for the sub-pixel grid and the rounding of the viewport. */
    float limit = 32768.0f;
    l = (float)vp->x + (l * 0.5f + 0.5f) * (float)vp->w - 2.0f; r = (float)vp->x + (r * 0.5f + 0.5f) * (float)vp->w + 2.0f;
    t = (float)vp->y + (t * 0.5f + 0.5f) * (float)vp->h - 2.0f; bottom = (float)vp->y + (bottom * 0.5f + 0.5f) * (float)vp->h + 2.0f;
    out->l = (int32_t)floorf(fmaxf(-limit, fminf(limit, l))); out->t = (int32_t)floorf(fmaxf(-limit, fminf(limit, t)));
    out->r = (int32_t)ceilf(fmaxf(-limit, fminf(limit, r))); out->b = (int32_t)ceilf(fmaxf(-limit, fminf(limit, bottom)));
    return WHY_KNOWN;
}

static void clamp_area(area *a, int32_t w, int32_t h)
{
    if (a->l < 0) a->l = 0;
    if (a->t < 0) a->t = 0;
    if (a->r > w) a->r = w;
    if (a->b > h) a->b = h;
    if (a->l >= a->r || a->t >= a->b) *a = (area){ 0, 0, 0, 0 };
}

static void on_draw(r10_device *d, const r10_draw *dr)
{
    const r10_state *st = &d->st;
    int into = 0;
    for (uint32_t i = 0; i < st->rtv_count; ++i) if (st->rtv[i]) {
        if (st->rtv[i]->res == pair.dst) { forget(WHY_WRITTEN); return; }
        into |= st->rtv[i]->res == pair.src;
    }
    if (st->dsv) touched(st->dsv->res);
    if (!into || (pair.why != WHY_KNOWN && mode < 2)) return;
    area a = { 0, 0, 0, 0 };
    int late = 0, why = draw_area(d, dr, &a, &late);
    if (why) forget(why);
    else {
        if (mode == 3 && more && late) a = (area){ 0, 0, 0, 0 };
        clamp_area(&a, (int32_t)pair.src->desc.width, (int32_t)pair.src->desc.height);
        if (a.l < a.r) {
            if (pair.dirty.l >= pair.dirty.r) pair.dirty = a;
            else {
                if (a.l < pair.dirty.l) pair.dirty.l = a.l;
                if (a.t < pair.dirty.t) pair.dirty.t = a.t;
                if (a.r > pair.dirty.r) pair.dirty.r = a.r;
                if (a.b > pair.dirty.b) pair.dirty.b = a.b;
            }
        }
    }
    if (mode >= 2 && pair.written++ < WRITERS)
        pair.writers[pair.written - 1] = (writer){ st->vs.shader ? st->vs.shader->hash : 0, st->ps.shader ? st->ps.shader->hash : 0, d->stats.draws, dr->count, a, why };
}
static void sd_draw(r10_device *d, const r10_draw *dr)
{
    if (pair.src) on_draw(d, dr);
    real.draw(d, dr);
}

/* ------------------------------------------------------------------ comparison (modes 2 and 3) */
typedef struct { int ticket; uint32_t w, h, bytes, copy; uint64_t frame; area at; uint32_t written; writer writers[WRITERS]; } check;
static check checks[R10_VK_PAIR_READS];
static uint32_t part_number, parts_before;
static void check_report(const check *c, const uint8_t *copy, const uint8_t *scene)
{
    uint64_t outside = 0, inside = 0;
    area seen = { INT32_MAX, INT32_MAX, 0, 0 };
    for (uint32_t y = 0; y < c->h; ++y) {
        const uint8_t *a = copy + (size_t)y * c->w * c->bytes, *b = scene + (size_t)y * c->w * c->bytes;
        if (!memcmp(a, b, (size_t)c->w * c->bytes)) continue;
        for (uint32_t x = 0; x < c->w; ++x) if (memcmp(a + (size_t)x * c->bytes, b + (size_t)x * c->bytes, c->bytes)) {
            if ((int32_t)x >= c->at.l && (int32_t)x < c->at.r && (int32_t)y >= c->at.t && (int32_t)y < c->at.b) ++inside; else ++outside;
            if ((int32_t)x < seen.l) seen.l = (int32_t)x;
            if ((int32_t)y < seen.t) seen.t = (int32_t)y;
            if ((int32_t)x >= seen.r) seen.r = (int32_t)x + 1;
            if ((int32_t)y >= seen.b) seen.b = (int32_t)y + 1;
        }
    }
    ++sum.checked;
    if (!outside && !inside) return;
    ++sum.different;
    static uint32_t logged;
    if (logged++ >= 200) return;
    R10_LOG("[scene-dirty] DIFFERENT picture %llu copy %u, rectangle %d,%d..%d,%d: %llu pixels outside it, %llu inside, all in %d,%d..%d,%d; %u draws since the copy before",
            (unsigned long long)c->frame, c->copy, c->at.l, c->at.t, c->at.r, c->at.b, (unsigned long long)outside, (unsigned long long)inside, seen.l, seen.t, seen.r, seen.b, c->written);
    for (uint32_t i = 0; i < c->written && i < WRITERS; ++i) {
        const writer *w = &c->writers[i];
        R10_LOG("[scene-dirty]   draw %u: vs %016llx ps %016llx count %u, rectangle %d,%d..%d,%d", w->draw, (unsigned long long)w->vs, (unsigned long long)w->ps, w->count, w->at.l, w->at.t, w->at.r, w->at.b);
    }
}
static void checks_poll(void)
{
    for (uint32_t i = 0; i < R10_VK_PAIR_READS; ++i) {
        check *c = &checks[i];
        const uint8_t *bytes = c->ticket ? (gles ? r10_gles_pair_ready(c->ticket - 1) : r10_vk_pair_ready(c->ticket - 1)) : NULL;
        if (!bytes) continue;
        check_report(c, bytes, bytes + (size_t)c->w * c->h * c->bytes);
        if (gles) r10_gles_pair_free(c->ticket - 1); else r10_vk_pair_free(c->ticket - 1);
        c->ticket = 0;
    }
}
static void check_start(r10_device *d, r10_resource *dst, r10_resource *src, const area *at)
{
    /* Four neighbours of the picture's rectangles, other ones in the next picture. */
    uint32_t n = part_number++, turn = parts_before ? (uint32_t)(d->frame * R10_VK_PAIR_READS % parts_before) : 0;
    if (n < turn || n >= turn + R10_VK_PAIR_READS) return;
    int ticket = gles ? r10_gles_pair_read(dst, src) : r10_vk_pair_read(dst, src);
    if (ticket < 0) return;
    check *c = &checks[ticket];
    *c = (check){ ticket + 1, src->desc.width, src->desc.height, gles ? 16 : src->fmt->bytes, copy_number, d->frame, *at, pair.written, { { 0 } } };
    memcpy(c->writers, pair.writers, sizeof c->writers);
}

/* ------------------------------------------------------------------ copies */
/* The first level of both; a write into another level or layer of them counts as one into the first. */
static int scene_pair(const r10_resource *dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z, const r10_resource *src, uint32_t src_sub, const uint32_t *box)
{
    return !box && !x && !y && !z && !dst_sub && !src_sub && dst != src && !r10_area.w &&
           src->desc.dim == R10_DIM_TEXTURE2D && dst->desc.dim == R10_DIM_TEXTURE2D &&
           src->desc.width == dst->desc.width && src->desc.height == dst->desc.height && src->desc.format == dst->desc.format &&
           src->desc.samples <= 1 && dst->desc.samples <= 1 && src->desc.usage == D3D10_USAGE_DEFAULT && dst->desc.usage == D3D10_USAGE_DEFAULT &&
           src->desc.bind & D3D10_BIND_RENDER_TARGET && !(src->desc.bind & D3D10_BIND_DEPTH_STENCIL) && src->fmt->block == 1 &&
           !src->is_backbuffer && !dst->is_backbuffer && !src->converted && !dst->converted;
}
static void sd_copy(r10_device *d, r10_resource *dst, uint32_t dst_sub, uint32_t x, uint32_t y, uint32_t z, r10_resource *src, uint32_t src_sub, const uint32_t *box)
{
    if (!scene_pair(dst, dst_sub, x, y, z, src, src_sub, box)) {
        touched(dst);
        real.copy(d, dst, dst_sub, x, y, z, src, src_sub, box);
        return;
    }
    int32_t w = (int32_t)src->desc.width, h = (int32_t)src->desc.height;
    int same = pair.src == src && pair.dst == dst && pair.src_id == src->obj.id && pair.dst_id == dst->obj.id && pair.frame == d->frame;
    int why = same ? pair.why : WHY_FIRST;
    area a = pair.dirty;
    if (!why && a.l < a.r) {
        /* Whole blocks of 16 pixels: compressed targets are stored in such blocks. */
        a.l &= ~15; a.t &= ~15; a.r = (a.r + 15) & ~15; a.b = (a.b + 15) & ~15;
        clamp_area(&a, w, h);
        if (mode == 3 && !more) { int32_t dx = (a.r - a.l) / 4, dy = (a.b - a.t) / 4; a.l += dx; a.r -= dx; a.t += dy; a.b -= dy; }
        /* A Mali driver answers a write into a part of a texture that earlier draws still read with a copy of the rest: two copies. */
        if (gles || (int64_t)(a.r - a.l) * (a.b - a.t) * 8 > (int64_t)w * h * 7) why = WHY_LARGE;
    }
    ++sum.copies; ++sum.why[why];
    sum.full += (uint64_t)w * h;
    if (why) { sum.pixels += (uint64_t)w * h; real.copy(d, dst, 0, 0, 0, 0, src, 0, NULL); }
    else {
        if (a.l < a.r) {
            uint32_t part[6] = { (uint32_t)a.l, (uint32_t)a.t, 0, (uint32_t)a.r, (uint32_t)a.b, 1 };
            ++sum.part;
            sum.pixels += (uint64_t)(a.r - a.l) * (a.b - a.t);
            real.copy(d, dst, 0, part[0], part[1], 0, src, 0, part);
        } else ++sum.none;                               /* nothing was drawn, or all of it beside the picture */
        if (mode >= 2) { check_start(d, dst, src, &a); real.copy(d, dst, 0, 0, 0, 0, src, 0, NULL); }
    }
    if (d->tracing) R10_LOG("TRACE   scene copy %u: %s, rectangle %d,%d..%d,%d of %dx%d", copy_number, why_name[why], a.l, a.t, a.r, a.b, w, h);
    ++copy_number;
    pair.src = src; pair.dst = dst;
    pair.src_id = src->obj.id; pair.dst_id = dst->obj.id;
    pair.frame = d->frame;
    pair.why = WHY_KNOWN;
    pair.dirty = (area){ 0, 0, 0, 0 };
    pair.written = 0;
}

/* ------------------------------------------------------------------ every other way to write a picture */
static void sd_update(r10_device *d, r10_resource *r, uint32_t sub, uint32_t x, uint32_t y, uint32_t z, uint32_t w, uint32_t h, uint32_t depth, const void *data, uint32_t row, uint32_t slice)
{
    if (r->desc.dim != R10_DIM_BUFFER) touched(r);
    real.resource_update(d, r, sub, x, y, z, w, h, depth, data, row, slice);
}
static void sd_resolve(r10_device *d, r10_resource *dst, uint32_t dst_sub, r10_resource *src, uint32_t src_sub) { touched(dst); real.resolve(d, dst, dst_sub, src, src_sub); }
static void sd_mips(r10_device *d, r10_view *v) { touched(v->res); real.generate_mips(d, v); }
static void sd_clear_rtv(r10_device *d, r10_view *v, const float color[4]) { touched(v->res); real.clear_rtv(d, v, color); }
static void sd_clear_dsv(r10_device *d, r10_view *v, uint32_t flags, float depth, uint8_t stencil) { touched(v->res); real.clear_dsv(d, v, flags, depth, stencil); }
static void sd_destroy(r10_device *d, r10_resource *r) { if (r == pair.src || r == pair.dst) pair.src = pair.dst = NULL; real.resource_destroy(d, r); }
static int sd_store(r10_device *d, r10_resource *r) { touched(r); return real.resource_store(d, r); }
static int sd_upscale(r10_device *d, int mode, r10_resource *bb, uint32_t sw, uint32_t sh, float sharpness) { pair.src = pair.dst = NULL; return real.upscale(d, mode, bb, sw, sh, sharpness); }
static uint32_t sd_present(r10_device *d, r10_resource *backbuffer, uint32_t interval)
{
    pair.src = pair.dst = NULL;
    scanned = 0;
    parts_before = part_number;
    copies_before = copy_number;
    copy_number = part_number = 0;
    if (mode >= 2) checks_poll();
    if (++sum.frames == 600) {
        if (sum.copies) {
            char why[200];
            size_t n = 0;
            for (int i = WHY_FIRST; i < WHY_COUNT; ++i) if (sum.why[i] && n < sizeof why) n += (size_t)snprintf(why + n, sizeof why - n, " %s %llu", why_name[i], (unsigned long long)sum.why[i]);
            R10_LOG("[scene-dirty] mode %d, %llu pictures, %llu copies: %llu rectangles, %llu left out, whole:%s; %.1f %% of the pixels, %llu boxes made, %llu water draws, %llu live, %llu cut", mode + water + more, (unsigned long long)sum.frames,
                    (unsigned long long)sum.copies, (unsigned long long)sum.part, (unsigned long long)sum.none, n ? why : " 0", 100.0 * (double)sum.pixels / (double)sum.full, (unsigned long long)sum.scans, (unsigned long long)sum.waves, (unsigned long long)sum.live, (unsigned long long)sum.cuts);
            if (mode >= 2) R10_LOG("[scene-dirty] compared %llu copies, DIFFERENT %llu", (unsigned long long)sum.checked, (unsigned long long)sum.different);
        }
        memset(&sum, 0, sizeof sum);
    }
    return real.present(d, backbuffer, interval);
}

/* Before the first buffer is made: will the vertices of static buffers be read? (OpenGL ES) */
int r10_scene_dirty_reads(void)
{
    static int reads = -1;
    if (reads < 0) reads = r10_env_int("BIOSHOCK_SCENE_DIRTY_GLES", r10_gles_mali() ? 5 : 0, 0, 15) & 3;
    return reads;
}

/* Called once when the renderer runs. In mode 0 the backend stays as it is. */
void r10_scene_dirty_install(r10_device *d)
{
    if (mode >= 0) return;
    gles = d->be == &r10_gles_backend;
    if (!gles && d->be != &r10_vulkan_backend) { mode = 0; return; }
    mode = gles ? r10_env_int("BIOSHOCK_SCENE_DIRTY_GLES", r10_gles_mali() ? 5 : 0, 0, 15) : r10_env_int("BIOSHOCK_SCENE_DIRTY", 5, 0, 15);
    water = mode & 4;
    more = mode & 8;
    mode &= 3;
    if (!mode) { if (gles) R10_LOG("[scene-dirty] OpenGL ES: whole copies"); return; }
    r10_backend *be = gles ? &r10_gles_backend : &r10_vulkan_backend;
    real = *be;
    be->draw = sd_draw;
    be->copy = sd_copy;
    be->resource_update = sd_update;
    be->resolve = sd_resolve;
    be->generate_mips = sd_mips;
    be->clear_rtv = sd_clear_rtv;
    be->clear_dsv = sd_clear_dsv;
    be->resource_destroy = sd_destroy;
    if (real.resource_store) be->resource_store = sd_store;
    if (real.upscale) be->upscale = sd_upscale;
    be->present = sd_present;
    R10_LOG("[scene-dirty] mode %d%s", mode + water + more, gles ? " (OpenGL ES)" : "");
}
