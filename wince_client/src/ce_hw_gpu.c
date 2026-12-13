/*
 * ce_hw_gpu.c - WinCE 5.0/6.0/7.0 Hardware GPU Renderer (PowerVR MBX-Lite / OpenGL ES 1.1 CM)
 * Author: EVOLZ
 * License: MIT
 *
 * Key engineering fixes for Imagination PowerVR MBXLite (FLYAUDIO WinCE 6.0) & universal GLES 1.1:
 *   1. Full-POT-width staging buffer (vid_upload stride == vid_tex_w, e.g. 1024):
 *      PowerVR MBXLite EGL 1.1 glTexSubImage2D assumes source row stride == full texture width
 *      (ignoring sub-width 800). Uploading width == vid_tex_w eliminates 100% of stride garbling!
 *   2. Prefers glTexParameteri over glTexParameterx (unambiguous enum handling on MBXLite).
 *   3. Persistent vertex/UV arrays inside struct (TBDR deferred-render safe) + explicit glClear
 *      (PowerVR TBDR fast-path avoids external SDRAM tile reload).
 *   4. Queries GL_MAX_TEXTURE_SIZE and auto-falls back to GDI BitBlt if hardware limits insufficient.
 *   5. Zero static imports outside COREDLL (dynamically loads libEGL.dll + libGLES_CM.dll).
 */
#include "ce_hw_gpu.h"

extern void ce_boot_log(const char *msg);

/* ===================== Standard Khronos EGL 1.1 Constants & Types ===================== */
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef int   EGLint;
typedef unsigned int EGLBoolean;

#define EGL_FALSE           0
#define EGL_TRUE            1
#define EGL_DEFAULT_DISPLAY ((void *)0)
#define EGL_NO_DISPLAY      ((EGLDisplay)0)
#define EGL_NO_CONTEXT      ((EGLContext)0)
#define EGL_NO_SURFACE      ((EGLSurface)0)

#define EGL_BUFFER_SIZE     0x3020
#define EGL_BLUE_SIZE       0x3022
#define EGL_GREEN_SIZE      0x3023
#define EGL_RED_SIZE        0x3024
#define EGL_DEPTH_SIZE      0x3025
#define EGL_SURFACE_TYPE    0x3033
#define EGL_NONE            0x3038
#define EGL_WINDOW_BIT      0x0004

/* ===================== Standard Khronos OpenGL ES 1.1 CM Constants ===================== */
typedef unsigned int   GLenum;
typedef int            GLint;
typedef unsigned int   GLuint;
typedef int            GLsizei;
typedef int            GLfixed;

#define GL_NO_ERROR             0
#define GL_TRIANGLE_STRIP       0x0005
#define GL_DEPTH_TEST           0x0B71
#define GL_DITHER               0x0BD0
#define GL_BLEND                0x0BE2
#define GL_MAX_TEXTURE_SIZE     0x0D33
#define GL_TEXTURE_2D           0x0DE1
#define GL_UNPACK_ALIGNMENT     0x0CF5
#define GL_SHORT                0x1402
#define GL_FIXED                0x140C
#define GL_MODELVIEW            0x1700
#define GL_PROJECTION           0x1701
#define GL_RGB                  0x1907
#define GL_NEAREST              0x2600
#define GL_LINEAR               0x2601
#define GL_TEXTURE_MAG_FILTER   0x2800
#define GL_TEXTURE_MIN_FILTER   0x2801
#define GL_TEXTURE_WRAP_S       0x2802
#define GL_TEXTURE_WRAP_T       0x2803
#define GL_CLAMP_TO_EDGE        0x812F
#define GL_UNSIGNED_SHORT_5_6_5 0x8363
#define GL_VERTEX_ARRAY         0x8074
#define GL_TEXTURE_COORD_ARRAY  0x8078
#define GL_COLOR_BUFFER_BIT     0x00004000
#define GL_VENDOR               0x1F00
#define GL_RENDERER             0x1F01

/* ===================== Dynamic EGL / GLES Function Pointers ===================== */
typedef EGLDisplay   (WINAPI *PFN_eglGetDisplay)(void *);
typedef EGLBoolean   (WINAPI *PFN_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
typedef EGLBoolean   (WINAPI *PFN_eglTerminate)(EGLDisplay);
typedef EGLBoolean   (WINAPI *PFN_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
typedef EGLSurface   (WINAPI *PFN_eglCreateWindowSurface)(EGLDisplay, EGLConfig, HWND, const EGLint *);
typedef EGLBoolean   (WINAPI *PFN_eglDestroySurface)(EGLDisplay, EGLSurface);
typedef EGLContext   (WINAPI *PFN_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
typedef EGLBoolean   (WINAPI *PFN_eglDestroyContext)(EGLDisplay, EGLContext);
typedef EGLBoolean   (WINAPI *PFN_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
typedef EGLBoolean   (WINAPI *PFN_eglSwapBuffers)(EGLDisplay, EGLSurface);
typedef EGLBoolean   (WINAPI *PFN_eglSwapInterval)(EGLDisplay, EGLint);
typedef EGLint       (WINAPI *PFN_eglGetError)(void);

typedef void         (WINAPI *PFN_glViewport)(GLint, GLint, GLsizei, GLsizei);
typedef void         (WINAPI *PFN_glMatrixMode)(GLenum);
typedef void         (WINAPI *PFN_glLoadIdentity)(void);
typedef void         (WINAPI *PFN_glOrthox)(GLfixed, GLfixed, GLfixed, GLfixed, GLfixed, GLfixed);
typedef void         (WINAPI *PFN_glEnable)(GLenum);
typedef void         (WINAPI *PFN_glDisable)(GLenum);
typedef void         (WINAPI *PFN_glEnableClientState)(GLenum);
typedef void         (WINAPI *PFN_glPixelStorei)(GLenum, GLint);
typedef void         (WINAPI *PFN_glGenTextures)(GLsizei, GLuint *);
typedef void         (WINAPI *PFN_glDeleteTextures)(GLsizei, const GLuint *);
typedef void         (WINAPI *PFN_glBindTexture)(GLenum, GLuint);
typedef void         (WINAPI *PFN_glTexParameteri)(GLenum, GLenum, GLint);
typedef void         (WINAPI *PFN_glTexParameterx)(GLenum, GLenum, GLfixed);
typedef void         (WINAPI *PFN_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
typedef void         (WINAPI *PFN_glTexSubImage2D)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
typedef void         (WINAPI *PFN_glVertexPointer)(GLint, GLenum, GLsizei, const void *);
typedef void         (WINAPI *PFN_glTexCoordPointer)(GLint, GLenum, GLsizei, const void *);
typedef void         (WINAPI *PFN_glDrawArrays)(GLenum, GLint, GLsizei);
typedef void         (WINAPI *PFN_glClearColorx)(GLfixed, GLfixed, GLfixed, GLfixed);
typedef void         (WINAPI *PFN_glClear)(GLenum);
typedef GLenum       (WINAPI *PFN_glGetError)(void);
typedef void         (WINAPI *PFN_glGetIntegerv)(GLenum, GLint *);
typedef const char * (WINAPI *PFN_glGetString)(GLenum);

struct _CE_HW_GPU {
    int        active;
    int        is_flyaudio;
    char       name[80];
    HWND       hwnd;
    HDC        hdc;

    HMODULE    h_egl;
    HMODULE    h_gles;
    EGLDisplay dpy;
    EGLSurface surf;
    EGLContext ctx;

    GLuint     tex_vid;
    int        vid_tex_w;
    int        vid_tex_h;
    int        vid_filter;
    uint16_t  *vid_upload;    /* Full POT-width RGB565 staging buffer (stride == vid_tex_w) */

    GLuint     tex_dock;
    int        dock_tex_w;
    int        dock_tex_h;
    int        dock_uploaded;
    uint16_t  *dock_upload;   /* Full POT-width RGB565 staging buffer (stride == dock_tex_w) */

    /* Persistent vertex & UV arrays for PowerVR TBDR safety (2 quads: 0=dock, 1=video) */
    int16_t    verts[2][8];
    GLfixed    uvs[2][8];

    int        vp_w;
    int        vp_h;
    int        swap_fail_cnt;

    /* EGL APIs */
    PFN_eglGetDisplay          p_eglGetDisplay;
    PFN_eglInitialize          p_eglInitialize;
    PFN_eglTerminate           p_eglTerminate;
    PFN_eglChooseConfig        p_eglChooseConfig;
    PFN_eglCreateWindowSurface p_eglCreateWindowSurface;
    PFN_eglDestroySurface      p_eglDestroySurface;
    PFN_eglCreateContext       p_eglCreateContext;
    PFN_eglDestroyContext      p_eglDestroyContext;
    PFN_eglMakeCurrent         p_eglMakeCurrent;
    PFN_eglSwapBuffers         p_eglSwapBuffers;
    PFN_eglSwapInterval        p_eglSwapInterval;
    PFN_eglGetError            p_eglGetError;

    /* GLES 1.1 APIs */
    PFN_glViewport             p_glViewport;
    PFN_glMatrixMode           p_glMatrixMode;
    PFN_glLoadIdentity         p_glLoadIdentity;
    PFN_glOrthox               p_glOrthox;
    PFN_glEnable               p_glEnable;
    PFN_glDisable              p_glDisable;
    PFN_glEnableClientState    p_glEnableClientState;
    PFN_glPixelStorei          p_glPixelStorei;
    PFN_glGenTextures          p_glGenTextures;
    PFN_glDeleteTextures       p_glDeleteTextures;
    PFN_glBindTexture          p_glBindTexture;
    PFN_glTexParameteri        p_glTexParameteri;
    PFN_glTexParameterx        p_glTexParameterx;
    PFN_glTexImage2D           p_glTexImage2D;
    PFN_glTexSubImage2D        p_glTexSubImage2D;
    PFN_glVertexPointer        p_glVertexPointer;
    PFN_glTexCoordPointer      p_glTexCoordPointer;
    PFN_glDrawArrays           p_glDrawArrays;
    PFN_glClearColorx          p_glClearColorx;
    PFN_glClear                p_glClear;
    PFN_glGetError             p_glGetError;
    PFN_glGetIntegerv          p_glGetIntegerv;
    PFN_glGetString            p_glGetString;
};

static int next_pow2(int v) {
    int p = 64;
    while (p < v && p < 2048) p <<= 1;
    return p;
}

static GLfixed fixed_ratio(int num, int pow2_den) {
    int shift = 0;
    int p = 1;
    if (pow2_den <= 0) return 65536;
    while (p < pow2_den && shift < 16) { p <<= 1; shift++; }
    return (GLfixed)(num << (16 - shift));
}

static void set_tex_param(CE_HW_GPU *g, GLenum pname, GLint val) {
    if (g->p_glTexParameteri) {
        g->p_glTexParameteri(GL_TEXTURE_2D, pname, val);
    } else if (g->p_glTexParameterx) {
        g->p_glTexParameterx(GL_TEXTURE_2D, pname, (GLfixed)val);
    }
}

static int init_pot_texture(CE_HW_GPU *g, GLuint *out_tex, uint16_t **out_buf, int tw, int th) {
    uint16_t *buf;
    GLenum err;
    *out_tex = 0;
    *out_buf = NULL;
    buf = (uint16_t *)LocalAlloc(LPTR, (SIZE_T)tw * (SIZE_T)th * 2U);
    if (!buf) return -1;

    g->p_glGenTextures(1, out_tex);
    if (*out_tex == 0) { LocalFree(buf); return -1; }
    g->p_glBindTexture(GL_TEXTURE_2D, *out_tex);
    set_tex_param(g, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    set_tex_param(g, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    set_tex_param(g, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    set_tex_param(g, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    g->p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, tw, th, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, buf);
    err = g->p_glGetError ? g->p_glGetError() : GL_NO_ERROR;
    if (err != GL_NO_ERROR) {
        LocalFree(buf);
        return -1;
    }
    *out_buf = buf;
    return 0;
}

static void setup_viewport(CE_HW_GPU *g, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (g->vp_w == w && g->vp_h == h) return;
    g->vp_w = w;
    g->vp_h = h;
    g->p_glViewport(0, 0, w, h);
    g->p_glMatrixMode(GL_PROJECTION);
    g->p_glLoadIdentity();
    g->p_glOrthox(0, (GLfixed)(w << 16), (GLfixed)(h << 16), 0, -(1 << 16), (1 << 16));
    g->p_glMatrixMode(GL_MODELVIEW);
    g->p_glLoadIdentity();
}

static void draw_textured_quad(CE_HW_GPU *g, int slot,
                               int x0, int y0, int x1, int y1,
                               GLfixed u0, GLfixed v0, GLfixed u1, GLfixed v1) {
    int16_t *verts = g->verts[slot];
    GLfixed *uvs   = g->uvs[slot];
    verts[0] = (int16_t)x0; verts[1] = (int16_t)y0;
    verts[2] = (int16_t)x1; verts[3] = (int16_t)y0;
    verts[4] = (int16_t)x0; verts[5] = (int16_t)y1;
    verts[6] = (int16_t)x1; verts[7] = (int16_t)y1;

    uvs[0] = u0; uvs[1] = v0;
    uvs[2] = u1; uvs[3] = v0;
    uvs[4] = u0; uvs[5] = v1;
    uvs[6] = u1; uvs[7] = v1;

    g->p_glVertexPointer(2, GL_SHORT, 0, verts);
    g->p_glTexCoordPointer(2, GL_FIXED, 0, uvs);
    g->p_glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* Pack dirty rows [dy0..dy1) into full POT-width staging buffer and upload with width == tex_w */
static void upload_rows_pot(CE_HW_GPU *g, uint16_t *pot_buf, int tex_w,
                            const uint16_t *src, int src_stride, int copy_w,
                            int dy0, int dy1) {
    int y;
    size_t row_bytes = (size_t)copy_w * 2U;
    for (y = dy0; y < dy1; y++) {
        memcpy(pot_buf + y * tex_w, src + y * src_stride, row_bytes);
    }
    g->p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, dy0, tex_w, dy1 - dy0,
                         GL_RGB, GL_UNSIGNED_SHORT_5_6_5,
                         pot_buf + dy0 * tex_w);
}

#define LOAD_SYM(mod, dst, type, name) do { \
    dst = (type)GetProcAddressW(mod, name); \
    if (!dst) goto fail; \
} while (0)

CE_HW_GPU *ce_hw_gpu_create(HWND hwnd, int screen_w, int screen_h, int dock_w, int is_flyaudio) {
    CE_HW_GPU *g;
    EGLint maj = 0, min = 0, num_cfg = 0;
    EGLConfig cfg = NULL;
    GLint max_tex = 1024;
    char log[200];
    static const EGLint attrs_rgb565[] = {
        EGL_RED_SIZE, 5,
        EGL_GREEN_SIZE, 6,
        EGL_BLUE_SIZE, 5,
        EGL_BUFFER_SIZE, 16,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_NONE
    };
    static const EGLint attrs_any[] = {
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_NONE
    };

    if (!hwnd || screen_w <= 0 || screen_h <= 0) return NULL;
    g = (CE_HW_GPU *)LocalAlloc(LPTR, sizeof(CE_HW_GPU));
    if (!g) return NULL;

    g->hwnd = hwnd;
    g->is_flyaudio = is_flyaudio;

    g->h_egl = LoadLibraryW(L"libEGL.dll");
    if (!g->h_egl) goto fail;
    g->h_gles = LoadLibraryW(L"libGLES_CM.dll");
    if (!g->h_gles) goto fail;

    LOAD_SYM(g->h_egl, g->p_eglGetDisplay,          PFN_eglGetDisplay,          L"eglGetDisplay");
    LOAD_SYM(g->h_egl, g->p_eglInitialize,          PFN_eglInitialize,          L"eglInitialize");
    LOAD_SYM(g->h_egl, g->p_eglTerminate,           PFN_eglTerminate,           L"eglTerminate");
    LOAD_SYM(g->h_egl, g->p_eglChooseConfig,        PFN_eglChooseConfig,        L"eglChooseConfig");
    LOAD_SYM(g->h_egl, g->p_eglCreateWindowSurface, PFN_eglCreateWindowSurface, L"eglCreateWindowSurface");
    LOAD_SYM(g->h_egl, g->p_eglDestroySurface,      PFN_eglDestroySurface,      L"eglDestroySurface");
    LOAD_SYM(g->h_egl, g->p_eglCreateContext,       PFN_eglCreateContext,       L"eglCreateContext");
    LOAD_SYM(g->h_egl, g->p_eglDestroyContext,      PFN_eglDestroyContext,      L"eglDestroyContext");
    LOAD_SYM(g->h_egl, g->p_eglMakeCurrent,         PFN_eglMakeCurrent,         L"eglMakeCurrent");
    LOAD_SYM(g->h_egl, g->p_eglSwapBuffers,         PFN_eglSwapBuffers,         L"eglSwapBuffers");
    g->p_eglSwapInterval = (PFN_eglSwapInterval)GetProcAddressW(g->h_egl, L"eglSwapInterval");
    g->p_eglGetError     = (PFN_eglGetError)GetProcAddressW(g->h_egl, L"eglGetError");

    LOAD_SYM(g->h_gles, g->p_glViewport,          PFN_glViewport,          L"glViewport");
    LOAD_SYM(g->h_gles, g->p_glMatrixMode,        PFN_glMatrixMode,        L"glMatrixMode");
    LOAD_SYM(g->h_gles, g->p_glLoadIdentity,      PFN_glLoadIdentity,      L"glLoadIdentity");
    LOAD_SYM(g->h_gles, g->p_glOrthox,            PFN_glOrthox,            L"glOrthox");
    LOAD_SYM(g->h_gles, g->p_glEnable,            PFN_glEnable,            L"glEnable");
    LOAD_SYM(g->h_gles, g->p_glDisable,           PFN_glDisable,           L"glDisable");
    LOAD_SYM(g->h_gles, g->p_glEnableClientState, PFN_glEnableClientState, L"glEnableClientState");
    LOAD_SYM(g->h_gles, g->p_glPixelStorei,       PFN_glPixelStorei,       L"glPixelStorei");
    LOAD_SYM(g->h_gles, g->p_glGenTextures,       PFN_glGenTextures,       L"glGenTextures");
    LOAD_SYM(g->h_gles, g->p_glDeleteTextures,    PFN_glDeleteTextures,    L"glDeleteTextures");
    LOAD_SYM(g->h_gles, g->p_glBindTexture,       PFN_glBindTexture,       L"glBindTexture");
    g->p_glTexParameteri = (PFN_glTexParameteri)GetProcAddressW(g->h_gles, L"glTexParameteri");
    g->p_glTexParameterx = (PFN_glTexParameterx)GetProcAddressW(g->h_gles, L"glTexParameterx");
    if (!g->p_glTexParameteri && !g->p_glTexParameterx) goto fail;
    LOAD_SYM(g->h_gles, g->p_glTexImage2D,        PFN_glTexImage2D,        L"glTexImage2D");
    LOAD_SYM(g->h_gles, g->p_glTexSubImage2D,     PFN_glTexSubImage2D,     L"glTexSubImage2D");
    LOAD_SYM(g->h_gles, g->p_glVertexPointer,     PFN_glVertexPointer,     L"glVertexPointer");
    LOAD_SYM(g->h_gles, g->p_glTexCoordPointer,   PFN_glTexCoordPointer,   L"glTexCoordPointer");
    LOAD_SYM(g->h_gles, g->p_glDrawArrays,        PFN_glDrawArrays,        L"glDrawArrays");
    g->p_glClearColorx = (PFN_glClearColorx)GetProcAddressW(g->h_gles, L"glClearColorx");
    g->p_glClear       = (PFN_glClear)GetProcAddressW(g->h_gles, L"glClear");
    g->p_glGetError    = (PFN_glGetError)GetProcAddressW(g->h_gles, L"glGetError");
    g->p_glGetIntegerv = (PFN_glGetIntegerv)GetProcAddressW(g->h_gles, L"glGetIntegerv");
    g->p_glGetString   = (PFN_glGetString)GetProcAddressW(g->h_gles, L"glGetString");

    g->hdc = GetDC(hwnd);
    g->dpy = g->hdc ? g->p_eglGetDisplay((void *)g->hdc) : EGL_NO_DISPLAY;
    if (g->dpy == EGL_NO_DISPLAY) g->dpy = g->p_eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g->dpy == EGL_NO_DISPLAY) goto fail;

    if (!g->p_eglInitialize(g->dpy, &maj, &min)) goto fail;
    if (!g->p_eglChooseConfig(g->dpy, attrs_rgb565, &cfg, 1, &num_cfg) || num_cfg < 1) {
        if (!g->p_eglChooseConfig(g->dpy, attrs_any, &cfg, 1, &num_cfg) || num_cfg < 1) goto fail;
    }

    g->surf = g->p_eglCreateWindowSurface(g->dpy, cfg, hwnd, NULL);
    if (g->surf == EGL_NO_SURFACE) goto fail;
    g->ctx = g->p_eglCreateContext(g->dpy, cfg, EGL_NO_CONTEXT, NULL);
    if (g->ctx == EGL_NO_CONTEXT) goto fail;
    if (!g->p_eglMakeCurrent(g->dpy, g->surf, g->surf, g->ctx)) goto fail;

    if (g->p_eglSwapInterval) g->p_eglSwapInterval(g->dpy, 0);

    if (g->p_glGetIntegerv) g->p_glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    g->vid_tex_w = next_pow2(screen_w);
    g->vid_tex_h = next_pow2(screen_h);
    if (max_tex > 0 && (g->vid_tex_w > max_tex || g->vid_tex_h > max_tex)) {
        sprintf(log, "HWGPU: GL_MAX_TEXTURE_SIZE=%d < %dx%d -> GDI fallback",
                (int)max_tex, g->vid_tex_w, g->vid_tex_h);
        ce_boot_log(log);
        goto fail;
    }

    g->p_glDisable(GL_DEPTH_TEST);
    g->p_glDisable(GL_BLEND);
    g->p_glDisable(GL_DITHER);
    g->p_glEnable(GL_TEXTURE_2D);
    g->p_glEnableClientState(GL_VERTEX_ARRAY);
    g->p_glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    g->p_glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
    if (g->p_glClearColorx) g->p_glClearColorx(0, 0, 0, 1 << 16);

    g->vid_filter = GL_NEAREST;
    if (init_pot_texture(g, &g->tex_vid, &g->vid_upload, g->vid_tex_w, g->vid_tex_h) != 0) {
        ce_boot_log("HWGPU: init video POT texture failed -> GDI fallback");
        goto fail;
    }

    g->dock_tex_w = next_pow2((dock_w > 0) ? dock_w : 64);
    g->dock_tex_h = next_pow2(screen_h);
    if (init_pot_texture(g, &g->tex_dock, &g->dock_upload, g->dock_tex_w, g->dock_tex_h) != 0) {
        ce_boot_log("HWGPU: init dock POT texture failed -> GDI fallback");
        goto fail;
    }

    setup_viewport(g, screen_w, screen_h);
    g->active = 1;

    {
        const char *gl_ren = g->p_glGetString ? g->p_glGetString(GL_RENDERER) : NULL;
        strcpy(g->name, is_flyaudio ? "FLYAUDIO PowerVR GPU" : "OpenGL ES GPU");
        sprintf(log, "HWGPU: Active [%s] EGL %d.%d | %s | MaxTex=%d | POT %dx%d + %dx%d",
                g->name, maj, min, gl_ren ? gl_ren : "?", (int)max_tex,
                g->vid_tex_w, g->vid_tex_h, g->dock_tex_w, g->dock_tex_h);
        ce_boot_log(log);
    }
    return g;

fail:
    ce_hw_gpu_destroy(g);
    return NULL;
}

void ce_hw_gpu_destroy(CE_HW_GPU *g) {
    if (!g) return;
    g->active = 0;
    if (g->dpy != EGL_NO_DISPLAY) {
        if (g->p_eglMakeCurrent && g->ctx != EGL_NO_CONTEXT) {
            if (g->tex_vid && g->p_glDeleteTextures)  g->p_glDeleteTextures(1, &g->tex_vid);
            if (g->tex_dock && g->p_glDeleteTextures) g->p_glDeleteTextures(1, &g->tex_dock);
            g->p_eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (g->ctx != EGL_NO_CONTEXT && g->p_eglDestroyContext) g->p_eglDestroyContext(g->dpy, g->ctx);
        if (g->surf != EGL_NO_SURFACE && g->p_eglDestroySurface) g->p_eglDestroySurface(g->dpy, g->surf);
        if (g->p_eglTerminate) g->p_eglTerminate(g->dpy);
    }
    if (g->vid_upload)  { LocalFree(g->vid_upload);  g->vid_upload = NULL; }
    if (g->dock_upload) { LocalFree(g->dock_upload); g->dock_upload = NULL; }
    if (g->hdc && g->hwnd) ReleaseDC(g->hwnd, g->hdc);
    if (g->h_gles) FreeLibrary(g->h_gles);
    if (g->h_egl)  FreeLibrary(g->h_egl);
    LocalFree(g);
}

int ce_hw_gpu_is_active(const CE_HW_GPU *gpu)   { return (gpu && gpu->active) ? 1 : 0; }
int ce_hw_gpu_is_flyaudio(const CE_HW_GPU *gpu) { return (gpu && gpu->active && gpu->is_flyaudio) ? 1 : 0; }
const char *ce_hw_gpu_get_name(const CE_HW_GPU *gpu) { return (gpu && gpu->active) ? gpu->name : "GDI"; }

int ce_hw_gpu_present_full(CE_HW_GPU *g,
                           const uint16_t *fb_rgb565,
                           int fb_w, int fb_h,
                           int win_w, int win_h,
                           int dy0, int dy1) {
    int want_filter;
    if (!g || !g->active || !fb_rgb565 || !g->vid_upload || fb_w <= 0 || fb_h <= 0 || win_w <= 0 || win_h <= 0) return -1;
    if (fb_w > g->vid_tex_w || fb_h > g->vid_tex_h) return -1;

    if (dy0 < 0) dy0 = 0;
    if (dy1 > fb_h || dy1 <= dy0) { dy0 = 0; dy1 = fb_h; }

    setup_viewport(g, win_w, win_h);
    if (g->p_glClear) g->p_glClear(GL_COLOR_BUFFER_BIT);

    g->p_glBindTexture(GL_TEXTURE_2D, g->tex_vid);
    want_filter = (fb_w == win_w && fb_h == win_h) ? GL_NEAREST : GL_LINEAR;
    if (want_filter != g->vid_filter) {
        g->vid_filter = want_filter;
        set_tex_param(g, GL_TEXTURE_MIN_FILTER, want_filter);
        set_tex_param(g, GL_TEXTURE_MAG_FILTER, want_filter);
    }

    /* Pack rows into POT-width vid_upload and upload full POT 1024x512 in one call (Morton-tile safe) */
    {
        int y;
        size_t rb = (size_t)fb_w * 2U;
        for (y = dy0; y < dy1; y++) {
            memcpy(g->vid_upload + y * g->vid_tex_w, fb_rgb565 + y * fb_w, rb);
        }
        g->p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, g->vid_tex_w, g->vid_tex_h,
                             GL_RGB, GL_UNSIGNED_SHORT_5_6_5, g->vid_upload);
    }

    draw_textured_quad(g, 1, 0, 0, win_w, win_h,
                       0, 0, fixed_ratio(fb_w, g->vid_tex_w), fixed_ratio(fb_h, g->vid_tex_h));

    if (!g->p_eglSwapBuffers(g->dpy, g->surf)) {
        g->swap_fail_cnt++;
        if (g->swap_fail_cnt >= 3) {
            ce_boot_log("HWGPU: eglSwapBuffers failed -> auto-fallback to GDI BitBlt");
            g->active = 0;
        }
        return -1;
    }
    g->swap_fail_cnt = 0;
    return 0;
}

int ce_hw_gpu_present_stream(CE_HW_GPU *g,
                             const uint16_t *dock_fb, int dock_w, int dock_h, int dock_dirty,
                             const uint16_t *vid_fb, int vid_stride_px, int src_w, int src_h,
                             int vid_dy0, int vid_dy1, int vid_dirty,
                             int win_w, int win_h) {
    int want_filter;
    int dst_x = (dock_fb && dock_w > 0) ? dock_w : 0;
    int dst_w = (win_w > dst_x) ? (win_w - dst_x) : win_w;

    if (!g || !g->active || !vid_fb || !g->vid_upload || vid_stride_px <= 0 || src_w <= 0 || src_h <= 0) return -1;
    if (src_w > g->vid_tex_w || src_h > g->vid_tex_h) return -1;

    setup_viewport(g, win_w, win_h);
    if (g->p_glClear) g->p_glClear(GL_COLOR_BUFFER_BIT);

    /* 1. Upload & draw left dock texture (width == dock_tex_w == 64) */
    if (dock_fb && g->dock_upload && dock_w > 0 && dock_h > 0 &&
        dock_w <= g->dock_tex_w && dock_h <= g->dock_tex_h) {
        g->p_glBindTexture(GL_TEXTURE_2D, g->tex_dock);
        if (dock_dirty || !g->dock_uploaded) {
            int y;
            size_t rb = (size_t)dock_w * 2U;
            for (y = 0; y < dock_h; y++) {
                memcpy(g->dock_upload + y * g->dock_tex_w, dock_fb + y * dock_w, rb);
            }
            g->p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, g->dock_tex_w, g->dock_tex_h,
                                 GL_RGB, GL_UNSIGNED_SHORT_5_6_5, g->dock_upload);
            g->dock_uploaded = 1;
        }
        draw_textured_quad(g, 0, 0, 0, dock_w, win_h,
                           0, 0, fixed_ratio(dock_w, g->dock_tex_w), fixed_ratio(dock_h, g->dock_tex_h));
    }

    /* 2. Pack ONLY dirty video rows [vid_dy0..vid_dy1) into POT-width vid_upload & upload */
    g->p_glBindTexture(GL_TEXTURE_2D, g->tex_vid);
    want_filter = (src_w == dst_w && src_h == win_h) ? GL_NEAREST : GL_LINEAR;
    if (want_filter != g->vid_filter) {
        g->vid_filter = want_filter;
        set_tex_param(g, GL_TEXTURE_MIN_FILTER, want_filter);
        set_tex_param(g, GL_TEXTURE_MAG_FILTER, want_filter);
    }
    if (vid_dirty) {
        int a_y0, a_y1;
        if (vid_dy0 < 0) vid_dy0 = 0;
        if (vid_dy1 > src_h || vid_dy1 <= vid_dy0) { vid_dy0 = 0; vid_dy1 = src_h; }
        /* Copy only dirty rows into POT staging buffer, then upload 16-row aligned band for MBXLite Morton tiles */
        {
            int y;
            size_t rb = (size_t)src_w * 2U;
            for (y = vid_dy0; y < vid_dy1; y++) {
                memcpy(g->vid_upload + y * g->vid_tex_w, vid_fb + y * vid_stride_px, rb);
            }
        }
        a_y0 = vid_dy0 & ~15;
        a_y1 = (vid_dy1 + 15) & ~15;
        if (a_y1 > g->vid_tex_h) a_y1 = g->vid_tex_h;
        g->p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, a_y0, g->vid_tex_w, a_y1 - a_y0,
                             GL_RGB, GL_UNSIGNED_SHORT_5_6_5,
                             g->vid_upload + a_y0 * g->vid_tex_w);
    }

    draw_textured_quad(g, 1, dst_x, 0, win_w, win_h,
                       0, 0, fixed_ratio(src_w, g->vid_tex_w), fixed_ratio(src_h, g->vid_tex_h));

    if (!g->p_eglSwapBuffers(g->dpy, g->surf)) {
        g->swap_fail_cnt++;
        if (g->swap_fail_cnt >= 3) {
            ce_boot_log("HWGPU: eglSwapBuffers failed -> auto-fallback to GDI BitBlt");
            g->active = 0;
        }
        return -1;
    }
    g->swap_fail_cnt = 0;
    return 0;
}
