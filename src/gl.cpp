// OpenGL ES on top of the PC's OpenGL.
#include "guest.h"
#include <GL/gl.h>
#include <map>
#include <mutex>
#include <string>
#pragma comment(lib, "opengl32.lib")

typedef char GLchar; typedef ptrdiff_t GLsizeiptr; typedef ptrdiff_t GLintptr;
#define GLS(X) \
  X(ActiveTexture, void, GLenum) X(AttachShader, void, GLuint, GLuint) X(BindAttribLocation, void, GLuint, GLuint, const GLchar*) X(BindBuffer, void, GLenum, GLuint) X(BindFramebuffer, void, GLenum, GLuint) X(BindRenderbuffer, void, GLenum, GLuint) X(BindTexture, void, GLenum, GLuint) \
  X(BlendColor, void, float, float, float, float) X(BlendEquation, void, GLenum) X(BlendEquationSeparate, void, GLenum, GLenum) X(BlendFunc, void, GLenum, GLenum) X(BlendFuncSeparate, void, GLenum, GLenum, GLenum, GLenum) X(BufferData, void, GLenum, GLsizeiptr, const void*, GLenum) X(BufferSubData, void, GLenum, GLintptr, GLsizeiptr, const void*) X(CheckFramebufferStatus, GLenum, GLenum) \
  X(Clear, void, GLbitfield) X(ClearColor, void, float, float, float, float) X(ClearDepthf, void, float) X(ClearStencil, void, int) X(ColorMask, void, GLboolean, GLboolean, GLboolean, GLboolean) X(CompileShader, void, GLuint) X(CopyTexImage2D, void, GLenum, int, GLenum, int, int, int, int, int) X(CopyTexSubImage2D, void, GLenum, int, int, int, int, int, int, int) \
  X(CreateProgram, GLuint) X(CreateShader, GLuint, GLenum) X(CullFace, void, GLenum) X(DeleteBuffers, void, int, const GLuint*) X(DeleteFramebuffers, void, int, const GLuint*) X(DeleteProgram, void, GLuint) X(DeleteRenderbuffers, void, int, const GLuint*) X(DeleteShader, void, GLuint) X(DeleteTextures, void, int, const GLuint*) X(DepthFunc, void, GLenum) X(DepthMask, void, GLboolean) X(DepthRangef, void, float, float) X(DetachShader, void, GLuint, GLuint) \
  X(Disable, void, GLenum) X(DisableVertexAttribArray, void, GLuint) X(DrawArrays, void, GLenum, int, int) X(DrawElements, void, GLenum, int, GLenum, const void*) X(Enable, void, GLenum) X(EnableVertexAttribArray, void, GLuint) X(Finish, void) X(Flush, void) X(FramebufferRenderbuffer, void, GLenum, GLenum, GLenum, GLuint) X(FramebufferTexture2D, void, GLenum, GLenum, GLenum, GLuint, int) X(FrontFace, void, GLenum) \
  X(GenBuffers, void, int, GLuint*) X(GenFramebuffers, void, int, GLuint*) X(GenRenderbuffers, void, int, GLuint*) X(GenTextures, void, int, GLuint*) X(GenerateMipmap, void, GLenum) X(GetActiveAttrib, void, GLuint, GLuint, int, int*, int*, GLenum*, GLchar*) X(GetActiveUniform, void, GLuint, GLuint, int, int*, int*, GLenum*, GLchar*) X(GetAttribLocation, int, GLuint, const GLchar*) X(GetError, GLenum) X(GetFloatv, void, GLenum, float*) X(GetIntegerv, void, GLenum, int*) \
  X(GetProgramInfoLog, void, GLuint, int, int*, GLchar*) X(GetProgramiv, void, GLuint, GLenum, int*) X(GetShaderInfoLog, void, GLuint, int, int*, GLchar*) X(GetShaderiv, void, GLuint, GLenum, int*) X(GetUniformLocation, int, GLuint, const GLchar*) X(Hint, void, GLenum, GLenum) X(IsTexture, GLboolean, GLuint) X(LineWidth, void, float) X(LinkProgram, void, GLuint) X(PixelStorei, void, GLenum, int) X(PolygonOffset, void, float, float) X(ReadPixels, void, int, int, int, int, GLenum, GLenum, void*) \
  X(RenderbufferStorage, void, GLenum, GLenum, int, int) X(Scissor, void, int, int, int, int) X(ShaderSource, void, GLuint, int, const GLchar* const*, const int*) X(StencilFunc, void, GLenum, int, GLuint) X(StencilMask, void, GLuint) X(StencilOp, void, GLenum, GLenum, GLenum) X(TexParameterf, void, GLenum, GLenum, float) X(TexParameteri, void, GLenum, GLenum, int) X(TexSubImage2D, void, GLenum, int, int, int, int, int, GLenum, GLenum, const void*) \
  X(CompressedTexImage2D, void, GLenum, int, GLenum, int, int, int, int, const void*) X(CompressedTexSubImage2D, void, GLenum, int, int, int, int, int, GLenum, int, const void*) X(TexImage2D, void, GLenum, int, int, int, int, int, GLenum, GLenum, const void*) X(Uniform1f, void, int, float) X(Uniform1fv, void, int, int, const float*) X(Uniform1i, void, int, int) X(Uniform1iv, void, int, int, const int*) X(Uniform2fv, void, int, int, const float*) X(Uniform3fv, void, int, int, const float*) X(Uniform4fv, void, int, int, const float*) X(Uniform4f, void, int, float, float, float, float) \
  X(UniformMatrix2fv, void, int, int, GLboolean, const float*) X(UniformMatrix3fv, void, int, int, GLboolean, const float*) X(UniformMatrix4fv, void, int, int, GLboolean, const float*) X(UseProgram, void, GLuint) X(ValidateProgram, void, GLuint) X(VertexAttribPointer, void, GLuint, int, GLenum, GLboolean, int, const void*) X(VertexAttrib4fv, void, GLuint, const float*) X(Viewport, void, int, int, int, int) \
  X(GenVertexArrays, void, int, GLuint*) X(BindVertexArray, void, GLuint) X(DeleteVertexArrays, void, int, const GLuint*) X(MapBufferRange, void*, GLenum, GLintptr, GLsizeiptr, GLbitfield) X(UnmapBuffer, GLboolean, GLenum) X(BlitFramebuffer, void, int, int, int, int, int, int, int, int, GLbitfield, GLenum)
#define X(n, r, ...) typedef r (APIENTRY* T_##n)(__VA_ARGS__); static T_##n p_##n;
GLS(X)
#undef X
static const GLubyte* (APIENTRY* p_GetString)(GLenum);

struct Context { HGLRC rc; HDC dc; HWND wnd; bool used; };
static HGLRC (WINAPI* makeContext)(HDC, HGLRC, const int*); static BOOL (WINAPI* swapInterval)(int);
static HDC mainDc; static Context spare[6]; static Context mainContext; static HMODULE lib;
void* glProc(const char* n) { void* p = (void*)wglGetProcAddress(n); if ((u64)p < 4 || p == (void*)-1) p = (void*)GetProcAddress(lib, n); return p; }

template<auto* P> struct Direct; template<class R, class... A, R (APIENTRY** P)(A...)> struct Direct<P> {
  static void call(Ctx* c) { int xi = 0, vi = 0; (void)xi; (void)vi; std::tuple<A...> a{ argOf<A>(c, xi, vi)... }; if constexpr (std::is_void_v<R>) std::apply(*P, a); else result<R>(c, std::apply(*P, a)); }
};
// ---------------------------------------------------------------- where the phone's OpenGL differs
static std::string pcShader(std::string s) {
  std::string o = "#version 130\n#define lowp\n#define mediump\n#define highp\n"; size_t k = 0;
  while (k < s.size()) { size_t e = s.find('\n', k); if (e == s.npos) e = s.size(); std::string l = s.substr(k, e - k); size_t f = l.find_first_not_of(" \t\r"); std::string t = f == l.npos ? "" : l.substr(f);
    if (!t.compare(0, 8, "#version")) l = ""; else if (!t.compare(0, 10, "#extension") && t.find("GL_ARB") == t.npos) l = "";
    for (size_t p; (p = l.find("precision ")) != l.npos;) { size_t q = l.find(';', p); if (q == l.npos) break; l.erase(p, q - p + 1); } o += l + "\n"; k = e + 1; }
  return o;
}
static void g_glShaderSource(GLuint sh, int n, const char* const* s, const int* len) { std::string t; for (int k = 0; k < n; k++) t += len && len[k] >= 0 ? std::string(s[k], len[k]) : std::string(s[k]); t = pcShader(t); const char* p = t.c_str(); p_ShaderSource(sh, 1, &p, nullptr); }
static void g_glCompileShader(GLuint sh) { p_CompileShader(sh); int ok; p_GetShaderiv(sh, 0x8B81, &ok); if (!ok) { char t[1500]; p_GetShaderInfoLog(sh, sizeof t, nullptr, t); say("shader: %s", t); } }
static void g_glLinkProgram(GLuint pr) { p_LinkProgram(pr); int ok; p_GetProgramiv(pr, 0x8B82, &ok); if (!ok) { char t[1500]; p_GetProgramInfoLog(pr, sizeof t, nullptr, t); say("program: %s", t); } }
static const char* g_glGetString(GLenum n) {
  switch (n) { case GL_VENDOR: return "Qualcomm"; case GL_RENDERER: return "Adreno (TM) 640"; case GL_VERSION: return "OpenGL ES 2.0"; case 0x8B8C: return "OpenGL ES GLSL ES 1.00";
    case GL_EXTENSIONS: return "GL_OES_compressed_ETC1_RGB8_texture GL_OES_depth24 GL_OES_depth_texture GL_OES_element_index_uint GL_OES_packed_depth_stencil GL_OES_rgb8_rgba8 GL_OES_standard_derivatives GL_OES_texture_npot GL_OES_texture_float GL_OES_texture_half_float GL_EXT_texture_filter_anisotropic GL_EXT_texture_format_BGRA8888 GL_EXT_shader_texture_lod "; }
  return "";
}
static GLenum format(GLenum f) { return f == 0x8D64 ? 0x9274 : f; }       // ETC1 is a part of ETC2, which PCs know
static void g_glCompressedTexImage2D(GLenum t, int l, GLenum f, int w, int h, int b, int n, const void* d) { p_CompressedTexImage2D(t, l, format(f), w, h, b, n, d); static u32 told = 0; if (GLenum e = p_GetError()) { if (told++ < 20) say("compressed picture %x %dx%d: error %x", f, w, h, e); } }
static void g_glCompressedTexSubImage2D(GLenum t, int l, int x, int y, int w, int h, GLenum f, int n, const void* d) { p_CompressedTexSubImage2D(t, l, x, y, w, h, format(f), n, d); }
static GLenum type(GLenum t) { return t == 0x8D61 ? 0x140B : t; }         // half floats have another number
static void g_glTexImage2D(GLenum t, int l, int in, int w, int h, int b, GLenum f, GLenum ty, const void* d) { if (in == 0x80E1) in = GL_RGBA; if (f == GL_DEPTH_COMPONENT && in == GL_DEPTH_COMPONENT) in = 0x81A6; if (ty == 0x8D61) in = f == GL_RGB ? 0x881B : 0x881A; else if (ty == GL_FLOAT && f != GL_DEPTH_COMPONENT) in = f == GL_RGB ? 0x8815 : 0x8814; p_TexImage2D(t, l, in, w, h, b, f, type(ty), d); }
static void g_glTexSubImage2D(GLenum t, int l, int x, int y, int w, int h, GLenum f, GLenum ty, const void* d) { p_TexSubImage2D(t, l, x, y, w, h, f, type(ty), d); }
static void g_glRenderbufferStorage(GLenum t, GLenum f, int w, int h) { if (f == 0x8D62) f = 0x8051; p_RenderbufferStorage(t, f, w, h); }                                        // RGB565 -> RGB8
static void g_glGetShaderPrecisionFormat(GLenum, GLenum, int* r, int* p) { r[0] = r[1] = 127; *p = 23; }
static void g_glDiscardFramebufferEXT(GLenum, int, const GLenum*) {} static void g_glReleaseShaderCompiler() {}

static const Export table[] = {
#define X(n, r, ...) { "gl" #n, Direct<&p_##n>::call },
  GLS(X)
#undef X
  { "glGenVertexArraysOES", Direct<&p_GenVertexArrays>::call }, { "glBindVertexArrayOES", Direct<&p_BindVertexArray>::call }, { "glDeleteVertexArraysOES", Direct<&p_DeleteVertexArrays>::call },
};
static const Export special[] = { FN(glShaderSource), FN(glCompileShader), FN(glLinkProgram), FN(glGetString), FN(glCompressedTexImage2D), FN(glCompressedTexSubImage2D), FN(glTexImage2D), FN(glTexSubImage2D), FN(glRenderbufferStorage), FN(glGetShaderPrecisionFormat), FN(glDiscardFramebufferEXT), FN(glReleaseShaderCompiler) };
static struct Both { Both() { addExports(table, _countof(table)); addExports(special, _countof(special)); } } both;
u64 glSymbol(const char* n) { say("no OpenGL function %s", n); return 0; }

// ---------------------------------------------------------------- windows and contexts
static bool pixelFormat(HDC dc) { PIXELFORMATDESCRIPTOR d = { sizeof d, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 }; d.cAlphaBits = 8; d.cDepthBits = 24; d.cStencilBits = 8; int f = ChoosePixelFormat(dc, &d); return f && SetPixelFormat(dc, f, &d); }
bool glStart(HWND w, std::string& error) {
  lib = LoadLibraryW(L"opengl32.dll"); mainDc = GetDC(w); if (!pixelFormat(mainDc)) { error = "This PC's graphics driver has no usable OpenGL."; return false; }
  HGLRC t = wglCreateContext(mainDc); if (!t || !wglMakeCurrent(mainDc, t)) { error = "OpenGL could not be started. A newer graphics driver may help."; return false; }
  makeContext = (decltype(makeContext))wglGetProcAddress("wglCreateContextAttribsARB"); swapInterval = (decltype(swapInterval))wglGetProcAddress("wglSwapIntervalEXT");
  const char* v = (const char*)glGetString(GL_VERSION); say("OpenGL %s on %s", v, glGetString(GL_RENDERER)); if (!v || atof(v) < 3.3 || !makeContext) { error = std::string("This game needs OpenGL 3.3 or newer; this PC has ") + (v ? v : "none") + "."; return false; }
  static const int want[] = { 0x2091, 3, 0x2092, 3, 0x9126, 2, 0 };       // 3.3 with the older functions
  mainContext = { makeContext(mainDc, nullptr, want), mainDc, w, true }; if (!mainContext.rc) { error = "OpenGL 3.3 could not be started."; return false; }
  for (auto& s : spare) { s.wnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr); s.dc = GetDC(s.wnd); pixelFormat(s.dc); s.rc = makeContext(s.dc, mainContext.rc, want); s.used = false; }
  wglMakeCurrent(mainDc, mainContext.rc); wglDeleteContext(t); self()->gl = &mainContext;
#define X(n, r, ...) p_##n = (T_##n)glProc("gl" #n); if (!p_##n) say("no gl" #n);
  GLS(X)
#undef X
  p_GetString = glGetString; GLuint va; p_GenVertexArrays(1, &va); p_BindVertexArray(0); glEnable(0x8642); glEnable(0x8861); return true;   // point sizes from shaders, point sprites
}
// The game draws into a picture of its own; that picture is then shown in the window, in any size.
static GLuint screenFb, screenTex, screenDepth; static int sw, sh;
void glScreen(int w, int h) {
  if (!screenFb) { p_GenFramebuffers(1, &screenFb); glGenTextures(1, &screenTex); p_GenRenderbuffers(1, &screenDepth); } sw = w; sh = h; glBindTexture(GL_TEXTURE_2D, screenTex); glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR); glBindTexture(GL_TEXTURE_2D, 0);
  p_BindRenderbuffer(0x8D41, screenDepth); p_RenderbufferStorage(0x8D41, 0x88F0, w, h); p_BindRenderbuffer(0x8D41, 0); p_BindFramebuffer(0x8D40, screenFb); p_FramebufferTexture2D(0x8D40, 0x8CE0, GL_TEXTURE_2D, screenTex, 0); p_FramebufferRenderbuffer(0x8D40, 0x821A, 0x8D41, screenDepth); GLenum s = p_CheckFramebufferStatus(0x8D40); if (s != 0x8CD5) say("screen picture: %x", s); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}
static bool onMain() { return self()->gl == &mainContext; }
static void g_glBindFramebuffer(GLenum t, GLuint f) { p_BindFramebuffer(t, f || !onMain() ? f : screenFb); }
static void g_glGetIntegerv(GLenum n, int* v) { p_GetIntegerv(n, v); if (n == 0x8CA6 && *v == (int)screenFb && onMain()) *v = 0; }
static const Export mine[] = { FN(glBindFramebuffer), FN(glGetIntegerv) }; static struct Later { Later() { addExports(mine, _countof(mine)); } } later;
void glShow(RECT r, int w, int h) {
  int old; glGetIntegerv(0x8CA6, &old); GLboolean sc = glIsEnabled(GL_SCISSOR_TEST), mask[4]; float cc[4]; glGetBooleanv(GL_COLOR_WRITEMASK, mask); glGetFloatv(GL_COLOR_CLEAR_VALUE, cc); glDisable(GL_SCISSOR_TEST); glColorMask(1, 1, 1, 1); p_BindFramebuffer(0x8CA9, 0); p_BindFramebuffer(0x8CA8, screenFb);
  if (r.left || r.top) { glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); } p_BlitFramebuffer(0, 0, sw, sh, r.left, h - r.bottom, r.right, h - r.top, GL_COLOR_BUFFER_BIT, r.right - r.left == sw ? GL_NEAREST : GL_LINEAR); p_BindFramebuffer(0x8D40, old); if (sc) glEnable(GL_SCISSOR_TEST); glColorMask(mask[0], mask[1], mask[2], mask[3]); glClearColor(cc[0], cc[1], cc[2], cc[3]); (void)w;
}
bool glShot(const wchar_t* path) {
  std::vector<u8> b(sw * sh * 4); int old; glGetIntegerv(0x8CA6, &old); p_BindFramebuffer(0x8D40, screenFb); glPixelStorei(GL_PACK_ALIGNMENT, 4); glReadPixels(0, 0, sw, sh, GL_BGRA_EXT, GL_UNSIGNED_BYTE, b.data()); p_BindFramebuffer(0x8D40, old); for (size_t k = 3; k < b.size(); k += 4) b[k] = 255;
  BITMAPFILEHEADER f = { 0x4D42, (DWORD)(54 + b.size()), 0, 0, 54 }; BITMAPINFOHEADER i = { 40, sw, sh, 1, 32, 0, (DWORD)b.size() }; FILE* o = _wfopen(path, L"wb"); if (!o) return false; fwrite(&f, 14, 1, o); fwrite(&i, 40, 1, o); fwrite(b.data(), b.size(), 1, o); fclose(o); return true;
}
void glSwap() { SwapBuffers(mainDc); } // 60 to 100 pictures a second, evenly spread over what the monitor shows
bool glVsync(bool on) { extern bool screenPaces; int hz = GetDeviceCaps(mainDc, VREFRESH), n = !on ? 0 : hz < 60 ? 1 : (hz + 3) / 60; if (!n && on) n = 1; screenPaces = swapInterval && swapInterval(n) && on; say("monitor %d Hz, every %d", hz, n); return screenPaces; }
void glRead(int w, int h, void* p) { glPixelStorei(GL_PACK_ALIGNMENT, 1); glReadBuffer(GL_BACK); glReadPixels(0, 0, w, h, GL_BGRA_EXT, GL_UNSIGNED_BYTE, p); }
void glThreadGone(Thread* t) { if (t->gl) { Context* c = (Context*)t->gl; wglMakeCurrent(nullptr, nullptr); c->used = c == &mainContext; t->gl = nullptr; } }

static u64 g_eglGetDisplay(u64) { return 1; } static int g_eglInitialize(u64, int* a, int* b) { if (a) *a = 1; if (b) *b = 4; return 1; } static int yes() { return 1; }
static int g_eglChooseConfig(u64, const int*, u64* c, int n, int* got) { if (c && n) c[0] = 1; *got = 1; return 1; } static int g_eglGetConfigs(u64, u64* c, int n, int* got) { if (c && n) c[0] = 1; *got = 1; return 1; }
static int g_eglGetConfigAttrib(u64, u64, int a, int* v) { switch (a) { case 0x3021: case 0x3022: case 0x3023: case 0x3024: *v = 8; break; case 0x3020: *v = 32; break; case 0x3025: *v = 24; break; case 0x3026: *v = 8; break; case 0x3028: *v = 1; break; case 0x3033: *v = 5; break; case 0x3040: *v = 4; break; case 0x302E: *v = 1; break; default: *v = 0; } return 1; }
static u64 g_eglCreateContext(u64, u64, u64, const int*) { for (auto& s : spare) if (!s.used && s.rc) { s.used = true; say("the game makes an extra OpenGL context"); return (u64)&s; } say("no OpenGL context left"); return 0; }
static int g_eglDestroyContext(u64, Context* c) { if (c != &mainContext) c->used = false; return 1; } static u64 g_eglCreateWindowSurface(u64, u64, u64, u64) { return (u64)&mainContext; }
static int g_eglMakeCurrent(u64, u64, u64, Context* c) { Thread* t = self(); if (!c) { wglMakeCurrent(nullptr, nullptr); t->gl = nullptr; return 1; } if (t->gl == c) return 1; BOOL ok = wglMakeCurrent(c->dc, c->rc); if (!ok) say("OpenGL context refused: %lu", GetLastError()); if (ok) { t->gl = c; glEnable(0x8642); glEnable(0x8861); } return ok; }
static u64 g_eglGetCurrentContext() { return (u64)self()->gl; } static u64 g_eglGetCurrentSurface(int) { return self()->gl ? (u64)&mainContext : 0; } static int g_eglSwapBuffers(u64, u64) { glSwap(); return 1; }
static const char* g_eglQueryString(u64, int n) { return n == 0x3055 ? "EGL_KHR_image_base EGL_KHR_surfaceless_context" : n == 0x3054 ? "1.4 PC" : "PC"; } static int g_eglQuerySurface(u64, u64, int a, int* v) { *v = a == 0x3057 ? screenW : a == 0x3056 ? screenH : 0; return 1; }
static u64 g_eglGetProcAddress(const char* n) { u64 a = symbol(n); if (!a) say("eglGetProcAddress %s: not there", n); return a; } static int g_eglSwapInterval(u64, int n) { (void)n; return 1; } static int g_ANativeWindow_setBuffersGeometry(u64, int, int, int) { return 0; }
static const Export egl[] = { FN(eglGetDisplay), FN(eglInitialize), FNAS("eglTerminate", yes), FNAS("eglBindAPI", yes), FN(eglChooseConfig), FN(eglGetConfigs), FN(eglGetConfigAttrib), FN(eglCreateContext), FN(eglDestroyContext), FN(eglCreateWindowSurface), FNAS("eglDestroySurface", yes), FNAS("eglSurfaceAttrib", yes), FN(eglMakeCurrent), FN(eglGetCurrentContext), FN(eglGetCurrentSurface), FN(eglSwapBuffers), FN(eglQueryString), FN(eglQuerySurface), FN(eglGetProcAddress), FN(eglSwapInterval), FN(ANativeWindow_setBuffersGeometry) };
static Exporter addEgl(egl, _countof(egl));
