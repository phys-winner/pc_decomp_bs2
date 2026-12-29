/* QA29 Prelude-2 and WelcomeBack use the same depth, material and light draws. */
#undef NDEBUG
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "r10_rigid_vs.h"

#define UT3_ANDROID_APP 1
#define JNIEXPORT
#define JNICALL
#define void_log(...) ((void)0)
#define D3D10_USAGE_DYNAMIC 2
typedef int JNIEnv, jclass, jint;
typedef struct { struct { unsigned width, usage; } desc; int mapped; } r10_resource;
typedef struct { uint64_t hash; } shader;
typedef struct {
    struct { shader *shader; r10_resource *cb[1]; } vs;
    struct { r10_resource *buf; unsigned stride; } vb[1];
    unsigned topology;
} r10_state;
typedef struct { unsigned count, indexed, instances; } r10_draw;
typedef struct r10_device r10_device;
typedef struct { void (*draw)(r10_device *, const r10_draw *); } backend;
struct r10_device { r10_state st; const backend *be; uint64_t frame; };

static int water, more, calls, writes, reads, fov;
static const backend *read_with;
static float constants[64], original[64], seen[64];
static void capture(r10_device *d, const r10_draw *dr) { ++calls; memcpy(seen, constants, sizeof seen); }
static const backend r10_gles_backend = {capture}, vk = {capture};
static const uint8_t *r10_gles_constants(r10_resource *cb) { ++reads; read_with=&r10_gles_backend; return (const uint8_t *)constants; }
static const uint8_t *r10_vk_constants(r10_resource *cb) { ++reads; read_with=&vk; return (const uint8_t *)constants; }
static void r10_buffer_write(r10_device *d, r10_resource *cb, unsigned at, unsigned n, float *src)
{
    assert(at+n <= sizeof constants);
    memcpy((uint8_t *)constants+at, src, n);
    ++writes;
}

#include "helmet.inc"
int void_bioshock_fov(int foreground) { assert(foreground); return fov; }
static void select_mode(int mode) { Java_org_bioshock2_port_GameActivity_nativeHelmetMode(NULL, 0, mode); }
static void issue(r10_device *d, r10_draw dr, int expected)
{
    calls = writes = reads = 0;
    #include "dispatch.inc"
    assert(calls == (expected != 0));
    assert(writes == (expected == 2 ? 2 : 0) && reads == (expected == 2));
    if (reads) assert(read_with == d->be);
    assert(!memcmp(constants, original, sizeof constants));
    if (!expected) return;
    int start = 4*r10_rigid_position_row(d->st.vs.shader->hash);
    for (int i=0; i<64; ++i) {
        float wanted = original[i];
        if (expected == 2 && i >= start && i < start+8)
            wanted *= tan(fov*M_PI/360.0)/tan(75*M_PI/360.0);
        assert(fabsf(wanted-seen[i]) < 0.0001f);
    }
}

int main(void)
{
    const uint64_t passes[] = {0xf2dcb0869161d2a9ULL, 0x4e3db3ed5185b694ULL, 0x8b0c936df63b651eULL};
    shader vs = {passes[0]};
    r10_resource mesh = {{13520,0}}, cb = {{sizeof constants,0}};
    r10_draw visor = {3810,1,1};
    r10_device d = {.st={.vs={&vs,{&cb}}, .vb={{&mesh,20}}, .topology=4}, .be=&r10_gles_backend};
    for (int i=0; i<64; ++i) original[i] = constants[i] = i+1;
    fov = 60;
    issue(&d, visor, 0); /* default */
    select_mode(2);
    issue(&d, visor, 0); /* mode cannot change between prepass and lighting */
    for (int gpu=0; gpu<2; ++gpu) {
        d.be = gpu ? &vk : &r10_gles_backend;
        for (int mode=0; mode<=2; ++mode) {
            select_mode(mode);
            for (fov=60; fov<=90; fov+=15) {
                ++d.frame;
                for (int p=0; p<3; ++p) {
                    vs.hash = passes[p];
                    issue(&d, visor, mode==2 && fov==75 ? 1 : mode);
                }
                vs.hash = passes[0];
                issue(&d, (r10_draw){8919,1,1}, 1); /* adjacent draw with the same depth shader */
                issue(&d, (r10_draw){3810,0,1}, 1);
                issue(&d, (r10_draw){3810,1,2}, 1);
                d.st.topology = 5; issue(&d, visor, 1); d.st.topology = 4;
                d.st.vb[0].stride = 24; issue(&d, visor, 1); d.st.vb[0].stride = 20;
                mesh.desc.usage = D3D10_USAGE_DYNAMIC; issue(&d, visor, 1); mesh.desc.usage = 0;
                mesh.desc.width = 13540; issue(&d, visor, 1); mesh.desc.width = 13520;
            }
        }
        fov = 60;
        cb.mapped = 1; issue(&d, visor, 1); cb.mapped = 0;
        vs.hash = 0; issue(&d, visor, 1); vs.hash = passes[0];
    }
    select_mode(-1); ++d.frame; issue(&d, visor, 0);
    select_mode(3); ++d.frame; issue(&d, visor, 0);
    puts("PASS: helmet modes, three passes, FOV isolation and unchanged unrelated draws");
}
