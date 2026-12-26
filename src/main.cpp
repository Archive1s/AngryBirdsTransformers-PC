// Angry Birds Transformers for Windows: the window, the mouse and keyboard, and the start of the game.
#include "guest.h"
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <mmsystem.h>
#include <mutex>
#include <deque>
#include <functional>
#include <algorithm>
#include <intrin.h>

int screenW = 1280, screenH = 720; HWND window; volatile bool quitting; bool logCalls;
extern bool soundSilent; extern std::wstring soundFile; static bool profile; static HANDLE gameThread;
static bool aside; bool hidden; static bool fullscreen, vsync = true; static int winW = 1280, winH = 720; static std::wstring logFile, control; static FILE* logOut; static std::mutex logLock; static volatile bool gameDone;
extern float masterVolume; extern std::vector<u8> symbolFile;

void say(const char* f, ...) {
  char t[4000]; va_list v; va_start(v, f); _vsnprintf_s(t, sizeof t, _TRUNCATE, f, v); va_end(v);
  std::lock_guard<std::mutex> l(logLock); if (logOut) { fprintf(logOut, "%9.3f %5lu %s\n", now(), GetCurrentThreadId(), t); fflush(logOut); }
}
static std::wstring wide(const std::string& s) { int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0); std::wstring w(n ? n - 1 : 0, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n); return w; }
static void tell(const std::string& s) { say("message: %s", s.c_str()); if (!hidden) MessageBoxW(window, wide(s).c_str(), L"Angry Birds Transformers", MB_OK | MB_ICONINFORMATION); }

// ---------------------------------------------------------------- when something goes wrong
static bool readable(u64 a) { MEMORY_BASIC_INFORMATION m; return a > 0x10000 && !(a & 7) && VirtualQuery((void*)a, &m, sizeof m) && m.State == MEM_COMMIT && !(m.Protect & (PAGE_NOACCESS | PAGE_GUARD)); }
static void trace(Thread* t, u64 pc) {
  if (pc) say("  at %s", where(pc).c_str()); say("  from %s", where(t->c.x[30]).c_str()); u64 f = t->c.x[29];
  for (int k = 0; k < 40 && readable(f); k++) { u64 r = ((u64*)f)[1], n = ((u64*)f)[0]; if (!r) break; say("  from %s", where(r).c_str()); if (n <= f) break; f = n; }
}
void reportState(const char* why, CONTEXT* w) {
  Thread* t = self(); u64 pc = 0; if (w && (pc = cpuGuestPc(w->Rip))) cpuSpill(&t->c, w);
  say("=== %s (thread %d %s)", why, t->id, t->name); for (int k = 0; k < 32; k += 4) say("  x%-2d %016llx %016llx %016llx %016llx", k, t->c.x[k], t->c.x[k + 1], t->c.x[k + 2], k == 28 ? t->c.sp : t->c.x[k + 3]); trace(t, pc);
}
static LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
  DWORD c = e->ExceptionRecord->ExceptionCode; if (c != EXCEPTION_ACCESS_VIOLATION && c != EXCEPTION_ILLEGAL_INSTRUCTION && c != EXCEPTION_STACK_OVERFLOW && c != EXCEPTION_INT_DIVIDE_BY_ZERO && c != EXCEPTION_PRIV_INSTRUCTION && c != EXCEPTION_BREAKPOINT) return EXCEPTION_CONTINUE_SEARCH;
  static volatile long once; if (InterlockedExchange(&once, 1)) Sleep(3000); char t[200]; sprintf(t, "crash %08lx at %p, address %llx", c, e->ExceptionRecord->ExceptionAddress, e->ExceptionRecord->NumberParameters > 1 ? (u64)e->ExceptionRecord->ExceptionInformation[1] : 0); reportState(t, e->ContextRecord);
  if (!hidden) MessageBoxW(nullptr, L"The game ran into a problem and has to close.\n\nDetails are in log.txt in the save folder.", L"Angry Birds Transformers", MB_OK | MB_ICONERROR); ExitProcess(5);
}
static void onTrap(Ctx* c, u32 i) { if (i == 0xD4000001) { c->x[0] = (u64)-38; return; } char t[80]; sprintf(t, "instruction %08x at %x", i, c->pc); say("%s %s", t, where(c->pc).c_str()); if (!i || c->pc) { static int n; if (n++ > 20) { reportState(t, nullptr); ExitProcess(6); } } }
static void allThreads() { eachThread([](Thread* t, void*) { say("--- thread %d %s", t->id, t->name); trace(t, 0); }, nullptr); }

// ---------------------------------------------------------------- mouse, touch and keyboard go to the game's own thread
struct Event { int kind; int id; float x, y; int v; std::wstring s; }; static std::deque<Event> events; static std::mutex eventLock; static volatile bool typing;
static void post(int kind, int id, float x, float y, int v = 0, const std::wstring& s = L"") { std::lock_guard<std::mutex> l(eventLock); if (kind == 1 && !events.empty() && events.back().kind == 1 && events.back().id == id) { events.back().x = x; events.back().y = y; return; } events.push_back({ kind, id, x, y, v, s }); }
enum { DOWN, MOVE, UP, CANCEL, BACK, LETTER, SHOT, FOCUS, DUMP, CALLS, WHEEL };
void openKeyboard(bool on) { typing = on; }
static RECT view() { RECT r; GetClientRect(window, &r); int w = r.right, h = r.bottom; if (w < 1 || h < 1) return { 0, 0, 1, 1 }; int vw = w, vh = (int)((i64)w * screenH / screenW); if (vh > h) { vh = h; vw = (int)((i64)h * screenW / screenH); } r.left = (w - vw) / 2; r.top = (h - vh) / 2; r.right = r.left + vw; r.bottom = r.top + vh; return r; }
static void toGame(LPARAM l, float& x, float& y) { RECT r = view(); x = (GET_X_LPARAM(l) - r.left) * (float)screenW / (r.right - r.left); y = (GET_Y_LPARAM(l) - r.top) * (float)screenH / (r.bottom - r.top); }
static void setFullscreen(bool on) {
  static WINDOWPLACEMENT was = { sizeof was }; DWORD s = GetWindowLongW(window, GWL_STYLE);
  if (on) { GetWindowPlacement(window, &was); MONITORINFO m = { sizeof m }; GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m); SetWindowLongW(window, GWL_STYLE, s & ~WS_OVERLAPPEDWINDOW); SetWindowPos(window, HWND_TOP, m.rcMonitor.left, m.rcMonitor.top, m.rcMonitor.right - m.rcMonitor.left, m.rcMonitor.bottom - m.rcMonitor.top, SWP_FRAMECHANGED | SWP_NOOWNERZORDER); }
  else { SetWindowLongW(window, GWL_STYLE, s | WS_OVERLAPPEDWINDOW); SetWindowPlacement(window, &was); SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED); } fullscreen = on; if (!aside) WritePrivateProfileStringW(L"game", L"fullscreen", on ? L"1" : L"0", (gameDir + L"\\config.ini").c_str());
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
  float x, y;
  switch (m) {
    case WM_LBUTTONDOWN: SetCapture(h); toGame(l, x, y); post(DOWN, 0, x, y); return 0;
    case WM_MOUSEMOVE: if (w & MK_LBUTTON && GetCapture() == h) { toGame(l, x, y); post(MOVE, 0, x, y); } return 0;
    case WM_LBUTTONUP: if (GetCapture() == h) { ReleaseCapture(); toGame(l, x, y); post(UP, 0, x, y); } return 0;
    case WM_MOUSEWHEEL: post(WHEEL, 0, 0, 0, GET_WHEEL_DELTA_WPARAM(w)); return 0;
    case WM_SYSKEYDOWN: if (w == VK_RETURN && !(l & 1 << 30)) { setFullscreen(!fullscreen); return 0; } break;
    case WM_SYSCHAR: if (w == VK_RETURN) return 0; break;
    case WM_KEYDOWN: if (l & 1 << 30) return 0; if (w == VK_F11) setFullscreen(!fullscreen); else if (w == VK_ESCAPE) post(BACK, 0, 0, 0, 1); else if (w == VK_F12) { wchar_t p[MAX_PATH]; SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, 0, p); SYSTEMTIME t; GetLocalTime(&t); wchar_t n[80]; swprintf(n, 80, L"\\Angry Birds Transformers %04d-%02d-%02d %02d.%02d.%02d.bmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond); post(SHOT, 0, 0, 0, 0, std::wstring(p) + n); } return 0;
    case WM_KEYUP: if (w == VK_ESCAPE) post(BACK, 0, 0, 0, 0); return 0;
    case WM_CHAR: if (typing) post(LETTER, 0, 0, 0, (int)w); return 0;
    case WM_SIZING: {                                                // the window keeps the shape of the picture
      RECT* r = (RECT*)l; RECT e = { 0, 0, 0, 0 }; AdjustWindowRectExForDpi(&e, GetWindowLongW(h, GWL_STYLE), FALSE, GetWindowLongW(h, GWL_EXSTYLE), GetDpiForWindow(h)); int ex = e.right - e.left, ey = e.bottom - e.top, cw = r->right - r->left - ex, ch = r->bottom - r->top - ey;
      if (w == WMSZ_TOP || w == WMSZ_BOTTOM) r->right = r->left + MulDiv(ch, screenW, screenH) + ex; else { ch = MulDiv(cw, screenH, screenW); if (w == WMSZ_TOPLEFT || w == WMSZ_TOPRIGHT) r->top = r->bottom - ch - ey; else r->bottom = r->top + ch + ey; } return TRUE;
    }
    case WM_ACTIVATEAPP: post(FOCUS, 0, 0, 0, w != 0); return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO*)l)->ptMinTrackSize = { 480, 320 }; return 0;
    case WM_ERASEBKGND: return 1; case WM_CLOSE: quitting = true; return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

// ---------------------------------------------------------------- the game's thread
extern bool glStart(HWND, std::string&); extern bool glVsync(bool); extern void glSwap(), glShow(RECT, int, int), glScreen(int, int); extern bool glShot(const wchar_t*); extern void jniFrameDone();
static const char* VIEW = "Java_com_exient_ExientGLSurfaceView_";
static u64 native(const std::string& n, std::initializer_list<u64> a = {}, std::initializer_list<float> f = {}) {
  static std::vector<std::pair<std::string, u64>> known; u64 fn = 0; for (auto& k : known) if (k.first == n) fn = k.second; if (!fn) { fn = symbol(n.c_str()); if (!fn) { say("the game has no %s", n.c_str()); return 0; } known.push_back({ n, fn }); }
  Ctx* c = &self()->c; c->x[0] = jniEnv(); c->x[1] = jniObject("java/lang/Class"); int k = 2; for (u64 v : a) c->x[k++] = v; k = 0; for (float v : f) { c->v[k].d[0] = c->v[k].d[1] = 0; c->v[k++].f[0] = v; } cpuCall(c, fn); u64 r = c->x[0]; jniFrameDone(); return r;
}
static void touch(int kind, int id, float x, float y) { float t = (float)now(); int k = kind == DOWN ? 0 : kind == MOVE ? 2 : 1; int act = kind == DOWN ? 0 : kind == MOVE ? 1 : 3; native(std::string(VIEW) + "nativeInputAddTouchEvent", { (u64)k, (u64)(kind != UP), (u64)act, (u64)id }, { x, y, t }); }
static std::vector<std::function<void()>> jobs; void inGame(std::function<void()> f) { std::lock_guard<std::mutex> l(eventLock); jobs.push_back(std::move(f)); }
static void handle() {
  if (!jobs.empty()) { std::vector<std::function<void()>> j; { std::lock_guard<std::mutex> l(eventLock); j.swap(jobs); } for (auto& f : j) f(); }
  std::deque<Event> q; { std::lock_guard<std::mutex> l(eventLock); q.swap(events); } static const std::string kb = "Java_com_exient_XGS_XGSVirtualKeyboard_";
  for (Event& e : q) switch (e.kind) {
    case DOWN: case MOVE: case UP: touch(e.kind, e.id, e.x, e.y); break; case CANCEL: native(std::string(VIEW) + "nativeInputCancelTouchEvents"); break;
    case BACK: native(kb + "nativeBackButtonCallback__Z", { (u64)e.v }); break; case LETTER: native(kb + "nativeUnicodeCharCallback__I", { (u64)e.v }); break;
    case SHOT: say(glShot(e.s.c_str()) ? "picture saved" : "no picture"); break; case FOCUS: if (!hidden) { native(std::string(VIEW) + "nativeWindowFocusChanged", { (u64)e.v }); if (!e.v) native(std::string(VIEW) + "nativeInputCancelTouchEvents"); } break;
    case DUMP: allThreads(); break; case CALLS: logCalls = e.v; break;
  }
}
static DWORD WINAPI profiler(void*);
static void peek(const char* s) { char n[300] = ""; int c = 1; sscanf(s, "%299s %d", n, &c); u64 base = libraries.back()->base; const char* p = (char*)symbolFile.data(); size_t len = strlen(n); while (p && *p) { const char* e = strchr(p, '\n'); if (!e) break; const char* t = e; while (t > p && (t[-1] == '\r' || t[-1] == ' ')) t--; if ((size_t)(t - p) > len + 1 && t[-(i64)len - 1] == ' ' && !strncmp(t - len, n, len)) { u32* v = (u32*)(base + strtoull(p, nullptr, 16)); std::string o; char b[60]; for (int k = 0; k < c; k++) { sprintf(b, " %08x(%g)", v[k], *(float*)&v[k]); o += b; } say("%s =%s", n, o.c_str()); return; } p = e + 1; } say("no name %s", n); }
static void readControl() {                       // for tests: one command per line in a file
  static double next; if (control.empty() || now() < next) return; next = now() + .05; std::wstring t = control + L".run"; if (!MoveFileExW(control.c_str(), t.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
  FILE* f = _wfopen(t.c_str(), L"r"); if (!f) return; char l[600]; while (fgets(l, sizeof l, f)) { char w[32], s[500] = ""; float x = 0, y = 0; int id = 0; if (sscanf(l, "%31s", w) != 1) continue; std::string c = w; sscanf(l, "%*s %f %f %d", &x, &y, &id); sscanf(l, "%*s %499[^\r\n]", s);
    if (c == "down") post(DOWN, id, x, y); else if (c == "move") post(MOVE, id, x, y); else if (c == "up") post(UP, id, x, y); else if (c == "back") { post(BACK, 0, 0, 0, 1); post(BACK, 0, 0, 0, 0); } else if (c == "shot") post(SHOT, 0, 0, 0, 0, wide(s)); else if (c == "threads") post(DUMP, 0, 0, 0); else if (c == "calls") post(CALLS, 0, 0, 0, (int)x); else if (c == "peek") peek(s); else if (c == "profile") CreateThread(nullptr, 0, profiler, nullptr, 0, nullptr); else if (c == "quit") quitting = true; }
  fclose(f);
}
static void loadGame() {
  static const char* names[] = { "libc++_shared.so", "libBeaconSDK.so", "libABBS.so" };
  for (const char* n : names) { std::vector<u8> f = readApk(std::string("lib/arm64-v8a/") + n); if (f.empty() || !loadLibrary(n, f)) { tell(std::string("The game's file ") + n + " could not be loaded."); ExitProcess(2); } }
  jniStart(); if (!linkLibraries()) { tell("The game's code could not be prepared."); ExitProcess(2); }
  for (Library* l : libraries) { double t = now(); initLibrary(l); say("%s started in %.2f s", l->name.c_str(), now() - t); u64 on = 0; if (l->name == "libBeaconSDK.so") on = symbol("JNI_OnLoad"); if (on) say("JNI_OnLoad: %llx", call(on, jniVm(), 0)); }
}
static DWORD WINAPI game(void*) {
  std::string error; if (!glStart(window, error)) { tell(error); quitting = gameDone = true; return 1; } glVsync(vsync && !hidden); glScreen(screenW, screenH);
  loadGame(); const std::string v = VIEW; u64 act = jniObject("com/rovio/angrybirdstransformers/AngryBirdsTransformersActivity");
  native("Java_com_rovio_angrybirdstransformers_AngryBirdsTransformersActivity_nativeOnCreate", { act }); say("created");
  native(v + "nativeContextCreated"); native(v + "nativeWindowSurfaceCreated"); native(v + "nativeInitialize", { act, jniObject("android/content/res/AssetManager") }); say("initialised");
  native(v + "nativeSurfaceCreated"); native(v + "nativeSurfaceChanged", { (u64)screenW, (u64)screenH }); native(v + "nativeResume"); native(v + "nativeWindowFocusChanged", { 1 }); say("running");
  double stat = now(); int frames = 0;            // the game keeps to 60 pictures a second by itself
  bool away = false;
  while (!quitting) {
    if (!hidden && IsIconic(window)) { if (!away) { away = true; native(v + "nativeInputCancelTouchEvents"); native(v + "nativePause"); soundPause(true); } Sleep(30); continue; } if (away) { away = false; native(v + "nativeResume"); soundPause(false); }
    readControl(); handle(); if (!native(v + "nativeDrawFrame")) { say("the game ended itself"); break; }
    RECT r = view(), c; GetClientRect(window, &c); glShow(r, c.right, c.bottom); if (!hidden) glSwap();
    if (++frames == 300) { say("%.1f pictures a second", frames / (now() - stat)); frames = 0; stat = now(); }
  }
  native(v + "nativePause"); native(v + "nativeStop"); gameDone = quitting = true; return 0;
}

// ---------------------------------------------------------------- for tests: where the time goes
#include <dbghelp.h>
#include <map>
static DWORD WINAPI profiler(void*) {
  HMODULE d = LoadLibraryW(L"dbghelp.dll"); auto init = (decltype(&SymInitialize))GetProcAddress(d, "SymInitialize"); auto from = (decltype(&SymFromAddr))GetProcAddress(d, "SymFromAddr"); init(GetCurrentProcess(), nullptr, TRUE); std::map<std::string, int> m, mods; int n = 0; Thread* gt = nullptr; double t0 = now();
  while (now() - t0 < 10) {
    Sleep(1); CONTEXT c; c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER; if (!gt) { eachThread([](Thread* t, void* p) { if (!*(Thread**)p) *(Thread**)p = t; }, &gt); } SuspendThread(gameThread); if (!GetThreadContext(gameThread, &c)) { ResumeThread(gameThread); continue; } u64 lr = gt ? gt->c.x[30] : 0; ResumeThread(gameThread);
    n++; std::string s; u64 g = cpuGuestPc(c.Rip); if (g) { s = where(g); size_t p = s.find('+'); if (p != s.npos) s.resize(p); mods["game"]++; }
    else { alignas(8) char b[sizeof(SYMBOL_INFO) + 300]; SYMBOL_INFO* i = (SYMBOL_INFO*)b; i->SizeOfStruct = sizeof(SYMBOL_INFO); i->MaxNameLen = 299; DWORD64 o; HMODULE h = nullptr; wchar_t w[MAX_PATH] = L"?"; GetModuleHandleExW(6, (LPCWSTR)c.Rip, &h); GetModuleFileNameW(h, w, MAX_PATH); std::wstring f = w; f = f.substr(f.rfind('\\') + 1); std::string mod(f.begin(), f.end()); mods[mod]++; std::string by = where(lr); size_t p = by.find('+'); if (p != by.npos) by.resize(p); s = mod + " " + (from(GetCurrentProcess(), c.Rip, &o, i) ? i->Name : "") + " <- " + by; }
    m[s]++;
  }
  auto show = [&](std::map<std::string, int>& x, int top) { std::vector<std::pair<int, std::string>> v; for (auto& e : x) v.push_back({ e.second, e.first }); std::sort(v.rbegin(), v.rend()); for (int k = 0; k < (int)v.size() && k < top; k++) say("profile %5.1f%% %s", v[k].first * 100. / n, v[k].second.c_str()); }; show(mods, 12); show(m, 45); return 0;
}

// ---------------------------------------------------------------- start
std::string playerId() { static std::string id; if (!id.empty()) return id; std::wstring p = saveDir + L"\\id.txt"; if (FILE* f = _wfopen(p.c_str(), L"r")) { char t[64] = ""; fscanf(f, "%63s", t); fclose(f); id = t; } if (id.size() < 16) { GUID g; CoCreateGuid(&g); char t[20]; sprintf(t, "%08lx%04x%04x", g.Data1, g.Data2, g.Data3); id = t; if (FILE* f = _wfopen(p.c_str(), L"w")) { fputs(t, f); fclose(f); } } return id; }
void leave() { soundStop(); }
static bool goodCpu() { int r[4]; __cpuid(r, 1); if ((r[2] & (1 << 12 | 1 << 27 | 1 << 28)) != (1 << 12 | 1 << 27 | 1 << 28)) return false; if ((_xgetbv(0) & 6) != 6) return false; __cpuidex(r, 7, 0); if ((r[1] & (1 << 5 | 1 << 8 | 1 << 3)) != (1 << 5 | 1 << 8 | 1 << 3)) return false; __cpuid(r, 0x80000001); return r[2] >> 5 & 1; }
static void makeDirs(const std::wstring& w) { for (size_t k = 3; k <= w.size(); k++) if (k == w.size() || w[k] == '\\') CreateDirectoryW(w.substr(0, k).c_str(), nullptr); }
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED); now(); wchar_t me[MAX_PATH]; GetModuleFileNameW(nullptr, me, MAX_PATH); std::wstring exe = me; gameDir = exe.substr(0, exe.rfind('\\'));
  std::wstring ini = gameDir + L"\\config.ini"; auto num = [&](const wchar_t* k, int d) { return (int)GetPrivateProfileIntW(L"game", k, d, ini.c_str()); }; winW = num(L"width", 1280); winH = num(L"height", 720); fullscreen = num(L"fullscreen", 0); vsync = num(L"vsync", 1); masterVolume = num(L"volume", 100) / 100.f; bool log = num(L"log", 0); { extern double fpsScale; int f = num(L"fps", 60); fpsScale = f <= 0 ? 1000 : f / 60.; }
  wchar_t sv[MAX_PATH] = L""; GetPrivateProfileStringW(L"game", L"save", L"", sv, MAX_PATH, ini.c_str()); std::wstring data = gameDir; std::wstring syms;
  int n; wchar_t** a = CommandLineToArgvW(GetCommandLineW(), &n); for (int k = 1; k < n; k++) { std::wstring s = a[k]; auto next = [&] { return k + 1 < n ? std::wstring(a[++k]) : std::wstring(); }; if (s == L"--data") data = next(); else if (s == L"--wav") soundFile = next(); else if (s == L"--profile") profile = true; else if (s == L"--save") wcscpy(sv, next().c_str()); else if (s == L"--log") log = true; else if (s == L"--calls") log = logCalls = true; else if (s == L"--hidden") hidden = true; else if (s == L"--aside") aside = true; else if (s == L"--control") control = next(); else if (s == L"--symbols") syms = next(); else if (s == L"--size") swscanf(next().c_str(), L"%dx%d", &winW, &winH); else if (s == L"--window") fullscreen = false; else if (s == L"--full") fullscreen = true; }
  if (sv[0]) saveDir = sv; else { wchar_t p[MAX_PATH]; SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, p); saveDir = std::wstring(p) + L"\\Rovio\\Angry Birds Transformers"; } makeDirs(saveDir + L"\\files"); makeDirs(saveDir + L"\\cache"); makeDirs(saveDir + L"\\sdcard\\Android\\data\\com.rovio.angrybirdstransformers\\files");
  logFile = saveDir + L"\\log.txt"; logOut = _wfsopen(logFile.c_str(), L"w", _SH_DENYNO); (void)log; if (!syms.empty()) if (FILE* f = _wfopen(syms.c_str(), L"rb")) { fseek(f, 0, SEEK_END); symbolFile.resize(ftell(f) + 1); fseek(f, 0, SEEK_SET); fread(symbolFile.data(), 1, symbolFile.size() - 1, f); fclose(f); }
  if (!goodCpu()) { tell("This game needs a processor with AVX2 (Intel from 2013, AMD from 2015)."); return 1; } timeBeginPeriod(1);
  std::string error; if (!openGameData(data, error)) { tell(error + "\n\nPut the .xapk file of Angry Birds Transformers 2.43.0 (Android) into this folder, next to the game's .exe, and start it again."); return 1; }
  if (!cpuInit(48 << 20, 64 << 20)) { tell("There is not enough free memory for the game."); return 1; } cpuTrap = onTrap; AddVectoredExceptionHandler(1, crashed);
  WNDCLASSW wc = { CS_OWNDC, proc, 0, 0, inst, LoadIconW(inst, MAKEINTRESOURCEW(1)), LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)), nullptr, nullptr, L"AngryBirdsTransformers" }; if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512)); RegisterClassW(&wc);
  { // the picture has the shape and the size of the monitor and is then fitted into the window
    MONITORINFO mi = { sizeof mi }; GetMonitorInfoW(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &mi); int mw = mi.rcMonitor.right - mi.rcMonitor.left, mh = mi.rcMonitor.bottom - mi.rcMonitor.top, want = num(L"render", 0); double shape = std::max(4 / 3., std::min(2.4, (double)mw / std::max(mh, 1)));
    screenH = want >= 240 && want <= 4320 ? want : std::min(mh, 1440); screenW = (int)(screenH * shape + .5) & ~1; if (hidden) { screenW = winW; screenH = winH; } else winW = (int)(winH * shape + .5);
  }
  RECT area; SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0); RECT r = { 0, 0, winW, winH }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE); int ww = std::min<int>(r.right - r.left, area.right - area.left), wh = std::min<int>(r.bottom - r.top, area.bottom - area.top); bool full = fullscreen; fullscreen = false;
  window = CreateWindowExW(hidden ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : 0, wc.lpszClassName, L"Angry Birds Transformers", hidden ? WS_POPUP : WS_OVERLAPPEDWINDOW, area.left + (area.right - area.left - ww) / 2, area.top + (area.bottom - area.top - wh) / 2, hidden ? winW : ww, hidden ? winH : wh, nullptr, nullptr, inst, nullptr);
  { extern std::vector<u8> gameIcon; auto icon = [&](int m) { return CreateIconFromResourceEx(gameIcon.data(), (DWORD)gameIcon.size(), TRUE, 0x30000, GetSystemMetrics(m), GetSystemMetrics(m), 0); }; if (!gameIcon.empty()) if (HICON a = icon(SM_CXICON), b = icon(SM_CXSMICON); a && b) { SendMessageW(window, WM_SETICON, ICON_BIG, (LPARAM)a); SendMessageW(window, WM_SETICON, ICON_SMALL, (LPARAM)b); } else say("no window icon: %lu", GetLastError()); }
  if (aside) { SetWindowLongW(window, GWL_EXSTYLE, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE); SetWindowPos(window, HWND_BOTTOM, GetSystemMetrics(SM_CXSCREEN) - 12, 0, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE); ShowWindow(window, SW_SHOWNOACTIVATE); }     // for tests: a real window, out of sight
  else if (!hidden) { ShowWindow(window, SW_SHOW); if (full) setFullscreen(true); }
  soundSilent = hidden; HANDLE t = gameThread = CreateThread(nullptr, 4 << 20, game, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
  while (!gameDone) { MsgWaitForMultipleObjects(1, &t, FALSE, 100, QS_ALLINPUT); MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } if (quitting) { static double q = now(); if (!hidden) ShowWindow(window, SW_HIDE); if (now() - q > 6) break; } }
  leave(); say("closed"); ExitProcess(0);
}
