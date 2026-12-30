/* g80emu libGLESv2.so.2 stand-in: OpenGL ES 2.0 entry points forwarded to the
 * desktop OpenGL 2.1 in the guest's own Mesa libGL (software rasterizer).
 * See egl.c for the why. Emulator only (SHIMS.md R7).
 *
 * Most calls are identical in ES 2.0 and GL 2.1 and go through a signature-less
 * i386 trampoline (cdecl: all arguments on the stack, %ecx is scratch).
 * The few that differ are written out at the bottom:
 *   - shaders: GLSL ES 1.00 source -> GLSL 1.20 (drop precision qualifiers)
 *   - glGetString: report an ES 2.0 version and an ES extension list
 *   - glClearDepthf / glDepthRangef, ES-only glGetIntegerv names, RGB565
 *     renderbuffers, shader precision / binary stubs
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef __i386__
#error "i386 only: the trampolines assume cdecl"
#endif

#define FORWARDED(F) \
 F(glActiveTexture) F(glAttachShader) F(glBindAttribLocation) F(glBindBuffer) F(glBindFramebuffer) \
 F(glBindRenderbuffer) F(glBindTexture) F(glBlendColor) F(glBlendEquation) F(glBlendEquationSeparate) \
 F(glBlendFunc) F(glBlendFuncSeparate) F(glBufferData) F(glBufferSubData) F(glCheckFramebufferStatus) \
 F(glClear) F(glClearColor) F(glClearStencil) F(glColorMask) F(glCompileShader) F(glCompressedTexImage2D) \
 F(glCompressedTexSubImage2D) F(glCopyTexImage2D) F(glCopyTexSubImage2D) F(glCreateProgram) \
 F(glCreateShader) F(glCullFace) F(glDeleteBuffers) F(glDeleteFramebuffers) F(glDeleteProgram) \
 F(glDeleteRenderbuffers) F(glDeleteShader) F(glDeleteTextures) F(glDepthFunc) F(glDepthMask) \
 F(glDetachShader) F(glDisable) F(glDisableVertexAttribArray) F(glDrawArrays) F(glDrawElements) \
 F(glEnable) F(glEnableVertexAttribArray) F(glFinish) F(glFlush) F(glFramebufferRenderbuffer) \
 F(glFramebufferTexture2D) F(glFrontFace) F(glGenBuffers) F(glGenerateMipmap) F(glGenFramebuffers) \
 F(glGenRenderbuffers) F(glGenTextures) F(glGetActiveAttrib) F(glGetActiveUniform) \
 F(glGetAttachedShaders) F(glGetAttribLocation) F(glGetBooleanv) F(glGetBufferParameteriv) \
 F(glGetError) F(glGetFloatv) F(glGetFramebufferAttachmentParameteriv) F(glGetProgramiv) \
 F(glGetProgramInfoLog) F(glGetRenderbufferParameteriv) F(glGetShaderiv) F(glGetShaderInfoLog) \
 F(glGetShaderSource) F(glGetTexParameterfv) F(glGetTexParameteriv) F(glGetUniformfv) \
 F(glGetUniformiv) F(glGetUniformLocation) F(glGetVertexAttribfv) F(glGetVertexAttribiv) \
 F(glGetVertexAttribPointerv) F(glHint) F(glIsBuffer) F(glIsEnabled) F(glIsFramebuffer) F(glIsProgram) \
 F(glIsRenderbuffer) F(glIsShader) F(glIsTexture) F(glLineWidth) F(glLinkProgram) F(glPixelStorei) \
 F(glPolygonOffset) F(glReadPixels) F(glSampleCoverage) F(glScissor) F(glStencilFunc) \
 F(glStencilFuncSeparate) F(glStencilMask) F(glStencilMaskSeparate) F(glStencilOp) \
 F(glStencilOpSeparate) F(glTexImage2D) F(glTexParameterf) F(glTexParameterfv) F(glTexParameteri) \
 F(glTexParameteriv) F(glTexSubImage2D) F(glUniform1f) F(glUniform1fv) F(glUniform1i) F(glUniform1iv) \
 F(glUniform2f) F(glUniform2fv) F(glUniform2i) F(glUniform2iv) F(glUniform3f) F(glUniform3fv) \
 F(glUniform3i) F(glUniform3iv) F(glUniform4f) F(glUniform4fv) F(glUniform4i) F(glUniform4iv) \
 F(glUniformMatrix2fv) F(glUniformMatrix3fv) F(glUniformMatrix4fv) F(glUseProgram) \
 F(glValidateProgram) F(glVertexAttrib1f) F(glVertexAttrib1fv) F(glVertexAttrib2f) \
 F(glVertexAttrib2fv) F(glVertexAttrib3f) F(glVertexAttrib3fv) F(glVertexAttrib4f) \
 F(glVertexAttrib4fv) F(glVertexAttribPointer) F(glViewport)

#define SLOT(n) __attribute__((visibility("hidden"))) void *g80p_##n;
FORWARDED(SLOT)

#define TRAMP(n) __asm__( \
    ".text\n.globl " #n "\n.type " #n ",@function\n" #n ":\n" \
    "  call 1f\n1: popl %ecx\n" \
    "  addl $_GLOBAL_OFFSET_TABLE_+(.-1b), %ecx\n" \
    "  jmp *g80p_" #n "@GOTOFF(%ecx)\n" \
    ".size " #n ", .-" #n "\n");
FORWARDED(TRAMP)

static void *gl;
static int dbg;

static int missing(void) { return 0; }

static void *real(const char *name)
{
    static const char *suffix[] = { "", "EXT", "ARB", NULL };
    char buf[96];
    void *p = NULL;
    int i;
    for (i = 0; gl && !p && suffix[i]; i++) {
        snprintf(buf, sizeof buf, "%s%s", name, suffix[i]);
        p = dlsym(gl, buf);
    }
    if (!p) { fprintf(stderr, "g80gl gles2: libGL has no %s; calls are ignored\n", name); p = missing; }
    return p;
}

static const unsigned char *(*r_GetString)(unsigned);
static void (*r_GetIntegerv)(unsigned, int *);
static void (*r_ShaderSource)(unsigned, int, const char **, const int *);
static void (*r_ClearDepth)(double);
static void (*r_DepthRange)(double, double);
static void (*r_RenderbufferStorage)(unsigned, unsigned, int, int);

__attribute__((constructor)) static void init(void)
{
    dbg = getenv("G80GL_DEBUG") != NULL;
    gl = dlopen("libGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!gl) fprintf(stderr, "g80gl gles2: cannot load libGL.so.1: %s\n", dlerror());
#define FILL(n) g80p_##n = real(#n);
    FORWARDED(FILL)
    r_GetString = real("glGetString");
    r_GetIntegerv = real("glGetIntegerv");
    r_ShaderSource = real("glShaderSource");
    r_ClearDepth = real("glClearDepth");
    r_DepthRange = real("glDepthRange");
    r_RenderbufferStorage = real("glRenderbufferStorage");
}

/* ---- calls that differ between ES 2.0 and desktop GL 2.1 ---- */

void glClearDepthf(float d) { r_ClearDepth(d); }
void glDepthRangef(float n, float f) { r_DepthRange(n, f); }

const unsigned char *glGetString(unsigned name)
{
    static char version[160];
    switch (name) {
    case 0x1F02: /* GL_VERSION */
        if (!version[0]) {
            const unsigned char *v = r_GetString(name);
            snprintf(version, sizeof version, "OpenGL ES 2.0 g80emu (on GL %s)", v ? (const char *)v : "?");
        }
        return (const unsigned char *)version;
    case 0x8B8C: /* GL_SHADING_LANGUAGE_VERSION */
        return (const unsigned char *)"OpenGL ES GLSL ES 1.00";
    case 0x1F03: /* GL_EXTENSIONS: only names whose ES behaviour desktop GL gives us unchanged */
        return (const unsigned char *)"GL_OES_rgb8_rgba8 GL_OES_depth24 GL_OES_element_index_uint "
                                      "GL_OES_packed_depth_stencil GL_OES_texture_npot";
    }
    return r_GetString(name);
}

void glGetIntegerv(unsigned name, int *v)
{
    switch (name) {
    case 0x8DFB: r_GetIntegerv(0x8B4A, v); *v /= 4; return;  /* MAX_VERTEX_UNIFORM_VECTORS */
    case 0x8DFD: r_GetIntegerv(0x8B49, v); *v /= 4; return;  /* MAX_FRAGMENT_UNIFORM_VECTORS */
    case 0x8DFC: r_GetIntegerv(0x8B4B, v); *v /= 4; return;  /* MAX_VARYING_VECTORS */
    case 0x8B9A: *v = 0x1401; return;                        /* IMPLEMENTATION_COLOR_READ_TYPE: UNSIGNED_BYTE */
    case 0x8B9B: *v = 0x1908; return;                        /* IMPLEMENTATION_COLOR_READ_FORMAT: RGBA */
    case 0x8DF8: case 0x8DF9: *v = 0; return;                /* (NUM_)SHADER_BINARY_FORMATS */
    case 0x8D57: *v = 1; return;                             /* MAX_SAMPLES_EXT */
    }
    r_GetIntegerv(name, v);
}

void glRenderbufferStorage(unsigned target, unsigned fmt, int w, int h)
{
    if (fmt == 0x8D62) fmt = 0x8051;   /* RGB565 -> RGB8 */
    r_RenderbufferStorage(target, fmt, w, h);
}

/* Single-sampled fallback for EXT_multisampled_render_to_texture (Mesa swrast has no MSAA FBOs) */
void glRenderbufferStorageMultisampleEXT(unsigned target, int samples, unsigned fmt, int w, int h)
{
    (void)samples;
    glRenderbufferStorage(target, fmt, w, h);
}

void glFramebufferTexture2DMultisampleEXT(unsigned target, unsigned att, unsigned textarget,
                                          unsigned tex, int level, int samples)
{
    (void)samples;
    ((void (*)(unsigned, unsigned, unsigned, unsigned, int))g80p_glFramebufferTexture2D)(
        target, att, textarget, tex, level);
}

void glGetShaderPrecisionFormat(unsigned shader, unsigned ptype, int *range, int *precision)
{
    int is_int = ptype >= 0x8DF3 && ptype <= 0x8DF5;
    (void)shader;
    if (range) { range[0] = is_int ? 31 : 127; range[1] = is_int ? 30 : 127; }
    if (precision) *precision = is_int ? 0 : 23;
}
void glReleaseShaderCompiler(void) {}
void glShaderBinary(int n, const unsigned *s, unsigned f, const void *b, int len) { (void)n; (void)s; (void)f; (void)b; (void)len; }

static int ident(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; }

/* GLSL ES 1.00 -> GLSL 1.20, in place: blank out `precision ...;` statements, the
 * lowp/mediump/highp qualifiers and any #version line. Lengths and line numbers are kept. */
static void es_to_desktop(char *s)
{
    char *p = s;
    while (*p) {
        if (p[0] == '/' && p[1] == '/') { while (*p && *p != '\n') p++; continue; }
        if (p[0] == '/' && p[1] == '*') { p += 2; while (*p && !(p[0] == '*' && p[1] == '/')) p++; if (*p) p += 2; continue; }
        if (*p == '#') {
            char *q = p + 1;
            while (*q == ' ' || *q == '\t') q++;
            if (!strncmp(q, "version", 7)) { while (*p && *p != '\n') *p++ = ' '; continue; }
            while (*p && *p != '\n') p++;      /* the qualifiers in '#define highp' and the like stay */
            continue;
        }
        if (ident(*p) && !(*p >= '0' && *p <= '9')) {
            char *q = p;
            size_t n;
            while (ident(*q)) q++;
            n = (size_t)(q - p);
            if (n == 9 && !strncmp(p, "precision", 9)) {
                while (*p && *p != ';') { if (*p != '\n') *p = ' '; p++; }
                if (*p == ';') *p++ = ' ';
                continue;
            }
            if ((n == 4 && !strncmp(p, "lowp", 4)) || (n == 7 && !strncmp(p, "mediump", 7)) ||
                (n == 5 && !strncmp(p, "highp", 5)))
                memset(p, ' ', n);
            p = q; continue;
        }
        p++;
    }
}

void glShaderSource(unsigned shader, int count, const char **str, const int *len)
{
    static const char head[] = "#version 120\n#line 1\n";
    size_t total = sizeof head, off;
    const char *one;
    char *buf;
    int i;
    for (i = 0; i < count; i++)
        total += (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
    buf = malloc(total);
    if (!buf) return;
    memcpy(buf, head, sizeof head - 1);
    off = sizeof head - 1;
    for (i = 0; i < count; i++) {
        size_t n = (len && len[i] >= 0) ? (size_t)len[i] : strlen(str[i]);
        memcpy(buf + off, str[i], n);
        off += n;
    }
    buf[off] = 0;
    es_to_desktop(buf + sizeof head - 1);
    if (dbg) fprintf(stderr, "g80gl gles2: shader %u source:\n%s\n", shader, buf);
    one = buf;
    r_ShaderSource(shader, 1, &one, NULL);
    free(buf);
}
