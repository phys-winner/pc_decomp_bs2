/* SGSR 1 on the device's GPU: the port's GLSL ES shader (tools/build_android.py, sgsr1_shaders) against Qualcomm's
 * original (android/render10/sgsr1, edge direction) in full precision, pixel by pixel, on a picture of edges and on one of
 * weak edges at the filter's threshold (the original as published, in 16-bit floats, is the measure); then the GPU time. Built and run by test_sgsr1_gpu.py. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>
#define TIME_ELAPSED 0x88BF

static GLuint stage(GLenum type, const char *a, const char *b)
{
    const char *parts[] = { a, b };
    GLuint s = glCreateShader(type);
    glShaderSource(s, 2, parts, NULL); glCompileShader(s);
    GLint ok; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[4096]; glGetShaderInfoLog(s, sizeof log, NULL, log); puts(log); exit(1); }
    return s;
}
static GLuint program(const char *a, const char *b)
{
    static const char vs[] = "layout(location=0) out highp vec4 uv;void main(){vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);"
                             "uv=vec4(p,0,0);gl_Position=vec4(p*2.0-1.0,0,1);}";
    GLuint p = glCreateProgram();
    glAttachShader(p, stage(GL_VERTEX_SHADER, "#version 320 es\n", vs)); glAttachShader(p, stage(GL_FRAGMENT_SHADER, a, b));
    glLinkProgram(p);
    GLint ok; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[4096]; glGetProgramInfoLog(p, sizeof log, NULL, log); puts(log); exit(1); }
    return p;
}
static GLuint texture(int w, int h, const void *data, GLenum filter)
{
    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    if (data) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    return t;
}
static GLuint fbo;
static void draw(GLuint p, GLuint source, GLuint target, int w, int h, int iw, int ih)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    glViewport(0, 0, w, h); glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "ViewportInfo[0]"), 1.f / iw, 1.f / ih, (float)iw, (float)ih);
    glUniform4f(glGetUniformLocation(p, "OutputInfo"), 1.f / w, 1.f / h, 0, 0);
    glBindTexture(GL_TEXTURE_2D, source); glDrawArrays(GL_TRIANGLES, 0, 3);
}
static char *slurp(const char *path)
{
    static char text[2][65536]; static int n; char *t = text[n++ & 1];
    FILE *f = fopen(path, "rb"); assert(f); t[fread(t, 1, 65535, f)] = 0; fclose(f);
    return t;
}
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

int main(int argc, char **argv)
{
    assert(argc == 3);
    char *original = strstr(slurp(argv[1]), "precision mediump float;"), *port = slurp(argv[2]);
    assert(original);
    for (char *m; (m = strstr(original, "highp vec2(")); ) memcpy(m, "      ", 5);   /* not allowed after ES 3.0 */
    char *high = strdup(original);
    for (char *m; (m = strstr(high, "mediump")); ) memcpy(m, "highp  ", 7);
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); assert(eglInitialize(d, NULL, NULL));
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_NONE }, n; EGLConfig config;
    assert(eglChooseConfig(d, ca, &config, 1, &n) && n);
    EGLint pa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE }, xa[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    EGLSurface surface = eglCreatePbufferSurface(d, config, pa); EGLContext context = eglCreateContext(d, config, EGL_NO_CONTEXT, xa);
    assert(eglMakeCurrent(d, surface, surface, context)); printf("GPU %s\n", glGetString(GL_RENDERER));
    GLuint vao; glGenVertexArrays(1, &vao); glBindVertexArray(vao); glGenFramebuffers(1, &fbo);
    GLuint exact = program("#version 320 es\n#define UseEdgeDirection\n", high);
    GLuint published = program("#version 320 es\n#define UseEdgeDirection\n", original), ours = program(port, "");
    enum { W = 2780, H = 1264 };
    const int sizes[][2] = { { 1390, 632 }, { 2085, 948 }, { 2502, 1138 } };
    uint8_t *a = malloc(W * H * 4), *b = malloc(W * H * 4); int failed = 0;
    for (int s = 0; s < 6; ++s) {
        int iw = sizes[s % 3][0], ih = sizes[s % 3][1], weak = s >= 3;
        uint8_t *in = malloc((size_t)iw * ih * 4); uint32_t seed = 1;
        for (int y = 0; y < ih; ++y) for (int x = 0; x < iw; ++x) {
            float u = (float)x / iw, v = (float)y / ih, g; uint8_t *q = in + 4 * ((size_t)y * iw + x); seed = seed * 1664525u + 1013904223u;
            if (weak) g = (100 + (int)(u * 12) * 10 + (((x / 3 + y / 5) & 1) ? 2 + (int)(v * 5) : 0) + (int)(seed >> 31)) / 255.f;   /* steps of 2-7 of 255 */
            else if (u < .25f) g = sinf((x * .31f + y * .17f * (1 + v))) > 0 ? .85f : .2f;
            else if (u < .5f) g = (x % 9 == 0 || y % 7 == 0) ? .9f : .3f + .2f * v;
            else if (u < .75f) { float X = x - .625f * iw, Y = y - .5f * ih; g = .5f + .45f * sinf((X * X + Y * Y) * .004f); }
            else g = v < .5f ? u : (seed >> 24) / 255.f;
            q[0] = q[1] = (uint8_t)(255 * g + .5f); q[2] = (uint8_t)(255 * (1 - g) * .7f); q[3] = 255;
        }
        GLuint source = texture(iw, ih, in, GL_LINEAR), target = texture(W, H, NULL, GL_NEAREST), p[2] = { published, ours };
        draw(exact, source, target, W, H, iw, ih); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, a);
        uint64_t published_over = 0;   /* its own 16-bit arithmetic decides pixels at the filter's threshold the other way */
        for (int i = 0; i < 2; ++i) {
            draw(p[i], source, target, W, H, iw, ih); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, b);
            assert(!glGetError());
            unsigned worst = 0; uint64_t sum = 0, over = 0;
            for (size_t k = 0; k < (size_t)W * H * 4; ++k) { unsigned e = (unsigned)abs(a[k] - b[k]); if (e > worst) worst = e; sum += e; over += e > 2; }
            printf("%s %dx%d -> %dx%d %s: worst %u, mean %.5f, channels over 2: %llu of %d\n", weak ? "weak " : "edges", iw, ih, W, H,
                   i ? "port     " : "published", worst, (double)sum / ((double)W * H * 4), (unsigned long long)over, W * H * 4);
            if (!i) published_over = over;
            else if (over > published_over + published_over / 10 + 500) failed = 1;   /* no further from the exact one than the original */
        }
        if (s == 1) for (int i = 0; i < 3; ++i) {   /* GPU time at 75 % */
            GLuint q; glGenQueries(1, &q); double t[31];
            for (int k = 0; k < 31; ++k) {
                glBeginQuery(TIME_ELAPSED, q); for (int r = 0; r < 4; ++r) draw(i ? p[i - 1] : exact, source, target, W, H, iw, ih); glEndQuery(TIME_ELAPSED);
                glFinish(); GLuint ns = 0; glGetQueryObjectuiv(q, GL_QUERY_RESULT, &ns); t[k] = ns / 4e6;
            }
            qsort(t, 31, sizeof t[0], cmp); printf("GPU time %s: median %.3f ms\n", i == 0 ? "full precision" : i == 1 ? "published" : "port", t[15]);
        }
        glDeleteTextures(1, &source); glDeleteTextures(1, &target); free(in);
    }
    puts(failed ? "FAILED" : "PASS");
    return failed;
}
