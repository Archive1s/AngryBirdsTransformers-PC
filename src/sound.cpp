// OpenSL ES, Android's sound interface: players that ask for the next piece of sound, mixed here for Windows.
#include "guest.h"
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mutex>
#include <deque>
#include <cmath>
#include <algorithm>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <shlwapi.h>
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "delayimp.lib")

struct Piece { const i16* p; u32 frames; u32 bytes; };
struct Song { std::vector<u8> file; i16* pcm = nullptr; volatile size_t frames = 0; volatile bool ended = false, stop = false; volatile int channels = 2, hz = 44100; HANDLE thread = nullptr; };
struct Player { Song* song = nullptr; bool loop = false; u32 playMask = 0; u64 object, play, queue, volume, rate, seek; int state = 1; int channels = 1, hz = 44100, bits = 16; std::deque<Piece> q; double at = 0; float level = 1, pan = 0; int mb = 0; float speed = 1; bool mute = false; u64 cb = 0, cbData = 0, playCb = 0, playData = 0; u32 done = 0; float l = 0, r = 0; bool gone = false; };
static std::mutex lock; static std::vector<Player*> players; static volatile bool paused, stopping; static HANDLE thread; float masterVolume = 1;

bool soundSilent; std::wstring soundFile; static FILE* record; static u32 recorded;
// ---------------------------------------------------------------- music files: Windows knows how to read MP3
int fdRead(int fd, void* p, size_t n, i64 at);
static const size_t SONG_MAX = 256 << 20;
static DWORD WINAPI decode(void* a) {
  Song* s = (Song*)a; CoInitializeEx(nullptr, COINIT_MULTITHREADED); IStream* is = nullptr; IMFByteStream* bs = nullptr; IMFAttributes* at = nullptr; IMFSourceReader* r = nullptr; IMFMediaType *want = nullptr, *got = nullptr; size_t bytes = 0, committed = 0; double t0 = now();
  static bool have = LoadLibraryW(L"mfplat.dll") && LoadLibraryW(L"mfreadwrite.dll"); HRESULT h = have ? MFStartup(MF_VERSION, MFSTARTUP_LITE) : E_FAIL; const DWORD st = (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM;
  if (SUCCEEDED(h)) { is = SHCreateMemStream(s->file.data(), (UINT)s->file.size()); h = is ? MFCreateMFByteStreamOnStream(is, &bs) : E_FAIL; } if (SUCCEEDED(h) && SUCCEEDED(bs->QueryInterface(IID_PPV_ARGS(&at)))) at->SetString(MF_BYTESTREAM_CONTENT_TYPE, s->file.size() > 8 && !memcmp(&s->file[4], "ftyp", 4) ? L"audio/mp4" : L"audio/mpeg");
  if (SUCCEEDED(h)) h = MFCreateSourceReaderFromByteStream(bs, nullptr, &r); if (SUCCEEDED(h)) h = MFCreateMediaType(&want); if (SUCCEEDED(h)) { want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio); want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM); want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); h = r->SetCurrentMediaType(st, nullptr, want); }
  if (SUCCEEDED(h)) h = r->GetCurrentMediaType(st, &got); if (SUCCEEDED(h)) { UINT32 c = 2, z = 44100; got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &c); got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &z); s->channels = c; s->hz = z; }
  while (SUCCEEDED(h) && !s->stop) {
    IMFSample* m = nullptr; IMFMediaBuffer* b = nullptr; DWORD fl = 0; h = r->ReadSample(st, 0, nullptr, &fl, nullptr, &m); if (FAILED(h) || fl & MF_SOURCE_READERF_ENDOFSTREAM) { if (m) m->Release(); break; } if (!m) continue;
    if (SUCCEEDED(m->ConvertToContiguousBuffer(&b))) { BYTE* d; DWORD n; if (SUCCEEDED(b->Lock(&d, nullptr, &n))) { if (bytes + n <= SONG_MAX) { while (committed < bytes + n) { VirtualAlloc((u8*)s->pcm + committed, 4 << 20, MEM_COMMIT, PAGE_READWRITE); committed += 4 << 20; } memcpy((u8*)s->pcm + bytes, d, n); bytes += n; s->frames = bytes / (2 * s->channels); } b->Unlock(); } b->Release(); } m->Release();
  }
  if (FAILED(h)) say("a music file could not be read: %08lx", h); else if (logCalls) say("music: %zu frames, %d Hz, %d channels, read in %.2f s", s->frames, s->hz, s->channels, now() - t0); s->ended = true;
  if (got) got->Release(); if (want) want->Release(); if (r) r->Release(); if (at) at->Release(); if (bs) bs->Release(); if (is) is->Release(); CoUninitialize(); return 0;
}
static void endSong(Song* s) { if (!s) return; s->stop = true; WaitForSingleObject(s->thread, INFINITE); CloseHandle(s->thread); VirtualFree(s->pcm, 0, MEM_RELEASE); delete s; }
static void mixSong(Player* p, float* out, int frames, int hz) {
  Song* s = p->song; int ch = s->channels; float vol = p->mute ? 0 : p->level * masterVolume; double step = (double)s->hz / hz;
  for (int k = 0; k < frames; k++) {
    size_t i = (size_t)p->at, n = s->frames; if (i + 1 >= n) { if (!s->ended) return; if (!p->loop || !n) { p->state = 2; return; } p->at = 0; i = 0; if (n < 2) return; }
    float f = float(p->at - i); const i16 *a = s->pcm + i * ch, *b = a + ch; p->l += (vol - p->l) * .003f; float g = p->l / 32768; out[k * 2] += (a[0] + (b[0] - a[0]) * f) * g; out[k * 2 + 1] += (a[ch > 1] + (b[ch > 1] - a[ch > 1]) * f) * g; p->at += step;
  }
}
// ---------------------------------------------------------------- mixing
static void mix(float* out, int frames, int hz, std::vector<Player*>& asked) {
  memset(out, 0, frames * 8); std::lock_guard<std::mutex> l(lock);
  for (Player* p : players) {
    if (p->song) { if (p->state == 3) mixSong(p, out, frames, hz); continue; }
    if (p->state != 3 || p->q.empty()) continue; double step = p->hz * (double)p->speed / hz; float vol = p->mute ? 0 : p->level * masterVolume; float gl = vol * std::min(1.f, 1 - p->pan), gr = vol * std::min(1.f, 1 + p->pan); int ch = p->channels;
    for (int k = 0; k < frames; k++) {
      while (!p->q.empty() && p->at >= p->q.front().frames) { p->at -= p->q.front().frames; p->q.pop_front(); p->done++; asked.push_back(p); }
      if (p->q.empty()) { p->at = 0; break; }
      const Piece& a = p->q.front(); u32 i = (u32)p->at, j = i + 1; float f = float(p->at - i); const i16* s = a.p + i * ch; const i16* t = j < a.frames ? a.p + j * ch : p->q.size() > 1 && p->q[1].frames ? p->q[1].p : s;
      float x = s[0] + (t[0] - s[0]) * f, y = ch > 1 ? s[1] + (t[1] - s[1]) * f : x; out[k * 2] += x * gl / 32768; out[k * 2 + 1] += y * gr / 32768; p->at += step;
    }
  }
}
static DWORD WINAPI run(void*) {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED); std::vector<Player*> asked;
  auto answer = [&] { for (Player* p : asked) if (!p->gone && p->cb) call(p->cb, p->queue, p->cbData); asked.clear(); };
  while (!stopping) {
    IMMDeviceEnumerator* e = nullptr; IMMDevice* d = nullptr; IAudioClient* c = nullptr; IAudioRenderClient* r = nullptr; WAVEFORMATEX* f = nullptr; HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr); UINT32 size = 0; bool ok = false;
    WAVEFORMATEX w = { WAVE_FORMAT_IEEE_FLOAT, 2, 48000, 48000 * 8, 8, 32, 0 };
    if (!soundSilent && SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&e)) && SUCCEEDED(e->GetDefaultAudioEndpoint(eRender, eConsole, &d)) && SUCCEEDED(d->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&c))
      && SUCCEEDED(c->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 400000, 0, &w, nullptr)) && SUCCEEDED(c->SetEventHandle(ev)) && SUCCEEDED(c->GetBufferSize(&size)) && SUCCEEDED(c->GetService(__uuidof(IAudioRenderClient), (void**)&r)) && SUCCEEDED(c->Start())) ok = true;
    if (!soundSilent) say(ok ? "sound started, %u frames ahead" : "no sound device", size); std::vector<float> silent(960);
    double next = now();
    while (!stopping) {
      if (!ok) { next += .01; double s = next - now(); if (s > 0) Sleep((DWORD)(s * 1000)); mix(silent.data(), 480, 48000, asked); answer(); if (!soundFile.empty()) { if (!record) { record = _wfopen(soundFile.c_str(), L"wb"); u8 h[44] = {}; fwrite(h, 44, 1, record); } i16 t[960]; for (int k = 0; k < 960; k++) t[k] = (i16)(std::max(-1.f, std::min(1.f, silent[k])) * 32767); fwrite(t, 1920, 1, record); recorded += 1920; } if (next > 1e9) break; continue; }
      if (WaitForSingleObject(ev, 1000) != WAIT_OBJECT_0) break; UINT32 pad = 0; if (FAILED(c->GetCurrentPadding(&pad))) break; UINT32 n = size - pad; if (!n) continue; BYTE* b; if (FAILED(r->GetBuffer(n, &b))) break;
      if (paused) memset(b, 0, n * 8); else for (UINT32 k = 0; k < n; k += 480) { mix((float*)b + k * 2, (int)std::min<UINT32>(480, n - k), 48000, asked); if (!asked.empty()) answer(); }
      for (UINT32 k = 0; k < n * 2; k++) { float& v = ((float*)b)[k]; v = std::max(-1.f, std::min(1.f, v)); } r->ReleaseBuffer(n, 0);
    }
    if (c) c->Stop(); if (r) r->Release(); if (c) c->Release(); if (d) d->Release(); if (e) e->Release(); CloseHandle(ev);
  }
  return 0;
}
void soundPause(bool p) { paused = p; } void soundStop() { stopping = true; if (thread) WaitForSingleObject(thread, 500); if (record) { u32 h[11] = { 0x46464952, 36 + recorded, 0x45564157, 0x20746D66, 16, 2 << 16 | 1, 48000, 192000, 16 << 16 | 4, 0x61746164, recorded }; fseek(record, 0, SEEK_SET); fwrite(h, 44, 1, record); fclose(record); record = nullptr; } }

// ---------------------------------------------------------------- the interfaces: a pointer to a pointer to functions
struct Itf { u64 table; Player* p; }; static u64 tObject[10], tEngine[15], tCaps[7], tPlay[12], tQueue[4], tVolume[9], tRate[6], tSeek[3], tMix[5]; static u64 ids[7][2];
static const char* idNames[7] = { "ENGINE", "ENGINECAPABILITIES", "PLAY", "ANDROIDSIMPLEBUFFERQUEUE", "VOLUME", "PLAYBACKRATE", "SEEK" }; static u64 idPtr[7];
u64 slIid(const char* n) { for (int k = 0; k < 7; k++) if (!strcmp(n, idNames[k])) { idPtr[k] = (u64)ids[k]; return (u64)&idPtr[k]; } return 0; }
static u64 itf(u64* t, Player* p) { return (u64)new Itf{ (u64)t, p }; }
#define SL_FN(n) cpuHost(Wrap<&n>::call, #n)
static u32 slOk() { return 0; } static u32 slNo() { return 12; }
static Itf engineObject = { (u64)tObject, nullptr }, engine = { (u64)tEngine, nullptr }, caps = { (u64)tCaps, nullptr }, mixObject = { (u64)tObject, nullptr }, mixItf = { (u64)tMix, nullptr };
static u32 objGetState(u64, u32* s) { *s = 2; return 0; }
static u32 objGet(Itf* o, u64* iid, u64* out) {
  int k = -1; for (int j = 0; j < 7; j++) if ((u64)iid == (u64)ids[j]) k = j; Player* p = o->p; *out = 0;
  if (o == &engineObject) *out = k == 1 ? (u64)&caps : (u64)&engine; else if (p) switch (k) { case 2: *out = p->play; break; case 3: *out = p->queue; break; case 4: *out = p->volume; break; case 5: *out = p->rate; break; case 6: *out = p->seek; break; } else *out = (u64)&mixItf;
  return *out ? 0 : 12;
}
static void objDestroy(Itf* o) { Player* p = o->p; if (!p) return; Song* old = nullptr; { std::lock_guard<std::mutex> l(lock); old = p->song; p->song = nullptr; } endSong(old); std::lock_guard<std::mutex> l(lock); p->gone = true; p->q.clear(); p->state = 1; auto f = std::find(players.begin(), players.end(), p); if (f != players.end()) players.erase(f); }
struct Source { u32* loc; u32* fmt; };
static u32 engPlayer(u64, u64* out, Source* s, u64, u32, u64, u64) {
  Player* p = new Player; if (s->fmt[0] == 2) { p->channels = s->fmt[1]; p->hz = s->fmt[2] / 1000; p->bits = s->fmt[3]; } if (s->loc[0] == 0x800007BC) {              // a file: SLDataLocator_AndroidFD
    int fd = (int)s->loc[1]; i64 off = *(i64*)&s->loc[2], len = *(i64*)&s->loc[4]; Song* g = new Song; g->file.resize(len > 0 && len < 64 << 20 ? (size_t)len : 32 << 20); int n = fdRead(fd, g->file.data(), g->file.size(), off < 0 ? 0 : off); g->file.resize(n > 0 ? n : 0); g->pcm = (i16*)VirtualAlloc(nullptr, SONG_MAX, MEM_RESERVE, PAGE_READWRITE); g->thread = CreateThread(nullptr, 1 << 20, decode, g, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr); p->song = g; if (logCalls) say("music file: %d bytes at %lld", n, off);
  }
  else if (s->loc[0] != 0x800007BD || p->bits != 16) say("sound source %x format %u bits %d", s->loc[0], s->fmt[0], p->bits);
  p->object = itf(tObject, p); p->play = itf(tPlay, p); p->queue = itf(tQueue, p); p->volume = itf(tVolume, p); p->rate = itf(tRate, p); p->seek = itf(tSeek, p); *out = p->object;
  std::lock_guard<std::mutex> l(lock); players.push_back(p); if (!thread) thread = CreateThread(nullptr, 1 << 20, run, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr), SetThreadPriority(thread, THREAD_PRIORITY_TIME_CRITICAL); return 0;
}
static u32 engMix(u64, u64* out, u32, u64, u64) { *out = (u64)&mixObject; return 0; }
static u32 capVoices(u64, u16, i16* n, u32* abs, i16* fr) { *n = 64; if (abs) *abs = 1; if (fr) *fr = 64; return 0; } static u32 capVersion(u64, i16* a, i16* b, i16* c) { *a = 1; *b = 0; *c = 1; return 0; } static u32 capProfiles(u64, u16* p) { *p = 7; return 0; } static u32 capSafe(u64, u32* s) { *s = 1; return 0; }
static u32 playSet(Itf* i, u32 s) { std::lock_guard<std::mutex> l(lock); i->p->state = s; return 0; } static u32 playGet(Itf* i, u32* s) { *s = i->p->state; return 0; } static u32 playZero(Itf*, u32* v) { *v = 0; return 0; } static u32 playCall(Itf* i, u64 cb, u64 d) { i->p->playCb = cb; i->p->playData = d; return 0; }
static u32 bqEnqueue(Itf* i, const i16* b, u32 n) { std::lock_guard<std::mutex> l(lock); if (i->p->gone) return 1; i->p->q.push_back({ b, n / (2 * i->p->channels), n }); return 0; } static u32 bqClear(Itf* i) { std::lock_guard<std::mutex> l(lock); i->p->q.clear(); i->p->at = 0; return 0; }
static u32 bqState(Itf* i, u32* s) { std::lock_guard<std::mutex> l(lock); s[0] = (u32)i->p->q.size(); s[1] = i->p->done; return 0; } static u32 bqCall(Itf* i, u64 cb, u64 d) { i->p->cb = cb; i->p->cbData = d; return 0; }
static u32 volSet(Itf* i, i16 mb) { i->p->mb = mb; i->p->level = mb <= -9600 ? 0 : powf(10, mb / 2000.f); return 0; } static u32 volGet(Itf* i, i16* mb) { *mb = (i16)i->p->mb; return 0; } static u32 volMax(Itf*, i16* mb) { *mb = 0; return 0; } static u32 volMute(Itf* i, u32 m) { i->p->mute = m; return 0; } static u32 volPan(Itf* i, i16 p) { i->p->pan = p / 1000.f; return 0; }
static u32 seekLoop(Itf* i, u32 on, u32, u32) { i->p->loop = on; return 0; } static u32 seekTo(Itf* i, u32 ms, u32) { std::lock_guard<std::mutex> l(lock); if (i->p->song) i->p->at = ms / 1000. * i->p->song->hz; return 0; } static u32 playAt(Itf* i, u32* ms) { *ms = i->p->song ? (u32)(i->p->at * 1000 / i->p->song->hz) : 0; return 0; } static u32 playLength(Itf* i, u32* ms) { Song* s = i->p->song; *ms = s && s->ended ? (u32)(s->frames * 1000 / s->hz) : ~0u; return 0; }
static u32 rateSet(Itf* i, i16 r) { if (i->p->song) return 0; i->p->speed = r / 1000.f; return 0; } static u32 rateGet(Itf* i, i16* r) { *r = (i16)(i->p->speed * 1000); return 0; } static u32 rateRange(Itf*, u8 n, i16* a, i16* b, i16* st, u32* c) { if (n) return 2; *a = 100; *b = 4000; *st = 0; if (c) *c = 0; return 0; }
static u32 create(u64* out, u32, u64, u32, u64, u64) {
  if (!tObject[0]) {
    u64 ok = SL_FN(slOk), no = SL_FN(slNo); for (u64& t : tObject) t = ok; for (u64& t : tEngine) t = no; for (u64& t : tCaps) t = no; for (u64& t : tPlay) t = ok; for (u64& t : tVolume) t = ok; for (u64& t : tRate) t = ok; for (u64& t : tSeek) t = ok; for (u64& t : tMix) t = no;
    tObject[2] = SL_FN(objGetState); tObject[3] = SL_FN(objGet); tObject[6] = SL_FN(objDestroy); tEngine[2] = SL_FN(engPlayer); tEngine[7] = SL_FN(engMix); tCaps[0] = SL_FN(capProfiles); tCaps[1] = SL_FN(capVoices); tCaps[3] = SL_FN(capVersion); tCaps[6] = SL_FN(capSafe);
    tPlay[0] = SL_FN(playSet); tPlay[1] = SL_FN(playGet); tPlay[2] = SL_FN(playLength); tPlay[3] = SL_FN(playAt); tSeek[0] = SL_FN(seekTo); tSeek[1] = SL_FN(seekLoop); tPlay[4] = SL_FN(playCall); tQueue[0] = SL_FN(bqEnqueue); tQueue[1] = SL_FN(bqClear); tQueue[2] = SL_FN(bqState); tQueue[3] = SL_FN(bqCall);
    tVolume[0] = SL_FN(volSet); tVolume[1] = SL_FN(volGet); tVolume[2] = SL_FN(volMax); tVolume[3] = SL_FN(volMute); tVolume[7] = SL_FN(volPan); tRate[0] = SL_FN(rateSet); tRate[1] = SL_FN(rateGet); tRate[5] = SL_FN(rateRange);
  }
  *out = (u64)&engineObject; return 0;
}
static const Export table[] = { FNAS("slCreateEngine", create) }; static Exporter add(table, 1);
