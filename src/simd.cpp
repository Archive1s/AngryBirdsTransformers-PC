// The rare vector and floating point instructions, done one at a time in plain C++.
#include "cpu.h"
#include <cmath>
#include <cstring>
#include <intrin.h>
#include <immintrin.h>

static inline u64 gu(const Vec& v, int sz, int i) { switch (sz) { case 0: return v.b[i]; case 1: return v.h[i]; case 2: return v.s[i]; default: return v.d[i]; } }
static inline i64 gs(const Vec& v, int sz, int i) { switch (sz) { case 0: return v.sb[i]; case 1: return v.sh[i]; case 2: return v.ss[i]; default: return v.sd[i]; } }
static inline void st(Vec& v, int sz, int i, u64 x) { switch (sz) { case 0: v.b[i] = (u8)x; break; case 1: v.h[i] = (u16)x; break; case 2: v.s[i] = (u32)x; break; default: v.d[i] = x; } }
static inline u64 mask(int bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }
static inline i64 sext(u64 v, int bits) { return bits >= 64 ? (i64)v : (i64)(v << (64 - bits)) >> (64 - bits); }

template<class F> static F& el(Vec& v, int i);
template<> float& el<float>(Vec& v, int i) { return v.f[i]; }
template<> double& el<double>(Vec& v, int i) { return v.g[i]; }
template<class F> struct Bits; template<> struct Bits<float> { typedef u32 T; }; template<> struct Bits<double> { typedef u64 T; };
template<class F> static F ones() { typename Bits<F>::T b = ~(typename Bits<F>::T)0; F f; memcpy(&f, &b, sizeof f); return f; }

template<class F> static F fmaxA(F a, F b) { if (a != a) return a + a; if (b != b) return b + b; if (a == b) return std::signbit(a) ? b : a; return a > b ? a : b; }
template<class F> static F fminA(F a, F b) { if (a != a) return a + a; if (b != b) return b + b; if (a == b) return std::signbit(a) ? a : b; return a < b ? a : b; }
template<class F> static F fmaxN(F a, F b) { if (a != a) return b != b ? a + a : b; if (b != b) return a; return fmaxA(a, b); }
template<class F> static F fminN(F a, F b) { if (a != a) return b != b ? a + a : b; if (b != b) return a; return fminA(a, b); }
static float fma1(float a, float b, float c) { return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }
static double fma1(double a, double b, double c) { return _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(a), _mm_set_sd(b), _mm_set_sd(c))); }

enum { RN, RP, RM, RZ, RA };           // nearest even, up, down, to zero, nearest away
static double rnd(double v, int m) {
  __m128d x = _mm_set_sd(v);
  switch (m) {
    case RN: return _mm_cvtsd_f64(_mm_round_sd(x, x, 8)); case RP: return _mm_cvtsd_f64(_mm_round_sd(x, x, 10));
    case RM: return _mm_cvtsd_f64(_mm_round_sd(x, x, 9)); case RZ: return _mm_cvtsd_f64(_mm_round_sd(x, x, 11));
    default: { double t = _mm_cvtsd_f64(_mm_round_sd(x, x, 11)); if (std::fabs(v - t) >= 0.5) t += std::copysign(1.0, v); return std::copysign(t, v); }
  }
}
static u64 toInt(double v, int mode, bool uns, int bits) {
  if (v != v) return 0;
  v = rnd(v, mode);
  if (uns) { if (v <= 0) return 0; if (v >= std::ldexp(1.0, bits)) return mask(bits); return (u64)v; }
  if (v >= std::ldexp(1.0, bits - 1)) return mask(bits - 1);
  if (v <= -std::ldexp(1.0, bits - 1)) return 1ull << (bits - 1) | (bits == 64 ? 0 : 0);
  return (u64)(i64)v & mask(bits);
}
template<class F> static F fromInt(u64 v, bool uns, int bits, int fb) {
  F r = uns ? (F)(v & mask(bits)) : (F)sext(v, bits);
  return fb ? (F)std::ldexp(r, -fb) : r;
}
static u16 halfOf(float f) { return (u16)_mm_extract_epi16(_mm_cvtps_ph(_mm_set_ss(f), 0), 0); }
static float ofHalf(u16 h) { return _mm_cvtss_f32(_mm_cvtph_ps(_mm_cvtsi32_si128(h))); }

static u64 satS(i64 v, int bits) { i64 hi = (i64)mask(bits - 1), lo = -hi - 1; return (u64)(v > hi ? hi : v < lo ? lo : v); }
static u64 satU(i64 v, int bits) { return v < 0 ? 0 : (u64)v > mask(bits) ? mask(bits) : (u64)v; }

static u64 shiftReg(u64 a, i64 sh, bool uns, bool round, bool sat, int bits) {
  if (uns) {
    a &= mask(bits);
    if (sh >= 0) {
      if (sat) { if (a && (sh >= bits || (a << sh & mask(bits)) >> sh != a)) return mask(bits); }
      return sh >= bits ? 0 : a << sh;
    }
    sh = -sh; if (sh > bits) return 0;
    u64 r = sh >= 64 ? 0 : a >> sh;
    if (round) r += a >> (sh - 1) & 1; else if (sh == bits) r = 0;
    return r;
  }
  i64 s = sext(a, bits);
  if (sh >= 0) {
    if (sat) { if (s && (sh >= bits || sext((u64)s << sh, bits) >> sh != s)) return s < 0 ? 1ull << (bits - 1) : mask(bits - 1); }
    return sh >= bits ? 0 : (u64)s << sh;
  }
  sh = -sh; if (sh > bits) return round ? 0 : (u64)(s >> 63);
  i64 r = sh >= 64 ? s >> 63 : s >> sh;
  if (round) r += s >> (sh - 1) & 1;
  return (u64)r;
}

static bool three(Vec& D, const Vec& N, const Vec& M, int op, int U, int sz, int cnt) {
  int bits = 8 << sz; Vec R; R.d[0] = R.d[1] = 0;
  if (op == 20 || op == 21 || (op == 23 && !U)) {                        // pairwise
    int h = cnt / 2;
    for (int k = 0; k < cnt; k++) {
      const Vec& S = k < h ? N : M; int j = (k % h) * 2; u64 a = gu(S, sz, j), b = gu(S, sz, j + 1), r;
      if (op == 23) r = a + b;
      else if (U) r = op == 20 ? (a > b ? a : b) : (a < b ? a : b);
      else { i64 x = sext(a, bits), y = sext(b, bits); r = op == 20 ? (x > y ? x : y) : (x < y ? x : y); }
      st(R, sz, k, r);
    }
    D = R; return true;
  }
  for (int k = 0; k < cnt; k++) {
    u64 a = gu(N, sz, k), b = gu(M, sz, k), d = gu(D, sz, k), r; i64 x = sext(a, bits), y = sext(b, bits);
    switch (op) {
      case 0: r = U ? (a + b) >> 1 : (u64)((x + y) >> 1); break;
      case 2: r = U ? (a + b + 1) >> 1 : (u64)((x + y + 1) >> 1); break;
      case 4: r = U ? (u64)((i64)(a - b) >> 1) : (u64)((x - y) >> 1); break;
      case 1:
        if (sz == 3) { if (U) { r = a + b; if (r < a) r = ~0ull; } else { i64 s; if (__builtin_add_overflow(x, y, &s)) s = x < 0 ? INT64_MIN : INT64_MAX; r = (u64)s; } }
        else r = U ? satU((i64)(a + b), bits) : satS(x + y, bits);
        break;
      case 5:
        if (sz == 3) { if (U) r = a > b ? a - b : 0; else { i64 s; if (__builtin_sub_overflow(x, y, &s)) s = x < 0 ? INT64_MIN : INT64_MAX; r = (u64)s; } }
        else r = U ? satU((i64)a - (i64)b, bits) : satS(x - y, bits);
        break;
      case 6: r = (U ? a > b : x > y) ? ~0ull : 0; break;
      case 7: r = (U ? a >= b : x >= y) ? ~0ull : 0; break;
      case 8: case 9: case 10: case 11: r = shiftReg(a, (i8)b, U, op & 2, op & 1, bits); break;
      case 12: r = U ? (a > b ? a : b) : (u64)(x > y ? x : y); break;
      case 13: r = U ? (a < b ? a : b) : (u64)(x < y ? x : y); break;
      case 14: case 15: r = U ? (a > b ? a - b : b - a) : (u64)(x > y ? x - y : y - x); if (op == 15) r += d; break;
      case 16: r = U ? a - b : a + b; break;
      case 17: r = (U ? a == b : (a & b) != 0) ? ~0ull : 0; break;
      case 18: r = U ? d - a * b : d + a * b; break;
      case 19: if (U) { r = 0; for (int j = 0; j < 8; j++) if (b >> j & 1) r ^= a << j; } else r = a * b; break;
      case 22: { if (sz != 1 && sz != 2) return false; i64 p = 2 * x * y; if (sz == 2 && x == INT32_MIN && y == INT32_MIN) { r = 0x7FFFFFFF; break; } if (U) p += 1ll << (bits - 1); r = satS(p >> bits, bits); break; }
      default: return false;
    }
    st(R, sz, k, r);
  }
  D = R; return true;
}
template<class F> static bool threeF(Vec& D, Vec N, Vec M, int op, int U, int hi, int cnt) {
  Vec R; R.d[0] = R.d[1] = 0; const F T = ones<F>(); const F Z = 0;
  bool pair = U && (op == 24 || op == 30 || (op == 26 && !hi));
  for (int k = 0; k < cnt; k++) {
    F a = el<F>(N, k), b = el<F>(M, k), r;
    if (pair) { int h = cnt / 2; Vec& S = k < h ? N : M; int j = (k % h) * 2; a = el<F>(S, j); b = el<F>(S, j + 1); }
    switch (op) {
      case 24: r = hi ? fminN(a, b) : fmaxN(a, b); break;
      case 25: r = fma1(hi ? -a : a, b, el<F>(D, k)); break;
      case 26: r = !U ? (hi ? a - b : a + b) : hi ? std::fabs(a - b) : a + b; break;
      case 27: r = a * b; if (!U && r != r && a == a && b == b) r = std::signbit(a) != std::signbit(b) ? (F)-2 : (F)2; break;
      case 28: r = (!U ? a == b : hi ? a > b : a >= b) ? T : Z; break;
      case 29: r = (hi ? std::fabs(a) > std::fabs(b) : std::fabs(a) >= std::fabs(b)) ? T : Z; break;
      case 30: r = hi ? fminA(a, b) : fmaxA(a, b); break;
      case 31:
        if (U) r = a / b;
        else { bool zi = (a == 0 && std::isinf(b)) || (b == 0 && std::isinf(a)); if (!hi) r = zi ? (F)2 : fma1(-a, b, (F)2); else r = zi ? (F)1.5 : fma1(-a, b, (F)3) / 2; }
        break;
      default: return false;
    }
    el<F>(R, k) = r;
  }
  D = R; return true;
}

static bool different(Vec& D, const Vec& N, const Vec& M, int op, int U, int sz, int q, int elem) {   // elem >= 0: second operand is one lane
  int cnt = 8 >> sz, off = q ? cnt : 0, bits = 8 << sz; if (sz == 3 && op != 14) return false;
  Vec R = D;
  if (op == 14) {
    if (sz == 3) return false;                                           // 64x64 belongs to the crypto part
    for (int k = 0; k < 8; k++) { u32 a = N.b[k + off], b = M.b[k + off], r = 0; for (int j = 0; j < 8; j++) if (b >> j & 1) r ^= a << j; R.h[k] = (u16)r; }
    D = R; return true;
  }
  if (op == 4 || op == 6) {                                              // add or subtract, high half
    Vec T; for (int k = 0; k < cnt; k++) { u64 a = gu(N, sz + 1, k), b = gu(M, sz + 1, k), r = op == 4 ? a + b : a - b; if (U) r += 1ull << (bits - 1); st(T, sz, k, r >> bits); }
    if (q) D.d[1] = T.d[0]; else { D.d[0] = T.d[0]; D.d[1] = 0; }
    return true;
  }
  for (int k = 0; k < cnt; k++) {
    int m = elem >= 0 ? elem : k + off;
    u64 a = U ? gu(N, sz, k + off) : (u64)gs(N, sz, k + off), b = U ? gu(M, sz, m) : (u64)gs(M, sz, m), w = gu(N, sz + 1, k), d = gu(D, sz + 1, k), r;
    switch (op) {
      case 0: r = a + b; break; case 1: r = w + b; break; case 2: r = a - b; break; case 3: r = w - b; break;
      case 5: case 7: r = U ? (a > b ? a - b : b - a) : (u64)((i64)a > (i64)b ? a - b : b - a); if (op == 5) r += d; break;
      case 8: r = d + a * b; break; case 10: r = d - a * b; break; case 12: r = a * b; break;
      case 9: case 11: case 13: {
        i64 p = (i64)a * (i64)b; i64 s = sz == 1 ? (i64)satS(2 * p, 32) : p == 0x4000000000000000ll ? INT64_MAX : 2 * p;
        if (op != 13) { i64 e = gs(D, sz + 1, k); if (sz == 1) s = (i64)satS(op == 9 ? e + s : e - s, 32); else { i64 t; if (op == 9 ? __builtin_add_overflow(e, s, &t) : __builtin_sub_overflow(e, s, &t)) t = e < 0 ? INT64_MIN : INT64_MAX; s = t; } }
        r = (u64)s; break;
      }
      default: return false;
    }
    st(R, sz + 1, k, r);
  }
  D = R; return true;
}

template<class F> static bool miscF(Vec& D, Vec N, int op, int U, int hi, int cnt) {
  Vec R; R.d[0] = R.d[1] = 0; const F T = ones<F>(), Z = 0; int bits = sizeof(F) * 8;
  for (int k = 0; k < cnt; k++) {
    F a = el<F>(N, k), r = 0; int mode = -1; bool conv = false;
    switch (op) {
      case 12: if (!hi) return false; r = (U ? a >= 0 : a > 0) ? T : Z; break;
      case 13: if (!hi) return false; r = (U ? a <= 0 : a == 0) ? T : Z; break;
      case 14: if (!hi || U) return false; r = a < 0 ? T : Z; break;
      case 15: if (!hi) return false; r = U ? -a : std::fabs(a); break;
      case 24: mode = hi ? RP : U ? RA : RN; break;
      case 25: mode = hi ? (U ? RN : RZ) : U ? RN : RM; break;
      case 26: conv = true; mode = hi ? RP : RN; break;
      case 27: conv = true; mode = hi ? RZ : RM; break;
      case 28: if (hi) return false; conv = true; mode = RA; break;
      case 29:
        if (hi) {                                                        // estimates: 8 good bits, as ARM's table gives
          if (a != a) { r = a + a; break; }
          if (!U) { if (std::isinf(a)) r = std::copysign((F)0, a); else if (a == 0) r = std::copysign((F)INFINITY, a); else { int e; F m = std::frexp(std::fabs(a), &e); F s = std::floor(m * 512); F q2 = (F)1 / ((s + (F).5) / 512); q2 = std::floor(q2 * 256 + (F).5) / 256; r = std::copysign(std::ldexp(q2, -e), a); } }
          else { if (a < 0) r = (F)NAN; else if (a == 0) r = std::copysign((F)INFINITY, a); else if (std::isinf(a)) r = 0; else { int e; F m = std::frexp(a, &e); if (e & 1) { m /= 2; e++; } F s = m < (F).5 ? std::floor(m * 512) + (F).5 : (std::floor(m * 256) + (F).5) * 2; F q2 = 1 / std::sqrt(s / 512); q2 = std::floor(q2 * 256 + (F).5) / 256; r = std::ldexp(q2, -e / 2); } }
        } else r = fromInt<F>(gu(N, bits == 64 ? 3 : 2, k), U, bits, 0);
        break;
      case 31: if (!hi || !U) return false; r = std::sqrt(a); break;
      default: return false;
    }
    if (conv) { st(R, bits == 64 ? 3 : 2, k, toInt(a, mode, U, bits)); continue; }
    if (mode >= 0) r = a != a ? a + a : (F)std::copysign(rnd(a, mode), (double)a);
    el<F>(R, k) = r;
  }
  D = R; return true;
}
static bool misc(Vec& D, const Vec& N, int op, int U, int sz, int q, bool scalar) {
  int bits = 8 << sz, cnt = scalar ? 1 : (q ? 16 : 8) >> sz; Vec R; R.d[0] = R.d[1] = 0;
  if (op == 18 || op == 20) {                                            // narrow
    if (sz == 3) return false; Vec T; T.d[0] = 0; int n = scalar ? 1 : 8 >> sz;
    for (int k = 0; k < n; k++) { u64 a = gu(N, sz + 1, k); i64 x = gs(N, sz + 1, k); u64 r = op == 18 ? (U ? satU(x, bits) : a) : U ? (a > mask(bits) ? mask(bits) : a) : satS(x, bits); st(T, sz, k, r); }
    if (q && !scalar) D.d[1] = T.d[0]; else { D.d[0] = T.d[0]; D.d[1] = 0; }
    return true;
  }
  if (op == 19 && U) { int n = 8 >> sz; for (int k = 0; k < n; k++) st(R, sz + 1, k, gu(N, sz, k + (q ? n : 0)) << bits); D = R; return true; }
  if (op == 2 || op == 6) {                                              // pairwise long add
    for (int k = 0; k < cnt / 2; k++) { u64 r = U ? gu(N, sz, 2 * k) + gu(N, sz, 2 * k + 1) : (u64)(gs(N, sz, 2 * k) + gs(N, sz, 2 * k + 1)); if (op == 6) r += gu(D, sz + 1, k); st(R, sz + 1, k, r); }
    D = R; return true;
  }
  if (op == 0 || op == 1) { int g = (op ? 2 : U ? 4 : 8) >> sz; if (g < 2) return false; for (int k = 0; k < cnt; k++) st(R, sz, k, gu(N, sz, k / g * g + g - 1 - k % g)); D = R; return true; }
  if (op == 22 || op == 23) {                                            // change of float size
    bool dbl = sz & 1; int o = q ? 1 : 0; if (sz >> 1) return false;
    if (op == 23) { if (dbl) for (int k = 0; k < 2; k++) R.g[k] = N.f[k + 2 * o]; else for (int k = 0; k < 4; k++) R.f[k] = ofHalf(N.h[k + 4 * o]); D = R; return true; }
    Vec T; T.d[0] = 0; if (dbl) { for (int k = 0; k < (scalar ? 1 : 2); k++) T.f[k] = (float)N.g[k]; } else for (int k = 0; k < 4; k++) T.h[k] = halfOf(N.f[k]);
    if (o && !scalar) D.d[1] = T.d[0]; else { D.d[0] = T.d[0]; D.d[1] = 0; }
    return true;
  }
  if (op >= 12 && op != 18) { bool dbl = sz & 1; int n = scalar ? 1 : (q ? 16 : 8) >> (dbl ? 3 : 2); return dbl ? miscF<double>(D, N, op, U, sz >> 1, n) : miscF<float>(D, N, op, U, sz >> 1, n); }
  for (int k = 0; k < cnt; k++) {
    u64 a = gu(N, sz, k), r; i64 x = gs(N, sz, k);
    switch (op) {
      case 3: { i64 d = gs(D, sz, k); if (sz == 3) return false; r = U ? satU((i64)gu(D, sz, k) + x, bits) : satS(d + (i64)a, bits); break; }
      case 4: if (U) r = a ? (u64)(__lzcnt64(a) - (64 - bits)) : bits; else { u64 t = (a ^ (u64)(x >> 1)) & mask(bits - 1); t = (u64)(x ^ (x >> 1)) & mask(bits - 1); r = t ? __lzcnt64(t) - (64 - (bits - 1)) : bits - 1; } break;
      case 5: if (!U) r = __popcnt64(a); else if (sz == 0) r = ~a; else { r = 0; for (int j = 0; j < 8; j++) if (N.b[k] >> j & 1) r |= 0x80 >> j; } break;
      case 7: r = x == sext(1ull << (bits - 1), bits) ? mask(bits - 1) : U ? (u64)-x : (u64)(x < 0 ? -x : x); break;
      case 8: r = (U ? x >= 0 : x > 0) ? ~0ull : 0; break;
      case 9: r = (U ? x <= 0 : x == 0) ? ~0ull : 0; break;
      case 10: r = x < 0 ? ~0ull : 0; break;
      case 11: r = U ? 0 - a : (u64)(x < 0 ? 0 - (u64)x : (u64)x); break;
      default: return false;
    }
    if (op == 5 && U && sz == 1) { continue; }
    st(R, sz, k, r);
  }
  if (op == 5 && U && sz == 1) for (int k = 0; k < (q ? 16 : 8); k++) { u8 r = 0; for (int j = 0; j < 8; j++) if (N.b[k] >> j & 1) r |= 0x80 >> j; R.b[k] = r; }
  D = R; return true;
}
static bool across(Vec& D, Vec N, int op, int U, int sz, int q) {
  int cnt = (q ? 16 : 8) >> sz, bits = 8 << sz; Vec R; R.d[0] = R.d[1] = 0;
  if (op == 12 || op == 15) {
    float a = N.f[0], b = N.f[1], c = N.f[2], d = N.f[3]; bool mn = sz >> 1;
    if (op == 12) R.f[0] = mn ? fminN(fminN(a, b), fminN(c, d)) : fmaxN(fmaxN(a, b), fmaxN(c, d)); else R.f[0] = mn ? fminA(fminA(a, b), fminA(c, d)) : fmaxA(fmaxA(a, b), fmaxA(c, d));
    D = R; return true;
  }
  u64 r = U ? gu(N, sz, 0) : (u64)gs(N, sz, 0);
  for (int k = 1; k < cnt; k++) {
    u64 a = U ? gu(N, sz, k) : (u64)gs(N, sz, k);
    if (op == 3 || op == 27) r += a; else if (op == 10) r = U ? (a > r ? a : r) : ((i64)a > (i64)r ? a : r); else if (op == 26) r = U ? (a < r ? a : r) : ((i64)a < (i64)r ? a : r); else return false;
  }
  st(R, op == 3 ? sz + 1 : sz, 0, r); (void)bits; D = R; return true;
}
static bool shiftImm(Vec& D, const Vec& N, int op, int U, int hb, int q, bool scalar) {
  int e = 31 - (int)__lzcnt((u32)hb >> 3), bits = 8 << e, right = 2 * bits - hb, left = hb - bits, cnt = scalar ? 1 : (q ? 16 : 8) >> e; Vec R; R.d[0] = R.d[1] = 0;
  if (op >= 16 && op <= 19) {                                            // narrow
    if (e == 3) return false; Vec T; T.d[0] = 0; int n = scalar ? 1 : 8 >> e; bool rd = op & 1;
    for (int k = 0; k < n; k++) {
      u64 a = gu(N, e + 1, k); i64 x = gs(N, e + 1, k); bool arith = op < 18 ? U : !U; u64 r;
      if (arith) { i64 v = x >> right; if (rd) v += x >> (right - 1) & 1; r = op < 18 ? satU(v, bits) : satS(v, bits); }
      else { u64 v = a >> right; if (rd) v += a >> (right - 1) & 1; r = op < 18 ? v : v > mask(bits) ? mask(bits) : v; }
      st(T, e, k, r);
    }
    if (q && !scalar) D.d[1] = T.d[0]; else { D.d[0] = T.d[0]; D.d[1] = 0; }
    return true;
  }
  if (op == 20) { if (e == 3) return false; int n = 8 >> e; for (int k = 0; k < n; k++) { int j = k + (q ? n : 0); st(R, e + 1, k, (U ? gu(N, e, j) : (u64)gs(N, e, j)) << left); } D = R; return true; }
  if (op == 28 || op == 31) {                                            // fixed point
    if (e < 2) return false;
    for (int k = 0; k < cnt; k++) {
      if (op == 28) { if (e == 3) R.g[k] = fromInt<double>(N.d[k], U, 64, right); else R.f[k] = fromInt<float>(N.s[k], U, 32, right); }
      else st(R, e, k, toInt(std::ldexp(e == 3 ? N.g[k] : (double)N.f[k], right), RZ, U, bits));
    }
    D = R; return true;
  }
  for (int k = 0; k < cnt; k++) {
    u64 a = gu(N, e, k), d = gu(D, e, k), r; i64 x = gs(N, e, k);
    switch (op) {
      case 0: case 2: r = U ? (right >= 64 ? 0 : a >> right) : (u64)(x >> (right >= 64 ? 63 : right)); if (op == 2) r += d; break;
      case 4: case 6: r = shiftReg(a, -right, U, true, false, bits); if (op == 6) r += d; break;
      case 8: if (!U) return false; r = right >= bits ? d : (d & ~(mask(bits) >> right)) | a >> right; break;
      case 10: r = U ? (d & mask(left)) | a << left : a << left; break;
      case 12: if (!U) return false; r = x < 0 ? 0 : shiftReg(a, left, true, false, true, bits); break;
      case 14: r = shiftReg(a, left, U, false, true, bits); break;
      default: return false;
    }
    st(R, e, k, r);
  }
  D = R; return true;
}

static bool structs(Ctx* c, u32 i) {
  int q = i >> 30 & 1, n = i >> 5 & 31, t = i & 31, m = i >> 16 & 31; bool l = i >> 22 & 1, post = i >> 23 & 1;
  u64 a = n == 31 ? c->sp : c->x[n], start = a;
  if (!(i >> 24 & 1)) {
    static const u8 rpt[16] = { 1, 0, 4, 0, 1, 0, 3, 1, 1, 0, 2 }, sel[16] = { 4, 0, 1, 0, 3, 0, 1, 1, 2, 0, 1 };
    int op = i >> 12 & 15, sz = i >> 10 & 3, R = rpt[op], S = sel[op], cnt = (q ? 16 : 8) >> sz, by = 1 << sz; if (!R) return false;
    if (l) for (int r = 0; r < R * S; r++) c->v[(t + r) & 31].d[1] = 0;
    for (int r = 0; r < R; r++) for (int k = 0; k < cnt; k++) for (int s = 0; s < S; s++) {
      Vec& v = c->v[(t + r + s) & 31]; if (l) memcpy(&v.b[k * by], (void*)a, by); else memcpy((void*)a, &v.b[k * by], by); a += by;
    }
  } else {
    int op = i >> 13 & 7, sb = i >> 12 & 1, sz = i >> 10 & 3, S = ((op & 1) << 1 | (i >> 21 & 1)) + 1, sc = op >> 1, lane = q << 3 | sb << 2 | sz; bool rep = false;
    if (sc == 3) { rep = true; sc = sz; } else if (sc == 1) lane >>= 1; else if (sc == 2) { if (sz & 1) { sc = 3; lane >>= 3; } else lane >>= 2; }
    int by = 1 << sc;
    for (int s = 0; s < S; s++, a += by) {
      Vec& v = c->v[(t + s) & 31];
      if (rep) { int cnt = (q ? 16 : 8) >> sc; Vec w; w.d[1] = 0; for (int k = 0; k < cnt; k++) memcpy(&w.b[k * by], (void*)a, by); v = w; }
      else if (l) memcpy(&v.b[lane * by], (void*)a, by); else memcpy((void*)a, &v.b[lane * by], by);
    }
  }
  if (post) { u64 e = m == 31 ? a : start + c->x[m]; if (n == 31) c->sp = e; else c->x[n] = e; }
  return true;
}

static bool scalarFp(Ctx* c, u32 i) {
  int d = i & 31, n = i >> 5 & 31, m = i >> 16 & 31, type = i >> 22 & 3; bool sf = i >> 31; Vec& N = c->v[n]; Vec R; R.d[0] = R.d[1] = 0;
  if ((i & 0x7F200000) == 0x1E000000 || (i & 0x7F20FC00) == 0x1E200000) { // conversions, with or without a fraction part
    bool fixed = !(i >> 21 & 1); int rm = i >> 19 & 3, op = i >> 16 & 7, fb = fixed ? 64 - (i >> 10 & 63) : 0, bits = sf ? 64 : 32;
    if (type == 2) return false;
    if (op == 2 || op == 3) {
      u64 v = n == 31 ? 0 : c->x[n];
      if (type == 1) R.g[0] = fromInt<double>(v, op & 1, bits, fb); else if (type == 0) R.f[0] = fromInt<float>(v, op & 1, bits, fb); else return false;
      c->v[d] = R; return true;
    }
    if (type == 3) return false;
    double v = type ? N.g[0] : N.f[0]; if (fb) v = std::ldexp(v, fb);
    int mode; if (op == 4 || op == 5) { if (rm) return false; mode = RA; } else if (op < 2) mode = rm; else return false;
    u64 r = toInt(v, mode, op & 1, bits); if (d != 31) c->x[d] = r;
    return true;
  }
  if ((i & 0xFF207C00) == 0x1E204000) {                                  // one source
    int op = i >> 15 & 63; bool dbl = type == 1;
    if (type == 3) { if (op == 4) R.f[0] = ofHalf(N.h[0]); else if (op == 5) R.g[0] = ofHalf(N.h[0]); else return false; c->v[d] = R; return true; }
    if (op == 7) { if (dbl) { __m128d x = _mm_set_sd(N.g[0]); float f = (float)N.g[0]; if ((double)f != N.g[0] && f == f && !std::isinf(f)) { u32 b; memcpy(&b, &f, 4); if (std::fabs((double)f) > std::fabs(N.g[0])) b--; b |= 1; memcpy(&f, &b, 4); } (void)x; R.h[0] = halfOf(f); } else R.h[0] = halfOf(N.f[0]); c->v[d] = R; return true; }
    static const i8 md[8] = { RN, RP, RM, RZ, RA, -1, RN, RN }; if (op < 8 || op > 15 || md[op - 8] < 0) return false;
    double v = dbl ? N.g[0] : N.f[0], r = v != v ? v + v : std::copysign(rnd(v, md[op - 8]), v);
    if (dbl) R.g[0] = r; else R.f[0] = (float)r;
    c->v[d] = R; return true;
  }
  if ((i & 0xFF200C00) == 0x1E200800 && type < 2) {                      // two sources
    int op = i >> 12 & 15; Vec& M = c->v[m];
    auto f = [&](auto a, auto b) -> decltype(a) { switch (op) { case 0: return a * b; case 1: return a / b; case 2: return a + b; case 3: return a - b; case 4: return fmaxA(a, b); case 5: return fminA(a, b); case 6: return fmaxN(a, b); case 7: return fminN(a, b); default: return -(a * b); } };
    if (type) R.g[0] = f(N.g[0], M.g[0]); else R.f[0] = f(N.f[0], M.f[0]);
    c->v[d] = R; return true;
  }
  return false;
}

static bool simd(Ctx* c, u32 i) {
  int q = i >> 30 & 1, U = i >> 29 & 1, sz = i >> 22 & 3, d = i & 31, n = i >> 5 & 31, m = i >> 16 & 31;
  bool scalar = i >> 28 & 1; Vec& D = c->v[d]; const Vec N = c->v[n], M = c->v[m];
  if (scalar && !q) return false;
  if (!(i >> 24 & 1)) {
    if (!scalar && (i & 0x3F208C00) == 0x0E000000) {                     // tbl, tbx
      if (sz) return false;
      int len = (i >> 13 & 3) + 1; bool x = i >> 12 & 1; u8 tab[64]; for (int k = 0; k < len; k++) memcpy(tab + 16 * k, &c->v[(n + k) & 31], 16);
      Vec R; R.d[0] = R.d[1] = 0; for (int k = 0; k < (q ? 16 : 8); k++) { int j = M.b[k]; R.b[k] = j < len * 16 ? tab[j] : x ? D.b[k] : 0; }
      D = R; return true;
    }
    if (!scalar && (i & 0x3F208C00) == 0x0E000800) {                     // uzp, trn, zip
      int op = i >> 12 & 7, cnt = (q ? 16 : 8) >> sz, h = cnt / 2; bool hi = op >> 2; Vec R; R.d[0] = R.d[1] = 0;
      for (int k = 0; k < cnt; k++) {
        const Vec* S; int j;
        switch (op & 3) { case 1: S = k < h ? &N : &M; j = 2 * (k % h) + hi; break; case 2: S = k & 1 ? &M : &N; j = (k & ~1) + hi; break; case 3: S = k & 1 ? &M : &N; j = k / 2 + (hi ? h : 0); break; default: return false; }
        st(R, sz, k, gu(*S, sz, j));
      }
      D = R; return true;
    }
    if (!scalar && (i & 0x3F208400) == 0x2E000000) { u8 b[32]; int by = q ? 16 : 8; memcpy(b, &N, by); memcpy(b + by, &M, by); Vec R; R.d[0] = R.d[1] = 0; memcpy(&R, b + (i >> 11 & 15), by); D = R; return true; }   // ext
    if ((i & 0x0FE08400) == 0x0E000400) {                                // copies
      int e = (int)_tzcnt_u32(m | 32), lane = m >> (e + 1), op = i >> 11 & 15; if (e > 3) return false; Vec R; R.d[0] = R.d[1] = 0; int cnt = scalar ? 1 : (q ? 16 : 8) >> e;
      if (U) { st(D, e, lane, gu(N, e, op >> e)); return true; }
      u64 g = n == 31 ? 0 : c->x[n];
      switch (op) {
        case 0: for (int k = 0; k < cnt; k++) st(R, e, k, gu(N, e, lane)); D = R; return true;
        case 1: for (int k = 0; k < cnt; k++) st(R, e, k, g); D = R; return true;
        case 3: st(D, e, lane, g); return true;
        case 5: if (d != 31) c->x[d] = q ? (u64)gs(N, e, lane) : (u32)gs(N, e, lane); return true;
        case 7: if (d != 31) c->x[d] = gu(N, e, lane); return true;
      }
      return false;
    }
    if (!(i >> 21 & 1)) return false;
    if (i >> 10 & 1) {                                                   // three the same
      int op = i >> 11 & 31;
      if (op == 3) {
        if (scalar) return false; Vec R; for (int k = 0; k < 2; k++) { u64 a = N.d[k], b = M.d[k], o = D.d[k]; static u64 r; r = 0; switch (U << 2 | sz) { case 0: r = a & b; break; case 1: r = a & ~b; break; case 2: r = a | b; break; case 3: r = a | ~b; break; case 4: r = a ^ b; break; case 5: r = b ^ ((b ^ a) & o); break; case 6: r = o ^ ((o ^ a) & b); break; default: r = o ^ ((o ^ a) & ~b); } R.d[k] = r; }
        if (!q) R.d[1] = 0; D = R; return true;
      }
      if (op >= 24) { bool dbl = sz & 1; int cnt = scalar ? 1 : (q ? 16 : 8) >> (dbl ? 3 : 2); return dbl ? threeF<double>(D, N, M, op, U, sz >> 1, cnt) : threeF<float>(D, N, M, op, U, sz >> 1, cnt); }
      return three(D, N, M, op, U, sz, scalar ? 1 : (q ? 16 : 8) >> sz);
    }
    if (!(i >> 11 & 1)) {                                                // three different
      if (scalar) { int op = i >> 12 & 15; if (op != 9 && op != 11 && op != 13) return false; Vec T = D; if (!different(T, N, M, op, U, sz, 0, 0)) return false; Vec R; R.d[0] = R.d[1] = 0; st(R, sz + 1, 0, gu(T, sz + 1, 0)); D = R; return true; }
      return different(D, N, M, i >> 12 & 15, U, sz, q, -1);
    }
    int op = i >> 12 & 31;
    if ((i >> 17 & 15) == 0) return misc(D, N, op, U, sz, q, scalar);
    if ((i >> 17 & 15) == 8) {
      if (!scalar) return across(D, N, op, U, sz, q);
      Vec R; R.d[0] = R.d[1] = 0;                                        // pairs to one value
      if (!U) { if (op != 27) return false; R.d[0] = N.d[0] + N.d[1]; D = R; return true; }
      bool dbl = sz & 1, hi = sz >> 1;
      auto f = [&](auto a, auto b) -> decltype(a) { return op == 13 ? a + b : op == 12 ? (hi ? fminN(a, b) : fmaxN(a, b)) : (hi ? fminA(a, b) : fmaxA(a, b)); };
      if (op != 12 && op != 13 && op != 15) return false;
      if (dbl) R.g[0] = f(N.g[0], N.g[1]); else R.f[0] = f(N.f[0], N.f[1]);
      D = R; return true;
    }
    return false;
  }
  if (i >> 10 & 1) { int hb = i >> 16 & 127; if (i >> 23 & 1 || hb < 8) return false; return shiftImm(D, N, i >> 11 & 31, U, hb, q, scalar); }
  int op = i >> 12 & 15, L = i >> 21 & 1, H = i >> 11 & 1;               // by element
  if (op == 1 || op == 5 || op == 9) {
    if (sz < 2) return false; bool dbl = sz & 1; int lane = dbl ? H : H << 1 | L, cnt = scalar ? 1 : (q ? 16 : 8) >> (dbl ? 3 : 2); Vec E;
    for (int k = 0; k < 4; k++) if (dbl) E.d[k & 1] = M.d[lane]; else E.s[k] = M.s[lane];
    int o = op == 9 ? 27 : 25, u = op == 9 ? !U : 0, hi = op == 5;
    return dbl ? threeF<double>(D, N, E, o, u, hi, cnt) : threeF<float>(D, N, E, o, u, hi, cnt);
  }
  int lane, reg; if (sz == 1) { lane = H << 2 | L << 1 | (m >> 4); reg = m & 15; } else if (sz == 2) { lane = H << 1 | L; reg = m; } else return false;
  const Vec W = c->v[reg]; Vec E; for (int k = 0; k < 16 >> sz; k++) st(E, sz, k, gu(W, sz, lane));
  int cnt = scalar ? 1 : (q ? 16 : 8) >> sz;
  switch (op) {
    case 0: return U && three(D, N, E, 18, 0, sz, cnt);
    case 4: return U && three(D, N, E, 18, 1, sz, cnt);
    case 8: return !U && three(D, N, E, 19, 0, sz, cnt);
    case 12: return three(D, N, E, 22, 0, sz, cnt);
    case 13: return three(D, N, E, 22, 1, sz, cnt);
    case 2: case 6: case 10: case 3: case 7: case 11: {
      static const u8 k[12] = { 0, 0, 8, 9, 0, 0, 10, 11, 0, 0, 12, 13 }; Vec T = D;
      if (!different(T, N, E, k[op], U, sz, scalar ? 0 : q, 0)) return false;
      if (scalar) { Vec R; R.d[0] = R.d[1] = 0; st(R, sz + 1, 0, gu(T, sz + 1, 0)); D = R; } else D = T;
      return true;
    }
  }
  return false;
}

extern "C" void cpuInterp(Ctx* c, u32 i) {
  bool ok;
  if ((i & 0xBE000000) == 0x0C000000) ok = structs(c, i);
  else if ((i & 0x7F000000) == 0x1E000000) ok = scalarFp(c, i);
  else ok = simd(c, i);
  if (!ok) cpuTrap(c, i);
}
