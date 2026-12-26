// Files: the game's data is read straight out of the player's .xapk, everything the game writes goes to the save folder.
#include "guest.h"
#include <map>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <memory>
#include <deque>
#include <algorithm>
#include <unordered_map>

std::wstring saveDir, gameDir;
static std::wstring wide(const std::string& s) { int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0); std::wstring w(n, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n); return w; }
static std::string narrow(const std::wstring& w) { int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr); std::string s(n, 0); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr); return s; }
static size_t readAt(HANDLE h, void* p, size_t n, i64 at) {
  size_t done = 0; while (done < n) { OVERLAPPED o = {}; o.Offset = (DWORD)(at + done); o.OffsetHigh = (DWORD)((at + done) >> 32); DWORD got = 0; if (!ReadFile(h, (u8*)p + done, (DWORD)std::min<size_t>(n - done, 1 << 30), &got, &o) || !got) break; done += got; }
  return done;
}

// ---------------------------------------------------------------- unpacking
struct Huff { u16 count[16], sym[288]; };
static bool inflate(const u8* s, size_t sn, u8* d, size_t dn) {
  size_t sp = 0, dp = 0; u64 bits = 0; int nb = 0;
  auto need = [&](int n) { while (nb < n) { bits |= (u64)(sp < sn ? s[sp] : 0) << nb; sp++; nb += 8; } }; auto get = [&](int n) { if (!n) return 0u; need(n); u32 v = (u32)(bits & ((1ull << n) - 1)); bits >>= n; nb -= n; return v; };
  auto build = [](Huff& h, const u8* len, int n) { memset(h.count, 0, sizeof h.count); for (int k = 0; k < n; k++) h.count[len[k]]++; h.count[0] = 0; u16 off[16]; off[1] = 0; for (int k = 1; k < 15; k++) off[k + 1] = off[k] + h.count[k]; for (int k = 0; k < n; k++) if (len[k]) h.sym[off[len[k]]++] = (u16)k; };
  struct Fast { u16 v[1024]; }; static thread_local Fast fl, fd;
  auto fast = [](Fast& f, const Huff& h) { memset(f.v, 0, sizeof f.v); int code = 0, idx = 0; for (int l = 1; l <= 10; l++) { for (int k = 0; k < h.count[l]; k++, code++, idx++) { int r = 0; for (int b = 0; b < l; b++) if (code >> b & 1) r |= 1 << (l - 1 - b); for (; r < 1024; r += 1 << l) f.v[r] = (u16)(h.sym[idx] << 4 | l); } code <<= 1; } };
  auto sym = [&](const Huff& h, const Fast& f) { need(15); u16 v = f.v[bits & 1023]; if (v) { int l = v & 15; bits >>= l; nb -= l; return (int)(v >> 4); } int code = 0, first = 0, idx = 0; for (int l = 1; l < 16; l++) { code |= bits & 1; bits >>= 1; nb--; int c = h.count[l]; if (code - c < first) return (int)h.sym[idx + code - first]; idx += c; first = (first + c) << 1; code <<= 1; } return -1; };
  static const u16 lb[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 }, db[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
  static const u8 le[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 }, de[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
  for (bool last = false; !last;) {
    last = get(1); int type = get(2); static thread_local Huff L, D;
    if (type == 0) { bits >>= nb & 7; nb -= nb & 7; u32 n = get(16); get(16); while (n && nb >= 8) { if (dp >= dn) return false; d[dp++] = (u8)get(8); n--; } if (sp + n > sn || dp + n > dn) return false; memcpy(d + dp, s + sp, n); dp += n; sp += n; continue; }
    if (type == 3) return false; u8 len[320];
    if (type == 1) { for (int k = 0; k < 288; k++) len[k] = k < 144 ? 8 : k < 256 ? 9 : k < 280 ? 7 : 8; build(L, len, 288); for (int k = 0; k < 30; k++) len[k] = 5; build(D, len, 30); }
    else {
      int nl = get(5) + 257, nd = get(5) + 1, nc = get(4) + 4; static const u8 ord[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 }; memset(len, 0, sizeof len); for (int k = 0; k < nc; k++) len[ord[k]] = (u8)get(3);
      build(L, len, 19); fast(fl, L); u8 all[320] = {}; int k = 0; while (k < nl + nd) { int c = sym(L, fl); if (c < 0) return false; if (c < 16) all[k++] = (u8)c; else { int v = 0, r; if (c == 16) { if (!k) return false; v = all[k - 1]; r = 3 + get(2); } else r = c == 17 ? 3 + get(3) : 11 + get(7); if (k + r > nl + nd) return false; while (r--) all[k++] = (u8)v; } }
      build(L, all, nl); build(D, all + nl, nd);
    }
    fast(fl, L); fast(fd, D);
    for (;;) {
      int c = sym(L, fl); if (c < 0) return false; if (c < 256) { if (dp >= dn) return false; d[dp++] = (u8)c; continue; } if (c == 256) break; c -= 257; if (c > 28) return false;
      size_t n = lb[c] + get(le[c]); int q = sym(D, fd); if (q < 0 || q > 29) return false; size_t o = db[q] + get(de[q]); if (o > dp || dp + n > dn) return false; for (; n; n--, dp++) d[dp] = d[dp - o];
    }
  }
  return dp == dn;
}
struct Entry { i64 at; u32 packed, size; int method; };                  // at: local header, from the start of the outer file
struct Zip { HANDLE h = INVALID_HANDLE_VALUE; std::map<std::string, Entry> files; };
static bool openZip(Zip& z, HANDLE h, i64 base, i64 size) {
  z.h = h; size_t n = (size_t)std::min<i64>(size, 66000); std::vector<u8> t(n); if (readAt(h, t.data(), n, base + size - n) != n) return false; i64 e = -1;
  for (i64 k = (i64)n - 22; k >= 0; k--) if (*(u32*)&t[k] == 0x06054b50) { e = k; break; } if (e < 0) return false;
  u32 cn = *(u16*)&t[e + 10], cs = *(u32*)&t[e + 12], co = *(u32*)&t[e + 16]; std::vector<u8> c(cs); if (readAt(h, c.data(), cs, base + co) != cs) return false;
  for (size_t k = 0; cn-- && k + 46 <= cs;) { u8* p = &c[k]; if (*(u32*)p != 0x02014b50) return false; int nl = *(u16*)(p + 28), xl = *(u16*)(p + 30), cl = *(u16*)(p + 32); if (k + 46 + nl > cs) return false; z.files[std::string((char*)p + 46, nl)] = { base + *(u32*)(p + 42), *(u32*)(p + 20), *(u32*)(p + 24), *(u16*)(p + 10) }; k += 46 + nl + xl + cl; }
  return true;
}
static i64 dataAt(Zip& z, const Entry& e) { u8 h[30]; if (readAt(z.h, h, 30, e.at) != 30 || *(u32*)h != 0x04034b50) return -1; return e.at + 30 + *(u16*)(h + 26) + *(u16*)(h + 28); }
static std::vector<u8> readEntry(Zip& z, const Entry& e) {
  std::vector<u8> raw(e.packed); i64 at = dataAt(z, e); if (at < 0 || readAt(z.h, raw.data(), raw.size(), at) != raw.size()) return {};
  if (!e.method) return raw; std::vector<u8> out(e.size); if (!inflate(raw.data(), raw.size(), out.data(), out.size())) { say("damaged file in the package"); return {}; } return out;
}
static Zip apk; static HANDLE obbFile = INVALID_HANDLE_VALUE; static i64 obbBase; i64 obbSize;
static HANDLE openRead(const std::wstring& p) { return CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr); }
static i64 sizeOf(HANDLE h) { LARGE_INTEGER s; return GetFileSizeEx(h, &s) ? s.QuadPart : 0; }
static std::vector<std::wstring> list(const std::wstring& pat) { std::vector<std::wstring> r; WIN32_FIND_DATAW f; HANDLE h = FindFirstFileW(pat.c_str(), &f); if (h == INVALID_HANDLE_VALUE) return r; do if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) r.push_back(f.cFileName); while (FindNextFileW(h, &f)); FindClose(h); return r; }
std::vector<u8> gameIcon;               // the picture of the game, for its window
static bool isGame(Zip& z) { return z.files.count("lib/arm64-v8a/libABBS.so") != 0; }
bool openGameData(const std::wstring& dir, std::string& error) {
  bool sawOther = false;
  for (const wchar_t* pat : { L"\\*.xapk", L"\\*.zip" }) for (auto& n : list(dir + pat)) {
    HANDLE h = openRead(dir + L"\\" + n); if (h == INVALID_HANDLE_VALUE) continue; Zip x; i64 oa = -1, os = 0; bool ok = false;
    if (openZip(x, h, 0, sizeOf(h))) for (auto& f : x.files) {
      const std::string& s = f.first; if (f.second.method) continue;
      if (s.size() > 4 && !s.compare(s.size() - 4, 4, ".apk")) { Zip a; i64 at = dataAt(x, f.second); if (!ok && at >= 0 && openZip(a, h, at, f.second.size) && isGame(a)) { apk = a; ok = true; } else sawOther = true; }
      else if (s.size() > 4 && !s.compare(s.size() - 4, 4, ".obb") && s.find("main.") != s.npos) { oa = dataAt(x, f.second); os = f.second.size; }
    }
    if (ok && oa >= 0) { auto ic = x.files.find("icon.png"); if (ic != x.files.end()) gameIcon = readEntry(x, ic->second); obbFile = h; obbBase = oa; obbSize = os; say("game data: %s", narrow(n).c_str()); return true; }
    CloseHandle(h);
  }
  for (auto& n : list(dir + L"\\*.apk")) {
    HANDLE h = openRead(dir + L"\\" + n); if (h == INVALID_HANDLE_VALUE) continue; Zip a; if (!openZip(a, h, 0, sizeOf(h)) || !isGame(a)) { sawOther = true; CloseHandle(h); continue; }
    for (auto& o : list(dir + L"\\main.*.obb")) { HANDLE g = openRead(dir + L"\\" + o); if (g == INVALID_HANDLE_VALUE) continue; apk = a; obbFile = g; obbBase = 0; obbSize = sizeOf(g); say("game data: %s and %s", narrow(n).c_str(), narrow(o).c_str()); return true; }
    CloseHandle(h);
  }
  error = sawOther ? "There is an Android package here, but it is not the 64-bit Android version of Angry Birds Transformers." : "The game's files are missing."; return false;
}
std::vector<u8> readApk(const std::string& n) { auto f = apk.files.find(n); return f == apk.files.end() ? std::vector<u8>() : readEntry(apk, f->second); }
static std::wstring overlay(const std::string& n) { std::wstring p = gameDir + L"\\data\\" + wide(n); for (auto& c : p) if (c == '/') c = '\\'; DWORD a = GetFileAttributesW(p.c_str()); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) ? p : L""; }
bool assetExists(const std::string& n) { return apk.files.count("assets/" + n) || !overlay(n).empty(); }

// ---------------------------------------------------------------- open files
struct Pipe { std::deque<u8> q; bool closed = false; };
enum Kind { FREE, DISK, WINDOW, MEM, NUL, RANDOM, PIPE, EVENT, EPOLL, SOCKET };
struct Watch { u32 ev; u64 data; };
struct File { Kind kind = FREE; HANDLE h = INVALID_HANDLE_VALUE; i64 base = 0, size = 0, pos = 0; bool append = false, nonblock = false; std::vector<u8> mem; std::shared_ptr<Pipe> rd, wr; u64 count = 0; std::map<int, Watch> watch; std::string name; };
static std::shared_ptr<File> files[1024]; static std::mutex fileLock; static std::condition_variable_any fileEvent;
static int add(std::shared_ptr<File> f) { std::lock_guard<std::mutex> l(fileLock); for (int k = 3; k < 1024; k++) if (!files[k]) { files[k] = f; return k; } return ERR(24, -1); }
static std::shared_ptr<File> get(int fd) { std::lock_guard<std::mutex> l(fileLock); return fd >= 0 && fd < 1024 ? files[fd] : nullptr; }
static int winErr() { switch (GetLastError()) { case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: return 2; case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: return 17; case ERROR_DIR_NOT_EMPTY: return 39; case ERROR_DISK_FULL: return 28; case ERROR_DIRECTORY: return 20; default: return 13; } }

static std::string clean(const char* g) { std::string s = g, o; std::vector<std::string> p; size_t k = 0; while (k <= s.size()) { size_t e = s.find('/', k); if (e == s.npos) e = s.size(); std::string t = s.substr(k, e - k); if (t == "..") { if (!p.empty()) p.pop_back(); } else if (!t.empty() && t != ".") p.push_back(t); k = e + 1; } for (auto& t : p) o += "/" + t; return o.empty() ? "/" : o; }
std::wstring hostPath(const char* g) {
  std::string s = clean(g); static const char* roots[][2] = { { "/data/data/com.rovio.angrybirdstransformers", "" }, { "/data/user/0/com.rovio.angrybirdstransformers", "" }, { "/storage/emulated/0", "/sdcard" }, { "/sdcard", "/sdcard" } };
  std::string r = "/other" + s; for (auto& x : roots) { size_t n = strlen(x[0]); if (!s.compare(0, n, x[0]) && (s.size() == n || s[n] == '/')) { r = x[1] + s.substr(n); break; } }
  for (auto& c : r) { if (c == '/') c = '\\'; else if (strchr(":*?\"<>|", c)) c = '_'; } return saveDir + wide(r);
}
static std::shared_ptr<File> special(const std::string& s) {
  auto f = std::make_shared<File>(); f->name = s; auto text = [&](const char* t) { f->kind = MEM; f->mem.assign(t, t + strlen(t)); f->size = f->mem.size(); return f; };
  if (s.size() > 4 && !s.compare(s.size() - 4, 4, ".obb") && s.find("/main.") != s.npos) { f->kind = WINDOW; f->h = obbFile; f->base = obbBase; f->size = obbSize; return f; }
  if (s == "/dev/null") { f->kind = NUL; return f; } if (s == "/dev/urandom" || s == "/dev/random") { f->kind = RANDOM; return f; }
  if (s == "/proc/cpuinfo") return text("processor\t: 0\nprocessor\t: 1\nprocessor\t: 2\nprocessor\t: 3\nprocessor\t: 4\nprocessor\t: 5\nprocessor\t: 6\nprocessor\t: 7\nFeatures\t: fp asimd\nCPU implementer\t: 0x41\nCPU architecture: 8\nCPU part\t: 0xd0b\nHardware\t: PC\n");
  if (s == "/proc/meminfo") return text("MemTotal:        4194304 kB\nMemFree:         2097152 kB\nMemAvailable:    3145728 kB\n");
  if (s == "/proc/self/cmdline") return text("com.rovio.angrybirdstransformers");
  return nullptr;
}
static int openFile(const char* path, int fl, int) {
  std::string s = clean(path); if (auto f = special(s)) { if (logCalls) say("open %s", path); return add(f); }
  std::wstring w = hostPath(path); DWORD acc = (fl & 3) == 0 ? GENERIC_READ : (fl & 3) == 1 ? GENERIC_WRITE : GENERIC_READ | GENERIC_WRITE; DWORD how = fl & 0x40 ? fl & 0x80 ? CREATE_NEW : fl & 0x200 ? CREATE_ALWAYS : OPEN_ALWAYS : fl & 0x200 ? TRUNCATE_EXISTING : OPEN_EXISTING; if (how == TRUNCATE_EXISTING) acc |= GENERIC_WRITE;
  DWORD at = GetFileAttributesW(w.c_str()); if (at != INVALID_FILE_ATTRIBUTES && at & FILE_ATTRIBUTE_DIRECTORY) { if (fl & 3) return ERR(21, -1); auto f = std::make_shared<File>(); f->kind = NUL; f->name = s; return add(f); }
  HANDLE h = CreateFileW(w.c_str(), acc, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr); int e = h == INVALID_HANDLE_VALUE ? winErr() : 0;
  if (logCalls) say("open %s%s", path, e ? " - not there" : fl & 3 ? " (write)" : ""); if (e) return ERR(e, -1);
  auto f = std::make_shared<File>(); f->kind = DISK; f->h = h; f->append = fl & 0x400; f->name = s; return add(f);
}
static int g_open(const char* p, int fl, int mode) { return openFile(p, fl, mode); } static int g___open_2(const char* p, int fl) { return openFile(p, fl, 0); } static int g_openat(int, const char* p, int fl, int mode) { return openFile(p, fl, mode); }
static void shut(File& f) { if (f.kind == DISK) CloseHandle(f.h); if (f.rd) f.rd->closed = true; if (f.wr) f.wr->closed = true; }
static int g_close(int fd) { std::shared_ptr<File> f; { std::lock_guard<std::mutex> l(fileLock); if (fd < 3 || fd >= 1024 || !files[fd]) return ERR(9, -1); f = files[fd]; files[fd] = nullptr; for (auto& e : files) if (e && e->kind == EPOLL) e->watch.erase(fd); if (f.use_count() == 1) shut(*f); } fileEvent.notify_all(); return 0; }
static i64 length(File& f) { return f.kind == DISK ? sizeOf(f.h) : f.size; }
static i64 readFrom(std::shared_ptr<File> f, void* p, size_t n, i64 at) {
  switch (f->kind) {
    case DISK: return (i64)readAt(f->h, p, n, at);
    case WINDOW: if (at >= f->size) return 0; return (i64)readAt(f->h, p, (size_t)std::min<i64>(n, f->size - at), f->base + at);
    case MEM: { if (at >= f->size) return 0; size_t k = (size_t)std::min<i64>(n, f->size - at); memcpy(p, &f->mem[at], k); return k; }
    case RANDOM: { static HostFn rnd = nullptr; (void)rnd; u64 a = symbol("arc4random_buf"); call(a, (u64)p, n); return n; }
    default: return 0;
  }
}
int fdRead(int fd, void* p, size_t n, i64 at) { auto f = get(fd); return f ? (int)readFrom(f, p, n, at) : -1; }
static bool readable(File& f) { switch (f.kind) { case PIPE: return f.rd && (!f.rd->q.empty() || f.rd->closed); case EVENT: return f.count != 0; case SOCKET: return false; case EPOLL: return false; default: return true; } }
static bool writable(File& f) { return f.kind == PIPE ? (bool)f.wr : true; }
static i64 g_read(int fd, u8* p, size_t n) {
  auto f = get(fd); if (!f) return ERR(9, -1);
  if (f->kind == PIPE || f->kind == EVENT) {
    std::unique_lock<std::mutex> l(fileLock); while (!readable(*f)) { if (f->nonblock) return ERR(11, -1); fileEvent.wait(l); }
    if (f->kind == EVENT) { if (n < 8) return ERR(22, -1); *(u64*)p = f->count; f->count = 0; return 8; }
    size_t k = 0; auto& q = f->rd->q; while (k < n && !q.empty()) { p[k++] = q.front(); q.pop_front(); } return k;
  }
  if (f->kind == SOCKET) return ERR(107, -1);
  i64 r = readFrom(f, p, n, f->pos); f->pos += r; return r;
}
static i64 g___read_chk(int fd, u8* p, size_t n, size_t) { return g_read(fd, p, n); }
static i64 g_write(int fd, const u8* p, size_t n) {
  if (fd == 1 || fd == 2) { std::string s((char*)p, n); while (!s.empty() && s.back() == '\n') s.pop_back(); if (!s.empty()) say("%s", s.c_str()); return n; }
  auto f = get(fd); if (!f) return ERR(9, -1);
  if (f->kind == PIPE || f->kind == EVENT) { { std::lock_guard<std::mutex> l(fileLock); if (f->kind == EVENT) f->count += *(u64*)p; else { if (!f->wr || f->wr->closed) return ERR(32, -1); f->wr->q.insert(f->wr->q.end(), p, p + n); } } fileEvent.notify_all(); return n; }
  if (f->kind == NUL || f->kind == RANDOM) return n; if (f->kind != DISK) return ERR(9, -1);
  if (f->append) f->pos = sizeOf(f->h); size_t done = 0; while (done < n) { OVERLAPPED o = {}; i64 at = f->pos + done; o.Offset = (DWORD)at; o.OffsetHigh = (DWORD)(at >> 32); DWORD w = 0; if (!WriteFile(f->h, p + done, (DWORD)std::min<size_t>(n - done, 1 << 30), &w, &o)) return ERR(winErr(), -1); done += w; }
  f->pos += n; return n;
}
struct Iov { u8* p; size_t n; };
static i64 g_writev(int fd, Iov* v, int n) { i64 t = 0; for (int k = 0; k < n; k++) { i64 r = g_write(fd, v[k].p, v[k].n); if (r < 0) return t ? t : r; t += r; } return t; }
static i64 g_lseek(int fd, i64 o, int wh) { auto f = get(fd); if (!f) return ERR(9, -1); if (f->kind == PIPE || f->kind == EVENT) return ERR(29, -1); i64 p = wh == 0 ? o : wh == 1 ? f->pos + o : length(*f) + o; if (p < 0) return ERR(22, -1); return f->pos = p; }
static int cut(HANDLE h, i64 n) { FILE_END_OF_FILE_INFO e; e.EndOfFile.QuadPart = n; return SetFileInformationByHandle(h, FileEndOfFileInfo, &e, sizeof e) ? 0 : ERR(winErr(), -1); }
static int g_ftruncate(int fd, i64 n) { auto f = get(fd); return f && f->kind == DISK ? cut(f->h, n) : ERR(9, -1); }
static int g_fsync(int fd) { auto f = get(fd); if (f && f->kind == DISK) FlushFileBuffers(f->h); return 0; }
static int g_dup2(int a, int b) { std::lock_guard<std::mutex> l(fileLock); if (a < 0 || a > 1023 || b < 0 || b > 1023 || !files[a]) return ERR(9, -1); files[b] = files[a]; return b; }
static void g_fcntl(Ctx* c) { auto f = get((int)c->x[0]); int op = (int)c->x[1]; if (!f) { self()->err = 9; c->x[0] = ~0ull; return; } if (op == 4) f->nonblock = c->x[2] & 0x800; c->x[0] = op == 3 ? (f->nonblock ? 0x802 : 2) : 0; }
static void g_ioctl(Ctx* c) { auto f = get((int)c->x[0]); u32 op = (u32)c->x[1]; if (f && op == 0x5421) { f->nonblock = *(int*)c->x[2] != 0; c->x[0] = 0; return; } if (f && op == 0x541B) { std::lock_guard<std::mutex> l(fileLock); *(int*)c->x[2] = f->rd ? (int)f->rd->q.size() : 0; c->x[0] = 0; return; } self()->err = 25; c->x[0] = ~0ull; }

// ---------------------------------------------------------------- waiting for several at once
static int g_pipe2(int* p, int fl) { auto q = std::make_shared<Pipe>(); auto a = std::make_shared<File>(), b = std::make_shared<File>(); a->kind = b->kind = PIPE; a->rd = q; b->wr = q; a->nonblock = b->nonblock = fl & 0x800; p[0] = add(a); p[1] = add(b); return 0; }
static int g_pipe(int* p) { return g_pipe2(p, 0); }
static int g_socketpair(int, int, int, int* p) { auto q = std::make_shared<Pipe>(), r = std::make_shared<Pipe>(); auto a = std::make_shared<File>(), b = std::make_shared<File>(); a->kind = b->kind = PIPE; a->rd = q; a->wr = r; b->rd = r; b->wr = q; p[0] = add(a); p[1] = add(b); return 0; }
static int g_eventfd(u32 v, int fl) { auto a = std::make_shared<File>(); a->kind = EVENT; a->count = v; a->nonblock = fl & 0x800; return add(a); }
static int g_epoll_create1(int) { auto a = std::make_shared<File>(); a->kind = EPOLL; return add(a); }
struct EpollEvent { u32 ev; u32 pad; u64 data; };
static int g_epoll_ctl(int ep, int op, int fd, EpollEvent* e) { { std::lock_guard<std::mutex> l(fileLock); if (ep < 0 || ep > 1023 || !files[ep]) return ERR(9, -1); if (op == 2) files[ep]->watch.erase(fd); else files[ep]->watch[fd] = { e->ev, e->data }; } fileEvent.notify_all(); return 0; }
template<class F> static int waitFiles(int ms, F check) {
  std::unique_lock<std::mutex> l(fileLock); double end = now() + ms / 1000.0;
  for (;;) { int n = check(); if (n || !ms) return n; if (ms < 0) fileEvent.wait(l); else { double left = end - now(); if (left <= 0) return 0; fileEvent.wait_for(l, std::chrono::duration<double>(left)); } }
}
static int g_epoll_wait(int ep, EpollEvent* e, int max, int ms) {
  auto f = get(ep); if (!f) return ERR(9, -1);
  return waitFiles(ms, [&] { int n = 0; for (auto& w : f->watch) { if (n >= max) break; auto t = files[w.first]; u32 r = 0; if (!t) continue; if (w.second.ev & 1 && readable(*t)) r |= 1; if (w.second.ev & 4 && writable(*t)) r |= 4; if (r) e[n++] = { r, 0, w.second.data }; } return n; });
}
struct PollFd { int fd; i16 ev, rev; };
static int g_poll(PollFd* p, u64 n, int ms) { return waitFiles(ms, [&] { int c = 0; for (u64 k = 0; k < n; k++) { p[k].rev = 0; if (p[k].fd < 0) continue; auto t = p[k].fd < 1024 ? files[p[k].fd] : nullptr; if (!t) p[k].rev = 0x20; else { if (p[k].ev & 1 && readable(*t)) p[k].rev |= 1; if (p[k].ev & 4 && writable(*t)) p[k].rev |= 4; } if (p[k].rev) c++; } return c; }); }
static int g_select(int n, u64* r, u64* w, u64* x, i64* tv) {
  std::vector<u64> R(16), W(16); int words = (n + 63) / 64; if (r) memcpy(R.data(), r, words * 8); if (w) memcpy(W.data(), w, words * 8); if (x) memset(x, 0, words * 8);
  return waitFiles(tv ? (int)(tv[0] * 1000 + (tv[1] + 999) / 1000) : -1, [&] { int c = 0; if (r) memset(r, 0, words * 8); if (w) memset(w, 0, words * 8); for (int k = 0; k < n && k < 1024; k++) { auto& t = files[k]; if (!t) continue; if (R[k / 64] >> (k & 63) & 1 && readable(*t)) { r[k / 64] |= 1ull << (k & 63); c++; } if (W[k / 64] >> (k & 63) & 1 && writable(*t)) { w[k / 64] |= 1ull << (k & 63); c++; } } return c; });
}
static int g___FD_ISSET_chk(int fd, const u64* s, size_t) { return s[fd / 64] >> (fd & 63) & 1; } static void g___FD_SET_chk(int fd, u64* s, size_t) { s[fd / 64] |= 1ull << (fd & 63); }

// ---------------------------------------------------------------- there is no network
static int g_socket(int, int, int) { auto a = std::make_shared<File>(); a->kind = SOCKET; return add(a); }
static int offline() { return ERR(101, -1); }                             // network is unreachable
static int noName() { return 8; } static u64 noHost() { self()->herr = 1; return 0; } static u64 nothing() { return 0; } static int fine() { return 0; }
static int g_gethostname(char* p, size_t n) { strncpy(p, "localhost", n); return 0; }
static u32 g_inet_addr(const char* s) { u32 a, b, c, d; if (sscanf(s, "%u.%u.%u.%u", &a, &b, &c, &d) != 4) return ~0u; return a | b << 8 | c << 16 | d << 24; }
static int g_inet_pton(int af, const char* s, u8* d) { if (af != 2) return 0; u32 v = g_inet_addr(s); if (v == ~0u) return 0; memcpy(d, &v, 4); return 1; }
static const char* g_inet_ntop(int af, const u8* s, char* d, u32 n) { if (af == 2) _snprintf_s(d, n, _TRUNCATE, "%u.%u.%u.%u", s[0], s[1], s[2], s[3]); else _snprintf_s(d, n, _TRUNCATE, "::"); return d; }

// ---------------------------------------------------------------- questions about files
struct Stat { u64 dev, ino; u32 mode, nlink, uid, gid; u64 rdev, pad; i64 size; i32 blk, pad2; i64 blocks; i64 at, atn, mt, mtn, ct, ctn; u32 un[2]; };
static i64 unixTime(FILETIME f) { return (i64)(((u64)f.dwHighDateTime << 32 | f.dwLowDateTime) - 116444736000000000ull) / 10000000; }
static void fillStat(Stat* s, i64 size, bool dir, i64 t) { memset(s, 0, sizeof *s); s->mode = dir ? 0x41FF : 0x81B6; s->nlink = 1; s->uid = s->gid = 10123; s->size = dir ? 4096 : size; s->blk = 4096; s->blocks = (size + 511) / 512; s->at = s->mt = s->ct = t; s->dev = 1; s->ino = 1; }
static int g_stat(const char* p, Stat* s) {
  if (auto f = special(clean(p))) { fillStat(s, f->size, false, 1700000000); return 0; }
  WIN32_FILE_ATTRIBUTE_DATA a; if (!GetFileAttributesExW(hostPath(p).c_str(), GetFileExInfoStandard, &a)) { if (logCalls) say("stat %s - not there", p); return ERR(winErr(), -1); }
  fillStat(s, (i64)((u64)a.nFileSizeHigh << 32 | a.nFileSizeLow), a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY, unixTime(a.ftLastWriteTime)); return 0;
}
static int g_fstat(int fd, Stat* s) { auto f = get(fd); if (!f) return ERR(9, -1); FILETIME t = {}; i64 u = 1700000000; if (f->kind == DISK && GetFileTime(f->h, nullptr, nullptr, &t)) u = unixTime(t); fillStat(s, length(*f), false, u); if (f->kind == PIPE) s->mode = 0x1180; return 0; }
static int g_access(const char* p, int) { if (special(clean(p))) return 0; bool ok = GetFileAttributesW(hostPath(p).c_str()) != INVALID_FILE_ATTRIBUTES; if (logCalls) say("access %s%s", p, ok ? "" : " - not there"); return ok ? 0 : ERR(2, -1); }
static int g_mkdir(const char* p, int) { std::wstring w = hostPath(p); if (CreateDirectoryW(w.c_str(), nullptr)) return 0; return ERR(winErr(), -1); }
static int g_rmdir(const char* p) { return RemoveDirectoryW(hostPath(p).c_str()) ? 0 : ERR(winErr(), -1); }
static int g_unlink(const char* p) { return DeleteFileW(hostPath(p).c_str()) ? 0 : ERR(winErr(), -1); }
static int g_remove(const char* p) { std::wstring w = hostPath(p); DWORD a = GetFileAttributesW(w.c_str()); if (a == INVALID_FILE_ATTRIBUTES) return ERR(2, -1); return (a & FILE_ATTRIBUTE_DIRECTORY ? RemoveDirectoryW(w.c_str()) : DeleteFileW(w.c_str())) ? 0 : ERR(winErr(), -1); }
static int g_unlinkat(int, const char* p, int) { return g_remove(p); }
static int g_rename(const char* a, const char* b) { return MoveFileExW(hostPath(a).c_str(), hostPath(b).c_str(), MOVEFILE_REPLACE_EXISTING) ? 0 : ERR(winErr(), -1); }
static int g_truncate(const char* p, i64 n) { HANDLE h = CreateFileW(hostPath(p).c_str(), GENERIC_WRITE, 7, nullptr, OPEN_EXISTING, 0, nullptr); if (h == INVALID_HANDLE_VALUE) return ERR(winErr(), -1); int r = cut(h, n); CloseHandle(h); return r; }
static char* g_realpath(const char* p, char* o) { std::string s = clean(p); extern u64 gmalloc(size_t); if (!o) o = (char*)gmalloc(4096); strcpy(o, s.c_str()); return o; }
static char* g_getcwd(char* p, size_t) { strcpy(p, "/"); return p; }
static i64 g_readlink(const char*, u64, size_t) { return ERR(22, -1); }
static int g_statvfs(const char*, u64* s) { memset(s, 0, 112); s[0] = s[1] = 4096; ULARGE_INTEGER a, b; GetDiskFreeSpaceExW(saveDir.c_str(), &a, &b, nullptr); s[2] = b.QuadPart / 4096; s[3] = s[4] = a.QuadPart / 4096; s[10] = 255; return 0; }
struct Dirent { u64 ino; i64 off; u16 len; u8 type; char name[256]; };
struct Dir { std::vector<std::pair<std::string, bool>> v; size_t at = 0; Dirent e; };
static Dir* g_opendir(const char* p) { std::wstring w = hostPath(p); WIN32_FIND_DATAW f; HANDLE h = FindFirstFileW((w + L"\\*").c_str(), &f); if (h == INVALID_HANDLE_VALUE) return ERR(2, (Dir*)nullptr); Dir* d = new Dir; do d->v.push_back({ narrow(f.cFileName), (f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 }); while (FindNextFileW(h, &f)); FindClose(h); return d; }
static Dirent* g_readdir(Dir* d) { if (d->at >= d->v.size()) return nullptr; auto& x = d->v[d->at++]; memset(&d->e, 0, sizeof d->e); d->e.ino = d->at; d->e.off = d->at; d->e.len = 280; d->e.type = x.second ? 4 : 8; strncpy(d->e.name, x.first.c_str(), 255); return &d->e; }
static int g_closedir(Dir* d) { delete d; return 0; }

// ---------------------------------------------------------------- FILE
extern u8 standardFiles[];
struct Stream { int fd; bool wr, eof, err; std::vector<u8> buf; size_t at, len; i64 bufPos; int back; CRITICAL_SECTION cs; std::string line; };
static Stream* stdStream(int n) { static Stream s[3]; static bool made = [] { for (int k = 0; k < 3; k++) { s[k].fd = k; s[k].wr = k > 0; s[k].back = -1; InitializeCriticalSection(&s[k].cs); } return true; }(); return &s[n]; }
static Stream* S(u64 f) { u64 b = (u64)standardFiles; if (f >= b && f < b + 456) return stdStream(int(f - b) / 152); return (Stream*)f; }
struct Hold { Stream* s; Hold(Stream* x) : s(x) { EnterCriticalSection(&s->cs); } ~Hold() { LeaveCriticalSection(&s->cs); } };
static bool flush(Stream* s) { if (!s->wr || !s->len || s->fd < 3) return true; i64 r = g_write(s->fd, s->buf.data(), s->len); bool ok = r == (i64)s->len; s->len = 0; if (!ok) s->err = true; return ok; }
static void toRead(Stream* s) { if (s->wr) { flush(s); s->wr = false; s->at = s->len = 0; } }
static void toWrite(Stream* s) { if (!s->wr) { auto f = get(s->fd); if (f && s->len) f->pos -= s->len - s->at; s->at = s->len = 0; s->back = -1; s->wr = true; } }
static bool fill(Stream* s) { if (s->buf.empty()) s->buf.resize(16384); i64 r = g_read(s->fd, s->buf.data(), s->buf.size()); s->at = 0; s->len = r > 0 ? r : 0; if (r == 0) s->eof = true; if (r < 0) s->err = true; return r > 0; }
static Stream* makeStream(int fd, bool wr) { Stream* s = new Stream(); s->fd = fd; s->wr = wr; s->back = -1; InitializeCriticalSection(&s->cs); return s; }
static u64 g_fdopen(int fd, const char* m) { return (u64)makeStream(fd, *m != 'r'); }
static u64 g_fopen(const char* p, const char* m) { bool plus = strchr(m, '+'); int fl = *m == 'r' ? plus ? 2 : 0 : (plus ? 2 : 1) | 0x40 | (*m == 'a' ? 0x400 : 0x200); int fd = openFile(p, fl, 0666); if (fd < 0) return 0; if (*m == 'a') g_lseek(fd, 0, 2); return g_fdopen(fd, m); }
static int g_fflush(u64 f) { if (!f) return 0; Stream* s = S(f); Hold h(s); return flush(s) ? 0 : -1; }
static int g_fclose(u64 f) { Stream* s = S(f); if (s->fd < 3) return 0; { Hold h(s); flush(s); g_close(s->fd); } DeleteCriticalSection(&s->cs); delete s; return 0; }
static u64 g_freopen(const char*, const char*, u64 f) { return f; }
static size_t putBytes(Stream* s, const u8* p, size_t n) {
  if (s->fd < 3) { for (size_t k = 0; k < n; k++) { if (p[k] == '\n') { if (!s->line.empty()) say("%s", s->line.c_str()); s->line.clear(); } else s->line += (char)p[k]; } return n; }
  toWrite(s); if (s->buf.empty()) s->buf.resize(16384); if (n >= s->buf.size()) { flush(s); return g_write(s->fd, p, n) == (i64)n ? n : (s->err = true, 0); } if (s->len + n > s->buf.size()) flush(s); memcpy(&s->buf[s->len], p, n); s->len += n; return n;
}
static size_t getBytes(Stream* s, u8* p, size_t n) {
  toRead(s); size_t k = 0; if (n && s->back >= 0) { p[k++] = (u8)s->back; s->back = -1; }
  while (k < n) { if (s->at < s->len) { size_t m = std::min(n - k, s->len - s->at); memcpy(p + k, &s->buf[s->at], m); s->at += m; k += m; } else if (n - k >= 16384) { i64 r = g_read(s->fd, p + k, n - k); if (r <= 0) { if (r) s->err = true; else s->eof = true; break; } k += r; } else if (!fill(s)) break; } return k;
}
static size_t g_fread(u8* p, size_t a, size_t n, u64 f) { if (!a || !n) return 0; Stream* s = S(f); Hold h(s); return getBytes(s, p, a * n) / a; }
static size_t g_fwrite(const u8* p, size_t a, size_t n, u64 f) { if (!a || !n) return 0; Stream* s = S(f); Hold h(s); return putBytes(s, p, a * n) / a; }
static int g_fgetc(u64 f) { Stream* s = S(f); Hold h(s); u8 c; return getBytes(s, &c, 1) ? c : -1; }
static int g_ungetc(int c, u64 f) { Stream* s = S(f); Hold h(s); if (c < 0) return -1; if (s->back < 0) { s->back = c; s->eof = false; return c; } return -1; }
static char* g_fgets(char* p, int n, u64 f) { Stream* s = S(f); Hold h(s); int k = 0; while (k < n - 1) { u8 c; if (!getBytes(s, &c, 1)) break; p[k++] = c; if (c == '\n') break; } if (!k) return nullptr; p[k] = 0; return p; }
static int g_fputc(int c, u64 f) { u8 b = (u8)c; Stream* s = S(f); Hold h(s); return putBytes(s, &b, 1) ? b : -1; }
static int g_fputs(const char* t, u64 f) { Stream* s = S(f); Hold h(s); putBytes(s, (u8*)t, strlen(t)); return 1; }
static int g_puts(const char* t) { say("%s", t); return 1; } static int g_putchar(int c) { return g_fputc(c, (u64)standardFiles + 152); }
static i64 g_ftell(u64 f) { Stream* s = S(f); Hold h(s); auto x = get(s->fd); if (!x) return -1; return s->wr ? x->pos + s->len : x->pos - (s->len - s->at) - (s->back >= 0); }
static int g_fseek(u64 f, i64 o, int wh) { Stream* s = S(f); Hold h(s); auto x = get(s->fd); if (!x) return -1; if (s->wr) flush(s); else if (wh == 1) o -= (i64)(s->len - s->at) + (s->back >= 0); s->at = s->len = 0; s->back = -1; s->eof = false; return g_lseek(s->fd, o, wh) < 0 ? -1 : 0; }
static int g_feof(u64 f) { return S(f)->eof; } static int g_ferror(u64 f) { return S(f)->err; } static int g_fileno(u64 f) { return S(f)->fd; } static int g_setvbuf(u64, u64, int, size_t) { return 0; } static void g_clearerr(u64 f) { S(f)->eof = S(f)->err = false; } static void g_rewind(u64 f) { g_fseek(f, 0, 0); }
static int g_fprintf(u64 f, const char* t, Ctx* c) { std::string o; formatTo(o, t, Va(c, 2)); Stream* s = S(f); Hold h(s); putBytes(s, (u8*)o.data(), o.size()); return (int)o.size(); }
static int g_vfprintf(u64 f, const char* t, GuestVa* v) { std::string o; formatTo(o, t, Va(v)); Stream* s = S(f); Hold h(s); putBytes(s, (u8*)o.data(), o.size()); return (int)o.size(); }
static int g_printf(const char* t, Ctx* c) { std::string o; formatTo(o, t, Va(c, 1)); Stream* s = stdStream(1); Hold h(s); putBytes(s, (u8*)o.data(), o.size()); return (int)o.size(); }
static void g_perror(const char* t) { say("%s: error %d", t, self()->err); }
static u32 g_getwc(u64 f) { int c = g_fgetc(f); return c < 0 ? ~0u : c; } static u32 g_ungetwc(u32 c, u64 f) { return g_ungetc(c, f); } static u32 g_fputwc(u32 c, u64 f) { return g_fputc(c, f); }

// ---------------------------------------------------------------- assets
struct Asset { std::vector<u8> data; std::string name; i64 len; bool loaded; };
static u64 g_AAssetManager_fromJava(u64, u64) { return 0x1000; }
static std::vector<u8> readAll(const std::wstring& p) { HANDLE h = openRead(p); if (h == INVALID_HANDLE_VALUE) return {}; std::vector<u8> v((size_t)sizeOf(h)); readAt(h, v.data(), v.size(), 0); CloseHandle(h); return v; }
static Asset* g_AAssetManager_open(u64, const char* n, int) {
  std::string s = clean(n).substr(1); std::wstring o = overlay(s); auto f = apk.files.find("assets/" + s); if (logCalls) say("asset %s%s", n, o.empty() && f == apk.files.end() ? " - not there" : ""); if (o.empty() && f == apk.files.end()) return nullptr;
  Asset* a = new Asset; a->name = s; a->loaded = false; if (!o.empty()) { a->data = readAll(o); a->len = a->data.size(); a->loaded = true; } else a->len = f->second.size; return a;
}
static void loadAsset(Asset* a) { if (!a->loaded) { a->data = readApk("assets/" + a->name); a->loaded = true; } }
static void g_AAsset_close(Asset* a) { delete a; } static i64 g_AAsset_getLength(Asset* a) { return a->len; } static u64 g_AAsset_getBuffer(Asset* a) { loadAsset(a); return (u64)a->data.data(); }
int fdOpenAsset(const char* name, i64* start, i64* len) {
  auto f = std::make_shared<File>(); f->name = name; std::string s = clean(name).substr(1); std::wstring o = overlay(s);
  if (!o.empty()) { f->kind = MEM; f->mem = readAll(o); f->size = f->mem.size(); }
  else { auto e = apk.files.find("assets/" + s); if (e == apk.files.end()) return -1; if (e->second.method) { f->kind = MEM; f->mem = readEntry(apk, e->second); f->size = f->mem.size(); } else { f->kind = WINDOW; f->h = apk.h; f->base = dataAt(apk, e->second); f->size = e->second.size; } }
  *start = 0; *len = f->size; return add(f);
}
static int g_AAsset_openFileDescriptor(Asset* a, i64* st, i64* len) { return fdOpenAsset(a->name.c_str(), st, len); }
std::vector<std::string> assetList(const std::string& dir) { std::vector<std::string> v; std::string p = "assets/" + dir + "/"; for (auto f = apk.files.lower_bound(p); f != apk.files.end() && !f->first.compare(0, p.size(), p); ++f) { std::string r = f->first.substr(p.size()); r = r.substr(0, r.find('/')); if (!r.empty() && (v.empty() || v.back() != r)) v.push_back(r); } return v; }
struct AssetDir { std::vector<std::string> v; size_t at = 0; };
static AssetDir* g_AAssetManager_openDir(u64, const char* n) { AssetDir* d = new AssetDir; std::string p = clean(n); p = p == "/" ? "assets/" : "assets" + p + "/"; for (auto f = apk.files.lower_bound(p); f != apk.files.end() && !f->first.compare(0, p.size(), p); ++f) { std::string r = f->first.substr(p.size()); if (!r.empty() && r.find('/') == r.npos) d->v.push_back(r); } return d; }
static const char* g_AAssetDir_getNextFileName(AssetDir* d) { return d->at < d->v.size() ? d->v[d->at++].c_str() : nullptr; } static void g_AAssetDir_close(AssetDir* d) { delete d; }

static const Export table[] = {
  FN(open), FN(__open_2), FN(openat), FN(close), FN(read), FN(__read_chk), FN(write), FN(writev), FN(lseek), FNAS("lseek64", g_lseek), FN(ftruncate), FN(truncate), FN(fsync), FN(dup2), FN(fcntl), FN(ioctl), FN(pipe), FN(pipe2), FN(socketpair), FN(eventfd), FN(epoll_create1), FN(epoll_ctl), FN(epoll_wait), FN(poll), FN(select), FN(__FD_ISSET_chk), FN(__FD_SET_chk),
  FN(socket), FNAS("connect", offline), FNAS("bind", offline), FNAS("listen", offline), FNAS("accept", offline), FNAS("send", offline), FNAS("sendto", offline), FNAS("recv", offline), FNAS("recvfrom", offline), FNAS("sendfile", offline), FNAS("shutdown", fine), FNAS("getsockopt", offline), FNAS("setsockopt", fine), FNAS("getsockname", offline), FNAS("getpeername", offline), FNAS("getaddrinfo", noName), FNAS("getnameinfo", noName), FNAS("freeaddrinfo", fine), FNAS("gethostbyname", noHost), FNAS("gethostbyname2", noHost), FNAS("gethostbyaddr", noHost), FNAS("getprotobyname", nothing), FNAS("getprotobynumber", nothing), FNAS("getservbyname", nothing), FNAS("if_indextoname", nothing), FNAS("if_nametoindex", nothing), FN(gethostname), FN(inet_addr), FN(inet_pton), FN(inet_ntop),
  FN(stat), FNAS("stat64", g_stat), FNAS("lstat", g_stat), FN(fstat), FNAS("fstat64", g_fstat), FN(access), FN(mkdir), FN(rmdir), FN(unlink), FN(remove), FN(unlinkat), FN(rename), FN(realpath), FN(getcwd), FN(readlink), FN(statvfs), FN(opendir), FN(readdir), FN(closedir), FNAS("chdir", fine), FNAS("chmod", fine), FNAS("fchmod", fine), FNAS("fchmodat", fine), FNAS("fchown", fine), FNAS("flock", fine), FNAS("utime", fine), FNAS("utimes", fine), FNAS("utimensat", fine), FNAS("symlink", offline), FNAS("link", offline), FNAS("pathconf", offline), FNAS("fdopendir", nothing), FNAS("memfd_create", offline),
  FN(fopen), FN(fdopen), FN(freopen), FN(fflush), FN(fclose), FN(fread), FN(fwrite), FN(fgetc), FNAS("getc", g_fgetc), FN(ungetc), FN(fgets), FN(fputc), FNAS("putc", g_fputc), FN(fputs), FN(puts), FN(putchar), FN(ftell), FNAS("ftello", g_ftell), FN(fseek), FNAS("fseeko", g_fseek), FN(feof), FN(ferror), FN(fileno), FN(setvbuf), FN(clearerr), FN(rewind), FN(fprintf), FN(vfprintf), FN(printf), FN(perror), FN(getwc), FN(ungetwc), FN(fputwc),
  FN(AAssetManager_fromJava), FN(AAssetManager_open), FN(AAsset_close), FN(AAsset_getLength), FNAS("AAsset_getLength64", g_AAsset_getLength), FN(AAsset_getBuffer), FN(AAsset_openFileDescriptor), FN(AAssetManager_openDir), FN(AAssetDir_getNextFileName), FN(AAssetDir_close),
};
static Exporter addThem(table, _countof(table));
