// Threads, locks, memory and the small questions a program asks its system.
#include "guest.h"
#include <map>
#include <mutex>
#include <unordered_map>
#include <algorithm>
#include <process.h>

// ---------------------------------------------------------------- memory
static HANDLE heap() { static HANDLE h = HeapCreate(0, 64 << 20, 0); return h; }
struct Block { void* raw; size_t size; };
u64 gmalloc(size_t n) {
  u8* p = (u8*)HeapAlloc(heap(), 0, n + 16); if (!p) { say("out of memory for %zu bytes", n); return 0; }
  Block* b = (Block*)p; b->raw = p; b->size = n; return (u64)(p + 16);
}
static u64 aligned(size_t al, size_t n) {
  if (al <= 16) return gmalloc(n);
  u8* p = (u8*)HeapAlloc(heap(), 0, n + al + 16); if (!p) return 0; u64 a = ((u64)p + 16 + al - 1) & ~(u64)(al - 1);
  Block* b = (Block*)(a - 16); b->raw = p; b->size = n; return a;
}
static void g_free(u64 a) { if (a) HeapFree(heap(), 0, ((Block*)(a - 16))->raw); }
static u64 g_malloc(size_t n) { return gmalloc(n); }
static u64 g_calloc(size_t a, size_t b) { u64 p = gmalloc(a * b); if (p) memset((void*)p, 0, a * b); return p; }
static u64 g_realloc(u64 a, size_t n) {
  if (!a) return gmalloc(n); if (!n) { g_free(a); return 0; } Block* b = (Block*)(a - 16);
  if (b->raw == b) { u8* p = (u8*)HeapReAlloc(heap(), 0, b, n + 16); if (!p) return 0; Block* c = (Block*)p; c->raw = p; c->size = n; return (u64)(p + 16); }
  u64 p = gmalloc(n); memcpy((void*)p, (void*)a, std::min(n, b->size)); g_free(a); return p;
}
static u64 g_memalign(size_t al, size_t n) { return aligned(al, n); }
static int g_posix_memalign(u64* p, size_t al, size_t n) { *p = aligned(al, n); return *p ? 0 : 12; }
static size_t g_malloc_usable_size(u64 a) { return a ? ((Block*)(a - 16))->size : 0; }

int fdRead(int fd, void* p, size_t n, i64 at);
static std::map<u64, size_t> maps; static std::mutex mapLock;
static u64 g_mmap(u64 want, size_t n, int prot, int flags, int fd, i64 off) {
  n = (n + 4095) & ~4095ull; void* p;
  if (flags & 0x10) { p = VirtualAlloc((void*)want, n, MEM_COMMIT, PAGE_READWRITE); if (p) memset(p, 0, n); }
  else p = VirtualAlloc(nullptr, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
  if (logCalls || n >= 64 << 20) say("mmap %zu KB prot %d flags %x fd %d", n >> 10, prot, flags, fd);
  if (!p) { say("mmap of %zu MB failed", n >> 20); return ERR(12, ~0ull); }
  if (!(flags & 0x20) && fd >= 0) fdRead(fd, p, n, off);
  if (!(flags & 0x10)) { std::lock_guard<std::mutex> l(mapLock); maps[(u64)p] = n; }
  return (u64)p;
}
static int g_munmap(u64 a, size_t n) {
  n = (n + 4095) & ~4095ull; std::lock_guard<std::mutex> l(mapLock); auto m = maps.find(a);
  if (m != maps.end() && n >= m->second) { VirtualFree((void*)a, 0, MEM_RELEASE); maps.erase(m); } else VirtualFree((void*)a, n, MEM_DECOMMIT);
  return 0;
}
static u64 g_mremap(u64 a, size_t old, size_t n, int fl) { u64 p = g_mmap(0, n, 3, 0x22, -1, 0); if (p != ~0ull) { memcpy((void*)p, (void*)a, std::min(old, n)); g_munmap(a, old); } return p; }
static int g_msync(u64, size_t, int) { return 0; } static int g_madvise(u64, size_t, int) { return 0; } static int g_mprotect(u64, size_t, int) { return 0; }

// ---------------------------------------------------------------- threads
static thread_local Thread* current; static std::vector<Thread*> threads; static std::mutex threadLock; static volatile long nextId = 4300;
Thread* newThread(size_t stack) {
  Thread* t = (Thread*)_aligned_malloc(sizeof(Thread), 64); memset(t, 0, sizeof *t); new (&t->atExit) std::vector<std::pair<u64, u64>>();
  stack = std::max<size_t>((stack + 0xFFFF) & ~0xFFFFull, 0x40000);
  t->stack = VirtualAlloc(nullptr, stack, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); t->stackSize = stack; t->c.sp = (u64)t->stack + stack - 256; t->c.thread = t; t->c.exAddr = ~0ull;
  t->tls[8 + 1] = (u64)t; t->tls[8 + 5] = 0x5bd1e995a3c1f700ull; t->c.tpidr = (u64)&t->tls[8]; t->id = InterlockedIncrement(&nextId);
  std::lock_guard<std::mutex> l(threadLock); threads.push_back(t); return t;
}
Thread* self() { if (!current) { current = newThread(4 << 20); DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &current->handle, 0, FALSE, DUPLICATE_SAME_ACCESS); } return current; }
void eachThread(void (*f)(Thread*, void*), void* p) { std::lock_guard<std::mutex> l(threadLock); for (Thread* t : threads) f(t, p); }
u64 call(u64 fn, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) { return guestCall(&self()->c, fn, a0, a1, a2, a3, a4, a5); }

struct Key { bool used; u64 dtor; }; static Key keys[256]; static std::mutex keyLock;
static void finishThread(Thread* t) {
  while (!t->atExit.empty()) { auto a = t->atExit.back(); t->atExit.pop_back(); call(a.first, a.second); }
  for (int r = 0; r < 4; r++) { bool any = false; for (int k = 0; k < 256; k++) if (t->keys[k] && keys[k].used && keys[k].dtor) { u64 v = t->keys[k]; t->keys[k] = 0; call(keys[k].dtor, v); any = true; } if (!any) break; }
  extern void glThreadGone(Thread*); glThreadGone(t);
  std::lock_guard<std::mutex> l(threadLock); t->exited = true; threads.erase(std::find(threads.begin(), threads.end(), t));
}
static void freeThread(Thread* t) { if (t->handle) CloseHandle(t->handle); t->atExit.~vector(); _aligned_free(t); }
static DWORD WINAPI threadMain(void* p) {
  Thread* t = (Thread*)p; current = t; t->ret = call(t->start, t->arg); finishThread(t);
  void* s = t->stack; if (t->detached) freeThread(t); VirtualFree(s, 0, MEM_RELEASE); return 0;
}
struct Attr { u32 flags; u64 base; size_t size, guard; i32 pol, pri; };
static int g_pthread_attr_init(Attr* a) { memset(a, 0, 56); a->size = 1 << 20; a->guard = 4096; return 0; }
static int g_pthread_attr_destroy(Attr*) { return 0; }
static int g_pthread_attr_setdetachstate(Attr* a, int s) { a->flags = s ? a->flags | 1 : a->flags & ~1u; return 0; }
static int g_pthread_attr_setstacksize(Attr* a, size_t n) { a->size = n; return 0; }
static int g_pthread_create(u64* out, Attr* a, u64 fn, u64 arg) {
  Thread* t = newThread(a ? a->size : 1 << 20); t->start = fn; t->arg = arg; t->detached = a && a->flags & 1; if (out) *out = (u64)t;
  if (logCalls) say("new thread %d runs %s", t->id, where(fn).c_str());
  HANDLE h = CreateThread(nullptr, 1 << 20, threadMain, t, STACK_SIZE_PARAM_IS_A_RESERVATION | CREATE_SUSPENDED, nullptr); if (!h) return 11; t->handle = h; ResumeThread(h); return 0;
}
static int g_pthread_join(Thread* t, u64* r) { WaitForSingleObject(t->handle, INFINITE); if (r) *r = t->ret; freeThread(t); return 0; }
static int g_pthread_detach(Thread* t) { t->detached = true; return 0; }
static void g_pthread_exit(u64 r) { Thread* t = self(); t->ret = r; finishThread(t); ExitThread(0); }
static u64 g_pthread_self() { return (u64)self(); }
static int g_pthread_equal(u64 a, u64 b) { return a == b; }
static int g_pthread_kill(u64, int s) { if (s) say("signal %d for a thread ignored", s); return 0; }
static int g_pthread_setname_np(Thread* t, const char* n) { strncpy(t->name, n, 31); if (t->handle) { wchar_t w[32]; int k = 0; for (; n[k] && k < 31; k++) w[k] = n[k]; w[k] = 0; SetThreadDescription(t->handle, w); } return 0; }
static int g_pthread_key_create(u32* k, u64 d) { std::lock_guard<std::mutex> l(keyLock); for (int j = 1; j < 256; j++) if (!keys[j].used) { keys[j] = { true, d }; *k = j; return 0; } return 11; }
static int g_pthread_key_delete(u32 k) { std::lock_guard<std::mutex> l(keyLock); if (k < 256) keys[k].used = false; for (Thread* t : threads) t->keys[k] = 0; return 0; }
static u64 g_pthread_getspecific(u32 k) { return k < 256 ? self()->keys[k] : 0; }
static int g_pthread_setspecific(u32 k, u64 v) { if (k >= 256) return 22; self()->keys[k] = v; return 0; }
static int g_pthread_once(volatile long* o, u64 fn) {
  for (;;) { long v = *o; if (v == 2) return 0; if (v == 0 && InterlockedCompareExchange(o, 1, 0) == 0) { call(fn); InterlockedExchange(o, 2); WakeByAddressAll((void*)o); return 0; } if (v == 1) WaitOnAddress(o, &v, 4, INFINITE); }
}
static int g___cxa_thread_atexit_impl(u64 f, u64 a, u64) { self()->atExit.push_back({ f, a }); return 0; }

// ---------------------------------------------------------------- locks live inside the game's own structures
struct Mutex { u32 kind; volatile int owner; SRWLOCK lock; int count; };
int mutexLock(void* p, bool tryIt) {
  Mutex* m = (Mutex*)p; int me = self()->id; int type = m->kind >> 14 & 3;
  if (type && m->owner == me) { if (type == 2) return tryIt ? 16 : 35; m->count++; return 0; }
  if (tryIt) { if (!TryAcquireSRWLockExclusive(&m->lock)) return 16; } else AcquireSRWLockExclusive(&m->lock);
  m->owner = me; m->count = 1; return 0;
}
void mutexUnlock(void* p) { Mutex* m = (Mutex*)p; if (m->kind >> 14 & 3 && --m->count > 0) return; m->owner = 0; ReleaseSRWLockExclusive(&m->lock); }
static int g_pthread_mutex_lock(Mutex* m) { return mutexLock(m); } static int g_pthread_mutex_trylock(Mutex* m) { return mutexLock(m, true); } static int g_pthread_mutex_unlock(Mutex* m) { mutexUnlock(m); return 0; }
static int g_pthread_mutex_init(Mutex* m, i64* a) { memset(m, 0, 40); m->kind = a ? (u32)(*a & 3) << 14 : 0; return 0; } static int g_pthread_mutex_destroy(Mutex*) { return 0; }
static int g_pthread_mutexattr_init(i64* a) { *a = 0; return 0; } static int g_pthread_mutexattr_destroy(i64*) { return 0; } static int g_pthread_mutexattr_settype(i64* a, int t) { *a = t; return 0; }
struct Cond { u64 pad; CONDITION_VARIABLE cv; };
static int g_pthread_cond_init(Cond* c, u64) { memset(c, 0, 48); return 0; } static int g_pthread_cond_destroy(Cond*) { return 0; }
static int g_pthread_cond_signal(Cond* c) { WakeConditionVariable(&c->cv); return 0; } static int g_pthread_cond_broadcast(Cond* c) { WakeAllConditionVariable(&c->cv); return 0; }
static int condWait(Cond* c, Mutex* m, DWORD ms) { int n = m->count, me = self()->id; m->owner = 0; BOOL ok = SleepConditionVariableSRW(&c->cv, &m->lock, ms, 0); m->owner = me; m->count = n; return ok ? 0 : 110; }
static int g_pthread_cond_wait(Cond* c, Mutex* m) { return condWait(c, m, INFINITE); }
static DWORD until(const i64* ts) { FILETIME f; GetSystemTimePreciseAsFileTime(&f); i64 t = (i64)(((u64)f.dwHighDateTime << 32 | f.dwLowDateTime) - 116444736000000000ull); i64 d = ts[0] * 10000000 + ts[1] / 100 - t; return d <= 0 ? 0 : (DWORD)std::min<i64>((d + 9999) / 10000, 0x7FFFFFFF); }
static int g_pthread_cond_timedwait(Cond* c, Mutex* m, const i64* ts) { return condWait(c, m, until(ts)); }
struct Rw { int writer; int pad; SRWLOCK lock; };
static int g_pthread_rwlock_init(Rw* r, u64) { memset(r, 0, 56); return 0; } static int g_pthread_rwlock_destroy(Rw*) { return 0; }
static int g_pthread_rwlock_rdlock(Rw* r) { AcquireSRWLockShared(&r->lock); return 0; } static int g_pthread_rwlock_wrlock(Rw* r) { AcquireSRWLockExclusive(&r->lock); r->writer = self()->id; return 0; }
static int g_pthread_rwlock_unlock(Rw* r) { if (r->writer == self()->id) { r->writer = 0; ReleaseSRWLockExclusive(&r->lock); } else ReleaseSRWLockShared(&r->lock); return 0; }
static int g_sem_init(volatile long* s, int, u32 v) { memset((void*)s, 0, 16); *s = v; return 0; } static int g_sem_destroy(u64) { return 0; }
static int g_sem_post(volatile long* s) { InterlockedIncrement(s); WakeByAddressSingle((void*)s); return 0; }
static int semWait(volatile long* s, DWORD ms) { double end = now() + ms / 1000.0; for (;;) { long v = *s; if (v > 0) { if (InterlockedCompareExchange(s, v - 1, v) == v) return 0; continue; } DWORD w = ms; if (ms != INFINITE) { double l = end - now(); if (l <= 0) return ERR(110, -1); w = (DWORD)(l * 1000) + 1; } WaitOnAddress(s, &v, 4, w); } }
static int g_sem_wait(volatile long* s) { return semWait(s, INFINITE); } static int g_sem_timedwait(volatile long* s, const i64* ts) { return semWait(s, until(ts)); } static int g_sem_getvalue(volatile long* s, int* v) { *v = *s; return 0; }
static int g_sched_yield() { SwitchToThread(); return 0; }
static void rest(double s) {
  if (s <= 0) { SwitchToThread(); return; } static thread_local HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, 2, TIMER_ALL_ACCESS);      // high resolution
  LARGE_INTEGER d; d.QuadPart = -(i64)(s * 1e7); if (t && SetWaitableTimer(t, &d, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(t, INFINITE); else Sleep((DWORD)(s * 1000));
}
bool screenPaces;              // the monitor sets the speed: the game's own frame limiters only have to stay out of the way
static int g_usleep(u32 us) { if (screenPaces && us > 500 && us < 40000 && self()->gl) us = 500; rest(us * 1e-6); return 0; } static u32 g_sleep(u32 s) { rest(s); return 0; } static int g_nanosleep(const i64* a, i64* r) { rest(a[0] + a[1] * 1e-9); if (r) r[0] = r[1] = 0; return 0; }

// ---------------------------------------------------------------- jumps out of functions
static void g_setjmp(Ctx* c) { u64* b = (u64*)c->x[0]; for (int k = 0; k < 12; k++) b[k] = c->x[19 + k]; b[12] = c->sp; for (int k = 0; k < 8; k++) b[13 + k] = c->v[8 + k].d[0]; c->x[0] = 0; }
static void g_longjmp(Ctx* c) { u64* b = (u64*)c->x[0]; u32 v = (u32)c->x[1]; for (int k = 0; k < 12; k++) c->x[19 + k] = b[k]; c->sp = b[12]; for (int k = 0; k < 8; k++) c->v[8 + k].d[0] = b[13 + k]; c->x[0] = v ? v : 1; }

// ---------------------------------------------------------------- questions about the system
static long g_sysconf(int n) {
  SYSTEM_INFO s; GetSystemInfo(&s);
  switch (n) { case 0x27: case 0x28: return 4096; case 0x60: case 0x61: return std::min<int>(s.dwNumberOfProcessors, 8); case 0x62: return 1 << 20; case 0x63: return 1 << 19; case 6: return 100; case 9: case 5: case 0xb: case 0x26: return 1024; case 0x4c: return 16384; case 0x64: return 200809; case 0x47: case 0x48: return 1024; case 0: return 131072; default: return -1; }
}
static int g_getpagesize() { return 4096; }
static u64 g_getauxval(u64 t) { return t == 16 ? 3 : t == 6 ? 4096 : 0; }       // plain ARM64: no crypto or atomics extensions
static char* g_getenv(const char* n) { if (logCalls) say("getenv %s", n); return nullptr; } static int g_putenv(char*) { return 0; }
static int g_getpid() { return 4242; } static int g_getuid() { return 10123; } static int g_kill(int, int s) { say("kill %d", s); return 0; }
static int g_uname(char* u) { memset(u, 0, 390); strcpy(u, "Linux"); strcpy(u + 65, "localhost"); strcpy(u + 130, "5.10.0"); strcpy(u + 195, "#1"); strcpy(u + 260, "aarch64"); return 0; }
static int g___system_property_get(const char* n, char* v) {
  static const char* t[][2] = { { "ro.build.version.sdk", "30" }, { "ro.build.version.release", "11" }, { "ro.product.model", "PC" }, { "ro.product.name", "PC" }, { "ro.product.manufacturer", "generic_extrahigh" }, { "ro.product.brand", "PC" }, { "ro.product.device", "pc" }, { "ro.product.cpu.abi", "arm64-v8a" } };
  *v = 0; for (auto& p : t) if (!strcmp(p[0], n)) strcpy(v, p[1]); if (logCalls) say("property %s = %s", n, v); return (int)strlen(v);
}
static int g_sysinfo(u64* s) { memset(s, 0, 112); s[0] = (u64)now() + 1000; s[4] = 4ull << 30; s[5] = 2ull << 30; *(u16*)&s[10] = 200; *(u32*)((u8*)s + 104) = 1; return 0; }
static int g_getrlimit(int, u64* r) { r[0] = r[1] = 1024; return 0; } static int zero() { return 0; } static int none() { return ERR(38, -1); }
static int g_prctl(int op, u64 a) { if (op == 15) strncpy(self()->name, (char*)a, 15); return 0; }
static u64 g___errno() { return (u64)&self()->err; } static u64 g___get_h_errno() { return (u64)&self()->herr; }
static int g_getpwuid_r(int, u64, u64, u64, u64* r) { *r = 0; return 0; }
static void g_syscall(Ctx* c) {
  i64 r = -1; u64* x = c->x; int e = 38;
  switch ((int)x[0]) {
    case 178: r = self()->id; break; case 172: r = 4242; break; case 278: { extern u64 symbol(const char*); u8* p = (u8*)x[1]; for (size_t k = 0; k < x[2]; k++) p[k] = (u8)(__rdtsc() >> 3 ^ k * 73); r = x[2]; break; }
    case 98: { int op = (int)x[2] & 127; if (op == 0 || op == 9) { u32 v = (u32)x[3]; i64* ts = (i64*)x[4]; DWORD ms = INFINITE; if (ts) ms = op == 9 ? (DWORD)std::max(0.0, (ts[0] + ts[1] * 1e-9 - now() - 1000) * 1000) : (DWORD)(ts[0] * 1000 + (ts[1] + 999999) / 1000000); if (*(volatile u32*)x[1] != v) { e = 11; break; } if (WaitOnAddress((void*)x[1], &v, 4, ms)) r = 0; else e = 110; } else if (op == 1 || op == 10) { if ((int)x[3] == 1) WakeByAddressSingle((void*)x[1]); else WakeByAddressAll((void*)x[1]); r = 1; } break; }
    case 122: case 123: r = 0; break;
    default: say("syscall %d from %s", (int)x[0], where(c->x[30]).c_str());
  }
  if (r < 0) self()->err = e; c->x[0] = (u64)r;
}

// ---------------------------------------------------------------- the end, and messages
static void g_abort(Ctx* c) { reportState("The game stopped itself (abort)", nullptr); ExitProcess(3); }
static void g_exit(int n) { say("exit(%d)", n); extern void leave(); leave(); ExitProcess(n); }
static int g___cxa_atexit(u64, u64, u64) { return 0; } static void g___cxa_finalize(u64) {}
static void g___stack_chk_fail() { reportState("The game's stack is damaged", nullptr); ExitProcess(3); }
static void g___assert2(const char* f, int l, const char* fn, const char* e) { say("assert %s:%d %s %s", f, l, fn, e); reportState("The game found an error in itself", nullptr); ExitProcess(3); }
static void g_android_set_abort_message(const char* m) { say("abort message: %s", m); }
static int g___android_log_write(int, const char* t, const char* m) { say("%s: %s", t ? t : "", m); return 1; }
static int g___android_log_print(int, const char* t, const char* f, Ctx* c) { std::string s; formatTo(s, f, Va(c, 3)); say("%s: %s", t ? t : "", s.c_str()); return 1; }
static void g___android_log_assert(const char* e, const char* t, const char* f, Ctx* c) { std::string s; if (f) formatTo(s, f, Va(c, 3)); say("%s: assert %s %s", t ? t : "", e ? e : "", s.c_str()); reportState("The game found an error in itself", nullptr); ExitProcess(3); }

u8 standardFiles[3 * 152]; u64 slIid(const char* n);
u64 dataSymbol(const char* n) {
  static u64 env[1] = { 0 }, envp = (u64)env;
  if (!strcmp(n, "environ")) return (u64)&envp; if (!strcmp(n, "__sF")) return (u64)standardFiles; if (!strncmp(n, "SL_IID_", 7)) return slIid(n + 7); return 0;
}
static const Export table[] = {
  FN(malloc), FN(free), FN(calloc), FN(realloc), FN(memalign), FNAS("aligned_alloc", g_memalign), FN(posix_memalign), FN(malloc_usable_size), FN(mmap), FNAS("mmap64", g_mmap), FN(munmap), FN(mremap), FN(msync), FN(madvise), FN(mprotect),
  FN(pthread_attr_init), FN(pthread_attr_destroy), FN(pthread_attr_setdetachstate), FN(pthread_attr_setstacksize), FN(pthread_create), FN(pthread_join), FN(pthread_detach), FN(pthread_exit), FN(pthread_self), FN(pthread_equal), FN(pthread_kill), FN(pthread_setname_np), FN(pthread_key_create), FN(pthread_key_delete), FN(pthread_getspecific), FN(pthread_setspecific), FN(pthread_once), FN(__cxa_thread_atexit_impl),
  FN(pthread_mutex_lock), FN(pthread_mutex_trylock), FN(pthread_mutex_unlock), FN(pthread_mutex_init), FN(pthread_mutex_destroy), FN(pthread_mutexattr_init), FN(pthread_mutexattr_destroy), FN(pthread_mutexattr_settype), FN(pthread_cond_init), FN(pthread_cond_destroy), FN(pthread_cond_signal), FN(pthread_cond_broadcast), FN(pthread_cond_wait), FN(pthread_cond_timedwait),
  FN(pthread_rwlock_init), FN(pthread_rwlock_destroy), FN(pthread_rwlock_rdlock), FN(pthread_rwlock_wrlock), FN(pthread_rwlock_unlock), FN(sem_init), FN(sem_destroy), FN(sem_post), FN(sem_wait), FN(sem_timedwait), FN(sem_getvalue), FN(sched_yield), FN(usleep), FN(sleep), FN(nanosleep), FN(setjmp), FN(longjmp),
  FN(sysconf), FN(getpagesize), FN(getauxval), FN(getenv), FN(putenv), FN(getpid), FN(getuid), FNAS("geteuid", g_getuid), FNAS("getgid", g_getuid), FNAS("getegid", g_getuid), FN(kill), FN(uname), FN(__system_property_get), FN(sysinfo), FN(getrlimit), FNAS("setrlimit", zero), FN(prctl), FN(__errno), FN(__get_h_errno), FN(getpwuid_r), FN(syscall),
  FNAS("sigaction", zero), FNAS("signal", zero), FNAS("sigprocmask", zero), FNAS("sigaddset", zero), FNAS("sigemptyset", zero), FNAS("sigfillset", zero), FNAS("sigwait", none), FNAS("fork", none), FNAS("execv", none), FNAS("execve", none), FNAS("execvp", none), FNAS("waitpid", none), FNAS("openlog", zero), FNAS("closelog", zero), FNAS("syslog", zero),
  FN(abort), FN(exit), FNAS("_exit", g_exit), FN(__cxa_atexit), FN(__cxa_finalize), FN(__stack_chk_fail), FN(__assert2), FN(android_set_abort_message), FN(__android_log_write), FN(__android_log_print), FN(__android_log_assert),
};
static Exporter add(table, _countof(table));
