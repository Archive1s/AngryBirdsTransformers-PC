// Shared by everything that plays Android for the game.
#pragma once
#include "cpu.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <string>
#include <tuple>
#include <vector>
#include <cstring>

void say(const char* f, ...);
extern bool logCalls;

// ---------------------------------------------------------------- host functions for the game
template<class T> inline T argOf(Ctx* c, int& xi, int& vi) {
  if constexpr (std::is_same_v<T, Ctx*>) return c;
  else if constexpr (std::is_same_v<T, float>) return c->v[vi++].f[0];
  else if constexpr (std::is_same_v<T, double>) return c->v[vi++].g[0];
  else {
    u64 v = xi < 8 ? c->x[xi] : ((u64*)c->sp)[xi - 8]; xi++;
    if constexpr (std::is_pointer_v<T>) return (T)v; else return (T)v;
  }
}
template<class R> inline void result(Ctx* c, R r) {
  if constexpr (std::is_same_v<R, float>) { c->v[0].d[0] = c->v[0].d[1] = 0; c->v[0].f[0] = r; }
  else if constexpr (std::is_same_v<R, double>) { c->v[0].d[1] = 0; c->v[0].g[0] = r; }
  else if constexpr (std::is_pointer_v<R>) c->x[0] = (u64)r;
  else if constexpr (std::is_signed_v<R>) c->x[0] = (u64)(i64)r;
  else c->x[0] = (u64)r;
}
template<auto F> struct Wrap;
template<class R, class... A, R (*F)(A...)> struct Wrap<F> {
  static void call(Ctx* c) {
    int xi = 0, vi = 0; (void)xi; (void)vi; std::tuple<A...> a{ argOf<A>(c, xi, vi)... };
    if constexpr (std::is_void_v<R>) std::apply(F, a); else result<R>(c, std::apply(F, a));
  }
};
struct Export { const char* name; HostFn fn; };
void addExports(const Export* e, int n);
struct Exporter { Exporter(const Export* e, int n) { addExports(e, n); } };
#define FN(name) { #name, Wrap<&g_##name>::call }              // g_name is our version of name
#define FNAS(name, f) { name, Wrap<&f>::call }

// ---------------------------------------------------------------- variable arguments
struct GuestVa { u64 stack, gr, vr; i32 go, vo; };
struct Va {
  u64 stack, gr, vr; int go, vo;
  Va(Ctx* c, int ints, int floats = 0) : stack(c->sp), gr((u64)&c->x[8]), vr((u64)&c->v[8]), go(-(8 - ints) * 8), vo(-(8 - floats) * 16) {}
  Va(const GuestVa* g) : stack(g->stack), gr(g->gr), vr(g->vr), go(g->go), vo(g->vo) {}
  u64 i() { if (go < 0) { u64 v = *(u64*)(gr + go); go += 8; return v; } u64 v = *(u64*)stack; stack += 8; return v; }
  double d() { if (vo < 0) { double v = *(double*)(vr + vo); vo += 16; return v; } double v = *(double*)stack; stack += 8; return v; }
  const u8* q() { if (vo < 0) { const u8* p = (u8*)(vr + vo); vo += 16; return p; } stack = (stack + 15) & ~15ull; const u8* p = (u8*)stack; stack += 16; return p; }
};
int formatTo(std::string& out, const char* f, Va va);
double quadToDouble(const u8* q); void doubleToQuad(double d, void* q);

// ---------------------------------------------------------------- threads
struct Thread {
  Ctx c;
  u64 tls[64];                     // what the thread register points into
  u64 keys[256];
  int err, id; u64 herr;
  HANDLE handle; void* stack; size_t stackSize;
  u64 start, arg, ret; bool detached, exited;
  char name[32];
  std::vector<std::pair<u64, u64>> atExit;
  void* gl; u32 eglError;          // the GL context this thread holds
  char text[256];
};
Thread* self();                    // makes one for host threads that call the game for the first time
Thread* newThread(size_t stack);
u64 call(u64 fn, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0);
void eachThread(void (*f)(Thread*, void*), void* p);
#define ERR(e, r) (self()->err = (e), (r))
int mutexLock(void* m, bool tryIt = false); void mutexUnlock(void* m);

// ---------------------------------------------------------------- libraries
struct Library {
  std::string name; u64 base = 0, end = 0, textStart = 0, textEnd = 0; u8* image; const u8* dyn; const char* str; u64* sym; u32* gnu = nullptr; u64 count = 0;
  u64 init = 0; u64 *initArray = nullptr; size_t initCount = 0; u64 phdr = 0; int phnum = 0;
};
extern std::vector<Library*> libraries;
Library* loadLibrary(const char* name, const std::vector<u8>& file);
bool linkLibraries();              // resolve, translate, make executable
void initLibrary(Library* l);
u64 symbol(const char* name);      // 0 when nobody has it
std::string where(u64 addr);       // "libABBS.so CGame::Update()+0x20"
void reportState(const char* why, CONTEXT* w);

// ---------------------------------------------------------------- files
struct Package {                   // the game's data: an .xapk, or .apk and .obb, or a folder
  HANDLE file = INVALID_HANDLE_VALUE; i64 base = 0, size = 0;
};
bool openGameData(const std::wstring& folder, std::string& error);
bool assetExists(const std::string& name);
std::vector<u8> readApk(const std::string& name);      // empty when missing
extern std::wstring saveDir, gameDir;
extern i64 obbSize;
std::wstring hostPath(const char* guest);
int fdOpenAsset(const char* name, i64* start, i64* length);

// ---------------------------------------------------------------- the rest
void* glProc(const char* name);
struct Input { int kind, id; float x, y; };
extern int screenW, screenH;
extern HWND window;
extern volatile bool quitting;
double now();                      // seconds, never goes back
void soundPause(bool p); void soundStop();
u64 jniEnv(); u64 jniVm(); u64 jniObject(const char* cls);
void jniStart();
