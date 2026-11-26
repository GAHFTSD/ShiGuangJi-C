/* ============================================================
 * mods.dll 后端测试台（不进发布包）
 * ------------------------------------------------------------
 * 用假的 SgjHostApi 加载 build 出来的 mods.dll，直接调频道。
 *   modtest <dll> <dataDir> <channel> [argsJson] [--wait] [--waitsync gameId source]
 * ============================================================ */
#include "cJSON.h"
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

typedef struct SgjHostApi SgjHostApi;
typedef struct SgjModule SgjModule;
struct SgjHostApi {
  int abi;
  void *(*alloc)(size_t);
  void (*dealloc)(void *);
  void (*log)(int level, const char *msg);
  char *(*read_text)(const char *path);
  int (*write_text)(const char *path, const char *text);
  int (*file_exists)(const char *path);
  int (*ensure_dir)(const char *path);
  const char *(*data_dir)(void);
  const char *(*app_dir)(void);
  char *(*http_request)(const char *method, const char *url, const char *headers,
                        const void *body, size_t body_len, int timeout_ms,
                        int *status, size_t *out_len);
  char *(*store_get)(const char *key);
  void (*store_set)(const char *key, const char *json);
  void (*store_merge)(const char *key, const char *json);
  void (*emit)(const char *channel, const char *json);
  char *(*pick_folder)(int multi, const char *title);
  char *(*pick_file)(const char *filter, int save, const char *default_name);
  int (*message_box)(const char *title, const char *text, int yes_no);
  void (*open_path)(const char *path);
  void (*open_url)(const char *url);
  void (*reveal)(const char *path);
  void (*notify)(const char *title, const char *msg);
  int (*proc_running)(const char *exe);
  int (*run_command)(const char *cmdline, int wait);
  char *(*local_url)(const char *path);
};
struct SgjModule {
  int abi;
  const char *id;
  const char *manifest_json;
  const char *renderer_js;
  const char *style_css;
  int (*init)(const SgjHostApi *host);
  void (*shutdown)(void);
  int (*invoke)(const char *channel, const char *args_json, char **out_json, char **out_error);
};

static char g_data[MAX_PATH * 2];
static char g_app[MAX_PATH * 2];
static cJSON *g_store = NULL;
static char g_store_path[MAX_PATH * 2];

static wchar_t *u8w(const char *s) {
  int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
  wchar_t *w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)(n > 0 ? n : 1));
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
  else w[0] = 0;
  return w;
}
static char *wu8(const wchar_t *w) {
  int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
  char *s = (char *)malloc((size_t)(n > 0 ? n : 1));
  if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
  else s[0] = 0;
  return s;
}
static void *h_alloc(size_t n) { return calloc(1, n ? n : 1); }
static void h_dealloc(void *p) { free(p); }
static void h_log(int level, const char *msg) { (void)level; fprintf(stderr, "[log] %s\n", msg ? msg : ""); }

static char *read_all(const char *path) {
  wchar_t *w = u8w(path);
  FILE *f = _wfopen(w, L"rb");
  free(w);
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *b = (char *)h_alloc((size_t)n + 1);
  if (n > 0) fread(b, 1, (size_t)n, f);
  fclose(f);
  if (n >= 3 && (unsigned char)b[0] == 0xEF && (unsigned char)b[1] == 0xBB && (unsigned char)b[2] == 0xBF)
    memmove(b, b + 3, (size_t)n - 2);
  return b;
}
static char *h_read_text(const char *path) { return read_all(path); }
static int h_write_text(const char *path, const char *text) {
  wchar_t *w = u8w(path);
  FILE *f = _wfopen(w, L"wb");
  free(w);
  if (!f) return 0;
  fwrite(text, 1, strlen(text), f);
  fclose(f);
  return 1;
}
static int h_file_exists(const char *path) {
  wchar_t *w = u8w(path);
  DWORD a = GetFileAttributesW(w);
  free(w);
  return a != INVALID_FILE_ATTRIBUTES;
}
static int h_ensure_dir(const char *path) {
  char tmp[MAX_PATH * 2];
  snprintf(tmp, sizeof(tmp), "%s", path);
  for (char *p = tmp + 3; *p; p++) {
    if (*p == '\\' || *p == '/') {
      char c = *p; *p = 0;
      wchar_t *w = u8w(tmp);
      CreateDirectoryW(w, NULL);
      free(w);
      *p = c;
    }
  }
  wchar_t *w = u8w(tmp);
  CreateDirectoryW(w, NULL);
  free(w);
  return 1;
}
static const char *h_data_dir(void) { return g_data; }
static const char *h_app_dir(void) { return g_app; }

/* ---------------- HTTP ---------------- */
static int parse_url(const char *url, int *https, wchar_t *host, int hc, wchar_t *path, int pc, int *port) {
  const char *p = url;
  if (!strncmp(p, "https://", 8)) { *https = 1; *port = 443; p += 8; }
  else if (!strncmp(p, "http://", 7)) { *https = 0; *port = 80; p += 7; }
  else return 0;
  const char *slash = strchr(p, '/');
  size_t hl = slash ? (size_t)(slash - p) : strlen(p);
  char hb[512];
  if (hl >= sizeof(hb)) return 0;
  memcpy(hb, p, hl); hb[hl] = 0;
  char *colon = strrchr(hb, ':');
  if (colon) { *port = atoi(colon + 1); *colon = 0; }
  wchar_t *wh = u8w(hb), *wp = u8w(slash ? slash : "/");
  wcsncpy(host, wh, (size_t)(hc - 1)); host[hc - 1] = 0;
  wcsncpy(path, wp, (size_t)(pc - 1)); path[pc - 1] = 0;
  free(wh); free(wp);
  return 1;
}
static char *h_http(const char *method, const char *url, const char *headers,
                    const void *body, size_t body_len, int timeout_ms,
                    int *status, size_t *out_len) {
  if (status) *status = 0;
  if (out_len) *out_len = 0;
  const char *mock = getenv("MODTEST_HTTP_FILE");
  if (mock && *mock) {
    char *b = read_all(mock);
    printf("[mock] %s -> %s\n", mock, b ? "ok" : "null");
    if (b) {
      if (status) *status = 200;
      if (out_len) *out_len = strlen(b);
    }
    return b;
  }
  int https = 0, port = 0;
  wchar_t host[512], path[4096];
  if (!parse_url(url, &https, host, 512, path, 4096, &port)) return NULL;
  wchar_t wmethod[16];
  MultiByteToWideChar(CP_UTF8, 0, method ? method : "GET", -1, wmethod, 16);
  HINTERNET hs = WinHttpOpen(L"ShiGuangJi-test/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hs) return NULL;
  if (timeout_ms > 0) WinHttpSetTimeouts(hs, timeout_ms, timeout_ms, timeout_ms, timeout_ms);
  HINTERNET hc = WinHttpConnect(hs, host, (INTERNET_PORT)port, 0);
  HINTERNET hr = hc ? WinHttpOpenRequest(hc, wmethod, path, NULL, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0) : NULL;
  char *out = NULL;
  if (hr) {
    wchar_t *wh = headers && *headers ? u8w(headers) : NULL;
    if (WinHttpSendRequest(hr, wh ? wh : WINHTTP_NO_ADDITIONAL_HEADERS, wh ? (DWORD)-1L : 0,
                           (LPVOID)body, (DWORD)body_len, (DWORD)body_len, 0) &&
        WinHttpReceiveResponse(hr, NULL)) {
      DWORD st = 0, sl = sizeof(st);
      WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &st, &sl, WINHTTP_NO_HEADER_INDEX);
      if (status) *status = (int)st;
      size_t cap = 1 << 16, n = 0;
      out = (char *)h_alloc(cap + 1);
      for (;;) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hr, &avail) || !avail) break;
        if (n + avail + 1 > cap) { cap = (n + avail + 1) * 2; out = (char *)realloc(out, cap); }
        DWORD rd = 0;
        if (!WinHttpReadData(hr, out + n, avail, &rd) || !rd) break;
        n += rd;
      }
      out[n] = 0;
      if (out_len) *out_len = n;
    }
    free(wh);
  }
  if (hr) WinHttpCloseHandle(hr);
  if (hc) WinHttpCloseHandle(hc);
  WinHttpCloseHandle(hs);
  return out;
}

/* ---------------- store ---------------- */
static void save_store(void) {
  char *t = cJSON_PrintUnformatted(g_store);
  if (t) { h_write_text(g_store_path, t); cJSON_free(t); }
}
static char *h_store_get(const char *key) {
  cJSON *v = g_store ? cJSON_GetObjectItemCaseSensitive(g_store, key) : NULL;
  if (!v) return NULL;
  char *t = cJSON_PrintUnformatted(v);
  char *r = (char *)h_alloc(strlen(t) + 1);
  strcpy(r, t);
  cJSON_free(t);
  return r;
}
static void h_store_set(const char *key, const char *json) {
  cJSON *v = json ? cJSON_Parse(json) : NULL;
  if (!v) return;
  if (!g_store) g_store = cJSON_CreateObject();
  if (cJSON_GetObjectItemCaseSensitive(g_store, key)) cJSON_ReplaceItemInObjectCaseSensitive(g_store, key, v);
  else cJSON_AddItemToObject(g_store, key, v);
  save_store();
}
static void merge_obj(cJSON *dst, cJSON *src) {
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, src) {
    cJSON *old = cJSON_GetObjectItemCaseSensitive(dst, it->string);
    if (old && cJSON_IsObject(old) && cJSON_IsObject(it)) merge_obj(old, it);
    else {
      cJSON *dup = cJSON_Duplicate(it, 1);
      if (old) cJSON_ReplaceItemInObjectCaseSensitive(dst, it->string, dup);
      else cJSON_AddItemToObject(dst, it->string, dup);
    }
  }
}
static void h_store_merge(const char *key, const char *json) {
  cJSON *v = json ? cJSON_Parse(json) : NULL;
  if (!v) return;
  if (!g_store) g_store = cJSON_CreateObject();
  cJSON *old = cJSON_GetObjectItemCaseSensitive(g_store, key);
  if (old && cJSON_IsObject(old) && cJSON_IsObject(v)) merge_obj(old, v);
  else {
    if (old) cJSON_ReplaceItemInObjectCaseSensitive(g_store, key, v);
    else cJSON_AddItemToObject(g_store, key, v);
  }
  save_store();
}
static void h_emit(const char *channel, const char *json) {
  printf("[event] %s %s\n", channel ? channel : "", json ? json : "null");
  fflush(stdout);
}
static char *h_pick_folder(int multi, const char *title) {
  (void)multi; (void)title;
  const char *p = getenv("MODTEST_PICK");
  char *r = (char *)h_alloc(strlen(p ? p : "") + 1);
  strcpy(r, p ? p : "");
  return r;
}
static char *h_pick_file(const char *filter, int save, const char *def) {
  (void)filter; (void)save; (void)def;
  return h_pick_folder(0, "");
}
static int h_msgbox(const char *a, const char *b, int c) { (void)a; (void)b; (void)c; return 1; }
static void h_open_path(const char *p) { printf("[open] %s\n", p ? p : ""); }
static void h_open_url(const char *u) { printf("[url] %s\n", u ? u : ""); }
static void h_reveal(const char *p) { printf("[reveal] %s\n", p ? p : ""); }
static void h_notify(const char *a, const char *b) { (void)a; (void)b; }
static int h_proc_running(const char *e) { (void)e; return 0; }
static int h_run_command(const char *cmd, int wait) {
  (void)wait;
  printf("[cmd] %s\n", cmd ? cmd : "");
  fflush(stdout);
  return system(cmd);
}
static char *h_local_url(const char *p) {
  char *r = (char *)h_alloc(strlen(p ? p : "") + 16);
  sprintf(r, "file:///%s", p ? p : "");
  return r;
}

static SgjHostApi g_host = {
  2, h_alloc, h_dealloc, h_log,
  h_read_text, h_write_text, h_file_exists, h_ensure_dir, h_data_dir, h_app_dir,
  h_http,
  h_store_get, h_store_set, h_store_merge,
  h_emit,
  h_pick_folder, h_pick_file, h_msgbox,
  h_open_path, h_open_url, h_reveal, h_notify,
  h_proc_running, h_run_command,
  h_local_url
};

/* ---------------- 调用 ---------------- */
static int call(SgjModule *m, const char *channel, const char *args, char **out) {
  char *oj = NULL, *oe = NULL;
  int rc = m->invoke(channel, args ? args : "[]", &oj, &oe);
  if (rc != 0) {
    printf("ERR %s\n", oe ? oe : "(no error)");
    if (oj) h_dealloc(oj);
    if (oe) h_dealloc(oe);
    *out = NULL;
    return 0;
  }
  printf("OK %s\n", oj ? oj : "null");
  if (oe) h_dealloc(oe);
  *out = oj;
  return 1;
}

static int all_tasks_done(SgjModule *m) {
  char *oj = NULL, *oe = NULL;
  if (m->invoke("mods:queue", "[]", &oj, &oe) != 0) return 1;
  cJSON *r = oj ? cJSON_Parse(oj) : NULL;
  cJSON *tasks = r ? cJSON_GetObjectItemCaseSensitive(r, "tasks") : NULL;
  int pending = 0;
  cJSON *t = NULL;
  cJSON_ArrayForEach(t, tasks) {
    cJSON *sv = cJSON_GetObjectItemCaseSensitive(t, "state");
    const char *st = sv ? sv->valuestring : NULL;
    if (!st) continue;
    if (!strcmp(st, "queued") || !strcmp(st, "downloading") || !strcmp(st, "verifying") ||
        !strcmp(st, "extracting") || !strcmp(st, "installing") || !strcmp(st, "resolving")) pending++;
  }
  if (r) cJSON_Delete(r);
  if (oj) h_dealloc(oj);
  if (oe) h_dealloc(oe);
  return pending == 0;
}

int main(int argc, char **argv) {
  if (argc < 4) {
    printf("usage: modtest <dll> <dataDir> <channel> [argsJson] [--wait] [--waitsync gameId source]\n");
    return 2;
  }
  snprintf(g_data, sizeof(g_data), "%s", argv[2]);
  snprintf(g_app, sizeof(g_app), "%s", g_data);
  snprintf(g_store_path, sizeof(g_store_path), "%s\\shiguangji.json", g_data);
  char *st = read_all(g_store_path);
  g_store = st ? cJSON_Parse(st) : cJSON_CreateObject();
  if (st) free(st);
  if (!g_store) g_store = cJSON_CreateObject();
  h_ensure_dir(g_data);

  HMODULE h = LoadLibraryExA(argv[1], NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!h) { printf("LoadLibrary failed %lu\n", (unsigned long)GetLastError()); return 3; }
  typedef const SgjModule *(*EntryFn)(void);
  EntryFn entry = (EntryFn)GetProcAddress(h, "sgj_module_entry");
  if (!entry) { printf("no sgj_module_entry\n"); return 3; }
  const SgjModule *mod = entry();
  if (!mod || mod->abi != 2) { printf("bad abi\n"); return 3; }
  printf("module=%s manifest=%s\n", mod->id, mod->manifest_json ? "yes" : "no");
  if (mod->init && mod->init(&g_host) != 0) { printf("init failed\n"); return 4; }

  char *out = NULL;
  char *args = "[]";
  char *args_alloc = NULL;
  if (argc > 4) {
    if (argv[4][0] == '@') { args_alloc = read_all(argv[4] + 1); if (args_alloc) args = args_alloc; }
    else args = argv[4];
  }
  printf("args=%s\n", args);
  call((SgjModule *)mod, argv[3], args, &out);
  if (args_alloc) free(args_alloc);
  if (out) h_dealloc(out);

  int wait = 0, waitsync = 0;
  const char *wsGame = NULL, *wsSource = NULL;
  for (int i = 4; i < argc; i++) {
    if (!strcmp(argv[i], "--wait")) wait = 1;
    else if (!strcmp(argv[i], "--waitsync") && i + 2 < argc) { waitsync = 1; wsGame = argv[i + 1]; wsSource = argv[i + 2]; i += 2; }
  }
  if (wait) {
    for (int i = 0; i < 600; i++) {
      if (all_tasks_done((SgjModule *)mod)) break;
      Sleep(300);
    }
  }
  if (waitsync) {
    char args[512];
    snprintf(args, sizeof(args), "[{\"gameId\":\"%s\",\"source\":\"%s\"}]", wsGame, wsSource);
    for (int i = 0; i < 600; i++) {
      char *oj = NULL, *oe = NULL;
      if (mod->invoke("mods:syncStatus", args, &oj, &oe) == 0 && oj) {
        cJSON *r = cJSON_Parse(oj);
        int active = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "active"));
        cJSON *pv = cJSON_GetObjectItemCaseSensitive(r, "phase");
        const char *ph = pv ? pv->valuestring : "?";
        printf("[sync] %s active=%d\n", ph ? ph : "?", active);
        cJSON_Delete(r);
        if (oj) h_dealloc(oj);
        if (oe) h_dealloc(oe);
        if (!active) break;
      } else {
        if (oj) h_dealloc(oj);
        if (oe) h_dealloc(oe);
      }
      Sleep(300);
    }
  }

  if (mod->shutdown) mod->shutdown();
  /* 注意：不 FreeLibrary，后台线程可能还在跑；进程退出时统一回收 */
  save_store();
  printf("DONE\n");
  return 0;
}
