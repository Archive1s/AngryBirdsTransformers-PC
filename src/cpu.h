// The phone's processor as the translated code sees it, and the translator's interface.
#pragma once
#include <cstdint>
#include <cstddef>
#include <vector>
#include <string>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t i8; typedef int16_t i16; typedef int32_t i32; typedef int64_t i64;

union alignas(16) Vec {
  u8 b[16]; u16 h[8]; u32 s[4]; u64 d[2];
  i8 sb[16]; i16 sh[8]; i32 ss[4]; i64 sd[2];
  float f[4]; double g[2];
};

// One per game thread. Translated code keeps rbp at this + 128.
struct alignas(64) Ctx {
  u64 x[31]; u64 sp;             // 0
  Vec v[32];                     // 256
  u16 flags; u16 pad0;           // 768: low byte V, high byte like x86 AH: N 0x80, Z 0x40, C 0x01
  u32 fpcr, fpsr, pc;            // 772
  u64 tpidr;                     // 784
  u64 exAddr, exVal;             // 792: what the last exclusive load saw
  u64 hostSp;                    // 808: where the host stack starts for this run
  void* thread;                  // 816: the owner's own data
  u64 spare[6];
};

inline u32 nzcv(const Ctx* c) {
  u32 h = c->flags >> 8;
  return (h & 0x80 ? 8 : 0) | (h & 0x40 ? 4 : 0) | (h & 1 ? 2 : 0) | (c->flags & 1);
}
inline void setNzcv(Ctx* c, u32 n) { c->flags = u16((n & 8 ? 0x8000 : 0) | (n & 4 ? 0x4000 : 0) | (n & 2 ? 0x100 : 0) | (n & 1)); }

typedef void (*HostFn)(Ctx*);

// Low memory (below 2 GB) shared by the game's code, the address map and the translated code.
bool cpuInit(size_t guestSize, size_t codeSize);
u64 guestAlloc(size_t size);                    // a piece of the guest area, 64 KB steps
extern u64 guestBase, guestEnd;

// Makes a host function callable from the game. Returns the address the game sees.
u64 cpuHost(HostFn fn, const char* name);
const char* cpuHostName(u64 addr);

struct Range { u64 start, end; };
// Translates the code in these ranges. resolve() may turn a jump target into a better one (PLT entries).
void cpuTranslate(const std::vector<Range>& code, u64 (*resolve)(u64) = nullptr);
void cpuFinish();                               // makes the translated code executable

// Runs a game function to its end. Arguments are in c->x and c->v already.
void cpuCall(Ctx* c, u64 addr);
u64 guestCall(Ctx* c, u64 addr, u64 a0 = 0, u64 a1 = 0, u64 a2 = 0, u64 a3 = 0, u64 a4 = 0, u64 a5 = 0);
extern u64 exitAddr;

u64 cpuGuestPc(u64 hostPc);                     // 0 if this is not translated code
void cpuSpill(Ctx* c, void* winContext);        // copies the registers of a stopped thread back to c
size_t cpuCodeSize();

extern "C" void cpuInterp(Ctx* c, u32 insn);    // simd.cpp: the instructions that are not worth translating
extern void (*cpuTrap)(Ctx* c, u32 insn);       // called for instructions nobody knows
extern u32 cpuTrapCount;
