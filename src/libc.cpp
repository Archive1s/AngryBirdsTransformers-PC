// The parts of Android's C library that are only text, numbers and time.
#include "guest.h"
#include <cmath>
#include <ctime>
#include <cstdio>
#include <algorithm>
#include <unordered_map>
#include <mutex>
#include <bcrypt.h>

double now() { static LARGE_INTEGER f, s; if (!f.QuadPart) { QueryPerformanceFrequency(&f); QueryPerformanceCounter(&s); } LARGE_INTEGER t; QueryPerformanceCounter(&t); return double(t.QuadPart - s.QuadPart) / f.QuadPart; }

// ---------------------------------------------------------------- 128-bit floating point, only as a way through
double quadToDouble(const u8* q) {
  u64 l, h; memcpy(&l, q, 8); memcpy(&h, q + 8, 8); int e = int(h >> 48 & 0x7FFF); u64 m = (h & 0xFFFFFFFFFFFFull) << 4 | l >> 60; if (l << 4) m |= (l >> 59 & 1) && 0;
  u64 s = h & 0x8000000000000000ull, r; if (e == 0x7FFF) r = s | 0x7FF0000000000000ull | m; else if (e == 0) r = s; else { int x = e - 16383 + 1023; if (x <= 0) r = s; else if (x >= 2047) r = s | 0x7FF0000000000000ull; else r = (s | (u64)x << 52 | m) + (l >> 59 & 1); }
  double d; memcpy(&d, &r, 8); return d;
}
void doubleToQuad(double d, void* q) {
  if (d != 0 && std::fabs(d) < 2.3e-308) d = 0; u64 b; memcpy(&b, &d, 8); u64 s = b & 0x8000000000000000ull, m = b & 0xFFFFFFFFFFFFFull; int e = int(b >> 52 & 0x7FF); u64 h, l = m << 60;
  if (e == 0) { h = s; l = 0; } else h = s | (u64)(e == 0x7FF ? 0x7FFF : e - 1023 + 16383) << 48 | m >> 4;
  memcpy(q, &l, 8); memcpy((u8*)q + 8, &h, 8);
}

// ---------------------------------------------------------------- printf and scanf
static void utf8(std::string& o, u32 c) { if (c < 0x80) o += (char)c; else if (c < 0x800) { o += (char)(0xC0 | c >> 6); o += (char)(0x80 | (c & 63)); } else if (c < 0x10000) { o += (char)(0xE0 | c >> 12); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); } else { o += (char)(0xF0 | c >> 18); o += (char)(0x80 | (c >> 12 & 63)); o += (char)(0x80 | (c >> 6 & 63)); o += (char)(0x80 | (c & 63)); } }
int formatTo(std::string& out, const char* f, Va va) {
  size_t start = out.size();
  while (*f) {
    if (*f != '%') { const char* e = f; while (*e && *e != '%') e++; out.append(f, e - f); f = e; continue; }
    f++; if (*f == '%') { out += '%'; f++; continue; }
    bool left = false, plus = false, space = false, alt = false, zero = false; int width = 0, prec = -1, len = 0;
    for (;; f++) { if (*f == '-') left = true; else if (*f == '+') plus = true; else if (*f == ' ') space = true; else if (*f == '#') alt = true; else if (*f == '0') zero = true; else if (*f != '\'') break; }
    if (*f == '*') { width = (int)va.i(); if (width < 0) { left = true; width = -width; } f++; } else while (*f >= '0' && *f <= '9') width = width * 10 + *f++ - '0';
    if (*f == '.') { f++; prec = 0; if (*f == '*') { prec = (int)va.i(); f++; } else while (*f >= '0' && *f <= '9') prec = prec * 10 + *f++ - '0'; }
    for (;; f++) { if (*f == 'h') len--; else if (*f == 'l') len++; else if (*f == 'q' || *f == 'j' || *f == 'z' || *f == 't') len = 2; else if (*f == 'L') len = 3; else break; }
    char c = *f; if (!c) break; f++;
    char t[512]; std::string s, sign;
    switch (c) {
      case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'p': {
        u64 v = va.i(); if (c == 'p') { alt = true; len = 2; } bool neg = false;
        if (c == 'd' || c == 'i') { i64 x = len <= -2 ? (i8)v : len == -1 ? (i16)v : len == 0 ? (i32)v : (i64)v; neg = x < 0; v = neg ? 0 - (u64)x : (u64)x; if (neg) sign = "-"; else if (plus) sign = "+"; else if (space) sign = " "; }
        else v = len <= -2 ? (u8)v : len == -1 ? (u16)v : len == 0 ? (u32)v : v;
        if (!(prec == 0 && v == 0)) sprintf(t, c == 'x' || c == 'p' ? "%llx" : c == 'X' ? "%llX" : c == 'o' ? "%llo" : "%llu", v); else t[0] = 0;
        s = t; if (alt && c == 'o' && (s.empty() || s[0] != '0')) s = "0" + s; if (alt && (c == 'p' || ((c == 'x' || c == 'X') && v))) sign = c == 'X' ? "0X" : "0x";
        if ((int)s.size() < prec) s.insert(0, prec - s.size(), '0'); else if (prec < 0 && zero && !left && (int)(s.size() + sign.size()) < width) s.insert(0, width - s.size() - sign.size(), '0');
        s = sign + s; break;
      }
      case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
        double v = len == 3 ? quadToDouble(va.q()) : va.d();
        if (v != v || std::isinf(v)) { s = v != v ? "nan" : "inf"; if (c < 'a') s = v != v ? "NAN" : "INF"; if (v == v && v < 0) s = "-" + s; else if (plus) s = "+" + s; else if (space) s = " " + s; break; }
        char m[32], *w = m; *w++ = '%'; if (plus) *w++ = '+'; if (space) *w++ = ' '; if (alt) *w++ = '#'; if (zero && !left) *w++ = '0'; if (zero && !left && width) w += sprintf(w, "%d", width); if (prec >= 0) w += sprintf(w, ".%d", prec); *w++ = c; *w = 0;
        int n = _snprintf_s(t, sizeof t, _TRUNCATE, m, v); if (n >= 0) s = t; else { std::vector<char> big(400 + (prec > 0 ? prec : 0) + width); _snprintf_s(big.data(), big.size(), _TRUNCATE, m, v); s = big.data(); }
        break;
      }
      case 'c': if (len > 0) utf8(s, (u32)va.i()); else s = std::string(1, (char)va.i()); break;
      case 's': case 'S':
        if (len > 0 || c == 'S') { const u32* p = (u32*)va.i(); if (!p) s = "(null)"; else for (; *p && (prec < 0 || (int)s.size() < prec); p++) utf8(s, *p); }
        else { const char* p = (char*)va.i(); if (!p) p = "(null)"; s.assign(p, prec < 0 ? strlen(p) : strnlen(p, prec)); }
        break;
      case 'n': { u64 p = va.i(); int n = int(out.size() - start); if (len > 0) *(i64*)p = n; else *(int*)p = n; continue; }
      case 'm': s = strerror(self()->err); break;
      default: s = c;
    }
    if ((int)s.size() < width) { if (left) s.append(width - s.size(), ' '); else s.insert(0, width - s.size(), ' '); }
    out += s;
  }
  return int(out.size() - start);
}
static int put(char* d, size_t n, const std::string& s) { if (n) { size_t k = std::min(n - 1, s.size()); memcpy(d, s.data(), k); d[k] = 0; } return (int)s.size(); }
static int g_vsnprintf(char* d, size_t n, const char* f, GuestVa* v) { std::string s; formatTo(s, f, Va(v)); return put(d, n, s); }
static int g___vsnprintf_chk(char* d, size_t n, int, size_t, const char* f, GuestVa* v) { return g_vsnprintf(d, n, f, v); }
static int g_vsprintf(char* d, const char* f, GuestVa* v) { return g_vsnprintf(d, 1 << 30, f, v); }
static int g_snprintf(char* d, size_t n, const char* f, Ctx* c) { std::string s; formatTo(s, f, Va(c, 3)); return put(d, n, s); }
static int g_sprintf(char* d, const char* f, Ctx* c) { std::string s; formatTo(s, f, Va(c, 2)); return put(d, 1 << 30, s); }
u64 gmalloc(size_t n);
static int g_vasprintf(char** d, const char* f, GuestVa* v) { std::string s; formatTo(s, f, Va(v)); *d = (char*)gmalloc(s.size() + 1); return put(*d, s.size() + 1, s); }
static int g_asprintf(char** d, const char* f, Ctx* c) { std::string s; formatTo(s, f, Va(c, 2)); *d = (char*)gmalloc(s.size() + 1); return put(*d, s.size() + 1, s); }
static int scan(const char* s, const char* f, Va va) {
  std::string g; void* p[32] = {}; int n = 0;
  while (*f) {
    if (*f != '%') { g += *f++; continue; }
    g += *f++; if (*f == '%') { g += *f++; continue; }
    bool skip = false; if (*f == '*') { skip = true; g += *f++; }
    while (*f >= '0' && *f <= '9') g += *f++;
    int len = 0; for (;; f++) { if (*f == 'h') len--; else if (*f == 'l') len++; else if (*f == 'q' || *f == 'j' || *f == 'z' || *f == 't' || *f == 'L') len = 2; else break; }
    char c = *f; if (!c) break;
    if (strchr("diuxXon", c)) g += len <= -2 ? "hh" : len == -1 ? "h" : len > 0 ? "ll" : ""; else if (strchr("fFeEgGaA", c)) g += len > 0 ? "l" : ""; else if (c == 'p') { g += "ll"; c = 'x'; }
    g += c; f++;
    if (c == '[') { if (*f == '^') g += *f++; if (*f == ']') g += *f++; while (*f && *f != ']') g += *f++; if (*f) g += *f++; }
    if (!skip && n < 32) p[n++] = (void*)va.i();
  }
  return sscanf(s, g.c_str(), p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8], p[9], p[10], p[11], p[12], p[13], p[14], p[15], p[16], p[17], p[18], p[19], p[20], p[21], p[22], p[23], p[24], p[25], p[26], p[27], p[28], p[29], p[30], p[31]);
}
static int g_sscanf(const char* s, const char* f, Ctx* c) { return scan(s, f, Va(c, 2)); }
static int g_vsscanf(const char* s, const char* f, GuestVa* v) { return scan(s, f, Va(v)); }

// ---------------------------------------------------------------- memory and strings
static u64 g_memcpy(u8* d, const u8* s, size_t n) { memmove(d, s, n); return (u64)d; }
static u64 g_memset(u8* d, int c, size_t n) { memset(d, c, n); return (u64)d; }
static u64 g_memchr(const u8* s, int c, size_t n) { return (u64)memchr(s, c, n); }
static u64 g_memrchr(const u8* s, int c, size_t n) { while (n--) if (s[n] == (u8)c) return (u64)(s + n); return 0; }
static int g_memcmp(const u8* a, const u8* b, size_t n) { return memcmp(a, b, n); }
static u64 g_memmem(const u8* h, size_t hn, const u8* s, size_t n) { if (!n) return (u64)h; for (size_t k = 0; k + n <= hn; k++) if (h[k] == s[0] && !memcmp(h + k, s, n)) return (u64)(h + k); return 0; }
static u64 g___memcpy_chk(u8* d, const u8* s, size_t n, size_t) { return g_memcpy(d, s, n); }
static u64 g___memset_chk(u8* d, int c, size_t n, size_t) { return g_memset(d, c, n); }
static size_t g_strlen(const char* s) { return strlen(s); }
static size_t g_strnlen(const char* s, size_t n) { return strnlen(s, n); }
static size_t g___strlen_chk(const char* s, size_t) { return strlen(s); }
static char* g_strchr(const char* s, int c) { return (char*)strchr(s, c); }
static char* g___strchr_chk(const char* s, int c, size_t) { return (char*)strchr(s, c); }
static char* g_strrchr(const char* s, int c) { return (char*)strrchr(s, c); }
static char* g___strrchr_chk(const char* s, int c, size_t) { return (char*)strrchr(s, c); }
static int g_strcmp(const char* a, const char* b) { return strcmp(a, b); }
static int g_strncmp(const char* a, const char* b, size_t n) { return strncmp(a, b, n); }
static int g_strcasecmp(const char* a, const char* b) { return _stricmp(a, b); }
static int g_strncasecmp(const char* a, const char* b, size_t n) { return _strnicmp(a, b, n); }
static char* g_strcpy(char* d, const char* s) { return strcpy(d, s); }
static char* g_strncpy(char* d, const char* s, size_t n) { return strncpy(d, s, n); }
static char* g___strncpy_chk(char* d, const char* s, size_t n, size_t) { return strncpy(d, s, n); }
static char* g_stpcpy(char* d, const char* s) { size_t n = strlen(s); memcpy(d, s, n + 1); return d + n; }
static char* g_strcat(char* d, const char* s) { return strcat(d, s); }
static char* g_strncat(char* d, const char* s, size_t n) { return strncat(d, s, n); }
static char* g_strstr(const char* a, const char* b) { return (char*)strstr(a, b); }
static char* g_strpbrk(const char* a, const char* b) { return (char*)strpbrk(a, b); }
static size_t g_strspn(const char* a, const char* b) { return strspn(a, b); }
static size_t g_strcspn(const char* a, const char* b) { return strcspn(a, b); }
static char* g_strtok(char* a, const char* b) { return strtok(a, b); }
static char* g_strdup(const char* s) { size_t n = strlen(s) + 1; char* d = (char*)gmalloc(n); memcpy(d, s, n); return d; }
static const char* g_strerror(int e) { return strerror(e); }
static int g_strerror_r(int e, char* b, size_t n) { put(b, n, strerror(e)); return 0; }
static const char* g_basename(const char* p) { if (!p || !*p) return "."; const char* s = strrchr(p, '/'); return s && s[1] ? s + 1 : p; }
static i64 g_strtol(const char* s, char** e, int b) { return _strtoi64(s, e, b); }
static u64 g_strtoul(const char* s, char** e, int b) { return _strtoui64(s, e, b); }
static i64 g_strtoll_l(const char* s, char** e, int b, u64) { return _strtoi64(s, e, b); }
static u64 g_strtoull_l(const char* s, char** e, int b, u64) { return _strtoui64(s, e, b); }
static double g_strtod(const char* s, char** e) { return strtod(s, e); }
static float g_strtof(const char* s, char** e) { return strtof(s, e); }
static void g_strtold(Ctx* c) { doubleToQuad(strtod((char*)c->x[0], (char**)c->x[1]), &c->v[0]); }
static int g_atoi(const char* s) { return (int)_strtoi64(s, nullptr, 10); }
static double g_atof(const char* s) { return atof(s); }
static int g_strcoll_l(const char* a, const char* b, u64) { return strcmp(a, b); }
static size_t g_strxfrm_l(char* d, const char* s, size_t n, u64) { size_t k = strlen(s); if (k < n) memcpy(d, s, k + 1); return k; }
static int g_fnmatch(const char* p, const char* s, int f) {
  for (; *p; p++) {
    if (*p == '*') { while (*p == '*') p++; if (!*p) return 0; for (; *s; s++) if (!g_fnmatch(p, s, f)) return 0; return 1; }
    if (!*s) return 1; if (*p == '?') { s++; continue; } if (*p == '\\' && p[1]) p++; if (*p != *s++) return 1;
  }
  return *s ? 1 : 0;
}
static int is(int c, int k) { return c >= 0 && c < 128 ? _isctype(c, k) != 0 : 0; }
static int g_isalnum(int c) { return is(c, _ALPHA | _DIGIT); } static int g_isalpha(int c) { return is(c, _ALPHA); } static int g_isspace(int c) { return is(c, _SPACE); }
static int g_isupper(int c) { return is(c, _UPPER); } static int g_islower(int c) { return is(c, _LOWER); } static int g_isdigit(int c) { return c >= '0' && c <= '9'; } static int g_isxdigit(int c) { return is(c, _HEX); }
static int g_isprint(int c) { return c >= 32 && c < 127; } static int g_ispunct(int c) { return is(c, _PUNCT); }
static int g_tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; } static int g_toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

// ---------------------------------------------------------------- numbers
static float g_sinf(float a) { return sinf(a); } static float g_cosf(float a) { return cosf(a); } static float g_tanf(float a) { return tanf(a); }
static float g_asinf(float a) { return asinf(a); } static float g_acosf(float a) { return acosf(a); } static float g_atanf(float a) { return atanf(a); } static float g_atan2f(float a, float b) { return atan2f(a, b); }
static float g_powf(float a, float b) { return powf(a, b); } static double g_pow(double a, double b) { return pow(a, b); } static float g_expf(float a) { return expf(a); } static float g_logf(float a) { return ::logf(a); } static float g_log10f(float a) { return log10f(a); }
static float g_sqrtf(float a) { return sqrtf(a); } static float g_fmodf(float a, float b) { return fmodf(a, b); } static double g_ldexp(double a, int b) { return ldexp(a, b); } static double g_modf(double a, double* b) { return modf(a, b); }
static double g_sin(double a) { return sin(a); } static double g_cos(double a) { return cos(a); } static double g_tan(double a) { return tan(a); } static double g_exp(double a) { return exp(a); } static double g_log(double a) { return log(a); } static double g_log10(double a) { return log10(a); }
static double g_fmod(double a, double b) { return fmod(a, b); } static double g_atan2(double a, double b) { return atan2(a, b); } static double g_floor(double a) { return floor(a); } static double g_ceil(double a) { return ceil(a); }
static void g_sincosf(float a, float* s, float* c) { *s = sinf(a); *c = cosf(a); }
static int g_isnan(double a) { return a != a; } static int g_isinf(double a) { return std::isinf(a); }
static std::mutex rndLock; static u64 rndState = 0x853c49e6748fea9bull;
static int g_rand() { std::lock_guard<std::mutex> l(rndLock); rndState = rndState * 6364136223846793005ull + 1442695040888963407ull; u32 x = (u32)(((rndState >> 18) ^ rndState) >> 27), r = (u32)(rndState >> 59); return (int)(_rotr(x, r) & 0x7FFFFFFF); }
static void g_srand(u32 s) { { std::lock_guard<std::mutex> l(rndLock); rndState = s * 0x9E3779B97F4A7C15ull + 0xDA3E39CB94B95BDBull; } g_rand(); g_rand(); }
static void g_arc4random_buf(u8* p, size_t n) { BCryptGenRandom(nullptr, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG); }
static u32 g_arc4random() { u32 v; g_arc4random_buf((u8*)&v, 4); return v; }
static void merge(u8* a, u8* t, size_t n, size_t w, u64 cmp) {          // sort through the game's own comparison
  if (n < 2) return; size_t h = n / 2; merge(a, t, h, w, cmp); merge(a + h * w, t, n - h, w, cmp);
  memcpy(t, a, h * w); size_t i = 0, j = h, k = 0;
  while (i < h && j < n) if ((i32)call(cmp, (u64)(t + i * w), (u64)(a + j * w)) <= 0) memcpy(a + k++ * w, t + i++ * w, w); else { memcpy(a + k++ * w, a + j++ * w, w); }
  memcpy(a + k * w, t + i * w, (h - i) * w);
}
static void g_qsort(u8* a, size_t n, size_t w, u64 cmp) { std::vector<u8> t((n / 2 + 1) * w); merge(a, t.data(), n, w, cmp); }
static u64 g_bsearch(u64 key, u8* a, size_t n, size_t w, u64 cmp) { while (n) { size_t h = n / 2; int r = (int)call(cmp, key, (u64)(a + h * w)); if (!r) return (u64)(a + h * w); if (r > 0) { a += (h + 1) * w; n -= h + 1; } else n = h; } return 0; }

// ---------------------------------------------------------------- time
struct GuestTm { int f[9]; int pad; i64 off; const char* zone; };
static i64 zoneSeconds(i64 t) { tm l; __time64_t x = t; if (_localtime64_s(&l, &x)) return 0; return _mkgmtime64(&l) - t; }
static GuestTm* fillTm(i64 t, GuestTm* g, bool local) { __time64_t x = t; tm m = {}; if (local ? _localtime64_s(&m, &x) : _gmtime64_s(&m, &x)) return nullptr; memcpy(g->f, &m, 36); g->pad = 0; g->off = local ? zoneSeconds(t) : 0; g->zone = local ? "LOC" : "GMT"; return g; }
static GuestTm* g_gmtime_r(const i64* t, GuestTm* g) { return fillTm(*t, g, false); }
static GuestTm* g_localtime_r(const i64* t, GuestTm* g) { return fillTm(*t, g, true); }
static GuestTm* g_gmtime(const i64* t) { static thread_local GuestTm g; return fillTm(*t, &g, false); }
static GuestTm* g_localtime(const i64* t) { static thread_local GuestTm g; return fillTm(*t, &g, true); }
static i64 g_mktime(GuestTm* g) { tm m; memcpy(&m, g->f, 36); i64 t = _mktime64(&m); if (t != -1) { memcpy(g->f, &m, 36); g->off = zoneSeconds(t); g->zone = "LOC"; } return t; }
static i64 g_timegm(GuestTm* g) { tm m; memcpy(&m, g->f, 36); return _mkgmtime64(&m); }
static size_t g_strftime(char* d, size_t n, const char* f, GuestTm* g) { tm m; memcpy(&m, g->f, 36); std::string s; for (const char* p = f; *p; p++) { if (*p == '%' && p[1]) { p++; if (*p == 's') s += std::to_string(_mktime64(&m)); else if (*p == 'z') { char t[16]; int o = int(g->off / 60); sprintf(t, "%c%02d%02d", o < 0 ? '-' : '+', abs(o) / 60, abs(o) % 60); s += t; } else if (*p == 'Z') s += g->off ? "LOC" : "GMT"; else { s += '%'; s += *p; } } else s += *p; } if (s.empty()) { if (n) *d = 0; return 0; } return strftime(d, n, s.c_str(), &m); }
static size_t g_strftime_l(char* d, size_t n, const char* f, GuestTm* g, u64) { return g_strftime(d, n, f, g); }
static void wall(i64& s, i64& ns) { FILETIME f; GetSystemTimePreciseAsFileTime(&f); u64 t = ((u64)f.dwHighDateTime << 32 | f.dwLowDateTime) - 116444736000000000ull; s = t / 10000000; ns = t % 10000000 * 100; }
static i64 g_time(i64* p) { i64 s, n; wall(s, n); if (p) *p = s; return s; }
static int g_gettimeofday(i64* tv, u64) { i64 s, n; wall(s, n); tv[0] = s; tv[1] = n / 1000; return 0; }
double fpsScale = 1;
int g_clock_gettime(int id, i64* ts) {
  if (id == 0 || id == 5) wall(ts[0], ts[1]);
  else if (id == 2) { double t = now() * fpsScale; ts[0] = (i64)t; ts[1] = i64((t - (double)ts[0]) * 1e9); }      // only the game's own frame limiter asks for this one
  else if (id == 3) { FILETIME a, b, k, u; GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u); u64 t = ((u64)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((u64)u.dwHighDateTime << 32 | u.dwLowDateTime); ts[0] = t / 10000000; ts[1] = t % 10000000 * 100; }
  else { double t = now() + 1000; ts[0] = (i64)t; ts[1] = i64((t - (double)ts[0]) * 1e9); }
  return 0;
}
static double g_difftime(i64 a, i64 b) { return double(a - b); }

// ---------------------------------------------------------------- wide characters are 32 bits on Android
static size_t g_wcslen(const u32* s) { size_t n = 0; while (s[n]) n++; return n; }
static u64 g_wmemchr(const u32* s, u32 c, size_t n) { for (size_t k = 0; k < n; k++) if (s[k] == c) return (u64)(s + k); return 0; }
static int g_wmemcmp(const u32* a, const u32* b, size_t n) { for (size_t k = 0; k < n; k++) if (a[k] != b[k]) return a[k] < b[k] ? -1 : 1; return 0; }
static size_t g_wcrtomb(char* d, u32 c, u64) { if (!d) return 1; std::string s; utf8(s, c); memcpy(d, s.data(), s.size()); return s.size(); }
static size_t g_mbrtowc(u32* d, const u8* s, size_t n, u64) {
  if (!s) return 0; if (!n) return (size_t)-2; u32 c = s[0]; int k = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0; if (!k) return ERR(84, (size_t)-1); if ((size_t)k > n) return (size_t)-2;
  if (k > 1) { c &= 0x7F >> k; for (int j = 1; j < k; j++) { if ((s[j] & 0xC0) != 0x80) return ERR(84, (size_t)-1); c = c << 6 | (s[j] & 63); } } if (d) *d = c; return c ? k : 0;
}
static int g_mbtowc(u32* d, const u8* s, size_t n) { if (!s) return 0; size_t r = g_mbrtowc(d, s, n, 0); return (i64)r < 0 ? -1 : (int)r; }
static size_t g_mbrlen(const u8* s, size_t n, u64) { return g_mbrtowc(nullptr, s, n, 0); }
static size_t g_mbsnrtowcs(u32* d, const u8** s, size_t nms, size_t len, u64) { const u8* p = *s; size_t n = 0; while (!d || n < len) { if (!nms) break; u32 c; size_t r = g_mbrtowc(&c, p, nms, 0); if (r == (size_t)-1) return r; if (r == (size_t)-2) { p += nms; break; } if (d) d[n] = c; if (!r) { p = nullptr; break; } p += r; nms -= r; n++; } if (d) *s = p; return n; }
static size_t g_mbsrtowcs(u32* d, const u8** s, size_t len, u64 st) { return g_mbsnrtowcs(d, s, ~0ull >> 1, len, st); }
static size_t g_wcsnrtombs(char* d, const u32** s, size_t nwc, size_t len, u64) { const u32* p = *s; size_t n = 0; while (nwc--) { if (!*p) { if (d && n < len) d[n] = 0; p = nullptr; break; } std::string t; utf8(t, *p); if (d) { if (n + t.size() > len) break; memcpy(d + n, t.data(), t.size()); } n += t.size(); p++; } if (d) *s = p; return n; }
static u32 g_btowc(int c) { return c >= 0 && c < 128 ? c : ~0u; } static int g_wctob(u32 c) { return c < 128 ? (int)c : -1; }
static std::string narrow(const u32* s) { std::string o; for (int k = 0; s[k] && k < 400; k++) utf8(o, s[k]); return o; }
static i64 g_wcstol(const u32* s, u32** e, int b) { std::string n = narrow(s); char* q; i64 v = _strtoi64(n.c_str(), &q, b); if (e) *e = (u32*)s + (q - n.c_str()); return v; }
static u64 g_wcstoul(const u32* s, u32** e, int b) { std::string n = narrow(s); char* q; u64 v = _strtoui64(n.c_str(), &q, b); if (e) *e = (u32*)s + (q - n.c_str()); return v; }
static double g_wcstod(const u32* s, u32** e) { std::string n = narrow(s); char* q; double v = strtod(n.c_str(), &q); if (e) *e = (u32*)s + (q - n.c_str()); return v; }
static float g_wcstof(const u32* s, u32** e) { return (float)g_wcstod(s, e); }
static void g_wcstold(Ctx* c) { doubleToQuad(g_wcstod((u32*)c->x[0], (u32**)c->x[1]), &c->v[0]); }
static int g_wcscoll_l(const u32* a, const u32* b, u64) { while (*a && *a == *b) a++, b++; return *a < *b ? -1 : *a > *b; }
static size_t g_wcsxfrm_l(u32* d, const u32* s, size_t n, u64) { size_t k = g_wcslen(s); if (k < n) memcpy(d, s, (k + 1) * 4); return k; }
static int g_swprintf(u32* d, size_t n, const u32* f, Ctx* c) { std::string s; formatTo(s, narrow(f).c_str(), Va(c, 3)); if (s.size() >= n) return -1; for (size_t k = 0; k <= s.size(); k++) d[k] = (u8)s.c_str()[k]; return (int)s.size(); }
static int wis(u32 c, int k) { return c < 128 ? _isctype(c, k) != 0 : c < 0x10000 ? iswctype((wint_t)c, k) != 0 : 0; }
static int g_iswalpha_l(u32 c, u64) { return wis(c, _ALPHA); } static int g_iswblank_l(u32 c, u64) { return c == ' ' || c == '\t'; } static int g_iswcntrl_l(u32 c, u64) { return wis(c, _CONTROL); } static int g_iswdigit_l(u32 c, u64) { return c >= '0' && c <= '9'; }
static int g_iswlower_l(u32 c, u64) { return wis(c, _LOWER); } static int g_iswprint_l(u32 c, u64) { return c >= 32 && c != 127; } static int g_iswpunct_l(u32 c, u64) { return wis(c, _PUNCT); } static int g_iswspace_l(u32 c, u64) { return wis(c, _SPACE); } static int g_iswupper_l(u32 c, u64) { return wis(c, _UPPER); } static int g_iswxdigit_l(u32 c, u64) { return c < 128 && _isctype(c, _HEX); }
static u32 g_towlower_l(u32 c, u64) { return c < 0x10000 ? towlower((wint_t)c) : c; } static u32 g_towupper_l(u32 c, u64) { return c < 0x10000 ? towupper((wint_t)c) : c; }
static u64 localeThing[4]; static u64 g_newlocale(int, const char*, u64) { return (u64)localeThing; } static void g_freelocale(u64) {} static u64 g_uselocale(u64) { return (u64)localeThing; } static const char* g_setlocale(int, const char*) { return "C.UTF-8"; }
static u64 g_localeconv() { static struct { const char *a[10]; char c[14]; } l = { { ".", "", "", "", "", "", "", "", "", "" }, { 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127, 127 } }; return (u64)&l; }
static size_t g___ctype_get_mb_cur_max() { return 4; }

static const Export table[] = {
  FN(vsnprintf), FN(__vsnprintf_chk), FN(vsprintf), FN(snprintf), FN(sprintf), FN(vasprintf), FN(asprintf), FN(sscanf), FN(vsscanf),
  FN(memcpy), FNAS("memmove", g_memcpy), FN(memset), FN(memchr), FN(memrchr), FN(memcmp), FN(memmem), FN(__memcpy_chk), FN(__memset_chk), FN(strlen), FN(strnlen), FN(__strlen_chk), FN(strchr), FN(__strchr_chk), FN(strrchr), FN(__strrchr_chk), FN(strcmp), FN(strncmp), FN(strcasecmp), FN(strncasecmp),
  FN(strcpy), FN(strncpy), FN(__strncpy_chk), FN(stpcpy), FN(strcat), FN(strncat), FN(strstr), FN(strpbrk), FN(strspn), FN(strcspn), FN(strtok), FN(strdup), FN(strerror), FN(strerror_r), FN(basename), FN(strtol), FNAS("strtoll", g_strtol), FN(strtoul), FNAS("strtoull", g_strtoul), FN(strtoll_l), FN(strtoull_l), FN(strtod), FN(strtof), FN(strtold), FNAS("strtold_l", g_strtold), FN(atoi), FNAS("atol", g_atoi), FN(atof), FN(strcoll_l), FN(strxfrm_l), FN(fnmatch),
  FN(isalnum), FN(isalpha), FN(isspace), FN(isupper), FN(islower), FN(isdigit), FN(isxdigit), FN(isprint), FN(ispunct), FN(tolower), FN(toupper),
  FN(sinf), FN(cosf), FN(tanf), FN(asinf), FN(acosf), FN(atanf), FN(atan2f), FN(powf), FN(pow), FN(expf), FN(logf), FN(log10f), FN(sqrtf), FN(fmodf), FN(ldexp), FN(modf), FN(sin), FN(cos), FN(tan), FN(exp), FN(log), FN(log10), FN(fmod), FN(atan2), FN(floor), FN(ceil), FN(sincosf), FN(isnan), FN(isinf),
  FN(rand), FNAS("random", g_rand), FN(srand), FNAS("srandom", g_srand), FN(arc4random_buf), FN(arc4random), FN(qsort), FN(bsearch),
  FN(gmtime_r), FN(localtime_r), FN(gmtime), FN(localtime), FN(mktime), FN(timegm), FN(strftime), FN(strftime_l), FN(time), FN(gettimeofday), FN(clock_gettime), FN(difftime),
  FN(wcslen), FN(wmemchr), FN(wmemcmp), FN(wcrtomb), FN(mbrtowc), FN(mbtowc), FN(mbrlen), FN(mbsnrtowcs), FN(mbsrtowcs), FN(wcsnrtombs), FN(btowc), FN(wctob), FN(wcstol), FNAS("wcstoll", g_wcstol), FN(wcstoul), FNAS("wcstoull", g_wcstoul), FN(wcstod), FN(wcstof), FN(wcstold), FN(wcscoll_l), FN(wcsxfrm_l), FN(swprintf),
  FN(iswalpha_l), FN(iswblank_l), FN(iswcntrl_l), FN(iswdigit_l), FN(iswlower_l), FN(iswprint_l), FN(iswpunct_l), FN(iswspace_l), FN(iswupper_l), FN(iswxdigit_l), FN(towlower_l), FN(towupper_l), FN(newlocale), FN(freelocale), FN(uselocale), FN(setlocale), FN(localeconv), FN(__ctype_get_mb_cur_max),
};
static Exporter add(table, _countof(table));
