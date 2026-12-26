// The game talks to Android's Java side for small things: screen size, language, dialogs. This answers instead.
#include "guest.h"
#include <shellapi.h>
#include <objbase.h>
#include <map>
#include <mutex>
#include <functional>
#include <algorithm>
#include <unordered_map>
#include <set>

struct Obj { std::string cls, text; int refs = 1; std::vector<u8> data; std::vector<Obj*> items; int step = 0; std::map<std::string, u64> f; std::vector<u16> wide; };
struct Method { std::string cls, name, sig; bool stat; std::vector<char> args; char ret; };
static std::mutex lock; static std::unordered_map<std::string, Obj*> classes; static std::vector<Method*> methods; static thread_local std::vector<Obj*> locals;

static Obj* keep(Obj* o) { if (o) locals.push_back(o); return o; }
static Obj* object(const std::string& cls) { Obj* o = new Obj; o->cls = cls; return keep(o); }
static Obj* text(const std::string& s) { Obj* o = object("java/lang/String"); o->text = s; return o; }
static Obj* classOf(const std::string& n) { std::lock_guard<std::mutex> l(lock); Obj*& c = classes[n]; if (!c) { c = new Obj; c->cls = "java/lang/Class"; c->text = n; c->refs = 1 << 30; } return c; }
static Obj* lasting(const char* cls) { static std::unordered_map<std::string, Obj*> m; std::lock_guard<std::mutex> l(lock); Obj*& o = m[cls]; if (!o) { o = new Obj; o->cls = cls; o->refs = 1 << 30; } return o; }
static void drop(Obj* o) { if (o && o->refs < 1 << 29 && InterlockedDecrement((long*)&o->refs) == 0) delete o; }
static Obj* array(const std::string& cls, int step, size_t n) { Obj* o = object(cls); o->step = step; o->data.resize(step * n + 16); o->f["n"] = n; if (!step) o->items.resize(n); return o; }
static Obj* floats(std::initializer_list<float> v) { Obj* o = array("[F", 4, v.size()); int k = 0; for (float f : v) ((float*)o->data.data())[k++] = f; return o; }
u64 jniObject(const char* cls) { return (u64)lasting(cls); }

static Method* method(Obj* c, const char* n, const char* s, bool st) {
  std::lock_guard<std::mutex> l(lock); for (Method* m : methods) if (m->stat == st && m->cls == c->text && m->name == n && m->sig == s) return m;
  Method* m = new Method{ c->text, n, s, st }; const char* p = s; if (*p == '(') p++;
  while (*p && *p != ')') { char t = *p; if (t == '[') { while (*p == '[') p++; if (*p == 'L') while (*p != ';') p++; p++; t = 'L'; } else if (t == 'L') { while (*p != ';') p++; p++; } else p++; m->args.push_back(t); }
  if (*p == ')') p++; m->ret = *p == '[' ? 'L' : *p; methods.push_back(m); return m;
}
struct Args { std::vector<u64> v; int i(int k) { return (int)v[k]; } bool z(int k) { return v[k] & 1; } double d(int k) { double r; memcpy(&r, &v[k], 8); return r; } std::string s(int k) { Obj* o = (Obj*)v[k]; return o ? o->text : ""; } };
static u64 F(double v) { u64 r; memcpy(&r, &v, 8); return r; }     // numbers with a fraction travel as doubles in here

// ---------------------------------------------------------------- what the phone would have answered
extern bool hidden; extern void openKeyboard(bool); extern int askPlayer(const std::string& title, const std::string& body, const std::vector<std::string>& buttons);
static std::string language() { wchar_t w[16]; GetUserDefaultLocaleName(w, 16); std::string s; for (int k = 0; w[k] && w[k] != '-'; k++) s += (char)w[k]; return s; }
static std::string country() { wchar_t w[16] = {}; GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SISO3166CTRYNAME, w, 16); std::string s; for (int k = 0; w[k]; k++) s += (char)w[k]; return s; }
static std::string currency() { wchar_t w[16] = {}; GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SINTLSYMBOL, w, 16); std::string s; for (int k = 0; w[k]; k++) s += (char)w[k]; return s; }
static const char* PKG = "com.rovio.angrybirdstransformers"; static const char* HOME = "/data/data/com.rovio.angrybirdstransformers";
typedef std::function<u64(Obj*, Args&)> Answer; u64 nativeOf(const char* cls, const char* name);
static std::unordered_map<std::string, Answer>& answers() {
  static std::unordered_map<std::string, Answer> m;
  if (!m.empty()) return m;
  auto T = [](const char* s) { std::string t = s; return [t](Obj*, Args&) { return (u64)text(t); }; }; auto I = [](i64 v) { return [v](Obj*, Args&) { return (u64)v; }; }; auto O = [](const char* c) { return [c](Obj*, Args&) { return (u64)lasting(c); }; }; auto D = [](double v) { return [v](Obj*, Args&) { return F(v); }; };
  // the game's own activity
  m["getExpansionFileName"] = [](Obj*, Args& a) { return (u64)text(a.s(0) == "main" ? std::string("/storage/emulated/0/Android/obb/") + PKG + "/main.24300." + PKG + ".obb" : ""); };
  m["getDeviceWidth"] = m["getDisplayWidth"] = [](Obj*, Args&) { return (u64)screenW; }; m["getDeviceHeight"] = m["getDisplayHeight"] = [](Obj*, Args&) { return (u64)screenH; };
  m["GetPixelsPerInch"] = [](Obj*, Args&) { return (u64)floats({ 160.f, 160.f }); }; m["getDPI"] = D(160); m["getBatteryLevel"] = D(1);
  m["getRotationIndex"] = I(1); m["xgsGetRequestedOrientation"] = I(0); m["getCurrentOrientation"] = I(2); m["getConfiguration"] = O("android/content/res/Configuration"); m["getApplication"] = O("android/app/Application"); m["getPackageManager"] = O("android/content/pm/PackageManager");
  m["getPackageName"] = m["packageName"] = T(PKG); m["getPackageInfo"] = O("android/content/pm/PackageInfo"); m["getApplicationInfo"] = O("android/content/pm/ApplicationInfo"); m["getVersionName"] = m["getAppVersion"] = T("2.43.0");
  m["getUserID"] = m["getAndroidID"] = m["getAndroidId"] = [](Obj*, Args&) { extern std::string playerId(); return (u64)text(playerId()); };
  m["getCountryCode"] = m["getCountry"] = [](Obj*, Args&) { return (u64)text(country()); }; m["getCurrencyCode"] = [](Obj*, Args&) { return (u64)text(currency()); }; m["getLanguage"] = [](Obj*, Args&) { return (u64)text(language()); };
  m["getTimeZoneOffset"] = [](Obj*, Args&) { TIME_ZONE_INFORMATION z; DWORD r = GetTimeZoneInformation(&z); return (u64)(i64)(-(z.Bias + (r == TIME_ZONE_ID_DAYLIGHT ? z.DaylightBias : 0)) * 60); };
  m["getSharedObjectFilename"] = T("/data/app/com.rovio.angrybirdstransformers/lib/arm64/libABBS.so"); m["xgsGetFreeInternalDataDiskSpace"] = I(8ll << 30); m["getRingerMode"] = I(2); m["getMusicVolumeLevel"] = I(10);
  m["CheckPermissions"] = I(1); m["RequestPermissions"] = I(1); m["virtualKeyboardSetVisible"] = [](Obj*, Args& a) { openKeyboard(a.z(0)); return 0ull; }; m["viewUrl"] = m["openUrl"] = [](Obj*, Args& a) { std::string u = a.s(0); say("the game opens %s", u.c_str()); if (!hidden && (!u.compare(0, 8, "https://") || !u.compare(0, 7, "http://"))) ShellExecuteA(nullptr, "open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL); return 0ull; };
  m["exit"] = [](Obj*, Args&) { quitting = true; return 0ull; };
  auto G = [](const char* k) { std::string n = k; return [n](Obj* o, Args&) { return o && o->f.count(n) ? o->f[n] : 0ull; }; };
  m["GetHasChosen"] = G("chosen"); m["GetHasCancelled"] = G("cancelled"); m["getHasPicked"] = G("picked"); m["getWasCancelled"] = G("cancelled"); m["getDayOfMonth"] = G("day"); m["getMonthOfYear"] = G("month"); m["getYear"] = G("year");
  m["com/rovio/beacon/AlertDialogWrapper.show"] = [](Obj* o, Args&) {
    extern void inBackground(std::function<void()>); extern void inGame(std::function<void()>); o->refs++; std::vector<std::string> b = { o->items[2]->text, o->items[3]->text, o->items[4]->text }; std::string t = o->items[0]->text, x = o->items[1]->text;
    inBackground([=] { int r = askPlayer(t, x, b); inGame([=] { u64 fn = symbol("Java_com_rovio_beacon_AlertDialogWrapper_showAlertResultCallback"); if (!fn) fn = nativeOf("com/rovio/beacon/AlertDialogWrapper", "showAlertResultCallback"); if (fn && o->f["listener"]) call(fn, jniEnv(), (u64)o, o->f["box"], o->f["listener"], o->f["type"], (u64)(i64)r); }); }); return 0ull; };
  // Android itself
  m["getFilesDir"] = m["getCacheDir"] = m["getExternalFilesDir"] = m["getExternalStorageDirectory"] = m["getExternalCacheDir"] = m["getDir"] = m["getObbDir"] = nullptr;
  m["getFilesDir"] = [](Obj*, Args&) { Obj* o = object("java/io/File"); o->text = std::string(HOME) + "/files"; return (u64)o; }; m["getCacheDir"] = [](Obj*, Args&) { Obj* o = object("java/io/File"); o->text = std::string(HOME) + "/cache"; return (u64)o; };
  m["getExternalFilesDir"] = [](Obj*, Args&) { Obj* o = object("java/io/File"); o->text = std::string("/storage/emulated/0/Android/data/") + PKG + "/files"; return (u64)o; }; m["getExternalCacheDir"] = [](Obj*, Args&) { Obj* o = object("java/io/File"); o->text = std::string("/storage/emulated/0/Android/data/") + PKG + "/cache"; return (u64)o; };
  m["getExternalStorageDirectory"] = [](Obj*, Args&) { Obj* o = object("java/io/File"); o->text = "/storage/emulated/0"; return (u64)o; }; m["getObbDir"] = [](Obj*, Args&) { Obj* o = object("java/io/File"); o->text = std::string("/storage/emulated/0/Android/obb/") + PKG; return (u64)o; }; m["getExternalStorageState"] = m["getStorageState"] = T("mounted"); m["hasSystemFeature"] = I(0); m["getFreeSpace"] = m["getUsableSpace"] = [](Obj*, Args&) { extern std::wstring saveDir; ULARGE_INTEGER n = {}; GetDiskFreeSpaceExW(saveDir.c_str(), &n, nullptr, nullptr); return (u64)n.QuadPart; };
  m["getAbsolutePath"] = m["getPath"] = m["getCanonicalPath"] = [](Obj* o, Args&) { return (u64)text(o ? o->text : ""); }; m["toString"] = m["getAbsolutePath"];
  m["exists"] = m["isDirectory"] = [](Obj* o, Args&) { return (u64)(o && GetFileAttributesW(hostPath(o->text.c_str()).c_str()) != INVALID_FILE_ATTRIBUTES); }; m["mkdirs"] = m["mkdir"] = [](Obj* o, Args&) { std::wstring w = hostPath(o->text.c_str()); for (size_t k = 3; k <= w.size(); k++) if (k == w.size() || w[k] == '\\') CreateDirectoryW(w.substr(0, k).c_str(), nullptr); return 1ull; };
  m["getRuntime"] = O("java/lang/Runtime"); m["maxMemory"] = m["totalMemory"] = I(512ll << 20); m["freeMemory"] = I(256ll << 20); m["availableProcessors"] = I(8);
  m["getClassLoader"] = O("java/lang/ClassLoader"); m["loadClass"] = m["findClass"] = [](Obj*, Args& a) { std::string s = a.s(0); for (char& c : s) if (c == '.') c = '/'; return (u64)classOf(s); }; m["getDefault"] = [](Obj*, Args&) { return 0ull; };
  m["java/util/Locale.getDefault"] = O("java/util/Locale"); m["java/util/TimeZone.getDefault"] = O("java/util/TimeZone"); m["getID"] = T("GMT"); m["getRawOffset"] = I(0); m["getAssets"] = O("android/content/res/AssetManager");
  m["equals"] = [](Obj* o, Args& a) { Obj* b = (Obj*)a.v[0]; return (u64)(o == b || (o && b && o->cls == b->cls && o->text == b->text)); }; m["length"] = [](Obj* o, Args&) { return (u64)(o ? o->text.size() : 0); };
  m["getExternalFilesDirs"] = [](Obj*, Args&) { Obj* a = array("[Ljava/io/File;", 0, 1); Obj* o = object("java/io/File"); o->text = std::string("/storage/emulated/0/Android/data/") + PKG + "/files"; o->refs++; a->items[0] = o; return (u64)a; };
  // Rovio's service library
  extern std::vector<std::string> assetList(const std::string&); m["deviceLocale"] = [](Obj*, Args&) { wchar_t w[86]; GetUserDefaultLocaleName(w, 86); std::string s; for (int k = 0; w[k]; k++) s += (char)w[k]; return (u64)text(s.empty() ? "en-US" : s); };
  m["listPath"] = [](Obj*, Args& a) { auto v = assetList(a.s(0)); Obj* r = array("[Ljava/lang/String;", 0, v.size()); for (size_t k = 0; k < v.size(); k++) { Obj* s = text(v[k]); s->refs++; r->items[k] = s; } return (u64)r; };
  m["com/rovio/beacon/AssetHelper.exists"] = [](Obj*, Args& a) { return (u64)(assetExists(a.s(0)) || !assetList(a.s(0)).empty()); }; m["com/rovio/beacon/AssetHelper.isDirectory"] = [](Obj*, Args& a) { return (u64)!assetList(a.s(0)).empty(); }; m["isFile"] = [](Obj*, Args& a) { return (u64)assetExists(a.s(0)); };
  m["getUniqueId"] = m["getUserID"];
  for (const char* n : { "isActiveNetworkConnected", "isActiveNetworkAvailable", "isActiveNetworkRoaming", "getWifiEnabled", "getMobileDataEnabled", "getConnectivityManager", "runAppThreadRunnables", "doNotificationCancelAll", "doNotificationCancel", "doNotificationAddUpdate", "lockOrientationIfAutoRotationIsOff", "setRotationManualLock", "isDemoMode", "advertisingTrackingEnabled", "areRemoteNotificationsEnabled" }) m[n] = I(0);   // no network, no advertising
  m["com/rovio/beacon/Globals.getActivity"] = O("com/rovio/angrybirdstransformers/AngryBirdsTransformersActivity"); m["getAPILevel"] = I(30); m["getPathToFileCacheDirectory"] = T((std::string(HOME) + "/cache").c_str()); m["getPathToFileDirectory"] = T((std::string(HOME) + "/files").c_str());
  m["getInstallSource"] = T(""); m["getAppSetId"] = m["advertisingId"] = m["getCarrierName"] = T(""); m["networkType"] = T("none"); m["getInstallTime"] = m["getUpdateTime"] = I(1700000000000ll);
  m["randomUUID"] = [](Obj*, Args&) { Obj* o = object("java/util/UUID"); GUID g; CoCreateGuid(&g); char t[64]; sprintf(t, "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]); o->text = t; return (u64)o; };
  for (const char* n : { "gamepadGetName", "getIntentDataUri", "GetFacebookAccessToken", "GetFacebookUserID", "GetPushNotificationCampaignID", "doGetDeviceIDForPushNotification", "getDebugSharedObjectSha1Digest", "getUserAgent" }) m[n] = T("");
  return m;
}
static u64 fieldValue(const std::string& cls, const std::string& n, const std::string& sig) {
  static const std::map<std::string, const char*> t = { { "MODEL", "PC" }, { "MANUFACTURER", "generic_extrahigh" }, { "BRAND", "PC" }, { "DEVICE", "pc" }, { "PRODUCT", "pc" }, { "HARDWARE", "pc" }, { "BOARD", "pc" }, { "FINGERPRINT", "pc" }, { "RELEASE", "11" }, { "ID", "PC" }, { "CPU_ABI", "arm64-v8a" }, { "versionName", "2.43.0" }, { "MEDIA_MOUNTED", "mounted" }, { "SERIAL", "0" }, { "sourceDir", "/data/app/base.apk" }, { "nativeLibraryDir", "/data/app/lib" }, { "dataDir", "/data/data/com.rovio.angrybirdstransformers" } };
  static const std::map<std::string, i64> i = { { "SDK_INT", 30 }, { "versionCode", 24300 }, { "orientation", 2 }, { "ROTATION_90", 1 }, { "ROTATION_180", 2 }, { "ROTATION_270", 3 }, { "keyboard", 1 }, { "screenLayout", 0x24 } };
  auto a = t.find(n); if (a != t.end()) return (u64)text(a->second); auto b = i.find(n); if (b != i.end()) return b->second; if (logCalls) say("java field %s.%s %s", cls.c_str(), n.c_str(), sig.c_str()); return sig == "Ljava/lang/String;" ? (u64)text("") : 0;
}
extern bool javaCall(const std::string& cls, const std::string& name, std::vector<u64>& args, u64& result);
static u64 invoke(Obj* self, Method* m, Args& a) {
  auto& t = answers(); auto f = t.find(m->cls + "." + m->name); if (f == t.end()) f = t.find(m->name);
  if (logCalls) { std::string s; for (size_t k = 0; k < a.v.size(); k++) s += (k ? ", " : "") + (m->args[k] == 'L' ? "\"" + a.s((int)k) + "\"" : std::to_string((i64)a.v[k])); say("java %s.%s(%s)%s", m->cls.c_str(), m->name.c_str(), s.c_str(), f == t.end() ? " ?" : ""); }
  if (f != t.end() && f->second) return f->second(self, a);
  static std::set<std::string> told; { std::lock_guard<std::mutex> l(lock); if (told.insert(m->cls + m->name + m->sig).second) { std::string s; for (size_t k = 0; k < a.v.size(); k++) if (m->args[k] == 'L') s += " \"" + a.s((int)k) + "\""; say("java %s.%s%s has no answer%s", m->cls.c_str(), m->name.c_str(), m->sig.c_str(), s.c_str()); } }
  size_t e = m->sig.find(')'); std::string r = m->sig.substr(e + 1); if (r == "Ljava/lang/String;") return (u64)text(""); if (r[0] == '[') return (u64)array(r, r == "[Ljava/lang/String;" || r[1] == '[' || r[1] == 'L' ? 0 : 4, 0); return 0;
}

// ---------------------------------------------------------------- the function table
static void natives(Ctx* c) {
  struct N { const char* name; const char* sig; u64 fn; }; Obj* k = (Obj*)c->x[1]; N* n = (N*)c->x[2]; std::lock_guard<std::mutex> l(lock);
  for (int j = 0; j < (int)c->x[3]; j++) { k->f[std::string("native ") + n[j].name] = n[j].fn; if (logCalls) say("native %s.%s", k->text.c_str(), n[j].name); } c->x[0] = 0;
}
u64 nativeOf(const char* cls, const char* name) { Obj* k = classOf(cls); std::lock_guard<std::mutex> l(lock); auto f = k->f.find(std::string("native ") + name); return f == k->f.end() ? 0 : f->second; }
static void giveNumber(Ctx* c, char ret, u64 r) { if (ret == 'F') { double d; memcpy(&d, &r, 8); c->v[0].d[0] = c->v[0].d[1] = 0; c->v[0].f[0] = (float)d; } else if (ret == 'D') { c->v[0].d[0] = r; c->v[0].d[1] = 0; } else c->x[0] = ret == 'Z' ? r & 1 : r; }
static void doCall(Ctx* c, int kind, bool stat, bool fresh) {             // kind 0 variable arguments, 1 va_list, 2 array
  Obj* o = (Obj*)c->x[1]; Method* m = (Method*)c->x[2]; Args a; if (!m) { c->x[0] = 0; return; }
  if (kind == 2) { u64* v = (u64*)c->x[3]; for (size_t k = 0; k < m->args.size(); k++) a.v.push_back(m->args[k] == 'F' ? F(*(float*)&v[k]) : m->args[k] == 'Z' ? (u8)v[k] : v[k]); }
  else { Va v = kind ? Va((GuestVa*)c->x[3]) : Va(c, 3); for (char t : m->args) { if (t == 'F' || t == 'D') a.v.push_back(F(v.d())); else { u64 x = v.i(); a.v.push_back(t == 'L' || t == 'J' ? x : (u64)(i64)(i32)x); } } }
  if (fresh) { Obj* n = object(o->text); for (size_t k = 0; k < a.v.size(); k++) if (m->args[k] == 'L' && a.v[k]) { Obj* s = (Obj*)a.v[k]; if (s->cls == "java/lang/String" || s->cls == "java/io/File") n->text += (n->text.empty() || n->text.back() == '/' ? "" : "/") + s->text; } if (logCalls) say("java new %s(%s)", o->text.c_str(), n->text.c_str()); c->x[0] = (u64)n;
    extern void inBackground(std::function<void()>); extern bool askDate(int&, int&, int&);
    if (o->text == "com/exient/XGS/XGSTwoButtonDialog") { n->refs++; std::string t = a.s(0), b = a.s(1); std::vector<std::string> y = { a.s(2), a.s(3) }; inBackground([=] { int r = askPlayer(t, b, y); n->f["cancelled"] = r != 0; n->f["chosen"] = 1; }); }
    else if (o->text == "com/exient/XGS/XGSDatePicker") { n->refs++; int d = a.i(0), mo = a.i(1), ye = a.i(2); inBackground([=] { int x = d, y = mo, z = ye; bool ok = askDate(x, y, z); if (ok) { n->f["day"] = x; n->f["month"] = y; n->f["year"] = z; n->f["picked"] = 1; } else n->f["cancelled"] = 1; }); }
    else if (o->text == "com/rovio/beacon/AlertDialogWrapper") { n->f["box"] = a.v[0]; n->f["listener"] = a.v[1]; n->f["type"] = a.v[2]; for (int k = 3; k < 8; k++) { Obj* s = new Obj; s->text = a.s(k); n->items.push_back(s); } }
    return; }
  u64 r = invoke(stat ? nullptr : o, m, a); giveNumber(c, m->ret, r);
}
template<int N> static void entry(Ctx* c) {
  u64* x = c->x; Obj* o = (Obj*)x[1]; static const u8 step[8] = { 1, 1, 2, 2, 4, 8, 4, 8 }; static const char* an[8] = { "[Z", "[B", "[C", "[S", "[I", "[J", "[F", "[D" };
  if (N >= 34 && N <= 63) { doCall(c, (N - 34) % 3, false, false); return; }
  if (N >= 64 && N <= 93) { x[2] = x[3]; for (int k = 3; k < 7; k++) x[k] = x[k + 1]; doCall(c, (N - 64) % 3, false, false); return; }
  if (N >= 114 && N <= 143) { doCall(c, (N - 114) % 3, true, false); return; }
  if (N >= 28 && N <= 30) { doCall(c, N - 28, true, true); return; }
  if (N >= 95 && N <= 103 || N >= 145 && N <= 153) { Method* m = (Method*)x[2]; u64 r; if (N < 145 && o && o->f.count(m->name)) r = o->f[m->name]; else r = fieldValue(m->cls, m->name, m->sig); if (m->sig == "F" || m->sig == "D") r = F((double)(i64)r); giveNumber(c, m->sig[0], r); return; }
  if (N >= 104 && N <= 112) { if (o) o->f[((Method*)x[2])->name] = x[3]; return; } if (N >= 154 && N <= 162) return;
  if (N >= 175 && N <= 182) { x[0] = (u64)array(an[N - 175], step[N - 175], (size_t)x[1]); return; }
  if (N >= 183 && N <= 190) { if (x[2]) *(u8*)x[2] = 0; x[0] = o ? (u64)o->data.data() : 0; return; } if (N >= 191 && N <= 198) return;
  if (N >= 199 && N <= 206) { int s = step[N - 199]; memcpy((void*)x[4], o->data.data() + x[2] * s, x[3] * s); return; }
  if (N >= 207 && N <= 214) { int s = step[N - 207]; memcpy(o->data.data() + x[2] * s, (void*)x[4], x[3] * s); return; }
  switch (N) {
    case 4: x[0] = 0x10006; return;
    case 6: { if (logCalls) say("java class %s", (char*)x[1]); x[0] = (u64)classOf((char*)x[1]); return; }
    case 10: x[0] = (u64)classOf("java/lang/Object"); return; case 11: x[0] = 1; return;
    case 13: case 14: say("java throw %s", N == 14 ? (char*)x[2] : o->cls.c_str()); x[0] = 0; return;
    case 15: case 228: x[0] = 0; return; case 16: case 17: case 191: return; case 18: say("java fatal: %s", (char*)x[1]); return;
    case 19: locals.push_back(nullptr); x[0] = 0; return;
    case 20: { Obj* r = (Obj*)x[1]; if (r) InterlockedIncrement((long*)&r->refs); while (!locals.empty() && locals.back()) { drop(locals.back()); locals.pop_back(); } if (!locals.empty()) locals.pop_back(); if (r) keep(r); x[0] = (u64)r; return; }
    case 21: case 226: if (o && o->refs < 1 << 29) InterlockedIncrement((long*)&o->refs); x[0] = (u64)o; return;
    case 25: if (o) { if (o->refs < 1 << 29) InterlockedIncrement((long*)&o->refs); keep(o); } x[0] = (u64)o; return;
    case 22: case 227: drop(o); return;
    case 23: { auto f = std::find(locals.rbegin(), locals.rend(), o); if (o && f != locals.rend()) { locals.erase(std::next(f).base()); drop(o); } return; }
    case 24: x[0] = x[1] == x[2]; return; case 26: x[0] = 0; return; case 27: x[0] = (u64)object(o->text); return;
    case 31: x[0] = o ? (u64)classOf(o->cls) : 0; return; case 32: x[0] = o && o->cls == ((Obj*)x[2])->text; return;
    case 33: case 113: case 94: case 144: x[0] = (u64)method(o, (char*)x[2], (char*)x[3], N >= 113); return;
    case 163: { std::string s; u16* w = (u16*)x[1]; int n = WideCharToMultiByte(CP_UTF8, 0, (wchar_t*)w, (int)x[2], nullptr, 0, nullptr, nullptr); s.resize(n); WideCharToMultiByte(CP_UTF8, 0, (wchar_t*)w, (int)x[2], s.data(), n, nullptr, nullptr); x[0] = (u64)text(s); return; }
    case 164: case 165: case 224: { int n = o ? MultiByteToWideChar(CP_UTF8, 0, o->text.c_str(), (int)o->text.size(), nullptr, 0) : 0; if (N == 164) { x[0] = n; return; } o->wide.resize(n + 1); MultiByteToWideChar(CP_UTF8, 0, o->text.c_str(), (int)o->text.size(), (wchar_t*)o->wide.data(), n); if (x[2]) *(u8*)x[2] = 0; x[0] = (u64)o->wide.data(); return; }
    case 167: x[0] = x[1] ? (u64)text((char*)x[1]) : 0; return; case 168: x[0] = o ? o->text.size() : 0; return;
    case 169: if (x[2]) *(u8*)x[2] = 0; x[0] = o ? (u64)o->text.c_str() : (u64)""; return; case 166: case 170: case 225: case 223: return;
    case 171: x[0] = o ? o->f["n"] : 0; return; case 172: { Obj* a = array("[L" + ((Obj*)x[2])->text + ";", 0, (size_t)x[1]); for (auto& e : a->items) { e = (Obj*)x[3]; if (e) e->refs++; } x[0] = (u64)a; return; }
    case 173: { Obj* e = o && x[2] < o->items.size() ? o->items[x[2]] : nullptr; if (e) { if (e->refs < 1 << 29) InterlockedIncrement((long*)&e->refs); keep(e); } x[0] = (u64)e; return; }
    case 174: { Obj* e = (Obj*)x[3]; if (e && e->refs < 1 << 29) InterlockedIncrement((long*)&e->refs); o->items[x[2]] = e; return; }
    case 215: natives(c); return; case 216: x[0] = 0; return; case 217: case 218: x[0] = 0; return; case 219: *(u64*)x[1] = jniVm(); x[0] = 0; return;
    case 221: memcpy((void*)x[4], o->text.c_str() + x[2], x[3]); ((char*)x[4])[x[3]] = 0; return; case 222: if (x[2]) *(u8*)x[2] = 0; x[0] = (u64)o->data.data(); return;
    case 229: { Obj* b = object("java/nio/ByteBuffer"); b->f["at"] = x[1]; b->f["n"] = x[2]; x[0] = (u64)b; return; } case 230: x[0] = o ? o->f["at"] : 0; return; case 231: x[0] = o ? o->f["n"] : 0; return; case 232: x[0] = 1; return;
  }
  say("java function %d is not there", N); x[0] = 0;
}
template<int... N> static void fillTable(u64* t, std::integer_sequence<int, N...>) { ((t[N] = cpuHost(entry<N>, "JNI")), ...); }
static u64 envTable[233], envPtr, vmTable[8], vmPtr;
u64 jniEnv() { return (u64)&envPtr; } u64 jniVm() { return (u64)&vmPtr; }
static int vmAttach(u64, u64* e, u64) { *e = jniEnv(); return 0; } static int vmFine(u64) { return 0; } static int vmGet(u64, u64* e, int) { *e = jniEnv(); return 0; }
void jniStart() {
  fillTable(envTable, std::make_integer_sequence<int, 233>()); envPtr = (u64)envTable; vmPtr = (u64)vmTable;
  vmTable[3] = cpuHost(Wrap<&vmFine>::call, "DestroyJavaVM"); vmTable[4] = vmTable[7] = cpuHost(Wrap<&vmAttach>::call, "AttachCurrentThread"); vmTable[5] = cpuHost(Wrap<&vmFine>::call, "DetachCurrentThread"); vmTable[6] = cpuHost(Wrap<&vmGet>::call, "GetEnv");
}
u64 jniText(const char* s) { return (u64)text(s); }
void jniFrameDone() { for (Obj* o : locals) drop(o); locals.clear(); }    // Java forgets these when a native function returns
