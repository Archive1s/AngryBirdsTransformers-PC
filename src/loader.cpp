// Puts the game's Android libraries into memory and connects them with our functions.
#include "guest.h"
#include <unordered_map>
#include <algorithm>

std::vector<Library*> libraries;
static std::unordered_map<std::string, HostFn>& exports() { static std::unordered_map<std::string, HostFn> m; return m; }
static std::unordered_map<std::string, u64> made;           // functions and data the game sees
void addExports(const Export* e, int n) { for (int k = 0; k < n; k++) exports()[e[k].name] = e[k].fn; }

static u32 gnuHash(const char* s) { u32 h = 5381; for (; *s; s++) h = h * 33 + (u8)*s; return h; }
static u64 findIn(Library* l, const char* name) {
  if (!l->gnu) { for (u64 k = 1; k < l->count; k++) { u64* s = l->sym + k * 3; if ((s[0] >> 48) && !strcmp(l->str + (u32)s[0], name)) return l->base + s[1]; } return 0; }
  u32* g = l->gnu; u32 nb = g[0], off = g[1], bl = g[2]; u64* bloom = (u64*)(g + 4); u32* bucket = (u32*)(bloom + bl); u32* chain = bucket + nb; u32 h = gnuHash(name);
  u32 k = bucket[h % nb]; if (k < off) return 0;
  for (;; k++) { u32 c = chain[k - off]; if ((c | 1) == (h | 1)) { u64* s = l->sym + k * 3; if (!strcmp(l->str + (u32)s[0], name)) return l->base + s[1]; } if (c & 1) return 0; }
}
u64 dataSymbol(const char* name);                           // libc.cpp: environ, __sF, SL_IID_...
static void missing(Ctx* c) { (void)c; }
static std::unordered_map<u64, std::string> missingNames;
static void missingCall(Ctx* c) {
  say("the game called something that is not there, from %s", where(c->x[30]).c_str()); c->x[0] = 0;
}
u64 symbol(const char* name) {
  for (Library* l : libraries) if (u64 a = findIn(l, name)) return a;
  auto f = made.find(name); if (f != made.end()) return f->second;
  if (u64 d = dataSymbol(name)) return made[name] = d;
  auto e = exports().find(name); if (e == exports().end()) return 0;
  return made[name] = cpuHost(e->second, name);
}

Library* loadLibrary(const char* name, const std::vector<u8>& f) {
  if (f.size() < 64 || memcmp(f.data(), "\177ELF\2\1", 6) || *(u16*)&f[18] != 183) { say("%s is not an ARM64 library", name); return nullptr; }
  Library* l = new Library; l->name = name;
  u64 ph = *(u64*)&f[32]; int n = *(u16*)&f[56]; u64 top = 0;
  for (int k = 0; k < n; k++) { const u8* p = &f[ph + k * 56]; if (*(u32*)p == 1) top = std::max(top, *(u64*)(p + 16) + *(u64*)(p + 40)); }
  l->base = guestAlloc(top); if (!l->base) { say("no room for %s", name); return nullptr; } l->end = l->base + top; l->image = (u8*)l->base;
  const u8* dyn = nullptr;
  for (int k = 0; k < n; k++) {
    const u8* p = &f[ph + k * 56]; u32 type = *(u32*)p, fl = *(u32*)(p + 4); u64 off = *(u64*)(p + 8), va = *(u64*)(p + 16), fs = *(u64*)(p + 32);
    if (type == 1) { memcpy(l->image + va, &f[off], fs); if (fl & 1) { l->textStart = l->base + va; l->textEnd = l->textStart + fs; } }
    else if (type == 2) dyn = l->image + va; else if (type == 6) l->phdr = l->base + va;
  }
  if (!l->phdr) l->phdr = l->base + ph; l->phnum = n;
  // the executable part of older libraries holds the headers and tables too: translate only real code
  u64 sh = *(u64*)&f[40]; int sn = *(u16*)&f[60], sx = *(u16*)&f[62];
  if (sh && sn) {
    u64 a = ~0ull, b = 0;
    for (int k = 0; k < sn; k++) { const u8* s = &f[sh + k * 64]; if ((*(u64*)(s + 8) & 6) == 6) { a = std::min(a, *(u64*)(s + 16)); b = std::max(b, *(u64*)(s + 16) + *(u64*)(s + 32)); } }
    if (b) { l->textStart = l->base + a; l->textEnd = l->base + b; }
  }
  (void)sx;
  u64 strtab = 0, symtab = 0, hash = 0, gnu = 0;
  l->dyn = dyn;
  for (const u64* d = (const u64*)dyn; d && d[0]; d += 2) switch (d[0]) {
    case 5: strtab = d[1]; break; case 6: symtab = d[1]; break; case 4: hash = d[1]; break; case 0x6ffffef5: gnu = d[1]; break;
    case 12: l->init = l->base + d[1]; break; case 25: l->initArray = (u64*)(l->base + d[1]); break; case 27: l->initCount = d[1] / 8; break;
  }
  l->str = (const char*)l->base + strtab; l->sym = (u64*)(l->base + symtab);
  if (gnu) l->gnu = (u32*)(l->base + gnu); if (hash) l->count = ((u32*)(l->base + hash))[1];
  libraries.push_back(l);
  return l;
}

static bool relocate(Library* l) {
  u64 rela = 0, relaSize = 0, jmp = 0, jmpSize = 0;
  for (const u64* d = (const u64*)l->dyn; d[0]; d += 2) switch (d[0]) { case 7: rela = d[1]; break; case 8: relaSize = d[1]; break; case 23: jmp = d[1]; break; case 2: jmpSize = d[1]; break; }
  int lost = 0;
  for (int pass = 0; pass < 2; pass++) {
    u64* r = (u64*)(l->base + (pass ? jmp : rela)); size_t n = (pass ? jmpSize : relaSize) / 24;
    for (size_t k = 0; k < n; k++, r += 3) {
      u64 at = l->base + r[0]; u32 type = (u32)r[1], si = (u32)(r[1] >> 32); u64 add = r[2], v = 0;
      if (type == 1027) { *(u64*)at = l->base + add; continue; }
      if (type != 257 && type != 1025 && type != 1026) { say("%s: relocation %u", l->name.c_str(), type); return false; }
      u64* s = l->sym + (u64)si * 3; const char* name = l->str + (u32)s[0]; bool weak = (s[0] >> 36 & 15) == 2;
      if (s[0] >> 48) v = l->base + s[1]; else v = symbol(name);          // its own first, as Android does
      if (!v && !weak) {
        say("%s needs %s", l->name.c_str(), name); lost++;
        u64 a = cpuHost(missingCall, name); made[name] = a; v = a;
      }
      *(u64*)at = v ? v + add : 0;
    }
  }
  return true;
}
// a call through the PLT goes straight to its target
static u64 throughPlt(u64 a) {
  if (a < guestBase || a + 16 > guestEnd) return a;
  u32* w = (u32*)a; if (w[0] == 0xD503245F) { a += 4; w++; }                   // bti c
  if ((w[0] & 0x9F00001F) != 0x90000010 || (w[1] & 0xFFC003FF) != 0xF9400211 || w[3] != 0xD61F0220) return a;
  i64 page = (i64)(((u64)(w[0] >> 5 & 0x7FFFF) << 2 | (w[0] >> 29 & 3)) << 43) >> 31;
  u64 slot = (a & ~0xFFFull) + page + ((w[1] >> 10 & 0xFFF) << 3); if (slot < guestBase || slot + 8 > guestEnd) return a;
  u64 t = *(u64*)slot; return t >= guestBase && t < guestEnd ? t : a;
}
bool linkLibraries() {
  for (Library* l : libraries) if (!relocate(l)) return false;
  std::vector<Range> r; for (Library* l : libraries) r.push_back({ l->textStart, l->textEnd });
  double t = now(); cpuTranslate(r, throughPlt); cpuFinish();
  say("translated %.1f MB of game code to %.1f MB in %.2f s, %u unknown", [&] { size_t n = 0; for (Range& x : r) n += x.end - x.start; return n / 1048576.0; }(), cpuCodeSize() / 1048576.0, now() - t, cpuTrapCount);
  return true;
}
void initLibrary(Library* l) {
  if (l->init) call(l->init);
  for (size_t k = 0; k < l->initCount; k++) if (l->initArray[k] && l->initArray[k] != ~0ull) call(l->initArray[k], 0, 0, 0);
}

// ---------------------------------------------------------------- names for reports
struct Sym { u64 a; u32 size; const char* n; };
static std::vector<Sym> names;
extern std::vector<u8> symbolFile;                          // optional list for debugging
std::vector<u8> symbolFile;
std::string where(u64 a) {
  if (const char* h = cpuHostName(a)) return std::string("[") + h + "]";
  for (Library* l : libraries) if (a >= l->base && a < l->end) {
    char t[64]; u64 best = 0; const char* bn = nullptr;
    for (u32 k = 1; k < 200000 && (l->gnu || k < l->count); k++) { u64* s = l->sym + (u64)k * 3; if ((u64)s >= (u64)l->str) break; if (!(s[0] >> 48) || (s[0] >> 32 & 15) != 2) continue; u64 v = l->base + s[1]; if (v <= a && v > best) { best = v; bn = l->str + (u32)s[0]; } }
    if (l->name == "libABBS.so" && symbolFile.size()) {
      if (names.empty()) { char* p = (char*)symbolFile.data(); char* e = p + symbolFile.size() - 1; while (p < e) { char* q = strchr(p, '\n'); if (!q) break; *q = 0; char* z; u64 v = strtoull(p, &z, 16); u32 sz = strtoul(z, &z, 10); while (*z == ' ') z++; names.push_back({ v, sz, z }); p = q + 1; } std::sort(names.begin(), names.end(), [](const Sym& x, const Sym& y) { return x.a < y.a; }); }
      u64 off = a - l->base; auto f = std::upper_bound(names.begin(), names.end(), off, [](u64 v, const Sym& s) { return v < s.a; }); if (f != names.begin()) { --f; best = l->base + f->a; bn = f->n; }
    }
    sprintf(t, "+0x%llx (0x%llx)", best ? a - best : a - l->base, a - l->base);
    return l->name + " " + (bn ? bn : "") + t;
  }
  char t[32]; sprintf(t, "0x%llx", a); return t;
}

// ---------------------------------------------------------------- dlopen and friends
static u64 g_dlopen(const char* n, int) {
  if (!n) return 1; std::string s = n; size_t k = s.rfind('/'); if (k != s.npos) s = s.substr(k + 1);
  for (Library* l : libraries) if (l->name == s) return (u64)l;
  say("dlopen %s", n);
  static const char* own[] = { "libc.so", "libm.so", "libdl.so", "liblog.so", "libandroid.so", "libGLESv2.so", "libEGL.so", "libOpenSLES.so" };
  for (const char* o : own) if (s == o) return 1;
  return 0;
}
static u64 g_dlsym(u64 h, const char* n) {
  u64 a = h > 1 && h < 0x7FFFFFFFFFFFull && std::find(libraries.begin(), libraries.end(), (Library*)h) != libraries.end() ? findIn((Library*)h, n) : symbol(n);
  if (!a && !strncmp(n, "gl", 2)) { extern u64 glSymbol(const char*); a = glSymbol(n); }
  if (!a) say("dlsym %s: not there", n);
  return a;
}
static int g_dlclose(u64) { return 0; }
static const char* g_dlerror() { return "not found"; }
struct PhInfo { u64 addr, name, phdr; u16 num; u64 adds, subs, tlsId, tlsData; };
static int g_dl_iterate_phdr(u64 cb, u64 data) {
  for (Library* l : libraries) { PhInfo i = {}; i.addr = l->base; i.name = (u64)l->name.c_str(); i.phdr = l->phdr; i.num = (u16)l->phnum; i.adds = libraries.size(); int r = (int)call(cb, (u64)&i, sizeof i, data); if (r) return r; }
  return 0;
}
struct DlInfo { const char* file; u64 base; const char* name; u64 addr; };
static int g_dladdr(u64 a, DlInfo* i) { for (Library* l : libraries) if (a >= l->base && a < l->end) { *i = { l->name.c_str(), l->base, nullptr, 0 }; return 1; } return 0; }
static const Export table[] = { FN(dlopen), FN(dlsym), FN(dlclose), FN(dlerror), FN(dl_iterate_phdr), FN(dladdr) };
static Exporter add(table, _countof(table));
