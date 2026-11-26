/* ============================================================
 * 拾光集 · C 版宿主入口（轻量版：不依赖 WebView2）
 * ------------------------------------------------------------
 * 结构：
 *   隐藏主窗口 + 托盘图标 + 内嵌 HTTP 服务
 *   界面由系统默认浏览器打开 http://127.0.0.1:<port>/t/<token>/
 *   dll 模块、store、IPC、SSE 全部照旧
 *
 * 这样交付只需要 exe + modules\*.dll，不需要 WebView2 Runtime，
 * 也不会在启动时创建第二个 Chromium 进程。
 * ============================================================ */
#include "sgj.h"
#include "store.h"
#include "modules.h"
#include "http_server.h"
#include "browser_view.h"
#include "uipack.h"
#include <shellapi.h>
#include <shlobj.h>

#ifndef WM_APP
#define WM_APP 0x8000
#endif
#define WM_APP_TRAY (WM_APP + 1)
#define WM_APP_OPEN (WM_APP + 2)

#define TRAY_ID 1
#define CMD_OPEN 40001
#define CMD_COPY 40002
#define CMD_QUIT 40003

static HWND g_hwnd = NULL;
static HINSTANCE g_inst = NULL;
static char g_data_dir[MAX_PATH * 2] = {0};
static char g_app_dir[MAX_PATH * 2] = {0};
static char g_token[64] = {0};
static char g_base[512] = {0};
static char g_ui_url[700] = {0};
static int g_no_open = 0;
static int g_tray = 0;
static NOTIFYICONDATAW g_nid;

HWND sgj_main_window(void) { return g_hwnd; }
const char *sgj_data_dir(void) { return g_data_dir; }
const char *sgj_app_dir(void) { return g_app_dir; }
const char *sgj_token(void) { return g_token; }
const char *sgj_base_url(void) { return g_base; }
int sgj_is_dev(void) { return 0; }

static void make_token(void) {
  GUID g1, g2;
  CoCreateGuid(&g1);
  CoCreateGuid(&g2);
  snprintf(g_token, sizeof(g_token), "%08lx%04x%04x%04x%012llx%08lx",
           (unsigned long)g1.Data1, g1.Data2, g1.Data3,
           (unsigned)((g1.Data4[0] << 8) | g1.Data4[1]),
           (unsigned long long)(*(unsigned long long *)&g1.Data4[2] & 0xFFFFFFFFFFFFULL),
           (unsigned long)g2.Data1);
}

/* 把界面地址写到数据目录，方便托盘/排障/浏览器直接打开 */
static void write_ui_url(void) {
  char *p = path_join(g_data_dir, "ui-url.txt");
  if (p) {
    file_write_text_atomic(p, g_ui_url);
    free(p);
  }
}

static void open_ui(void) {
  wchar_t *w = u8_to_w(g_ui_url);
  HINSTANCE r = ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
  free(w);
  if ((INT_PTR)r <= 32) {
    wchar_t msg[900];
    swprintf(msg, 900, L"没能自动打开浏览器。\n请手动打开：\n%hs", g_ui_url);
    MessageBoxW(NULL, msg, L"拾光集", MB_ICONINFORMATION);
  }
}

static void copy_ui_url(void) {
  if (!OpenClipboard(g_hwnd)) return;
  EmptyClipboard();
  int n = MultiByteToWideChar(CP_UTF8, 0, g_ui_url, -1, NULL, 0);
  if (n > 0) {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(wchar_t) * (size_t)n);
    if (h) {
      wchar_t *w = (wchar_t *)GlobalLock(h);
      if (w) {
        MultiByteToWideChar(CP_UTF8, 0, g_ui_url, -1, w, n);
        GlobalUnlock(h);
        SetClipboardData(CF_UNICODETEXT, h);
      } else GlobalFree(h);
    }
  }
  CloseClipboard();
}

static void tray_add(void) {
  memset(&g_nid, 0, sizeof(g_nid));
  g_nid.cbSize = sizeof(g_nid);
  g_nid.hWnd = g_hwnd;
  g_nid.uID = TRAY_ID;
  g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  g_nid.uCallbackMessage = WM_APP_TRAY;
  g_nid.hIcon = (HICON)LoadImageW(g_inst, L"APPICON", IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
  if (!g_nid.hIcon) g_nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
  wcsncpy(g_nid.szTip, L"拾光集 · 双击打开界面", 127);
  g_nid.szTip[127] = 0;
  g_tray = Shell_NotifyIconW(NIM_ADD, &g_nid) ? 1 : 0;
  if (g_tray) {
    g_nid.uFlags |= NIF_INFO;
    wcsncpy(g_nid.szInfoTitle, L"拾光集已启动", 63);
    wcsncpy(g_nid.szInfo, L"界面已在默认浏览器打开；双击托盘可再次打开。", 255);
    g_nid.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
  }
}

static void tray_remove(void) {
  if (g_tray) {
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_tray = 0;
  }
}

static void tray_menu(void) {
  HMENU m = CreatePopupMenu();
  if (!m) return;
  AppendMenuW(m, MF_STRING, CMD_OPEN, L"打开界面");
  AppendMenuW(m, MF_STRING, CMD_COPY, L"复制界面地址");
  AppendMenuW(m, MF_SEPARATOR, 0, NULL);
  AppendMenuW(m, MF_STRING, CMD_QUIT, L"退出");
  POINT pt;
  GetCursorPos(&pt);
  SetForegroundWindow(g_hwnd);
  TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_hwnd, NULL);
  DestroyMenu(m);
  PostMessageW(g_hwnd, WM_NULL, 0, 0);
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_APP_TRAY:
    if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) tray_menu();
    else if (LOWORD(lp) == WM_LBUTTONDBLCLK) open_ui();
    return 0;
  case WM_COMMAND:
    if (LOWORD(wp) == CMD_OPEN) { open_ui(); return 0; }
    if (LOWORD(wp) == CMD_COPY) { copy_ui_url(); return 0; }
    if (LOWORD(wp) == CMD_QUIT) { PostMessageW(h, WM_CLOSE, 0, 0); return 0; }
    break;
  case WM_APP_OPEN:
    open_ui();
    return 0;
  case WM_CLOSE:
    store_flush();
    DestroyWindow(h);
    return 0;
  case WM_DESTROY:
    tray_remove();
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

static void parse_cmdline(void) {
  int argc = 0;
  LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; i < argc; i++) {
    if (!wcscmp(argv[i], L"--no-open")) g_no_open = 1;
    else if (!wcscmp(argv[i], L"--data-dir") && i + 1 < argc) {
      char *d = w_to_u8(argv[++i]);
      snprintf(g_data_dir, sizeof(g_data_dir), "%s", d);
      free(d);
    }
  }
  if (argv) LocalFree(argv);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE prev, PWSTR cmd, int show) {
  (void)prev; (void)cmd; (void)show;
  g_inst = hInst;
  SetProcessDPIAware();
  CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

  char *dir = exe_dir();
  snprintf(g_app_dir, sizeof(g_app_dir), "%s", dir);
  free(dir);

  parse_cmdline();
  if (!g_data_dir[0]) {
    char *appdata = special_folder(CSIDL_APPDATA);
    snprintf(g_data_dir, sizeof(g_data_dir), "%s\\shiguangji", appdata);
    free(appdata);
  }
  char *local = special_folder(CSIDL_LOCAL_APPDATA);
  char logdir[MAX_PATH * 2];
  snprintf(logdir, sizeof(logdir), "%s\\ShiGuangJi-C\\logs", local);
  log_init(logdir);
  free(local);
  LOGI("==== 拾光集 C 版（浏览器界面）启动 %s ====", SGJ_VERSION);
  LOGI("app=%s data=%s", g_app_dir, g_data_dir);

  /* 单实例：第二个实例让第一个重新打开浏览器界面 */
  HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\ShiGuangJi-C-SingleInstance");
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND old = FindWindowW(L"SGJMainWnd", L"拾光集");
    if (old) PostMessageW(old, WM_APP_OPEN, 0, 0);
    return 0;
  }

  store_init(g_data_dir);
  make_token();

  /* UI：优先 exe 旁边的 ui/（开发态），否则解内嵌 UI_ZIP */
  char *ui = path_join(g_app_dir, "ui");
  char *idx = path_join(ui, "index.html");
  if (!path_exists(idx)) {
    free(idx);
    char *packed = uipack_extract();
    if (packed) { free(ui); ui = packed; }
  } else free(idx);
  {
    char *chk = path_join(ui, "index.html");
    int ok = path_exists(chk);
    free(chk);
    if (!ok) {
      MessageBoxW(NULL, L"界面资源解压失败。\n请确认 exe 旁边有 ui\\index.html，\n或把数据目录换到可写位置后重试。", L"拾光集", MB_ICONERROR);
      free(ui);
      return 1;
    }
  }
  if (!http_server_start(ui, g_token, 0)) {
    MessageBoxW(NULL, L"本地界面服务启动失败（端口被占用？）", L"拾光集", MB_ICONERROR);
    return 1;
  }
  free(ui);
  snprintf(g_base, sizeof(g_base), "http://127.0.0.1:%d/t/%s", http_server_port(), g_token);
  snprintf(g_ui_url, sizeof(g_ui_url), "%s/?shell=browser", g_base);
  write_ui_url();

  /* dll 模块 */
  char *moddir = path_join(g_app_dir, "modules");
  modules_init(moddir);
  free(moddir);

  /* 隐藏主窗口（单实例消息、托盘回调） */
  WNDCLASSEXW wc;
  memset(&wc, 0, sizeof(wc));
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = hInst;
  wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
  wc.lpszClassName = L"SGJMainWnd";
  wc.hIcon = (HICON)LoadImageW(hInst, L"APPICON", IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
  wc.hIconSm = (HICON)LoadImageW(hInst, L"APPICON", IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
  RegisterClassExW(&wc);

  g_hwnd = CreateWindowExW(0, L"SGJMainWnd", L"拾光集", WS_OVERLAPPED,
                           0, 0, 0, 0, NULL, NULL, hInst, NULL);
  if (!g_hwnd) return 1;
  browser_view_init(g_hwnd);
  tray_add();

  LOGI("ui=%s", g_ui_url);
  if (!g_no_open) open_ui();

  MSG msg;
  while (GetMessageW(&msg, NULL, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  store_flush();
  modules_shutdown();
  http_server_stop();
  if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
  CoUninitialize();
  return 0;
}
