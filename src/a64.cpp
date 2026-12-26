// Turns the game's ARM64 machine code into x86-64 machine code, once, when the game starts.
//
// Every ARM instruction becomes a short run of x86 instructions and leaves all registers in their fixed
// places, so the game may jump to any instruction. The busiest ARM registers live in x86 registers, the
// others in the Ctx. ARM calls become x86 calls: next to the x86 return address the stack holds the ARM
// one, and a return that does not match (exceptions, longjmp) goes through the address map instead.
#include "cpu.h"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <map>

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
enum { O, NO, B, AE, E, NE, BE, A, S, NS, P, NP, L, GE, LE, G };       // x86 conditions
enum { ADD, OR, ADC, SBB, AND, SUB, XOR, CMP };

static const i8 XMAP[32] = { RBX, RSI, RDI, R8, -1, -1, -1, -1, R9, R12, R13, -1, -1, -1, -1, -1,
                             -1, -1, -1, R10, R11, R14, -1, -1, -1, -1, -1, -1, -1, -1, -1, R15 };
static const i8 VMAP[32] = { 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, -1, -1, -1, -1, -1, -1,
                             14, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
#define OFF(f) (i32)(offsetof(Ctx, f) - 128)

struct Mem { int b = -1, i = -1, s = 0; i32 d = 0; };
struct Opd { int r; Mem m; Opd(int reg) : r(reg) {} Opd(const Mem& mm) : r(-1), m(mm) {} };
static inline Mem at(int b, i32 d = 0) { Mem m; m.b = b; m.d = d; return m; }
static inline Mem at(int b, int i, int s, i32 d = 0) { Mem m; m.b = b; m.i = i; m.s = s; m.d = d; return m; }
static inline Mem ctx(i32 off) { return at(RBP, off); }

u64 guestBase, guestEnd, exitAddr;
static u64 guestNext, guestLimit;
static u32* pcMap;                 // host address of every guest instruction, at mapDelta + guest address
static i32 mapDelta;
static u8 *code, *codeEnd, *p;     // p = where the next byte goes
static u64 stInterp, stTrap, stSlowRet, stHle, stEnter, stLost;
static std::vector<HostFn> hostFns;
static std::vector<std::string> hostNames;
static u64 hostStart, hostNext; static u8 *stubs, *stubsEnd; static CRITICAL_SECTION stubLock;
static const int HOSTS = 4096;
u32 cpuTrapCount;
static void trapDefault(Ctx* c, u32 insn) { fprintf(stderr, "unknown instruction %08x at %x\n", insn, c->pc); }
void (*cpuTrap)(Ctx*, u32) = trapDefault;

// ---------------------------------------------------------------- writing x86
static inline void b1(int v) { *p++ = (u8)v; }
static inline void b4(i32 v) { memcpy(p, &v, 4); p += 4; }
static inline void b8(u64 v) { memcpy(p, &v, 8); p += 8; }

static void modrm(int reg, const Opd& o) {
  reg &= 7;
  if (o.r >= 0) { b1(0xC0 | reg << 3 | (o.r & 7)); return; }
  const Mem& m = o.m;
  if (m.b < 0) { b1(reg << 3 | 4); b1(m.s << 6 | (m.i < 0 ? 4 : m.i & 7) << 3 | 5); b4(m.d); return; }
  bool sib = m.i >= 0 || (m.b & 7) == 4;
  int mod = m.d == 0 && (m.b & 7) != 5 ? 0 : m.d == (i8)m.d ? 1 : 2;
  b1(mod << 6 | reg << 3 | (sib ? 4 : m.b & 7));
  if (sib) b1(m.s << 6 | (m.i < 0 ? 4 : m.i & 7) << 3 | (m.b & 7));
  if (mod == 1) b1(m.d); else if (mod == 2) b4(m.d);
}
static void enc(int pfx, int w, u32 opc, int reg, const Opd& o, bool byteReg = false) {
  if (pfx) b1(pfx);
  int rex = w << 3 | (reg >> 3 & 1) << 2;
  if (o.r >= 0) rex |= o.r >> 3; else { if (o.m.i >= 0) rex |= (o.m.i >> 3) << 1; if (o.m.b >= 0) rex |= o.m.b >> 3; }
  if (rex || (byteReg && (reg >= 4 || o.r >= 4))) b1(0x40 | rex);
  if (opc > 0xFFFF) b1(opc >> 16);
  if (opc > 0xFF) b1(opc >> 8);
  b1(opc); modrm(reg, o);
}
static void vex(int pp, int mm, int w, int l, int opc, int reg, int v, const Opd& o) {
  int R = !(reg >> 3), X = 1, Bb = 1;
  if (o.r >= 0) Bb = !(o.r >> 3); else { if (o.m.i >= 0) X = !(o.m.i >> 3); if (o.m.b >= 0) Bb = !(o.m.b >> 3); }
  if (X && Bb && mm == 1 && !w) { b1(0xC5); b1(R << 7 | (~v & 15) << 3 | l << 2 | pp); }
  else { b1(0xC4); b1(R << 7 | X << 6 | Bb << 5 | mm); b1(w << 7 | (~v & 15) << 3 | l << 2 | pp); }
  b1(opc); modrm(reg, o);
}
// host flags: which comparison they hold right now
enum { NONE, SUBF, ADDF, FAB, FBA };        // x86 carry inverted / direct / float compare a,b / float compare b,a
static int hf; static bool hfDirty;          // dirty: the copy in the Ctx is out of date

static void alu(int op, int w, int d, const Opd& s) { enc(0, w, op * 8 + 3, d, s); hf = NONE; }
static void aluI(int op, int w, const Opd& d, i32 imm) {
  if (imm == (i8)imm) { enc(0, w, 0x83, op, d); b1(imm); } else { enc(0, w, 0x81, op, d); b4(imm); }
  hf = NONE;
}
static void test(int w, int a, int b) { enc(0, w, 0x85, b, a); hf = NONE; }
static void testI(int w, const Opd& a, i32 imm) { enc(0, w, 0xF7, 0, a); b4(imm); hf = NONE; }
static void mov(int w, int d, const Opd& s) { if (s.r == d && w) return; enc(0, w, 0x8B, d, s); }
static void movTo(int w, const Opd& d, int s) { enc(0, w, 0x89, s, d); }
static void movI(int r, u64 v) {
  if (v <= 0xFFFFFFFFu) { if (r >> 3) b1(0x41); b1(0xB8 | (r & 7)); b4((i32)v); }
  else if ((i64)v == (i32)v) { enc(0, 1, 0xC7, 0, r); b4((i32)v); }
  else { b1(0x48 | r >> 3); b1(0xB8 | (r & 7)); b8(v); }
}
static void lea(int w, int d, const Mem& m) { enc(0, w, 0x8D, d, m); }
static void movzx8(int d, const Opd& s) { enc(0, 0, 0x0FB6, d, s, s.r >= 4); }
static void movzx16(int d, const Opd& s) { enc(0, 0, 0x0FB7, d, s); }
static void movsx8(int w, int d, const Opd& s) { enc(0, w, 0x0FBE, d, s, s.r >= 4); }
static void movsx16(int w, int d, const Opd& s) { enc(0, w, 0x0FBF, d, s); }
static void movsxd(int d, const Opd& s) { enc(0, 1, 0x63, d, s); }
static void shI(int op, int w, int r, int n) { if (!n) return; enc(0, w, 0xC1, op, r); b1(n); hf = NONE; }   // 4 shl 5 shr 7 sar 1 ror
static void shX(int op, int w, int d, const Opd& s, int cnt) { vex(op == 4 ? 1 : op == 5 ? 3 : 2, 2, w, 0, 0xF7, d, cnt, s); }
static void rorx(int w, int d, const Opd& s, int n) { vex(3, 3, w, 0, 0xF0, d, 0, s); b1(n); }
static void un(int op, int w, const Opd& r) { enc(0, w, 0xF7, op, r); if (op != 2) hf = NONE; }              // 2 not 3 neg 4 mul 5 imul 6 div 7 idiv
static void imul(int w, int d, const Opd& s) { enc(0, w, 0x0FAF, d, s); hf = NONE; }
static void cmov(int cc, int w, int d, const Opd& s) { enc(0, w, 0x0F40 | cc, d, s); }
static void setcc(int cc, int r) { enc(0, 0, 0x0F90 | cc, 0, r, r >= 4); }
static void push(int r) { if (r >> 3) b1(0x41); b1(0x50 | (r & 7)); }
static void pop(int r) { if (r >> 3) b1(0x41); b1(0x58 | (r & 7)); }
static void callTo(u64 t) { b1(0xE8); b4((i32)(t - (u64)(p + 4))); }
static void jmpTo(u64 t) { b1(0xE9); b4((i32)(t - (u64)(p + 4))); }
static u8* jccS(int cc) { b1(0x70 | cc); b1(0); return p; }          // short jumps inside one instruction
static u8* jmpS() { b1(0xEB); b1(0); return p; }
static void here(u8* from) { ptrdiff_t n = p - from; if (n > 127) { fprintf(stderr, "short jump too long\n"); abort(); } from[-1] = (u8)n; }

// ---------------------------------------------------------------- guest registers
static inline Mem xm(int n) { return ctx(n * 8 - 128); }
static inline Opd xo(int n) { return XMAP[n] >= 0 ? Opd(XMAP[n]) : Opd(xm(n)); }           // 31 = sp
static void load(int w, int t, int n) { if (n == 31) movI(t, 0); else mov(w, t, xo(n)); }  // 31 = zero
static int rd(int w, int n, int t) { if (n != 31 && XMAP[n] >= 0) return XMAP[n]; load(w, t, n); return t; }
static int rds(int w, int n, int t) { if (XMAP[n] >= 0) return XMAP[n]; mov(w, t, xm(n)); return t; }       // 31 = sp
static int dst(int n, int t) { return n != 31 && XMAP[n] >= 0 ? XMAP[n] : t; }
static void put(int n, int r) { if (n == 31) return; if (XMAP[n] >= 0) mov(1, XMAP[n], r); else movTo(1, xm(n), r); }
static void puts_(int n, int r) { if (XMAP[n] >= 0) mov(1, XMAP[n], r); else movTo(1, xm(n), r); }          // 31 = sp
static void putI(int n, u64 v) {
  if (n == 31) return;
  if (XMAP[n] >= 0) { movI(XMAP[n], v); return; }
  if ((i64)v == (i32)v) { enc(0, 1, 0xC7, 0, xm(n)); b4((i32)v); return; }
  movI(RAX, v); movTo(1, xm(n), RAX);
}
// a zero for operands that need a register or memory
static Opd xz(int w, int n, int t) { if (n == 31) { movI(t, 0); return t; } (void)w; return xo(n); }

static inline Mem vm(int n, int off = 0) { return ctx(OFF(v) + n * 16 + off); }
static inline Opd vo(int n) { return VMAP[n] >= 0 ? Opd(VMAP[n]) : Opd(vm(n)); }
static void vmovaps(int d, const Opd& s) { if (s.r == d) return; vex(0, 1, 0, 0, 0x28, d, 0, s); }
static int vr(int n, int t) { if (VMAP[n] >= 0) return VMAP[n]; vmovaps(t, vm(n)); return t; }
static int vd(int n, int t) { return VMAP[n] >= 0 ? VMAP[n] : t; }
static void vput(int n, int r) { if (VMAP[n] >= 0) vmovaps(VMAP[n], r); else vex(0, 1, 0, 0, 0x29, r, 0, vm(n)); }
static u32 zeroS, zeroD;           // vector registers whose bits above 32 / 64 are known to be zero
static void scalarDone(int n, int r, bool dbl, bool clean) {
  if (!clean) { if (dbl) vex(2, 1, 0, 0, 0x7E, r, 0, r); else { vex(1, 3, 0, 0, 0x21, r, r, r); b1(0x0E); } }   // vmovq / vinsertps
  vput(n, r);
  zeroD |= 1u << n; if (dbl) zeroS &= ~(1u << n); else zeroS |= 1u << n;
}
static void vecDone(int n, int r, bool q) {
  if (!q) vex(2, 1, 0, 0, 0x7E, r, 0, r);
  vput(n, r); zeroS &= ~(1u << n); if (q) zeroD &= ~(1u << n); else zeroD |= 1u << n;
}

// ---------------------------------------------------------------- the code being read
static u64 lo, hi;                 // the range being translated
static std::vector<u64> labels;    // bit per instruction: something jumps here directly
static u64 (*resolver)(u64);
struct Fix { u8* at; u64 target; };
static std::vector<Fix> fixes;
struct Cold { u8* from; u8* back; u32 insn; u64 pc; };
static std::vector<Cold> colds;
struct ColdRange { u32 host; u32 pc; };
static std::vector<ColdRange> coldMap;
static inline u32 word(u64 pc) { return *(u32*)pc; }
static inline bool isLabel(u64 pc) { u64 i = (pc - lo) >> 2; return labels[i >> 6] >> (i & 63) & 1; }
static inline i64 sx(u64 v, int bits) { return (i64)(v << (64 - bits)) >> (64 - bits); }

// Direct jump target of a branch, or 0.
static u64 target(u64 pc, u32 i) {
  if ((i & 0x7C000000) == 0x14000000) return pc + sx(i & 0x3FFFFFF, 26) * 4;         // b, bl
  if ((i & 0xFF000010) == 0x54000000 || (i & 0x7E000000) == 0x34000000) return pc + sx(i >> 5 & 0x7FFFF, 19) * 4;
  if ((i & 0x7E000000) == 0x36000000) return pc + sx(i >> 5 & 0x3FFF, 14) * 4;       // tbz, tbnz
  return 0;
}
// Is a flag read before it is written again, starting at pc?
static bool live(u64 pc, int depth = 6) {
  for (int n = 0; n < 48; n++, pc += 4) {
    if (pc < lo || pc >= hi) return true;
    u32 i = word(pc);
    if ((i & 0xFF000010) == 0x54000000) return true;                                 // b.cond
    if ((i & 0x1FE00000) == 0x1A800000 || (i & 0x1FE00000) == 0x1A400000 || (i & 0x1FE00000) == 0x1A000000) return true;   // csel, ccmp, adc
    if ((i & 0x5F200C00) == 0x1E200C00 || (i & 0x5F200C00) == 0x1E200400) return true;                                     // fcsel, fccmp
    if ((i & 0xFFFFFFE0) == 0xD53B4200) return true;                                 // mrs nzcv
    if ((i & 0x3F800000) == 0x31000000 || (i & 0x3F000000) == 0x2B000000) return false;                                    // adds, subs
    if ((i & 0x7F800000) == 0x72000000 || (i & 0x7F000000) == 0x6A000000) return false;                                    // ands, bics
    if ((i & 0x5F203C00) == 0x1E202000) return false;                                // fcmp
    if ((i & 0xFC000000) == 0x94000000 || (i & 0xFE000000) == 0xD6000000 || (i & 0xFF000000) == 0xD4000000) return false;  // calls, returns, svc
    if ((i & 0xFC000000) == 0x14000000) { pc = target(pc, i) - 4; continue; }        // b
    if ((i & 0x7E000000) == 0x34000000 || (i & 0x7E000000) == 0x36000000) {          // cbz, tbz
      if (depth <= 0 || live(target(pc, i), depth - 1)) return true;
    }
  }
  return true;
}
// Instructions whose translation leaves the x86 flags alone.
static bool keeps(u32 i) {
  if ((i & 0xFF000010) == 0x54000000) return true;                                   // b.cond
  if ((i & 0x1FE00000) == 0x1A800000 || (i & 0x1FE00000) == 0x1A400000) return true; // csel, ccmp
  if ((i & 0x1FE0FC00) == 0x1A000000) return true;                                   // adc, sbc
  if ((i & 0xFF200C00) == 0x1E200C00) return true;                                   // fcsel
  if ((i & 0x1F000000) == 0x10000000) return true;                                   // adr, adrp
  if ((i & 0x3F800000) == 0x11000000) return true;                                   // add, sub immediate
  if ((i & 0x7F800000) == 0x52800000 || (i & 0x7F800000) == 0x12800000) return true; // movz, movn
  if ((i & 0x7FE0FFE0) == 0x2A0003E0) return true;                                   // mov register
  if ((i & 0x3B000000) == 0x39000000) return true;                                   // load, store with offset
  if ((i & 0x3B200000) == 0x38000000) return true;                                   // the same, unscaled or with write-back
  if ((i & 0x3A000000) == 0x28000000) return true;                                   // pairs
  if (i == 0xD503201F) return true;
  return false;
}

// ---------------------------------------------------------------- flags
static void saveFlags() {          // leaves the x86 flags as they are; uses rax, rcx
  int was = hf;
  if (hf == SUBF) { setcc(O, RAX); b1(0xF5); b1(0x9F); b1(0xF5); }
  else if (hf == ADDF) { setcc(O, RAX); b1(0x9F); }
  else {
    movI(RAX, 0x0100); movI(RCX, 0x8000);
    if (hf == FBA) { u32 t = 0x8000; p -= 10; movI(RAX, t); movI(RCX, 0x0100); }
    cmov(B, 0, RAX, RCX); movI(RCX, 0x4100); cmov(E, 0, RAX, RCX); movI(RCX, 0x0101); cmov(P, 0, RAX, RCX);
  }
  b1(0x66); movTo(0, ctx(OFF(flags)), RAX);
  hf = was; hfDirty = false;
}
static void loadFlags() {
  movzx16(RAX, ctx(OFF(flags))); b1(0x04); b1(0x7F); b1(0x9E);                      // add al,127 (V) ; sahf
  hf = ADDF; hfDirty = false;
}
// Gives the x86 condition for an ARM one. second: also needed (0 none, 1 "and not parity", 2 "or parity").
static int cond(int c, int& second) {
  second = 0;
  if (hf == NONE) loadFlags();
  if (hf == FAB || hf == FBA) {
    bool ab = hf == FAB;
    switch (c) {
      case 0: second = 1; return E;
      case 1: second = 2; return NE;
      case 6: return P; case 7: return NP;
      case 10: if (ab) return AE; break; case 11: if (ab) return B; break;
      case 12: if (ab) return A; break; case 13: if (ab) return BE; break;
      case 4: if (!ab) return A; break; case 5: if (!ab) return BE; break;
      case 2: if (!ab) return BE; break; case 3: if (!ab) return A; break;
      case 8: if (!ab) return B; break; case 9: if (!ab) return AE; break;
    }
    if (hfDirty) saveFlags();
    loadFlags();
  }
  switch (c) {
    case 0: return E; case 1: return NE; case 4: return S; case 5: return NS; case 6: return O; case 7: return NO;
    case 10: return GE; case 11: return L; case 12: return G; case 13: return LE;
    case 2: return hf == SUBF ? AE : B; case 3: return hf == SUBF ? B : AE;
    case 8: if (hf != SUBF) { b1(0xF5); hf = SUBF; } return A;
    case 9: if (hf != SUBF) { b1(0xF5); hf = SUBF; } return BE;
  }
  return -1;                       // always
}
static bool floatWantsBA(u64 pc) { // does the next reader of a float comparison want it the other way round?
  for (int n = 0; n < 4; n++, pc += 4) {
    if (pc >= hi) return false;
    u32 i = word(pc); int c = -1;
    if ((i & 0xFF000010) == 0x54000000) c = i & 15;
    else if ((i & 0x1FE00000) == 0x1A800000 || (i & 0x1FE00000) == 0x1A400000 || (i & 0x5F200C00) == 0x1E200C00 || (i & 0x5F200C00) == 0x1E200400) c = i >> 12 & 15;
    if (c >= 0) return c == 4 || c == 5 || c == 2 || c == 3 || c == 8 || c == 9;
    if (!keeps(i)) return false;
  }
  return false;
}
static void jccTo(int cc, u64 t) { b1(0x0F); b1(0x80 | cc); fixes.push_back({ p, t }); b4(0); }
static void jumpTo(u64 t) { b1(0xE9); fixes.push_back({ p, t }); b4(0); }

// ---------------------------------------------------------------- bigger pieces
static void fallback(u32 insn) {   // let cpuInterp do it
  movI(RAX, insn); callTo(stInterp); hf = NONE;
  if ((insn >> 25 & 7) == 7 || (insn & 0x0C000000) == 0x0C000000) { zeroS = zeroD = 0; }
}
static u8* coldJump(int cc) { b1(0x0F); b1(0x80 | cc); b4(0); return p; }
static void trap(u64 pc, u32 insn) {
  enc(0, 0, 0xC7, 0, ctx(OFF(pc))); b4((i32)pc); movI(RAX, insn); callTo(stTrap); hf = NONE; zeroS = zeroD = 0; cpuTrapCount++;
}
static void doReturn(int n) {
  mov(1, RAX, xo(n));
  enc(0, 1, 0x39, RAX, at(RSP, 8));                                                  // cmp [rsp+8],rax
  b1(0x0F); b1(0x85); b4((i32)(stSlowRet - (u64)(p + 4)));
  b1(0xC3);
}
static u64 bitmask(int N, int imms, int immr, bool w) {
  int len = 31 - __builtin_clz((N << 6) | (~imms & 0x3F));
  int size = 1 << len, s = imms & (size - 1), r = immr & (size - 1);
  u64 e = s == 63 ? ~0ull : (1ull << (s + 1)) - 1, m = size == 64 ? ~0ull : (1ull << size) - 1;
  e = r ? ((e >> r) | (e << (size - r))) & m : e;
  for (int k = size; k < 64; k *= 2) e |= e << k;
  return w ? e : (u32)e;
}
// a op b into rd; b is a host register (not rax) or a Ctx slot
static void alu3(int op, int w, int d, int n, const Opd& b) {
  int h = d == 31 ? -1 : XMAP[d];
  if (h >= 0 && !(b.r == h && n != d)) { if (n != d) load(w, h, n); alu(op, w, h, b); return; }
  if (h >= 0 && n != 31 && op != SUB && op != SBB) { alu(op, w, h, xo(n)); return; }
  load(w, RAX, n); alu(op, w, RAX, b); int f = hf; put(d, RAX); hf = f;
}
static Opd shifted(int w, int m, int type, int n) {        // register operand with a shift, in rcx if it needs work
  if (!n) return xz(w, m, RCX);
  if (type == 3) { if (m == 31) { movI(RCX, 0); return RCX; } rorx(w, RCX, xo(m), n); return RCX; }
  load(w, RCX, m); shI(type == 0 ? 4 : type == 1 ? 5 : 7, w, RCX, n); return RCX;
}
static void extend(int t, int m, int opt, int sh, int w) { // rm as #opt, shifted, into t
  if (m == 31) { movI(t, 0); return; }
  switch (opt) {
    case 0: if (XMAP[m] >= 0) movzx8(t, XMAP[m]); else movzx8(t, xm(m)); break;
    case 1: movzx16(t, xo(m)); break;
    case 2: mov(0, t, xo(m)); if (xo(m).r == t) enc(0, 0, 0x8B, t, t); break;
    case 4: movsx8(1, t, xo(m)); break;
    case 5: movsx16(1, t, xo(m)); break;
    case 6: movsxd(t, xo(m)); break;
    default: mov(1, t, xo(m));
  }
  shI(4, w || opt >= 4 || opt == 2 || opt == 3 ? 1 : 0, t, sh);
}

// ---------------------------------------------------------------- data processing, immediate
static void dpImm(u64 pc, u32 i) {
  int w = i >> 31, d = i & 31, n = i >> 5 & 31;
  switch (i >> 23 & 7) {
    case 0: case 1: {                                                               // adr, adrp
      i64 imm = sx((i >> 5 & 0x7FFFF) << 2 | (i >> 29 & 3), 21);
      putI(d, w ? (pc & ~0xFFFull) + (imm << 12) : pc + imm); return;
    }
    case 2: {                                                                       // add, sub
      i32 imm = (i >> 10 & 0xFFF) << (i >> 22 & 1 ? 12 : 0);
      bool sub = i >> 30 & 1;
      if (!(i >> 29 & 1)) {
        int s = rds(w, n, RAX), t = XMAP[d] >= 0 ? XMAP[d] : RAX;
        if (!imm) mov(w, t, s); else lea(w, t, at(s, sub ? -imm : imm));
        if (XMAP[d] < 0) movTo(1, xm(d), t);
        return;
      }
      if (d == 31 && sub) {
        Opd o = xo(n);
        if (!imm && o.r >= 0) test(w, o.r, o.r); else aluI(CMP, w, o, imm);
        hf = SUBF; hfDirty = true; return;
      }
      int t = d != 31 && XMAP[d] >= 0 ? XMAP[d] : RAX;
      if (!(n == d && t != RAX)) mov(w, t, xo(n));
      aluI(sub ? SUB : ADD, w, t, imm);
      if (t == RAX) put(d, RAX);
      hf = sub ? SUBF : ADDF; hfDirty = true; return;
    }
    case 4: {                                                                       // logical
      u64 imm = bitmask(i >> 22 & 1, i >> 10 & 63, i >> 16 & 63, w);
      int op = i >> 29 & 3;
      if (op == 1 && n == 31) { if (d == 31) { movI(RAX, imm); puts_(31, RAX); } else putI(d, imm); return; }
      if (op == 3 && d == 31 && (!w || imm <= 0x7FFFFFFF)) {
        testI(w && imm > 0x7FFFFFFF, xz(w, n, RAX), (i32)imm); hf = ADDF; hfDirty = true;
        if (!w) { /* 32-bit test sets the sign from bit 31, as ARM does */ }
        return;
      }
      int t = d != 31 && XMAP[d] >= 0 ? XMAP[d] : d == 31 && op != 3 ? R15 : RAX;
      if (op == 0 && (imm == 0xFF || imm == 0xFFFF) && n != 31) {
        if (imm == 0xFF) movzx8(t, xo(n)); else movzx16(t, xo(n));
        if (t == RAX) put(d, RAX);
        return;
      }
      bool fits = w ? (i64)imm == (i32)imm : true;
      if (!fits) movI(RCX, imm);
      if (!(n == d && t != RAX && n != 31)) load(w, t, n);
      int x = op == 1 ? OR : op == 2 ? XOR : AND;
      if (fits) aluI(x, w, t, (i32)imm); else alu(x, w, t, RCX);
      if (t == RAX && d != 31) put(d, RAX);
      if (op == 3) { hf = ADDF; hfDirty = true; }
      return;
    }
    case 5: {                                                                       // movn, movz, movk
      int sh = (i >> 21 & 3) * 16; u64 imm = (u64)(i >> 5 & 0xFFFF) << sh;
      int op = i >> 29 & 3;
      if (op == 0) { putI(d, w ? ~imm : (u32)~imm); return; }
      if (op == 2) { putI(d, imm); return; }
      if (sh == 0) { b1(0x66); if (XMAP[d] >= 0) { if (XMAP[d] >> 3) b1(0x41); b1(0xB8 | (XMAP[d] & 7)); b1(imm); b1(imm >> 8); if (!w) enc(0, 0, 0x8B, XMAP[d], XMAP[d]); }
        else { enc(0, 0, 0xC7, 0, xm(d)); b1(imm); b1(imm >> 8); if (!w) { enc(0, 0, 0xC7, 0, ctx(d * 8 - 124)); b4(0); } } return; }
      int t = XMAP[d] >= 0 ? XMAP[d] : RAX;
      if (t == RAX) mov(w, RAX, xm(d));
      if (!w || sh == 16) {
        if (!w) { aluI(AND, 0, t, 0xFFFF); if (imm) aluI(OR, 0, t, (i32)imm); }
        else { movI(RCX, ~(0xFFFFull << sh)); alu(AND, 1, t, RCX); if (imm) { movI(RCX, imm); alu(OR, 1, t, RCX); } }
      } else {
        movI(RCX, ~(0xFFFFull << sh)); alu(AND, 1, t, RCX); movI(RCX, imm); alu(OR, 1, t, RCX);
      }
      if (t == RAX) put(d, RAX);
      return;
    }
    case 6: {                                                                       // sbfm, bfm, ubfm
      int op = i >> 29 & 3, r = i >> 16 & 63, s = i >> 10 & 63, size = w ? 64 : 32;
      int t = d != 31 && XMAP[d] >= 0 ? XMAP[d] : RAX;
      if (op == 1) {
        int width, lsb; load(w, RAX, n);
        if (s >= r) { width = s - r + 1; lsb = 0; shI(5, w, RAX, r); } else { width = s + 1; lsb = size - r; }
        u64 m = width == 64 ? ~0ull : (1ull << width) - 1;
        if (m == (u32)m && (i64)m == (i32)m) aluI(AND, w, RAX, (i32)m); else { movI(RCX, m); alu(AND, 1, RAX, RCX); }
        shI(4, w, RAX, lsb);
        u64 k = ~(m << lsb); if (!w) k = (u32)k;
        load(w, RDX, d);
        if (!w) aluI(AND, 0, RDX, (i32)k); else if ((i64)k == (i32)k) aluI(AND, 1, RDX, (i32)k); else { movI(RCX, k); alu(AND, 1, RDX, RCX); }
        alu(OR, w, RAX, RDX); put(d, RAX); return;
      }
      if (n == 31) { putI(d, 0); return; }
      bool sg = op == 0; Opd o = xo(n);
      if (s >= r) {
        int width = s - r + 1;
        if (r == 0 && width == 8) { if (sg) movsx8(w, t, o); else movzx8(t, o); }
        else if (r == 0 && width == 16) { if (sg) movsx16(w, t, o); else movzx16(t, o); }
        else if (r == 0 && width == 32 && w) { if (sg) movsxd(t, o); else { if (o.r == t) enc(0, 0, 0x8B, t, t); else mov(0, t, o); } }
        else if (s == size - 1) { mov(w, t, o); shI(sg ? 7 : 5, w, t, r); if (!r && !w) enc(0, 0, 0x8B, t, t); }
        else if (sg) { mov(w, t, o); shI(4, w, t, size - 1 - s); shI(7, w, t, size - width); }
        else {
          mov(w, t, o); shI(5, w, t, r);
          if (width < 32) aluI(AND, 0, t, (i32)((1u << width) - 1)); else if (width == 32) enc(0, 0, 0x8B, t, t);
          else { movI(RCX, (1ull << width) - 1); alu(AND, 1, t, RCX); }
        }
      } else {
        int width = s + 1, lsb = size - r;
        mov(w, t, o);
        shI(4, w, t, size - width);
        if (size - width != lsb) shI(sg ? 7 : 5, w, t, size - width - lsb);
      }
      if (t == RAX) put(d, RAX);
      return;
    }
    case 7: {                                                                       // extr
      int m = i >> 16 & 31, s = i >> 10 & 63;
      if (n == m && n != 31) { int t = dst(d, RAX); rorx(w, t, xo(n), s); if (t == RAX) put(d, RAX); return; }
      load(w, RAX, m); int h = rd(w, n, RCX);
      if (s) { enc(0, w, 0x0FAC, h, RAX); b1(s); hf = NONE; }
      put(d, RAX); return;
    }
  }
  trap(pc, i);
}

// ---------------------------------------------------------------- data processing, registers
static void dpReg(u64 pc, u32 i) {
  int w = i >> 31, d = i & 31, n = i >> 5 & 31, m = i >> 16 & 31;
  int op1 = i >> 28 & 1, op2 = i >> 21 & 15;
  if (!op1) {
    if (!(op2 & 8)) {                                                               // logical, shifted
      int op = i >> 29 & 3, N = i >> 21 & 1, type = i >> 22 & 3, sh = i >> 10 & 63;
      if (op == 1 && !N && n == 31 && !sh) {                                        // mov
        if (d == 31) return;
        if (m == 31) { putI(d, 0); return; }
        int t = dst(d, RAX); if (xo(m).r == t && !w) enc(0, 0, 0x8B, t, t); else mov(w, t, xo(m));
        if (t == RAX) put(d, RAX);
        return;
      }
      if (op == 3 && !N && d == 31 && n == m && !sh && n != 31) { int s = rd(w, n, RAX); test(w, s, s); hf = ADDF; hfDirty = true; return; }
      Opd b = shifted(w, m, type, sh);
      int x = op == 1 ? OR : op == 2 ? XOR : AND;
      if (N) {
        if (op == 1 && n == 31) { mov(w, RAX, b); un(2, w, RAX); put(d, RAX); return; }                       // mvn
        if (x == AND) { int s; if (b.r >= 0) s = b.r; else { mov(w, RCX, b); s = RCX; }
          if (n == 31) { movI(RAX, 0); if (op == 3) test(w, RAX, RAX); }
          else vex(0, 2, w, 0, 0xF2, RAX, s, xo(n));                                                         // andn
          put(d, RAX); hf = NONE; if (op == 3) { test(w, RAX, RAX); hf = ADDF; hfDirty = true; } return; }
        mov(w, RCX, b); un(2, w, RCX); b = RCX;
      }
      alu3(x, w, d, n, b);
      if (op == 3) { hf = ADDF; hfDirty = true; }
      return;
    }
    bool sub = i >> 30 & 1, fl = i >> 29 & 1;
    if (!(op2 & 1)) {                                                               // add, sub, shifted
      int type = i >> 22 & 3, sh = i >> 10 & 63;
      if (!sub && !fl && type == 0 && sh <= 3 && n != 31 && m != 31) {
        int a = rd(w, n, RAX), b = rd(w, m, RCX), t = dst(d, RAX);
        lea(w, t, at(a, b, sh, 0)); if (t == RAX) put(d, RAX);
        return;
      }
      Opd b = shifted(w, m, type, sh);
      if (fl && sub && d == 31) {
        if (n == 31) { movI(RAX, 0); alu(CMP, w, RAX, b); }
        else if (b.r >= 0 && XMAP[n] < 0) enc(0, w, 0x39, b.r, xm(n));
        else alu(CMP, w, rd(w, n, RAX), b);
      } else alu3(sub ? SUB : ADD, w, d, n, b);
      if (fl) { hf = sub ? SUBF : ADDF; hfDirty = true; }
      return;
    }
    int opt = i >> 13 & 7, sh = i >> 10 & 7;                                        // add, sub, extended
    extend(RCX, m, opt, sh, w);
    if (fl) {
      if (sub && d == 31) alu(CMP, w, rds(w, n, RAX), RCX);
      else { mov(w, RAX, xo(n)); alu(sub ? SUB : ADD, w, RAX, RCX); put(d, RAX); }
      hf = sub ? SUBF : ADDF; hfDirty = true; return;
    }
    if (!sub) { int s = rds(1, n, RAX), t = XMAP[d] >= 0 ? XMAP[d] : RAX; lea(w, t, at(s, RCX, 0, 0)); if (XMAP[d] < 0) movTo(1, xm(d), t); return; }
    mov(w, RAX, xo(n)); alu(SUB, w, RAX, RCX); puts_(d, RAX);
    return;
  }
  if (op2 == 0) {                                                                   // adc, sbc
    bool sub = i >> 30 & 1, fl = i >> 29 & 1;
    if (hf == FAB || hf == FBA) { if (hfDirty) saveFlags(); hf = NONE; }
    if (hf == NONE) loadFlags();
    int want = sub ? SUBF : ADDF; bool was = hfDirty;
    if (fl == 0 && was && live(pc + 4)) { saveFlags(); }
    if (hf != want) b1(0xF5);
    load(w, RAX, n); Opd b = xz(w, m, RCX);
    alu(sub ? SBB : ADC, w, RAX, b); put(d, RAX);
    if (fl) { hf = want; hfDirty = true; } else hf = NONE;
    return;
  }
  if (op2 == 2) {                                                                   // ccmp, ccmn
    bool sub = i >> 30 & 1, imm = i >> 11 & 1; int c = i >> 12 & 15, z = i & 15, sec;
    int a = rd(w, n, RDX); if (!imm && m != 31 && XMAP[m] < 0) { load(w, RCX, m); }
    Opd b = imm ? Opd(RCX) : m == 31 ? Opd(RCX) : XMAP[m] >= 0 ? Opd(XMAP[m]) : Opd(RCX);
    if (!imm && m == 31) movI(RCX, 0);
    int cc = cond(c, sec);
    u8 *no = nullptr, *no2 = nullptr, *yes = nullptr;
    if (cc >= 0) {
      if (sec == 2) { yes = jccS(P); no = jccS(cc ^ 1); here(yes); }
      else { no = jccS(cc ^ 1); if (sec == 1) no2 = jccS(P); }
    }
    if (sub) { if (imm) aluI(CMP, w, a, m); else alu(CMP, w, a, b); }
    else { mov(w, RAX, a); if (imm) aluI(ADD, w, RAX, m); else alu(ADD, w, RAX, b); b1(0xF5); }
    if (cc >= 0) {
      u8* end = jmpS(); here(no); if (no2) here(no2);
      movI(RAX, (z & 8 ? 0x8000 : 0) | (z & 4 ? 0x4000 : 0) | (z & 2 ? 0 : 0x100) | (z & 1));
      b1(0x04); b1(0x7F); b1(0x9E); here(end);
    }
    hf = SUBF; hfDirty = true; return;
  }
  if (op2 == 4) {                                                                   // csel and relatives
    bool inv = i >> 30 & 1, inc = i >> 10 & 1; int c = i >> 12 & 15, sec;
    int cc = cond(c, sec);
    if (d == 31) return;
    if (n == 31 && m == 31 && cc >= 0) {
      if (!inv && !inc) { putI(d, 0); return; }
      if (inv != inc) {                                                             // cset (inc) or csetm (inv)
        if (sec == 0) { setcc(cc ^ 1, RAX); movzx8(RAX, RAX); }
        else { movI(RAX, sec == 1 ? 0 : 1); movI(RCX, sec == 1 ? 1 : 0); cmov(NE, 0, RAX, RCX == RCX ? RCX : RCX); cmov(P, 0, RAX, RCX); if (sec == 2) { /* ne: true when not equal or unordered, result 0 */ } }
        if (inv) { un(2, w, RAX); lea(w, RAX, at(RAX, 1)); }                       // 0/1 -> 0/-1
        put(d, RAX); return;
      }
    }
    if (cc < 0) { load(w, RAX, n); put(d, RAX); return; }
    load(w, RAX, m);
    if (inv) un(2, w, RAX);
    if (inc) lea(w, RAX, at(RAX, 1));
    Opd a = xz(w, n, RCX);
    if (sec == 1) { mov(w, RDX, a); cmov(NE, w, RDX, RAX); cmov(P, w, RDX, RAX); put(d, RDX); return; }
    cmov(cc, w, RAX, a); if (sec == 2) cmov(P, w, RAX, a);
    put(d, RAX); return;
  }
  if (op2 == 6) {
    if (i >> 30 & 1) {                                                              // one source
      int t = dst(d, RAX); Opd o = xz(w, n, RAX);
      switch (i >> 10 & 63) {
        case 0: movI(RCX, 0); break;                                                // rbit, below
        case 1: mov(w, RAX, o); if (!w) enc(0, 0, 0x8B, RAX, RAX); movI(RCX, w ? 0x00FF00FF00FF00FFull : 0x00FF00FF); mov(w, RDX, RAX); alu(AND, w, RDX, RCX); shI(5, w, RAX, 8); alu(AND, w, RAX, RCX); shI(4, w, RDX, 8); alu(OR, w, RAX, RDX); put(d, RAX); return;
        case 2: mov(w, RAX, o); if (w) { b1(0x48); b1(0x0F); b1(0xC8); shI(1, 1, RAX, 32); } else { b1(0x0F); b1(0xC8); } put(d, RAX); return;
        case 3: mov(1, RAX, o); b1(0x48); b1(0x0F); b1(0xC8); put(d, RAX); return;
        case 4: enc(0xF3, w, 0x0FBD, t, o); hf = NONE; if (t == RAX) put(d, RAX); return;
        case 5: mov(w, RAX, o); mov(w, RCX, RAX); if (!w) enc(0, 0, 0x8B, RCX, RCX); shI(7, w, RCX, 1); alu(XOR, w, RAX, RCX); shI(4, w, RAX, 1); aluI(OR, w, RAX, 1); enc(0xF3, w, 0x0FBD, RAX, RAX); hf = NONE; put(d, RAX); return;
        default: if ((i & 0xFFFF8000) == 0xDAC10000) return;                        // pointer signing: nothing to do
          trap(pc, i); return;
      }
      mov(w, RAX, o); if (w) { b1(0x48); b1(0x0F); b1(0xC8); } else { b1(0x0F); b1(0xC8); }                 // rbit: swap bytes, then bits in them
      static const u64 k[3] = { 0x0F0F0F0F0F0F0F0Full, 0x3333333333333333ull, 0x5555555555555555ull };
      for (int j = 0; j < 3; j++) {
        int s = 4 >> j; movI(RCX, w ? k[j] : (u32)k[j]); mov(w, RDX, RAX); if (!w) enc(0, 0, 0x8B, RDX, RDX);
        shI(5, w, RAX, s); alu(AND, w, RAX, RCX); alu(AND, w, RDX, RCX); shI(4, w, RDX, s); alu(OR, w, RAX, RDX);
      }
      put(d, RAX); return;
    }
    int op = i >> 10 & 63;                                                          // two sources
    if (op == 2 || op == 3) {
      bool sg = op == 3;
      int b = rd(w, m, RCX); load(w, RAX, n);
      test(w, b, b); u8* z = jccS(E); u8* neg = nullptr;
      if (sg) { aluI(CMP, w, b, -1); neg = jccS(E); if (w) b1(0x48); b1(0x99); un(7, w, b); }
      else { movI(RDX, 0); un(6, w, b); }
      u8* end = jmpS(); here(z); movI(RAX, 0); u8* end2 = sg ? jmpS() : nullptr;
      if (sg) { here(neg); un(3, w, RAX); here(end2); }
      here(end); put(d, RAX); return;
    }
    if (op >= 8 && op <= 10) { int t = dst(d, RAX), cnt = rd(w, m, RCX); shX(op == 8 ? 4 : op == 9 ? 5 : 7, w, t, xz(w, n, RAX), cnt); if (t == RAX) put(d, RAX); hf = hf; return; }
    if (op == 11) { load(w, RAX, n); load(w, RCX, m); enc(0, w, 0xD3, 1, RAX); hf = NONE; put(d, RAX); return; }
    trap(pc, i); return;
  }
  if (op2 & 8) {                                                                    // three sources
    int a = i >> 10 & 31, op = i >> 21 & 7; bool sub = i >> 15 & 1;
    if (op == 2 || op == 6) {                                                       // smulh, umulh
      load(1, RAX, n); Opd b = xz(1, m, RCX); un(op == 6 ? 4 : 5, 1, b); put(d, RDX); return;
    }
    if (op == 0) {
      if (!sub && a == 31) { load(w, RAX, n); imul(w, RAX, xz(w, m, RCX)); put(d, RAX); return; }
      load(w, RCX, n); imul(w, RCX, xz(w, m, RAX));
    } else {
      if (op == 1) { if (n == 31) movI(RCX, 0); else movsxd(RCX, xo(n)); if (m == 31) movI(RAX, 0); else movsxd(RAX, xo(m)); }
      else { load(0, RCX, n); if (n != 31 && xo(n).r == RCX) {} load(0, RAX, m); }
      imul(1, RCX, RAX); w = 1;
      if (a == 31 && !sub) { put(d, RCX); return; }
    }
    load(w, RAX, a); alu(sub ? SUB : ADD, w, RAX, RCX); put(d, RAX); return;
  }
  trap(pc, i);
}

// ---------------------------------------------------------------- loads and stores
static void loadInt(int size, bool sg, int w, int t, const Mem& m) {     // size 0..3
  switch (size) {
    case 0: if (sg) movsx8(w, t, m); else movzx8(t, m); break;
    case 1: if (sg) movsx16(w, t, m); else movzx16(t, m); break;
    case 2: if (sg) movsxd(t, m); else mov(0, t, m); break;
    default: mov(1, t, m);
  }
}
static void storeInt(int size, int s, const Mem& m) {
  if (size == 0) enc(0, 0, 0x88, s, m, true); else if (size == 1) enc(0x66, 0, 0x89, s, m); else movTo(size == 3, m, s);
}
static void loadVec(int size, int n, const Mem& m) {                     // size 0..4 = b h s d q
  int t = vd(n, 0);
  if (size == 4) { vex(0, 1, 0, 0, 0x10, t, 0, m); if (t == 0) vput(n, 0); zeroS &= ~(1u << n); zeroD &= ~(1u << n); return; }
  if (size == 3) vex(2, 1, 0, 0, 0x7E, t, 0, m);                         // vmovq
  else if (size == 2) vex(1, 1, 0, 0, 0x6E, t, 0, m);                    // vmovd
  else { if (size) movzx16(RAX, m); else movzx8(RAX, m); vex(1, 1, 0, 0, 0x6E, t, 0, RAX); }
  if (t == 0) vput(n, 0);
  zeroD |= 1u << n; if (size == 3) zeroS &= ~(1u << n); else zeroS |= 1u << n;
}
static void storeVec(int size, int n, const Mem& m, int t = RAX) {
  if (size == 4) { vex(0, 1, 0, 0, 0x11, vr(n, 0), 0, m); return; }
  if (VMAP[n] < 0) { mov(size == 3, t, vm(n)); storeInt(size, t, m); return; }
  if (size == 3) vex(1, 1, 0, 0, 0xD6, VMAP[n], 0, m);
  else if (size == 2) vex(1, 1, 0, 0, 0x7E, VMAP[n], 0, m);
  else { vex(1, 1, 0, 0, 0x7E, VMAP[n], 0, t); storeInt(size, t, m); }
}
static void access(u64 pc, u32 i, int size, int opc, bool vec, int t, const Mem& m) {
  if (vec) { int s = size | (opc >> 1) << 2; if (opc & 1) loadVec(s, t, m); else storeVec(s, t, m); return; }
  if (opc == 0) { storeInt(size, rd(1, t, RAX), m); return; }
  if (size == 3 && opc == 2) return;                                     // prfm
  bool sg = opc >= 2; int h = dst(t, RAX);
  loadInt(size, sg, opc == 2, h, m);
  if (h == RAX) put(t, RAX);
}
static void atomicOp(u64 pc, u32 i) {                                    // ldadd, swp and relatives
  int size = i >> 30, s = i >> 16 & 31, n = i >> 5 & 31, t = i & 31, op = i >> 12 & 7; bool swp = i >> 15 & 1;
  int a = rds(1, n, RCX), w = size == 3;
  auto locked = [&](u32 op8, u32 op32, int reg) { b1(0xF0); if (size == 0) enc(0, 0, op8, reg, at(a), true); else enc(size == 1 ? 0x66 : 0, w, op32, reg, at(a)); };
  if (swp || op == 0) {
    load(1, RAX, s);
    if (swp) { if (size == 0) enc(0, 0, 0x86, RAX, at(a), true); else enc(size == 1 ? 0x66 : 0, w, 0x87, RAX, at(a)); }
    else locked(0x0FC0, 0x0FC1, RAX);
  } else {
    loadInt(size, false, 0, RAX, at(a));
    u8* again = p;
    load(1, RDX, s);
    if (op == 1) { un(2, 1, RDX); alu(AND, 1, RDX, RAX); } else if (op == 2) alu(XOR, 1, RDX, RAX); else if (op == 3) alu(OR, 1, RDX, RAX); else { trap(pc, i); return; }
    locked(0x0FB0, 0x0FB1, RDX); b1(0x75); b1((int)(again - (p + 1)));
  }
  hf = NONE;
  if (size == 0) movzx8(RAX, RAX); else if (size == 1) movzx16(RAX, RAX); else if (size == 2) enc(0, 0, 0x8B, RAX, RAX);
  put(t, RAX);
}
static void loadStore(u64 pc, u32 i) {
  int size = i >> 30, t = i & 31, n = i >> 5 & 31; bool vec = i >> 26 & 1;
  int g = i >> 27 & 7;                                                   // bits 29..27
  if (g == 1 && !vec && !(i >> 28 & 2 >> 1)) {}
  if ((i & 0x3F000000) == 0x08000000) {                                  // exclusive, acquire, release, compare and swap
    int s = i >> 16 & 31, t2 = i >> 10 & 31; bool o2 = i >> 23 & 1, l = i >> 22 & 1, o1 = i >> 21 & 1;
    int w = size == 3;
    if (!o2 && !o1) {
      int a = rds(1, n, RCX);
      if (l) {                                                           // ldxr, ldaxr
        loadInt(size, false, 0, RAX, at(a)); movTo(1, ctx(OFF(exVal)), RAX); movTo(1, ctx(OFF(exAddr)), a); put(t, RAX); return;
      }
      movI(RAX, 1); enc(0, 1, 0x39, a, ctx(OFF(exAddr))); u8* no = jccS(NE);        // stxr
      load(1, RDX, t); mov(1, RAX, ctx(OFF(exVal)));
      b1(0xF0); if (size == 0) enc(0, 0, 0x0FB0, RDX, at(a), true); else enc(size == 1 ? 0x66 : 0, w, 0x0FB1, RDX, at(a));
      setcc(NE, RAX); movzx8(RAX, RAX); here(no);
      enc(0, 1, 0xC7, 0, ctx(OFF(exAddr))); b4(-1); hf = NONE; put(s, RAX); return;
    }
    if (o2 && !o1) {                                                     // ldar, stlr
      int a = rds(1, n, RCX);
      if (l) { int h = dst(t, RAX); loadInt(size, false, 0, h, at(a)); if (h == RAX) put(t, RAX); }
      else { load(1, RAX, t); if (size == 0) enc(0, 0, 0x86, RAX, at(a), true); else enc(size == 1 ? 0x66 : 0, w, 0x87, RAX, at(a)); }
      return;
    }
    if (o2 && o1 && t2 == 31) {                                          // cas
      int a = rds(1, n, RCX); load(1, RAX, s); load(1, RDX, t);
      b1(0xF0); if (size == 0) enc(0, 0, 0x0FB0, RDX, at(a), true); else enc(size == 1 ? 0x66 : 0, w, 0x0FB1, RDX, at(a));
      hf = NONE; if (size == 0) movzx8(RAX, RAX); else if (size == 1) movzx16(RAX, RAX); else if (size == 2) enc(0, 0, 0x8B, RAX, RAX);
      put(s, RAX); return;
    }
    trap(pc, i); return;
  }
  if ((i & 0x3B000000) == 0x18000000) {                                  // literal
    u64 a = pc + sx(i >> 5 & 0x7FFFF, 19) * 4; Mem m; m.d = (i32)a;
    if (vec) { loadVec(size + 2, t, m); return; }
    if (size == 3) return;
    int h = dst(t, RAX); loadInt(size == 1 ? 3 : 2, size == 2, 0, h, m); if (h == RAX) put(t, RAX);
    return;
  }
  if ((i & 0x3A000000) == 0x28000000) {                                  // pairs
    int t2 = i >> 10 & 31, mode = i >> 23 & 3; bool l = i >> 22 & 1;
    int sc = vec ? size + 2 : size == 2 ? 3 : 2, step = 1 << sc; bool sg = !vec && size == 1;
    i32 off = (i32)sx(i >> 15 & 0x7F, 7) * step;
    int a = rds(1, n, RCX);
    if (mode == 3) { if (XMAP[n] >= 0) lea(1, a, at(a, off)); else { lea(1, RCX, at(RCX, off)); movTo(1, xm(n), RCX); } }
    Mem m1 = at(a, mode == 2 || mode == 0 ? off : 0), m2 = m1; m2.d += step;
    if (vec) { if (l) { loadVec(sc, t, m1); loadVec(sc, t2, m2); } else { storeVec(sc, t, m1); storeVec(sc, t2, m2); } }
    else if (l) {
      if (t != 31 && t == n) { loadInt(sc, sg, 1, RAX, m1); loadInt(sc, sg, 1, RDX, m2); put(t, RAX); put(t2, RDX); }
      else {
        int h = dst(t, RAX); loadInt(sc, sg, 1, h, m1); if (h == RAX) put(t, RAX);
        h = dst(t2, RAX); loadInt(sc, sg, 1, h, m2); if (h == RAX) put(t2, RAX);
      }
    } else {
      auto st = [&](int r, const Mem& m) { if (r == 31) { enc(0, sc == 3, 0xC7, 0, m); b4(0); } else storeInt(sc, rd(1, r, RAX), m); };
      st(t, m1); st(t2, m2);
    }
    if (mode == 1) { if (XMAP[n] >= 0) lea(1, a, at(a, off)); else { lea(1, RCX, at(RCX, off)); movTo(1, xm(n), RCX); } }
    return;
  }
  if ((i & 0x3B000000) == 0x39000000) {                                  // unsigned offset
    int opc = i >> 22 & 3, sc = vec && opc >= 2 ? 4 : size;
    int a = rds(1, n, RCX); Mem m = at(a, (i32)(i >> 10 & 0xFFF) << sc);
    if (!vec && opc == 0 && t == 31) { if (size == 0) { enc(0, 0, 0xC6, 0, m); b1(0); } else if (size == 1) { enc(0x66, 0, 0xC7, 0, m); b1(0); b1(0); } else { enc(0, size == 3, 0xC7, 0, m); b4(0); } return; }
    access(pc, i, size, opc, vec, t, m); return;
  }
  if ((i & 0x3B000000) == 0x38000000) {
    int opc = i >> 22 & 3, mode = i >> 10 & 3;
    if (i >> 21 & 1) {
      if (mode == 2) {                                                   // register offset
        int m = i >> 16 & 31, opt = i >> 13 & 7, sc = vec && opc >= 2 ? 4 : size, sh = i >> 12 & 1 ? sc : 0;
        int a = rds(1, n, RCX), x;
        if (opt == 3 && m != 31) x = rd(1, m, RDX); else { extend(RDX, m, opt, 0, 1); x = RDX; }
        if (sh == 4) { mov(1, RDX, x); shI(4, 1, RDX, 4); x = RDX; sh = 0; }
        access(pc, i, size, opc, vec, t, at(a, x, sh, 0)); return;
      }
      if (mode == 0 && !vec) { 
        if ((i & 0x3FFFFC00) == 0x38BFC000) { int a = rds(1, n, RCX), h = dst(t, RAX); loadInt(size, false, 0, h, at(a)); if (h == RAX) put(t, RAX); return; }   // ldapr
        atomicOp(pc, i); return;
      }
      trap(pc, i); return;
    }
    i32 off = (i32)sx(i >> 12 & 0x1FF, 9); int a = rds(1, n, RCX);
    if (mode == 3) { lea(1, a, at(a, off)); if (XMAP[n] < 0) movTo(1, xm(n), a); }
    access(pc, i, size, opc, vec, t, at(a, mode == 0 || mode == 2 ? off : 0));
    if (mode == 1) { lea(1, a, at(a, off)); if (XMAP[n] < 0) movTo(1, xm(n), a); }
    return;
  }
  if ((i & 0x3F000000) == 0x19000000 && !(i >> 21 & 1) && !(i >> 10 & 3)) {         // ldapur, stlur
    int opc = i >> 22 & 3; int a = rds(1, n, RCX); Mem m = at(a, (i32)sx(i >> 12 & 0x1FF, 9));
    if (opc == 0) { load(1, RAX, t); if (size == 0) enc(0, 0, 0x86, RAX, m, true); else enc(size == 1 ? 0x66 : 0, size == 3, 0x87, RAX, m); return; }
    access(pc, i, size, opc, false, t, m); return;
  }
  if ((i & 0xBFBF0000) == 0x0C000000 || (i & 0xBFA00000) == 0x0C800000) {           // ld1..ld4, st1..st4, whole registers
    int q = i >> 30 & 1, op = i >> 12 & 15, sz = i >> 10 & 3, m = i >> 16 & 31; bool l = i >> 22 & 1, post = i >> 23 & 1;
    int cnt = op == 7 ? 1 : op == 10 ? 2 : op == 6 ? 3 : op == 2 ? 4 : 0;
    if (cnt) {
      int a = rds(1, n, RCX);
      for (int k = 0; k < cnt; k++) { int r = (t + k) & 31; Mem mm = at(a, k * (q ? 16 : 8)); if (l) loadVec(q ? 4 : 3, r, mm); else storeVec(q ? 4 : 3, r, mm); }
      if (post) { if (m == 31) lea(1, RAX, at(a, cnt * (q ? 16 : 8))); else { int x = rd(1, m, RDX); lea(1, RAX, at(a, x, 0, 0)); } puts_(n, RAX); }
      return;
    }
    (void)sz; fallback(i); return;
  }
  if ((i & 0xBF000000) == 0x0D000000) {                                  // one lane, or one value to all lanes
    int q = i >> 30 & 1, op = i >> 13 & 7, Sb = i >> 12 & 1, sz = i >> 10 & 3, m = i >> 16 & 31; bool l = i >> 22 & 1, R = i >> 21 & 1, post = i >> 23 & 1;
    int sc = op >> 1;
    if (!R && !(op & 1) && sc < 3) {
      int lane = q << 3 | Sb << 2 | sz; if (sc == 1) lane >>= 1; else if (sc == 2) { if (sz & 1) { sc = 3; lane >>= 3; } else lane >>= 2; }
      int a = rds(1, n, RCX), bytes = 1 << sc;
      if (l) {
        if (VMAP[t] < 0) { loadInt(sc, false, 0, RAX, at(a)); storeInt(sc, RAX, vm(t, lane * bytes)); }
        else {
          int x = VMAP[t];
          if (sc == 0) vex(1, 3, 0, 0, 0x20, x, x, at(a)); else if (sc == 1) vex(1, 1, 0, 0, 0xC4, x, x, at(a)); else vex(1, 3, sc == 3, 0, 0x22, x, x, at(a));
          b1(lane);
        }
        zeroS &= ~(1u << t); zeroD &= ~(1u << t);
      } else if (VMAP[t] < 0) { loadInt(sc, false, 0, RAX, vm(t, lane * bytes)); storeInt(sc, RAX, at(a)); }
      else {
        int x = VMAP[t];
        vex(1, 3, sc == 3, 0, sc == 0 ? 0x14 : sc == 1 ? 0x15 : 0x16, x, 0, at(a)); b1(lane);
      }
      if (post) { if (m == 31) lea(1, RAX, at(a, bytes)); else { int x = rd(1, m, RDX); lea(1, RAX, at(a, x, 0, 0)); } puts_(n, RAX); }
      return;
    }
    fallback(i); return;
  }
  trap(pc, i);
}

// ---------------------------------------------------------------- floating point
static u64 fpImm(int v, bool dbl) {
  u64 s = v >> 7 & 1, b = v >> 6 & 1, r = v & 63;
  if (dbl) return s << 63 | (b ? 0x3FC0000000000000ull : 0x4000000000000000ull) | r << 48;
  return s << 31 | (b ? 0x3E000000 : 0x40000000) | r << 19;
}
static bool clean(int n, bool dbl) { return (dbl ? zeroD : zeroS) >> n & 1; }
static void ss(int dbl, int opc, int d, int a, const Opd& b) { vex(dbl ? 3 : 2, 1, 0, 0, opc, d, a, b); }   // scalar op
static void signMask(int t, bool dbl, bool absMask) {
  movI(RAX, dbl ? absMask ? 0x7FFFFFFFFFFFFFFFull : 0x8000000000000000ull : absMask ? 0x7FFFFFFF : 0x80000000u);
  vex(1, 1, dbl, 0, 0x6E, t, 0, RAX);
}
static void fp(u64 pc, u32 i) {
  int d = i & 31, n = i >> 5 & 31, m = i >> 16 & 31, type = i >> 22 & 3; bool dbl = type == 1;
  if ((i & 0xFF000000) == 0x1F000000 && type < 2) {                      // fmadd and relatives
    int a = i >> 10 & 31; bool o1 = i >> 21 & 1, o0 = i >> 15 & 1;
    vmovaps(0, vo(a)); int x = vr(n, 1);
    int opc = !o1 ? (o0 ? 0xBD : 0xB9) : (o0 ? 0xBB : 0xBF);             // a-nm : a+nm ; nm-a : -nm-a
    vex(1, 2, dbl, 0, opc, 0, x, vo(m)); scalarDone(d, 0, dbl, clean(a, dbl)); return;
  }
  bool sf = i >> 31;
  if ((i & 0x7F200000) == 0x1E000000 && type < 2) { fallback(i); zeroS = zeroD = 0; return; }                // fixed point
  if ((i & 0x7F20FC00) == 0x1E200000) {                                  // to and from integers
    int rm = i >> 19 & 3, op = i >> 16 & 7;
    if (rm == 0 && (op == 6 || op == 7)) {
      if (type == 1 && !sf) goto unknown;
      if (type > 1) goto unknown;
      if (op == 6) { if (d != 31) { int h = dst(d, RAX); if (VMAP[n] >= 0) vex(1, 1, sf, 0, 0x7E, VMAP[n], 0, h); else mov(sf, h, vm(n)); if (h == RAX) put(d, RAX); } }
      else { int s = rd(sf, n, RAX), t = vd(d, 0); vex(1, 1, sf, 0, 0x6E, t, 0, s); scalarDone(d, t, sf, true); }
      return;
    }
    if (rm == 1 && type == 2 && (op == 6 || op == 7)) {                  // fmov x, v.d[1] and back
      if (op == 6) { int h = dst(d, RAX); if (VMAP[n] >= 0) { vex(1, 3, 1, 0, 0x16, VMAP[n], 0, h); b1(1); } else mov(1, h, vm(n, 8)); if (h == RAX) put(d, RAX); }
      else { int s = rd(1, n, RAX); if (VMAP[d] >= 0) { vex(1, 3, 1, 0, 0x22, VMAP[d], VMAP[d], s); b1(1); } else movTo(1, vm(d, 8), s); zeroS &= ~(1u << d); zeroD &= ~(1u << d); }
      return;
    }
    if (type > 1) goto unknown;
    if (rm == 0 && (op == 2 || (op == 3 && !sf))) {                      // scvtf, ucvtf (32 bit)
      int t = vd(d, 0); vex(0, 1, 0, 0, 0x57, 0, 0, 0);                  // vxorps xmm0
      int s = rd(sf, n, RAX); if (op == 3) { enc(0, 0, 0x8B, RAX, s); s = RAX; sf = true; }
      vex(dbl ? 3 : 2, 1, sf, 0, 0x2A, t, 0, s); scalarDone(d, t, dbl, true); return;
    }
    if (op == 0 && (rm == 3 || rm == 2 || rm == 1)) {                    // fcvtzs, fcvtms, fcvtps: out of range goes the slow way
      int s;
      if (rm == 3) s = vr(n, 0); else { vex(1, 3, 0, 0, dbl ? 0x0B : 0x0A, 0, vr(n, 0), vo(n)); b1(rm == 2 ? 9 : 10); s = 0; }
      vex(dbl ? 3 : 2, 1, sf, 0, 0x2C, RAX, 0, s);
      if (sf) { movI(RCX, 0x8000000000000000ull); alu(CMP, 1, RAX, RCX); } else aluI(CMP, 0, RAX, (i32)0x80000000);
      u8* j = coldJump(E); put(d, RAX); colds.push_back({ j, p, i, pc }); return;
    }
    if (op == 1 && !sf && (rm == 3 || rm == 2 || rm == 1)) {             // the same, unsigned
      int s;
      if (rm == 3) s = vr(n, 0); else { vex(1, 3, 0, 0, dbl ? 0x0B : 0x0A, 0, vr(n, 0), vo(n)); b1(rm == 2 ? 9 : 10); s = 0; }
      vex(dbl ? 3 : 2, 1, 1, 0, 0x2C, RAX, 0, s); enc(0, 0, 0x8B, RCX, RAX); alu(CMP, 1, RCX, RAX);
      u8* j = coldJump(NE); put(d, RAX); colds.push_back({ j, p, i, pc }); return;
    }
    fallback(i); return;
  }
  if ((i & 0xFF000000) != 0x1E000000 || !(i >> 21 & 1)) goto unknown;
  if ((i >> 10 & 31) == 16) {                                            // one source
    int op = i >> 15 & 63; int t = vd(d, 0);
    if (type > 1 && !(type == 3 && op <= 7)) goto unknown;
    if (type == 3) { fallback(i); return; }
    switch (op) {
      case 0: vex(dbl ? 2 : 1, 1, 0, 0, dbl ? 0x7E : 0x28, t, 0, vo(n)); scalarDone(d, t, dbl, dbl || clean(n, false)); return;
      case 1: case 2: signMask(1, dbl, op == 1); vex(0, 1, 0, 0, op == 1 ? 0x54 : 0x57, t, 1, vo(n)); scalarDone(d, t, dbl, op == 1 || clean(n, dbl)); return;
      case 3: { int s = vr(n, 1); ss(dbl, 0x51, t, s, s); scalarDone(d, t, dbl, clean(n, dbl)); return; }
      case 4: { int s = vr(n, 1); if (clean(n, true)) vex(1, 1, 0, 0, 0x5A, t, 0, s); else ss(1, 0x5A, t, s, s); scalarDone(d, t, false, clean(n, true)); return; }    // d -> s
      case 5: { int s = vr(n, 1); ss(0, 0x5A, t, s, s); scalarDone(d, t, true, clean(n, true)); return; }     // s -> d
      case 8: case 9: case 10: case 11: case 14: case 15: { int s = vr(n, 1); vex(1, 3, 0, 0, dbl ? 0x0B : 0x0A, t, s, s); b1(op == 8 ? 8 : op == 9 ? 10 : op == 10 ? 9 : op == 11 ? 11 : 4); scalarDone(d, t, dbl, clean(n, dbl)); return; }
      default: fallback(i); return;
    }
  }
  if (type > 1) goto unknown;
  if ((i >> 10 & 15) == 8) {                                             // fcmp
    int op2 = i & 31; bool zero = op2 & 8, ba = floatWantsBA(pc + 4);
    int a = vr(n, 0); Opd b = zero ? Opd(1) : vo(m);
    if (zero) vex(0, 1, 0, 0, 0x57, 1, 1, 1);
    if (ba) { int y = zero ? 1 : vr(m, 1); vex(dbl ? 1 : 0, 1, 0, 0, 0x2E, y, 0, a); hf = FBA; }
    else { vex(dbl ? 1 : 0, 1, 0, 0, 0x2E, a, 0, b); hf = FAB; }
    hfDirty = true; return;
  }
  if ((i >> 10 & 7) == 4) { u64 v = fpImm(i >> 13 & 255, dbl); int t = vd(d, 0); movI(RAX, v); vex(1, 1, dbl, 0, 0x6E, t, 0, RAX); scalarDone(d, t, dbl, true); return; }
  if ((i >> 10 & 3) == 1) {                                              // fccmp
    int c = i >> 12 & 15, z = i & 15, sec;
    int cc = cond(c, sec); u8 *no = nullptr, *no2 = nullptr, *yes = nullptr;
    if (cc >= 0) { if (sec == 2) { yes = jccS(P); no = jccS(cc ^ 1); here(yes); } else { no = jccS(cc ^ 1); if (sec == 1) no2 = jccS(P); } }
    vex(dbl ? 1 : 0, 1, 0, 0, 0x2E, vr(n, 0), 0, vo(m)); hf = FAB; hfDirty = true; saveFlags();
    if (cc >= 0) {
      u8* end = jmpS(); here(no); if (no2) here(no2);
      int v = (z & 8 ? 0x8000 : 0) | (z & 4 ? 0x4000 : 0) | (z & 2 ? 0x100 : 0) | (z & 1);
      enc(0x66, 0, 0xC7, 0, ctx(OFF(flags))); b1(v); b1(v >> 8); here(end);
    }
    hf = NONE; hfDirty = false; return;
  }
  if ((i >> 10 & 3) == 3) {                                              // fcsel
    int c = i >> 12 & 15, sec; int cc = cond(c, sec);
    auto get = [&](int t, int v) { if (VMAP[v] >= 0) vex(1, 1, dbl, 0, 0x7E, VMAP[v], 0, t); else mov(dbl, t, vm(v)); };
    get(RAX, m); get(RCX, n);
    if (cc < 0) mov(1, RAX, RCX);
    else if (sec == 1) { mov(1, RDX, RCX); cmov(NE, 1, RDX, RAX); cmov(P, 1, RDX, RAX); mov(1, RAX, RDX); }
    else { cmov(cc, 1, RAX, RCX); if (sec == 2) cmov(P, 1, RAX, RCX); }
    int t = vd(d, 0); vex(1, 1, dbl, 0, 0x6E, t, 0, RAX); scalarDone(d, t, dbl, true); return;
  }
  if ((i >> 10 & 3) == 2) {                                              // two sources
    int op = i >> 12 & 15; int a = vr(n, 0), t = vd(d, 1);
    if (op <= 3 || op == 8) {
      static const u8 k[9] = { 0x59, 0x5E, 0x58, 0x5C, 0, 0, 0, 0, 0x59 };
      ss(dbl, k[op], t, a, vo(m));
      if (op == 8) { signMask(2, dbl, false); vex(0, 1, 0, 0, 0x57, t, t, 2); }
      scalarDone(d, t, dbl, clean(n, dbl)); return;
    }
    if (op <= 7) {                                                       // max, min: equal numbers may be +0 and -0, NaN goes the slow way
      int b = vr(m, 2); bool mx = !(op & 1);
      vex(dbl ? 1 : 0, 1, 0, 0, 0x2E, a, 0, b); u8* j = coldJump(P); u8* ne = jccS(NE);
      vex(0, 1, 0, 0, mx ? 0x54 : 0x56, 3, a, b); u8* e = jmpS(); here(ne); ss(dbl, mx ? 0x5F : 0x5D, 3, a, b); here(e);
      hf = NONE; scalarDone(d, 3, dbl, false); colds.push_back({ j, p, i, pc }); return;
    }
  }
unknown:
  trap(pc, i);
}

// ---------------------------------------------------------------- vectors: the common ones; the rest goes to cpuInterp
static void vop(int pp, int mm, int opc, int d, int a, const Opd& b) { vex(pp, mm, 0, 0, opc, d, a, b); }
static void bcast(int t, int n, int lane, int sc) {                      // element to all lanes, sc 2 or 3
  int s = vr(n, t);
  if (sc == 2) { vex(1, 1, 0, 0, 0x70, t, 0, s); b1(lane * 0x55); } else { vex(1, 1, 0, 0, 0x70, t, 0, s); b1(lane ? 0xEE : 0x44); }
}
static void simd(u64 pc, u32 i) {
  int q = i >> 30 & 1, U = i >> 29 & 1, sz = i >> 22 & 3, d = i & 31, n = i >> 5 & 31, m = i >> 16 & 31;
  if (i >> 31) { trap(pc, i); return; }
  bool scalar = (i >> 28 & 1) != 0;
  int t = vd(d, 0);
  if (scalar) {
    if ((i & 0xFFE0FC00) == 0x5E000400) {                                // dup (element) to a scalar
      int k = i >> 16 & 31, sc = __builtin_ctz(k | 32); if (sc > 3) goto rest; int lane = k >> (sc + 1), by = 1 << sc;
      if (VMAP[n] < 0) { if (sc == 3) vex(2, 1, 0, 0, 0x7E, t, 0, vm(n, lane * 8)); else if (sc == 2) vex(1, 1, 0, 0, 0x6E, t, 0, vm(n, lane * 4)); else { loadInt(sc, false, 0, RAX, vm(n, lane * by)); vex(1, 1, 0, 0, 0x6E, t, 0, RAX); } }
      else { vex(1, 3, sc == 3, 0, sc == 0 ? 0x14 : sc == 1 ? 0x15 : 0x16, VMAP[n], 0, RAX); b1(lane); vex(1, 1, sc == 3, 0, 0x6E, t, 0, RAX); }
      scalarDone(d, t, sc == 3, true); return;
    }
    if ((i & 0xFFBFFC00) == 0x5E21D800) {                                // scvtf s,s
      bool dbl = sz & 1; int s = vr(n, 1); if (dbl) { goto rest; }
      vex(0, 1, 0, 0, 0x5B, t, 0, s); scalarDone(d, t, false, clean(n, false)); return;
    }
    if ((i & 0xFFA0FC00) == 0x7EA0D400) { bool dbl = sz & 1; ss(dbl, 0x5C, 1, vr(n, 1), vo(m)); signMask(2, dbl, true); vop(0, 1, 0x54, t, 1, 2); scalarDone(d, t, dbl, true); return; }   // fabd
    if ((i & 0xDF80F400) == 0x5F809000 || (i & 0xDF80F400) == 0x5F801000 || (i & 0xDF80F400) == 0x5F805000) {   // fmul, fmla, fmls by element
      if (U) goto rest;
      bool dbl = sz & 1; int lane = dbl ? i >> 11 & 1 : (i >> 11 & 1) << 1 | (i >> 21 & 1); int mm = m;
      bcast(2, mm, lane, dbl ? 3 : 2);
      if ((i >> 12 & 15) == 9) { ss(dbl, 0x59, t, vr(n, 1), 2); scalarDone(d, t, dbl, clean(n, dbl)); return; }
      vmovaps(0, vo(d)); vex(1, 2, dbl, 0, (i >> 12 & 15) == 1 ? 0xB9 : 0xBD, 0, vr(n, 1), 2); scalarDone(d, 0, dbl, clean(d, dbl)); return;
    }
    goto rest;
  }
  if (!(i >> 24 & 1)) {
    if ((i & 0xBFE0FC00) == 0x0E000400 || (i & 0xBFE0FC00) == 0x0E000C00) {        // dup
      int k = m, sc = __builtin_ctz(k | 32), lane = k >> (sc + 1); if (sc > 3) goto rest;
      if (i >> 11 & 1) {                                                 // from a general register
        int s = rd(1, n, RAX); vex(1, 1, sc == 3, 0, 0x6E, t, 0, s);
        static const u8 k2[4] = { 0x78, 0x79, 0x58, 0x59 }; vex(1, 2, 0, 0, k2[sc], t, 0, t);
      } else if (sc >= 2) bcast(t, n, lane, sc);
      else { int s = vr(n, 1); int r = s; if (lane) { vex(1, 1, 0, 0, 0x73, 1, 3, 1); p -= 4; vex(1, 1, 0, 0, 0x73, 3, 1, s); b1(lane << sc); r = 1; } vex(1, 2, 0, 0, sc ? 0x79 : 0x78, t, 0, r); }
      vecDone(d, t, q); return;
    }
    if ((i & 0xBFE0FC00) == 0x0E003C00) {                                // umov
      int k = m, sc = __builtin_ctz(k | 32), lane = k >> (sc + 1), h = dst(d, RAX); if (sc > 3) goto rest;
      if (VMAP[n] < 0) loadInt(sc, false, 0, h, vm(n, lane << sc)); else { vex(1, 3, sc == 3, 0, sc == 0 ? 0x14 : sc == 1 ? 0x15 : 0x16, VMAP[n], 0, h); b1(lane); }
      if (h == RAX) put(d, RAX);
      return;
    }
    if ((i & 0xFFE0FC00) == 0x4E001C00 || (i & 0xFFE08400) == 0x6E000400) {        // ins
      int k = m, sc = __builtin_ctz(k | 32), lane = k >> (sc + 1), by = 1 << sc; if (sc > 3) goto rest; int s;
      if (U) { int from = (i >> 11 & 15) >> sc; if (VMAP[n] < 0) loadInt(sc, false, 0, RAX, vm(n, from * by)); else { vex(1, 3, sc == 3, 0, sc == 0 ? 0x14 : sc == 1 ? 0x15 : 0x16, VMAP[n], 0, RAX); b1(from); } s = RAX; }
      else s = rd(1, n, RAX);
      if (VMAP[d] < 0) storeInt(sc, s, vm(d, lane * by));
      else { int x = VMAP[d]; if (sc == 0) vex(1, 3, 0, 0, 0x20, x, x, s); else if (sc == 1) vex(1, 1, 0, 0, 0xC4, x, x, s); else vex(1, 3, sc == 3, 0, 0x22, x, x, s); b1(lane); }
      zeroS &= ~(1u << d); zeroD &= ~(1u << d); return;
    }
    if ((i & 0xBFE08400) == 0x2E000000) {                                // ext
      int k = i >> 11 & 15; int a = vr(n, 1), b = vr(m, 2);
      if (q) { vex(1, 3, 0, 0, 0x0F, t, b, a); b1(k); }
      else { vex(1, 1, 0, 0, 0x6C, 1, a, b); vex(1, 1, 0, 0, 0x73, 3, 1, 1); b1(k); vmovaps(t, 1); }
      vecDone(d, t, q); return;
    }
    if ((i & 0xBF208C00) == 0x0E000800) {                                // zip, uzp, trn
      int op = i >> 12 & 7; int a = vr(n, 1), b = vr(m, 2);
      if (op == 3 || op == 7) {                                          // zip1, zip2
        static const u8 lo4[4] = { 0x60, 0x61, 0x62, 0x6C }, hi4[4] = { 0x68, 0x69, 0x6A, 0x6D };
        if (q) vop(1, 1, op == 3 ? lo4[sz] : hi4[sz], t, a, b);
        else { vop(1, 1, lo4[sz], t, a, b); if (op == 7) { vex(1, 1, 0, 0, 0x73, 3, t, t); b1(8); } }
        vecDone(d, t, q); return;
      }
      if (q && sz == 2 && (op == 1 || op == 5)) { vop(0, 1, 0xC6, t, a, b); b1(op == 1 ? 0x88 : 0xDD); vecDone(d, t, true); return; }
      if (q && sz == 3) { vop(1, 1, op == 1 || op == 2 ? 0x6C : 0x6D, t, a, b); vecDone(d, t, true); return; }
      goto rest;
    }
    if ((i & 0xBFE0FC00) == 0x0E000000) {                                // tbl, one table register
      int a = vr(n, 1), b = vr(m, 2); movI(RAX, 0x70707070); vex(1, 1, 0, 0, 0x6E, 3, 0, RAX); vex(1, 1, 0, 0, 0x70, 3, 0, 3); b1(0);
      vop(1, 1, 0xDC, 3, 3, b); vop(1, 2, 0x00, t, a, 3); vecDone(d, t, q); return;                          // index + 0x70 (saturated) > 0x7f gives zero
    }
    if ((i & 0x9F200400) == 0x0E200400) {                                // three the same
      int op = i >> 11 & 31; bool dbl = sz & 1;
      if (op == 3) {                                                     // logical
        int a, b;
        if (U) switch (sz) {
          case 0: vop(1, 1, 0xEF, t, vr(n, 1), vo(m)); vecDone(d, t, q); return;                             // eor
          default: {                                                     // bsl, bit, bif: x ^ ((x ^ y) & mask)
            a = vr(n, 1); b = vr(m, 2); int o = vr(d, 0);
            if (sz == 1) { vop(1, 1, 0xEF, 3, a, b); vop(1, 1, 0xDB, 3, 3, o); vop(1, 1, 0xEF, 3, 3, b); }
            else if (sz == 2) { vop(1, 1, 0xEF, 3, a, o); vop(1, 1, 0xDB, 3, 3, b); vop(1, 1, 0xEF, 3, 3, o); }
            else { vop(1, 1, 0xEF, 3, a, o); vop(1, 1, 0xDF, 3, b, 3); vop(1, 1, 0xEF, 3, 3, o); }
            vecDone(d, 3, q); return;
          }
        }
        if (sz == 0) vop(1, 1, 0xDB, t, vr(n, 1), vo(m));
        else if (sz == 1) vop(1, 1, 0xDF, t, vr(m, 1), vo(n));
        else if (sz == 2) { if (n == m) vmovaps(t, vo(n)); else vop(1, 1, 0xEB, t, vr(n, 1), vo(m)); }
        else { vop(1, 1, 0x76, 3, 3, 3); vop(1, 1, 0xEF, 3, 3, vo(m)); vop(1, 1, 0xEB, t, 3, vo(n)); }
        vecDone(d, t, q); return;
      }
      if (op == 16) { static const u8 ad[4] = { 0xFC, 0xFD, 0xFE, 0xD4 }, su[4] = { 0xF8, 0xF9, 0xFA, 0xFB }; vop(1, 1, U ? su[sz] : ad[sz], t, vr(n, 1), vo(m)); vecDone(d, t, q); return; }
      if (op == 17 && U) { static const u8 k[4] = { 0x74, 0x75, 0x76, 0x29 }; vop(1, sz == 3 ? 2 : 1, k[sz], t, vr(n, 1), vo(m)); vecDone(d, t, q); return; }                    // cmeq
      if (op == 6 && !U) { static const u8 k[4] = { 0x64, 0x65, 0x66, 0x37 }; vop(1, sz == 3 ? 2 : 1, k[sz], t, vr(n, 1), vo(m)); vecDone(d, t, q); return; }                    // cmgt
      if (op == 7 && !U) { static const u8 k[4] = { 0x64, 0x65, 0x66, 0x37 }; int b = vr(m, 2); vop(1, sz == 3 ? 2 : 1, k[sz], 3, b, vo(n)); vop(1, 1, 0x76, 2, 2, 2); vop(1, 1, 0xEF, t, 3, 2); vecDone(d, t, q); return; }   // cmge
      if ((op == 6 || op == 7) && U && sz < 3) {                         // cmhi, cmhs through unsigned min and max
        static const u8 mx[3] = { 0xDE, 0x3E, 0x3F }, eq[3] = { 0x74, 0x75, 0x76 }; int a = vr(n, 1), b = vr(m, 2);
        if (op == 7) { vop(1, sz ? 2 : 1, mx[sz], 3, a, b); vop(1, 1, eq[sz], t, 3, a); }
        else { vop(1, sz ? 2 : 1, mx[sz], 3, a, b); vop(1, 1, eq[sz], 3, 3, b); vop(1, 1, 0x76, 2, 2, 2); vop(1, 1, 0xEF, t, 3, 2); }
        vecDone(d, t, q); return;
      }
      if ((op == 12 || op == 13) && sz < 3) {                            // max, min
        static const u8 k[2][2][3] = { { { 0x3C, 0xEE, 0x3D }, { 0x38, 0xEA, 0x39 } }, { { 0xDE, 0x3E, 0x3F }, { 0xDA, 0x3A, 0x3B } } };
        int one = U ? sz == 0 : sz == 1; vop(1, one ? 1 : 2, k[U][op - 12][sz], t, vr(n, 1), vo(m)); vecDone(d, t, q); return;
      }
      if (op == 19 && !U && (sz == 1 || sz == 2)) { vop(1, sz == 1 ? 1 : 2, sz == 1 ? 0xD5 : 0x40, t, vr(n, 1), vo(m)); vecDone(d, t, q); return; }                              // mul
      if (op == 18 && (sz == 1 || sz == 2)) {                            // mla, mls
        static const u8 ad[4] = { 0, 0xFD, 0xFE, 0 }, su[4] = { 0, 0xF9, 0xFA, 0 };
        vop(1, sz == 1 ? 1 : 2, sz == 1 ? 0xD5 : 0x40, 3, vr(n, 1), vo(m)); vop(1, 1, U ? su[sz] : ad[sz], t, vr(d, 0), 3); vecDone(d, t, q); return;
      }
      if (op >= 24) {                                                    // floating point
        int w = dbl, pp = dbl; bool hiSz = sz >> 1; int a = vr(n, 1);
        if (op == 26) { vop(pp, 1, U && hiSz ? 0x5C : hiSz ? 0x5C : 0x58, 3, a, vo(m)); if (U && !hiSz) goto rest; if (U) { signMask(2, dbl, true); if (dbl) vex(3, 1, 0, 0, 0x12, 2, 0, 2); else { vex(1, 1, 0, 0, 0x70, 2, 0, 2); b1(0); } vop(0, 1, 0x54, 3, 3, 2); } vecDone(d, 3, q); return; }
        if (op == 27 && U) { vop(pp, 1, 0x59, t, a, vo(m)); vecDone(d, t, q); return; }                      // fmul
        if (op == 31 && U && !hiSz) { vop(pp, 1, 0x5E, t, a, vo(m)); vecDone(d, t, q); return; }             // fdiv
        if (op == 25 && !U) { vmovaps(0, vo(d)); vex(1, 2, w, 0, hiSz ? 0xBC : 0xB8, 0, a, vo(m)); vecDone(d, 0, q); return; }                                               // fmla, fmls
        if (op == 28) { int b = vr(m, 2); if (!U) { vop(pp, 1, 0xC2, t, a, b); b1(0); } else { vop(pp, 1, 0xC2, t, b, a); b1(hiSz ? 1 : 2); } vecDone(d, t, q); return; }     // fcmeq, fcmge, fcmgt
      }
      goto rest;
    }
    if ((i & 0x9F3E0C00) == 0x0E200800) {                                // two registers
      int op = i >> 12 & 31; int s;
      if (op == 0 || (op == 0 && U) || op == 1) {                        // rev64, rev32, rev16
        int g = op == 1 ? 1 : U ? 2 : 3; if (sz >= g) goto rest;
        u64 a = 0, b = 0; for (int k = 0; k < 16; k++) { int el = 1 << sz, gr = 1 << g; u64 v = (k / gr) * gr + (gr / el - 1 - (k % gr) / el) * el + k % el; if (k < 8) a |= v << (k * 8); else b |= v << ((k - 8) * 8); }
        movI(RAX, a); vex(1, 1, 1, 0, 0x6E, 2, 0, RAX); movI(RAX, b); vex(1, 3, 1, 0, 0x22, 2, 2, RAX); b1(1);
        vop(1, 2, 0x00, t, vr(n, 1), 2); vecDone(d, t, q); return;
      }
      if (op == 5 && U && sz == 0) { vop(1, 1, 0x76, 3, 3, 3); vop(1, 1, 0xEF, t, 3, vo(n)); vecDone(d, t, q); return; }        // mvn
      if (op == 11 && U) { static const u8 su[4] = { 0xF8, 0xF9, 0xFA, 0xFB }; vop(1, 1, 0xEF, 3, 3, 3); vop(1, 1, su[sz], t, 3, vo(n)); vecDone(d, t, q); return; }                // neg
      if (op == 11 && !U && sz < 3) { vex(1, 2, 0, 0, 0x1C + sz, t, 0, vo(n)); vecDone(d, t, q); return; }                       // abs
      if (op == 8 || op == 9 || op == 10) {                              // compare with zero
        static const u8 gt[4] = { 0x64, 0x65, 0x66, 0x37 }, eq[4] = { 0x74, 0x75, 0x76, 0x29 }; int mp = sz == 3 ? 2 : 1;
        vop(1, 1, 0xEF, 3, 3, 3); s = vr(n, 1);
        if (op == 9 && !U) vop(1, mp, eq[sz], t, s, 3); else if (op == 8 && !U) vop(1, mp, gt[sz], t, s, 3); else if (op == 10) vop(1, mp, gt[sz], t, 3, s);
        else { if (op == 8) vop(1, mp, gt[sz], 3, 3, s); else vop(1, mp, gt[sz], 3, s, 3); vop(1, 1, 0x76, 2, 2, 2); vop(1, 1, 0xEF, t, 3, 2); }     // ge, le
        vecDone(d, t, q); return;
      }
      if (op == 18 && !U && sz < 3) {                                    // xtn, xtn2
        static const u64 k[3] = { 0x0E0C0A0806040200ull, 0x0D0C090805040100ull, 0x0B0A090803020100ull };
        movI(RAX, k[sz]); vex(1, 1, 1, 0, 0x6E, 2, 0, RAX); vop(1, 2, 0x00, 1, vr(n, 1), 2);
        if (!q) { vecDone(d, 1, false); return; }
        vop(1, 1, 0x6C, t, vr(d, 0), 1); vecDone(d, t, true); return;
      }
      if (op == 15 && sz >= 2) { bool db = sz & 1; signMask(2, db, !U); if (db) vex(3, 1, 0, 0, 0x12, 2, 0, 2); else { vex(1, 1, 0, 0, 0x70, 2, 0, 2); b1(0); } vop(0, 1, U ? 0x57 : 0x54, t, 2, vo(n)); vecDone(d, t, q); return; }   // fabs, fneg
      if (op == 29 && !U && sz == 0) { vex(0, 1, 0, 0, 0x5B, t, 0, vo(n)); vecDone(d, t, q); return; }        // scvtf .4s
      if (op == 31 && U && sz >= 2) { vex(sz & 1, 1, 0, 0, 0x51, t, 0, vo(n)); vecDone(d, t, q); return; }   // fsqrt
      goto rest;
    }
    if ((i & 0xBFFFFC00) == 0x0EB1B800 && q) {                           // addv s, v.4s
      vex(1, 1, 0, 0, 0x70, 2, 0, vr(n, 1)); b1(0xEE); vop(1, 1, 0xFE, 1, 2, vo(n)); vex(1, 1, 0, 0, 0x70, 2, 0, 1); b1(0x55); vop(1, 1, 0xFE, t, 1, 2); scalarDone(d, t, false, false); return;
    }
    goto rest;
  }
  if ((i & 0x9FF80400) == 0x0F000400) {                                  // modified immediate
    int cm = i >> 12 & 15; u64 v = (i >> 16 & 7) << 5 | (i >> 5 & 31), r; bool inv = U;
    if (cm < 8) { r = v << (cm >> 1) * 8; r |= r << 32; } else if (cm < 12) { r = v << (cm >> 1 & 1) * 8; r |= r << 16; r |= r << 32; }
    else if (cm < 14) { r = cm & 1 ? v << 16 | 0xFFFF : v << 8 | 0xFF; r |= r << 32; }
    else if (cm == 14) { if (!U) { r = v * 0x0101010101010101ull; } else { r = 0; for (int k = 0; k < 8; k++) if (v >> k & 1) r |= 0xFFull << (k * 8); inv = false; } }
    else { if (i >> 11 & 1) goto rest; r = fpImm((int)v, U); if (!U) r |= r << 32; inv = false; }
    bool logic = cm < 12 && (cm & 1);
    if (!logic) {
      if (inv) r = ~r;
      if (!r) vop(1, 1, 0xEF, t, t, t); else if (r == ~0ull) vop(1, 1, 0x76, t, t, t); else { movI(RAX, r); vex(1, 1, 1, 0, 0x6E, t, 0, RAX); vex(3, 1, 0, 0, 0x12, t, 0, t); }
      vecDone(d, t, q); return;
    }
    movI(RAX, U ? ~r : r); vex(1, 1, 1, 0, 0x6E, 2, 0, RAX); vex(3, 1, 0, 0, 0x12, 2, 0, 2); vop(1, 1, U ? 0xDB : 0xEB, t, 2, vo(d)); vecDone(d, t, q); return;
  }
  if ((i & 0x9F800400) == 0x0F000400) {                                  // shift by immediate
    int hb = i >> 16 & 127, op = i >> 11 & 31, e = 31 - __builtin_clz(hb >> 3), bits = 8 << e; if (hb < 8) goto rest;
    int right = 2 * bits - hb, left = hb - bits;
    static const u8 grp[4] = { 0, 0x71, 0x72, 0x73 };
    if (op == 10 && !U && e) { vex(1, 1, 0, 0, grp[e], 6, t, vr(n, 1)); b1(left); vecDone(d, t, q); return; }                                                                     // shl
    if ((op == 0 || op == 2) && e && !(e == 3 && !U)) {                  // ushr, sshr, usra, ssra
      int s = vr(n, 1), rr = right; int o = U ? 2 : 4; if (!U && rr == bits) rr = bits - 1;
      vex(1, 1, 0, 0, grp[e], o, 2, s); b1(rr);
      if (op == 0) { vecDone(d, 2, q); return; }
      static const u8 ad[4] = { 0xFC, 0xFD, 0xFE, 0xD4 }; vop(1, 1, ad[e], t, 2, vo(d)); vecDone(d, t, q); return;
    }
    if (op == 20 && e < 3) {                                             // sshll, ushll
      int s = vr(n, 1); if (q) { vex(1, 1, 0, 0, 0x73, 3, 1, s); b1(8); s = 1; }
      static const u8 k[3] = { 0x20, 0x23, 0x25 }; vex(1, 2, 0, 0, k[e] + (U ? 0x10 : 0), t, 0, s);
      if (left) { vex(1, 1, 0, 0, grp[e + 1], 6, t, t); b1(left); }
      vecDone(d, t, true); return;
    }
    if (op == 28 && !U && 0) goto rest;
    goto rest;
  }
  if ((i & 0x9F000400) == 0x0F000000 && sz >= 2) {                       // by element: fmul, fmla, fmls
    int op = i >> 12 & 15; bool dbl = sz & 1; int lane = dbl ? i >> 11 & 1 : (i >> 11 & 1) << 1 | (i >> 21 & 1);
    if (!U && op == 9) { bcast(2, m, lane, dbl ? 3 : 2); vop(dbl, 1, 0x59, t, vr(n, 1), 2); vecDone(d, t, q); return; }
    if (!U && (op == 1 || op == 5)) { bcast(2, m, lane, dbl ? 3 : 2); vmovaps(0, vo(d)); vex(1, 2, dbl, 0, op == 1 ? 0xB8 : 0xBC, 0, vr(n, 1), 2); vecDone(d, 0, q); return; }
  }
rest:
  fallback(i);
}

// ---------------------------------------------------------------- branches and system instructions
static void branch(u64 pc, u32 i) {
  if ((i & 0x7C000000) == 0x14000000) {                                  // b, bl
    u64 t = target(pc, i); if (resolver) t = resolver(t);
    if (!(i >> 31)) { jumpTo(t); return; }
    putI(30, pc + 4); b1(0x68); b4((i32)(pc + 4)); b1(0xE8); fixes.push_back({ p, t }); b4(0); pop(RCX);
    hf = NONE; zeroS = zeroD = 0; return;
  }
  if ((i & 0xFF000010) == 0x54000000) {                                  // b.cond
    int c = i & 15, sec; u64 t = target(pc, i);
    int cc = cond(c, sec);
    if (hfDirty && (live(t) || live(pc + 4))) saveFlags();
    if (cc < 0) { jumpTo(t); return; }
    if (sec == 1) { u8* no = jccS(P); jccTo(cc, t); here(no); } else { jccTo(cc, t); if (sec == 2) jccTo(P, t); }
    return;
  }
  if ((i & 0x7E000000) == 0x34000000) {                                  // cbz, cbnz
    int w = i >> 31, r = i & 31; u64 t = target(pc, i); bool nz = i >> 24 & 1;
    if (r == 31) { if (!nz) jumpTo(t); return; }
    if (XMAP[r] >= 0) test(w, XMAP[r], XMAP[r]); else aluI(CMP, w, xm(r), 0);
    jccTo(nz ? NE : E, t); return;
  }
  if ((i & 0x7E000000) == 0x36000000) {                                  // tbz, tbnz
    int bit = (i >> 31) << 5 | (i >> 19 & 31), r = i & 31; u64 t = target(pc, i); bool nz = i >> 24 & 1;
    if (r == 31) { if (!nz) jumpTo(t); return; }
    if (XMAP[r] < 0) { enc(0, 0, 0xF6, 0, ctx(r * 8 - 128 + bit / 8)); b1(1 << (bit & 7)); jccTo(nz ? NE : E, t); }
    else if (bit < 32) { if (bit < 8 && XMAP[r] < 4) { enc(0, 0, 0xF6, 0, XMAP[r]); b1(1 << bit); } else testI(0, XMAP[r], (i32)(1u << bit)); jccTo(nz ? NE : E, t); }
    else { enc(0, 1, 0x0FBA, 4, XMAP[r]); b1(bit); jccTo(nz ? B : AE, t); }
    hf = NONE; return;
  }
  if ((i & 0xFE000000) == 0xD6000000) {
    int op = i >> 21 & 15, n = i >> 5 & 31;
    if (op == 2) { doReturn(n); return; }
    if (op == 0 || op == 1) {
      int s = rd(1, n, RAX); 
      if (op == 0) { mov(0, RCX, at(s, mapDelta)); b1(0xFF); b1(0xE1); return; }
      mov(0, RCX, at(s, mapDelta)); putI(30, pc + 4); b1(0x68); b4((i32)(pc + 4)); b1(0xFF); b1(0xD1); pop(RCX);
      hf = NONE; zeroS = zeroD = 0; return;
    }
    trap(pc, i); return;
  }
  if ((i & 0xFFFFF01F) == 0xD503201F) return;                            // nop, hints, pointer signing
  if ((i & 0xFFFFF000) == 0xD5033000) {                                  // barriers
    int op = i >> 5 & 7;
    if (op == 2) { enc(0, 1, 0xC7, 0, ctx(OFF(exAddr))); b4(-1); return; }
    if (op == 4 || op == 5) { b1(0x0F); b1(0xAE); b1(0xF0); }
    return;
  }
  u32 sys = i & 0xFFFFFFE0; int t = i & 31;
  if (sys == 0xD53BD040) { int h = dst(t, RAX); mov(1, h, ctx(OFF(tpidr))); if (h == RAX) put(t, RAX); return; }
  if (sys == 0xD53B4400 || sys == 0xD53B4420) { mov(0, RAX, ctx(sys == 0xD53B4400 ? OFF(fpcr) : OFF(fpsr))); put(t, RAX); return; }
  if (sys == 0xD51B4400 || sys == 0xD51B4420) { load(1, RAX, t); movTo(0, ctx(sys == 0xD51B4400 ? OFF(fpcr) : OFF(fpsr)), RAX); return; }
  if (sys == 0xD53BE040) { b1(0x0F); b1(0x31); shI(4, 1, RDX, 32); alu(OR, 1, RAX, RDX); put(t, RAX); return; }                                                              // time counter
  if (sys == 0xD53BE000) { putI(t, 1000000000); return; }
  if (sys == 0xD53B00E0) { putI(t, 4); return; }                         // dczid: no fast zeroing
  if (sys == 0xD53B0020) { putI(t, 0x84448004); return; }
  if ((i & 0xFFF00000) == 0xD5300000 && (i >> 16 & 15) == 8) { putI(t, 0); return; }                         // processor features: none
  if ((i & 0xFFF80000) == 0xD5080000) return;                            // cache upkeep
  trap(pc, i);
}

static void one(u64 pc, u32 i) {
  switch (i >> 25 & 15) {
    case 8: case 9: dpImm(pc, i); return;
    case 10: case 11: branch(pc, i); return;
    case 4: case 6: case 12: case 14: loadStore(pc, i); return;
    case 5: case 13: dpReg(pc, i); return;
    case 7: case 15:
      if ((i & 0x7F000000) == 0x1E000000 || (i & 0x7F000000) == 0x1F000000) fp(pc, i); else simd(pc, i);
      return;
    default: trap(pc, i);
  }
}

// ---------------------------------------------------------------- the whole program
static void spillAll(bool store) {
  for (int k = 0; k < 32; k++) if (XMAP[k] >= 0) { if (store) movTo(1, xm(k), XMAP[k]); else mov(1, XMAP[k], xm(k)); }
  for (int k = 0; k < 32; k++) if (VMAP[k] >= 0) vex(0, 1, 0, 0, store ? 0x29 : 0x28, VMAP[k], 0, vm(k));
}
static void hostCall(u64 fn) {     // with an aligned stack; rbx is free, it is in the Ctx
  mov(1, RBX, RSP); aluI(AND, 1, RSP, -16); aluI(SUB, 1, RSP, 32); lea(1, RCX, at(RBP, -128));
  if (fn) movI(RAX, fn);
  b1(0xFF); b1(0xD0); mov(1, RSP, RBX);
}
static void callTrap(Ctx* c, u32 insn) { cpuTrap(c, insn); }
static void callLost(Ctx* c) { cpuTrap(c, 0); }

bool cpuInit(size_t guestSize, size_t codeSize) {
  size_t map = guestSize, all = guestSize + map + codeSize;
  u8* base = nullptr;
  for (u64 a = 0x10000000; a + all < 0x7FF00000; a += 0x1000000)
    if ((base = (u8*)VirtualAlloc((void*)a, all, MEM_RESERVE, PAGE_NOACCESS))) break;
  if (!base) return false;
  guestBase = guestNext = (u64)base; guestLimit = guestEnd = guestBase + guestSize;
  pcMap = (u32*)(base + guestSize); mapDelta = (i32)guestSize;
  code = base + guestSize + map; codeEnd = code + codeSize; stubs = codeEnd - 0x20000; stubsEnd = codeEnd; codeEnd = stubs; p = code; InitializeCriticalSection(&stubLock);
  if (!VirtualAlloc(pcMap, map, MEM_COMMIT, PAGE_READWRITE) || !VirtualAlloc(code, codeSize, MEM_COMMIT, PAGE_READWRITE)) return false;

  stInterp = (u64)p; spillAll(true); mov(0, RDX, RAX); hostCall((u64)cpuInterp); spillAll(false); b1(0xC3);
  stTrap = (u64)p; spillAll(true); mov(0, RDX, RAX); hostCall((u64)callTrap); spillAll(false); b1(0xC3);
  stSlowRet = (u64)p; mov(1, RSP, ctx(OFF(hostSp))); mov(0, RCX, at(RAX, mapDelta)); b1(0xFF); b1(0xE1);
  stLost = (u64)p; spillAll(true); hostCall((u64)callLost); b1(0xCC);
  stHle = (u64)p; spillAll(true); hostCall(0); spillAll(false); doReturn(30);

  // enter(ctx, host address): runs game code until it returns to exitAddr
  hostStart = hostNext = guestAlloc(HOSTS * 4); exitAddr = hostNext; hostNext += 4; hostFns.push_back(nullptr); hostNames.push_back("exit");
  stEnter = (u64)p;
  static const int keep[] = { RBX, RBP, RSI, RDI, R12, R13, R14, R15 };
  for (int r : keep) push(r);
  aluI(SUB, 1, RSP, 168);
  for (int k = 0; k < 10; k++) vex(0, 1, 0, 0, 0x29, 6 + k, 0, at(RSP, k * 16));
  lea(1, RBP, at(RCX, 128)); lea(1, RAX, at(RSP, -16)); movTo(1, ctx(OFF(hostSp)), RAX); mov(1, RAX, RDX);
  movTo(1, ctx(OFF(spare)), RAX); spillAll(false); mov(1, RAX, ctx(OFF(spare)));
  b1(0x68); b4((i32)exitAddr); b1(0xFF); b1(0xD0); aluI(ADD, 1, RSP, 8);
  spillAll(true);
  for (int k = 0; k < 10; k++) vex(0, 1, 0, 0, 0x28, 6 + k, 0, at(RSP, k * 16));
  aluI(ADD, 1, RSP, 168);
  for (int k = 7; k >= 0; k--) pop(keep[k]);
  b1(0xC3);
  for (size_t k = 0; k < map / 4; k++) pcMap[k] = (u32)stLost;
  pcMap[(exitAddr - guestBase) / 4] = (u32)(u64)p;                       // a slow return to the host: behave like the fast one
  b1(0xC3);
  hf = NONE;
  return true;
}

u64 guestAlloc(size_t size) {
  size = (size + 0xFFFF) & ~(size_t)0xFFFF; u64 a = guestNext;
  if (a + size > guestLimit || !VirtualAlloc((void*)a, size, MEM_COMMIT, PAGE_READWRITE)) return 0;
  guestNext += size; return a;
}
u64 cpuHost(HostFn fn, const char* name) {
  u64 a = hostNext; if (a >= hostStart + HOSTS * 4) return 0;
  EnterCriticalSection(&stubLock); a = hostNext; hostNext += 4; hostFns.push_back(fn); hostNames.push_back(name);
  u8* was = p; p = stubs; pcMap[(a - guestBase) / 4] = (u32)(u64)p;      // these may be added while the game runs
  int keep = hf; movI(RAX, (u64)fn); jmpTo(stHle); hf = keep; stubs = p; p = was; LeaveCriticalSection(&stubLock);
  return a;
}
const char* cpuHostName(u64 a) { return a >= hostStart && a < hostNext ? hostNames[(a - hostStart) / 4].c_str() : nullptr; }

void cpuTranslate(const std::vector<Range>& ranges, u64 (*resolve)(u64)) {
  resolver = resolve;
  for (const Range& r : ranges) {
    lo = r.start; hi = r.end; size_t n = (hi - lo) / 4;
    labels.assign(n / 64 + 1, 0);
    for (u64 pc = lo; pc < hi; pc += 4) { u64 t = target(pc, word(pc)); if (t >= lo && t < hi) labels[(t - lo) >> 8] |= 1ull << ((t - lo) >> 2 & 63); }
    hf = NONE; hfDirty = false; zeroS = zeroD = 0; colds.clear();
    u32* map = pcMap + (lo - guestBase) / 4;
    for (u64 pc = lo; pc < hi; pc += 4) {
      u32 i = word(pc);
      bool label = isLabel(pc);
      if (hf != NONE && (label || !keeps(i))) { if (hfDirty && live(pc)) saveFlags(); hf = NONE; }
      if (label) { zeroS = zeroD = 0; hf = NONE; }
      map[(pc - lo) / 4] = (u32)(u64)p;
      one(pc, i);
    }
    if (hfDirty && hf != NONE) saveFlags();
    pcMap[(hi - guestBase) / 4] == (u32)stLost ? (void)jumpTo(hi) : (void)jumpTo(hi);
    for (const Cold& c : colds) {                                        // the slow halves of some instructions
      coldMap.push_back({ (u32)(u64)p, (u32)c.pc });
      i32 rel = (i32)(p - c.from); memcpy(c.from - 4, &rel, 4);
      movI(RAX, c.insn); callTo(stInterp); jmpTo((u64)c.back);
    }
  }
  for (const Fix& f : fixes) {
    u32 h = f.target >= guestBase && f.target < guestEnd ? pcMap[(f.target - guestBase) / 4] : (u32)stLost;
    i32 rel = (i32)(h - (u32)(u64)(f.at + 4)); memcpy(f.at, &rel, 4);
  }
  fixes.clear();
  if (p > codeEnd) { fprintf(stderr, "out of room for translated code\n"); abort(); }
}
void cpuFinish() { DWORD old; VirtualProtect(code, codeEnd - code, PAGE_EXECUTE_READ, &old); VirtualProtect(codeEnd, stubsEnd - codeEnd, PAGE_EXECUTE_READWRITE, &old); FlushInstructionCache(GetCurrentProcess(), code, codeEnd - code); }
size_t cpuCodeSize() { return p - code; }

void cpuCall(Ctx* c, u64 addr) {
  u64 keep = c->hostSp, lr = c->x[30];
  c->x[30] = exitAddr;
  ((void (*)(Ctx*, u64))stEnter)(c, pcMap[(addr - guestBase) / 4]);
  c->hostSp = keep; c->x[30] = lr;
}
u64 guestCall(Ctx* c, u64 addr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
  c->x[0] = a0; c->x[1] = a1; c->x[2] = a2; c->x[3] = a3; c->x[4] = a4; c->x[5] = a5;
  cpuCall(c, addr); return c->x[0];
}
u64 cpuGuestPc(u64 h) {
  if (h < (u64)code || h >= (u64)p) return 0; if (h >= stInterp && h < stLost) return 0;
  for (size_t k = 0; k < coldMap.size(); k++) if (h >= coldMap[k].host && h < coldMap[k].host + 16) return coldMap[k].pc;
  u32 best = 0; u64 pc = 0;                                              // the map is not sorted between ranges; this is for reports only
  for (u64 a = guestBase; a < guestNext; a += 4) { u32 v = pcMap[(a - guestBase) / 4]; if (v <= h && v > best && v != (u32)stLost) { best = v; pc = a; } }
  return pc;
}
void cpuSpill(Ctx* c, void* wc) {
  CONTEXT* w = (CONTEXT*)wc; DWORD64* g = &w->Rax;                       // Rax, Rcx, Rdx, Rbx, Rsp ... R15 in this order
  for (int k = 0; k < 32; k++) if (XMAP[k] >= 0) c->x[k] = g[XMAP[k]];
  for (int k = 0; k < 32; k++) if (VMAP[k] >= 0) memcpy(&c->v[k], &w->Xmm0 + VMAP[k], 16);
}
#ifdef CPU_TEST
typedef void (*Enter)(Ctx*, u64); Enter enterFn; u64 hostOf(u64 a) { enterFn = (Enter)stEnter; return pcMap[(a - guestBase) / 4]; }
#endif
