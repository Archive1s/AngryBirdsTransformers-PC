// Questions the game asks through Android: message boxes and a date. The player answers them in normal Windows boxes.
#include "guest.h"
#include <commctrl.h>
#include <functional>
#pragma comment(lib, "comctl32.lib")
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'\"")

extern bool hidden;
static std::wstring wide(const std::string& s) { int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0); std::wstring w(n ? n - 1 : 0, 0); MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n); return w; }
struct Job { std::function<void()> f; };
static DWORD WINAPI runJob(void* p) { Job* j = (Job*)p; j->f(); delete j; return 0; }
void inBackground(std::function<void()> f) { CloseHandle(CreateThread(nullptr, 0, runJob, new Job{ std::move(f) }, 0, nullptr)); }

int askPlayer(const std::string& title, const std::string& body, const std::vector<std::string>& names) {          // which button, or -1
  say("question: %s | %s | %s", title.c_str(), body.c_str(), names.empty() ? "" : names[0].c_str()); if (hidden) return -1;
  std::vector<std::wstring> t; for (auto& n : names) t.push_back(wide(n)); std::vector<TASKDIALOG_BUTTON> b; for (size_t k = 0; k < t.size(); k++) if (!t[k].empty()) b.push_back({ 100 + (int)k, t[k].c_str() });
  std::wstring a = wide(title), c = wide(body); TASKDIALOGCONFIG d = { sizeof d }; d.hwndParent = window; d.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW; d.pszWindowTitle = L"Angry Birds Transformers"; d.pszMainInstruction = a.c_str(); d.pszContent = c.c_str(); d.cButtons = (UINT)b.size(); d.pButtons = b.data(); if (b.empty()) d.dwCommonButtons = TDCBF_OK_BUTTON;
  int r = 0; if (FAILED(TaskDialogIndirect(&d, &r, nullptr, nullptr))) r = MessageBoxW(window, c.c_str(), a.c_str(), names.size() > 1 ? MB_YESNO : MB_OK) == IDNO ? 101 : 100; return r >= 100 ? r - 100 : -1;
}

static SYSTEMTIME picked; static HWND calendar;
static LRESULT CALLBACK dateProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL)) { if (LOWORD(w) == IDOK) DateTime_GetSystemtime(calendar, &picked); DestroyWindow(h); return 0; }
  if (m == WM_CLOSE) { DestroyWindow(h); return 0; } if (m == WM_DESTROY) { PostQuitMessage(0); return 0; } return DefWindowProcW(h, m, w, l);
}
bool askDate(int& day, int& month, int& year) {                       // month counts from 0, as on Android
  say("the game asks for a date"); if (hidden) return false; INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_DATE_CLASSES }; InitCommonControlsEx(&ic); HINSTANCE in = GetModuleHandleW(nullptr); WNDCLASSW wc = { 0, dateProc, 0, 0, in, nullptr, LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)), (HBRUSH)(COLOR_BTNFACE + 1), nullptr, L"AskDate" }; RegisterClassW(&wc);
  int dpi = GetDpiForWindow(window); auto z = [&](int v) { return MulDiv(v, dpi, 96); }; RECT o; GetWindowRect(window, &o); RECT r = { 0, 0, z(300), z(110) }; AdjustWindowRectExForDpi(&r, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, 0, dpi); int w = r.right - r.left, ht = r.bottom - r.top;
  HWND d = CreateWindowExW(WS_EX_DLGMODALFRAME, L"AskDate", L"Choose a date", WS_POPUP | WS_CAPTION | WS_SYSMENU, (o.left + o.right - w) / 2, (o.top + o.bottom - ht) / 2, w, ht, window, nullptr, in, nullptr);
  calendar = CreateWindowExW(0, DATETIMEPICK_CLASSW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | DTS_LONGDATEFORMAT, z(16), z(16), z(268), z(28), d, nullptr, in, nullptr); HWND ok = CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, z(116), z(66), z(80), z(28), d, (HMENU)IDOK, in, nullptr), no = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, z(204), z(66), z(80), z(28), d, (HMENU)IDCANCEL, in, nullptr);
  HFONT f = CreateFontW(-z(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"); for (HWND c : { calendar, ok, no }) SendMessageW(c, WM_SETFONT, (WPARAM)f, TRUE);
  SYSTEMTIME s = {}; if (year > 1900 && month >= 0 && day > 0) { s.wYear = (WORD)year; s.wMonth = (WORD)(month + 1); s.wDay = (WORD)day; DateTime_SetSystemtime(calendar, GDT_VALID, &s); } picked = {}; EnableWindow(window, FALSE); ShowWindow(d, SW_SHOW); SetFocus(calendar); MSG m;
  while (GetMessageW(&m, nullptr, 0, 0) > 0) if (!IsDialogMessageW(d, &m)) { TranslateMessage(&m); DispatchMessageW(&m); } EnableWindow(window, TRUE); SetForegroundWindow(window); DeleteObject(f); if (!picked.wYear) return false; day = picked.wDay; month = picked.wMonth - 1; year = picked.wYear; return true;
}
