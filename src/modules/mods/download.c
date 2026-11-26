/* ============================================================
 * 拾光集 · 下载队列 / 安装 / 已安装管理
 * ------------------------------------------------------------
 * invoke 只登记任务；真正的下载、解压、复制在工作线程。
 * 安装串行（g_ics），下载最多 2 个并发。
 * ============================================================ */
#include "mods.h"
#include <winhttp.h>

#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#endif

/* ============================================================
 *  队列
 * ============================================================ */
static ModTask *g_tasks = NULL;
static CRITICAL_SECTION g_qcs;
static int g_qinit = 0;
static volatile LONG g_taskseq = 0;
static CRITICAL_SECTION g_ics;
static int g_ics_init = 0;
static volatile LONG g_installing = 0;

static void qlock(void) {
  if (!g_qinit) { InitializeCriticalSection(&g_qcs); g_qinit = 1; }
  EnterCriticalSection(&g_qcs);
}
static void qunlock(void) { LeaveCriticalSection(&g_qcs); }
static void ilock(void) {
  if (!g_ics_init) { InitializeCriticalSection(&g_ics); g_ics_init = 1; }
  EnterCriticalSection(&g_ics);
}
static void iunlock(void) { LeaveCriticalSection(&g_ics); }

void queue_init(void) { qlock(); qunlock(); ilock(); iunlock(); }

static cJSON *task_json(ModTask *t) {
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "taskId", t->taskId);
  cJSON_AddStringToObject(o, "gameId", t->gameId);
  cJSON_AddStringToObject(o, "source", t->source);
  cJSON_AddStringToObject(o, "packageId", t->packageId);
  cJSON_AddStringToObject(o, "version", t->version);
  cJSON_AddStringToObject(o, "mode", t->mode);
  cJSON_AddStringToObject(o, "state", t->state);
  cJSON_AddStringToObject(o, "url", t->url);
  cJSON_AddStringToObject(o, "file", t->file);
  cJSON_AddStringToObject(o, "error", t->error);
  cJSON_AddStringToObject(o, "installId", t->installId);
  cJSON_AddNumberToObject(o, "received", (double)t->received);
  cJSON_AddNumberToObject(o, "total", (double)t->total);
  cJSON_AddNumberToObject(o, "createdAt", (double)t->createdAt);
  cJSON_AddBoolToObject(o, "running", t->running);
  return o;
}

static void task_emit(ModTask *t) {
  cJSON *o = task_json(t);
  char *s = cJSON_PrintUnformatted(o);
  cJSON_Delete(o);
  if (s) {
    mods_emit_json("queue", s);
    cJSON_free(s);
  }
}

static void queue_save_locked(void) {
  cJSON *root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "schemaVersion", MODS_SCHEMA);
  cJSON *arr = cJSON_CreateArray();
  for (ModTask *t = g_tasks; t; t = t->next) cJSON_AddItemToArray(arr, task_json(t));
  cJSON_AddItemToObject(root, "tasks", arr);
  char *p = mods_data("queue.json");
  mods_write_json(p, root);
  free(p);
  cJSON_Delete(root);
}

static ModTask *task_find(const char *id) {
  for (ModTask *t = g_tasks; t; t = t->next) if (!strcmp(t->taskId, id)) return t;
  return NULL;
}

static int active_downloads(void) {
  int n = 0;
  for (ModTask *t = g_tasks; t; t = t->next) if (t->running) n++;
  return n;
}

static void *task_thread(void *p);

void queue_pump(void) {
  qlock();
  int maxc = 2;
  int active = active_downloads();
  for (ModTask *t = g_tasks; t && active < maxc; t = t->next) {
    if (t->running || strcmp(t->state, "queued")) continue;
    t->running = 1;
    if (!mods_start_worker(task_thread, t)) {
      t->running = 0;
      snprintf(t->state, sizeof(t->state), "error");
      snprintf(t->error, sizeof(t->error), "无法创建下载线程");
      continue;
    }
    active++;
  }
  qunlock();
}

static void task_set(ModTask *t, const char *state, const char *error) {
  qlock();
  if (state) snprintf(t->state, sizeof(t->state), "%s", state);
  if (error) snprintf(t->error, sizeof(t->error), "%s", error);
  queue_save_locked();
  task_emit(t);
  qunlock();
}

static char *new_task_id(const char *prefix) {
  char *id = (char *)xmalloc(48);
  snprintf(id, 48, "%s_%ld_%ld", prefix, (long)GetCurrentProcessId(),
           (long)InterlockedIncrement(&g_taskseq));
  return id;
}

/* ============================================================
 *  目标目录
 * ============================================================ */
int mods_target(const GameInfo *g, char **root, const char **mode, char **err) {
  if (root) *root = NULL;
  if (mode) *mode = "mod-dir";
  if (err) *err = NULL;
  if (!g || !g->modDir[0]) {
    if (err) *err = mods_dup("这款游戏还没有 MOD 目录（先在游戏模块里指定）");
    return 0;
  }
  char *md = mods_norm(g->modDir);
  if (!path_is_dir(md)) {
    if (err) *err = mods_dup("MOD 目录不存在，请重新指定");
    free(md);
    return 0;
  }
  size_t n = strlen(md);
  if (n <= 3) { if (err) *err = mods_dup("MOD 目录不能是盘根"); free(md); return 0; }

  if (mods_ends_ci(md, "\\BepInEx\\plugins")) {
    char *p1 = path_dirname(md);          /* ...\BepInEx */
    char *p2 = path_dirname(p1);          /* 游戏根 */
    free(p1);
    if (root) *root = p2; else free(p2);
    if (mode) *mode = "game-root";
    free(md);
    return 1;
  }
  if (mods_ends_ci(md, "\\Data")) {
    char *p1 = path_dirname(md);
    if (root) *root = p1; else free(p1);
    if (mode) *mode = "data-root";
    free(md);
    return 1;
  }
  if (root) *root = xstrdup(md); else {}
  free(md);
  return 1;
}

/* ============================================================
 *  下载
 * ============================================================ */
typedef struct {
  int https, port;
  wchar_t host[512];
  wchar_t path[4096];
} UrlParts;

static int parse_url(const char *url, UrlParts *u) {
  memset(u, 0, sizeof(*u));
  const char *p = url;
  if (str_starts(p, "https://")) { u->https = 1; u->port = 443; p += 8; }
  else if (str_starts(p, "http://")) { u->https = 0; u->port = 80; p += 7; }
  else return 0;
  const char *slash = strchr(p, '/');
  size_t hl = slash ? (size_t)(slash - p) : strlen(p);
  char hb[512];
  if (hl >= sizeof(hb)) return 0;
  memcpy(hb, p, hl); hb[hl] = 0;
  char *colon = strrchr(hb, ':');
  if (colon) { u->port = atoi(colon + 1); *colon = 0; }
  wchar_t *wh = u8_to_w(hb);
  if (!wh) return 0;
  wcsncpy(u->host, wh, 511); u->host[511] = 0;
  free(wh);
  wchar_t *wp = u8_to_w(slash ? slash : "/");
  if (!wp) return 0;
  wcsncpy(u->path, wp, 4095); u->path[4095] = 0;
  free(wp);
  return 1;
}

static void emit_progress(ModTask *t) {
  qlock();
  task_emit(t);
  qunlock();
}

static int http_download(ModTask *t, const char *dest) {
  UrlParts u;
  if (!parse_url(t->url, &u)) { snprintf(t->error, sizeof(t->error), "下载地址不合法"); return 0; }
  char *part = (char *)xmalloc(strlen(dest) + 8);
  sprintf(part, "%s.part", dest);
  int64_t have = path_exists(part) ? file_size(part) : 0;
  if (have < 0) have = 0;

  wchar_t ua[128];
  wcsncpy(ua, L"User-Agent: ShiGuangJi/1.0 (mods)", 127);
  ua[127] = 0;
  HINTERNET hs = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hs) { snprintf(t->error, sizeof(t->error), "WinHttpOpen 失败"); free(part); return 0; }
  WinHttpSetTimeouts(hs, 15000, 15000, 30000, 60000);
  HINTERNET hc = WinHttpConnect(hs, u.host, (INTERNET_PORT)u.port, 0);
  HINTERNET hr = hc ? WinHttpOpenRequest(hc, L"GET", u.path, NULL, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, u.https ? WINHTTP_FLAG_SECURE : 0) : NULL;
  int ok = 0;
  if (hr) {
    wchar_t range[128];
    if (have > 0) swprintf(range, 128, L"Range: bytes=%lld-", (long long)have);
    if (WinHttpSendRequest(hr,
                           have > 0 ? range : WINHTTP_NO_ADDITIONAL_HEADERS,
                           have > 0 ? (DWORD)-1L : 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hr, NULL)) {
      DWORD status = 0, sl = sizeof(status);
      WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &sl, WINHTTP_NO_HEADER_INDEX);
      int64_t total = 0;
      wchar_t clen[64]; DWORD cl = sizeof(clen);
      if (WinHttpQueryHeaders(hr, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                              clen, &cl, WINHTTP_NO_HEADER_INDEX)) total = _wtoi64(clen);
      if (status == 200 && have > 0) { have = 0; file_delete(part); }
      if (status == 200 || status == 206) {
        FILE *fp = _wfopen(u8_to_w(part), have > 0 ? L"ab" : L"wb");
        if (!fp) snprintf(t->error, sizeof(t->error), "写文件失败（磁盘/权限）");
        else {
          if (total > 0) { qlock(); t->total = total; qunlock(); }
          int64_t got = have;
          int64_t lastEmit = 0, lastSave = 0;
          for (;;) {
            if (t->stop) break;
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hr, &avail) || !avail) break;
            char *buf = (char *)xmalloc(avail);
            DWORD rd = 0;
            if (!WinHttpReadData(hr, buf, avail, &rd) || !rd) { free(buf); break; }
            fwrite(buf, 1, rd, fp);
            free(buf);
            got += rd;
            int64_t now = now_ms();
            if (now - lastEmit > 400) {
              lastEmit = now;
              qlock(); t->received = got; qunlock();
              emit_progress(t);
              if (now - lastSave > 2000) { lastSave = now; qlock(); queue_save_locked(); qunlock(); }
            }
          }
          fclose(fp);
          qlock(); t->received = got; qunlock();
          if (t->stop) {
            /* paused / canceled：保留 .part */
          } else if (total > 0 && got != total) {
            snprintf(t->error, sizeof(t->error), "下载不完整（%lld/%lld 字节）", (long long)got, (long long)total);
          } else {
            file_delete(dest);
            if (MoveFileW(u8_to_w(part), u8_to_w(dest))) ok = 1;
            else snprintf(t->error, sizeof(t->error), "重命名下载文件失败");
          }
        }
      } else {
        char m[96]; snprintf(m, sizeof(m), "服务器返回 HTTP %lu", (unsigned long)status);
        snprintf(t->error, sizeof(t->error), "%s", m);
      }
    } else {
      snprintf(t->error, sizeof(t->error), "网络请求失败（错误码 %lu）", (unsigned long)GetLastError());
    }
  } else {
    snprintf(t->error, sizeof(t->error), "打开下载连接失败");
  }
  if (hr) WinHttpCloseHandle(hr);
  if (hc) WinHttpCloseHandle(hc);
  WinHttpCloseHandle(hs);
  free(part);
  return ok;
}

/* ---------------- ZIP 预检 ---------------- */
static unsigned int rd32(const unsigned char *p) {
  return (unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}
static unsigned int rd16(const unsigned char *p) { return (unsigned int)p[0] | ((unsigned int)p[1] << 8); }

static int zip_check(const char *path, char **err) {
  if (err) *err = NULL;
  FILE *fp = _wfopen(u8_to_w(path), L"rb");
  if (!fp) { if (err) *err = mods_dup("打不开压缩包"); return 0; }
  _fseeki64(fp, 0, SEEK_END);
  int64_t sz = _ftelli64(fp);
  if (sz < 22) { fclose(fp); if (err) *err = mods_dup("压缩包太小"); return 0; }
  int64_t tail = sz > 70000 ? 70000 : sz;
  unsigned char *buf = (unsigned char *)xmalloc((size_t)tail);
  _fseeki64(fp, sz - tail, SEEK_SET);
  size_t got = fread(buf, 1, (size_t)tail, fp);
  int64_t eocd = -1;
  for (int64_t i = (int64_t)got - 22; i >= 0; i--) {
    if (rd32(buf + i) == 0x06054b50) { eocd = i; break; }
  }
  if (eocd < 0) { free(buf); fclose(fp); if (err) *err = mods_dup("不是有效的 zip（找不到目录区）"); return 0; }
  unsigned int entries = rd16(buf + eocd + 10);
  unsigned int cdoff = rd32(buf + eocd + 16);
  free(buf);
  if (entries > 100000) { fclose(fp); if (err) *err = mods_dup("压缩包条目过多"); return 0; }
  if ((int64_t)cdoff >= sz) { fclose(fp); if (err) *err = mods_dup("zip 目录偏移不合法"); return 0; }
  _fseeki64(fp, cdoff, SEEK_SET);
  int64_t total = 0;
  for (unsigned int i = 0; i < entries; i++) {
    unsigned char h[46];
    if (fread(h, 1, 46, fp) != 46) { fclose(fp); if (err) *err = mods_dup("zip 目录截断"); return 0; }
    if (rd32(h) != 0x02014b50) { fclose(fp); if (err) *err = mods_dup("zip 目录签名不对"); return 0; }
    unsigned int nlen = rd16(h + 28), elen = rd16(h + 30), clen = rd16(h + 32);
    unsigned int usize = rd32(h + 24);
    total += usize;
    if (nlen > 1024) { fclose(fp); if (err) *err = mods_dup("zip 条目名过长"); return 0; }
    char name[1025];
    if (fread(name, 1, nlen, fp) != nlen) { fclose(fp); if (err) *err = mods_dup("zip 条目名截断"); return 0; }
    name[nlen] = 0;
    for (unsigned int k = 0; k < nlen; k++) if (name[k] == '\\') name[k] = '/';
    int bad = 0;
    if (name[0] == '/') bad = 1;
    if (nlen >= 2 && name[1] == ':' && isalpha((unsigned char)name[0])) bad = 1;
    if (strstr(name, "../") || !strcmp(name, "..") || str_starts(name, "../")) bad = 1;
    if (strstr(name, ":")) bad = 1;
    if (bad) { fclose(fp); if (err) *err = mods_dup("压缩包里有越界路径，已拒绝解压"); return 0; }
    if (elen || clen) _fseeki64(fp, (int64_t)elen + (int64_t)clen, SEEK_CUR);
  }
  fclose(fp);
  if (total > (int64_t)20 * 1024 * 1024 * 1024) {
    if (err) *err = mods_dup("解压后体积超过 20GB，已拒绝");
    return 0;
  }
  return 1;
}

/* ---------------- 解压 ---------------- */
static void remove_tree(const char *p) {
  if (!p || !*p) return;
  wchar_t *w = u8_to_w(p);
  WIN32_FILE_ATTRIBUTE_DATA d;
  if (!GetFileAttributesExW(w, GetFileExInfoStandard, &d)) { free(w); return; }
  if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
    char *pat = path_join(p, "*");
    wchar_t *wp = u8_to_w(pat);
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wp, &fd);
    free(wp); free(pat);
    if (h != INVALID_HANDLE_VALUE) {
      do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char *child = path_join(p, w_to_u8(fd.cFileName));
        remove_tree(child);
        free(child);
      } while (FindNextFileW(h, &fd));
      FindClose(h);
    }
    RemoveDirectoryW(w);
  } else {
    DeleteFileW(w);
  }
  free(w);
}

int mods_extract_zip(const char *zip, const char *dest, char **err) {
  if (err) *err = NULL;
  path_mkdirs(dest);
  char cmd[2048];
  snprintf(cmd, sizeof(cmd), "tar.exe -xf \"%s\" -C \"%s\"", zip, dest);
  int rc = g_host->run_command ? g_host->run_command(cmd, 1) : -1;
  if (rc != 0) {
    if (err) *err = mods_dup("解压失败（系统 tar.exe 不可用或压缩包损坏）");
    return 0;
  }
  return 1;
}

/* ---------------- 复制 / 记录 ---------------- */
typedef struct {
  char **files;
  int n, cap;
} StrList;

static void sl_add(StrList *l, const char *s) {
  if (l->n == l->cap) {
    l->cap = l->cap ? l->cap * 2 : 64;
    l->files = (char **)xrealloc(l->files, sizeof(char *) * (size_t)l->cap);
  }
  l->files[l->n++] = xstrdup(s);
}
static void sl_free(StrList *l) {
  for (int i = 0; i < l->n; i++) free(l->files[i]);
  free(l->files);
  memset(l, 0, sizeof(*l));
}

static char *rel_between(const char *root, const char *full) {
  char *r = mods_norm(root), *f = mods_norm(full);
  size_t n = strlen(r);
  char *rel = NULL;
  if (mods_starts_ci(f, r) && f[n] == '\\') rel = xstrdup(f + n + 1);
  free(r); free(f);
  return rel;
}

static int copy_tree(const char *src, const char *base, const char *root,
                     const char *installId, cJSON *files, cJSON *dirs, StrList *copied, char **err) {
  char *pat = path_join(src, "*");
  wchar_t *wp = u8_to_w(pat);
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW(wp, &fd);
  free(wp); free(pat);
  if (h == INVALID_HANDLE_VALUE) return 1;
  int ok = 1;
  do {
    if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
    char *name = w_to_u8(fd.cFileName);
    char *child = path_join(src, name);
    char *rel = rel_between(src, child);  /* 相对 src，仅用于拼 base */
    char *dst = path_join(base, rel ? rel : name);
    if (!mods_path_within(base, dst)) {
      if (err) *err = mods_dup("安装路径越界，已中止");
      free(rel); free(dst); free(child); free(name);
      ok = 0; break;
    }
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      path_mkdirs(dst);
      char *dr = rel_between(root, dst);
      if (dr) { cJSON_AddItemToArray(dirs, cJSON_CreateString(dr)); free(dr); }
      if (!copy_tree(child, dst, root, installId, files, dirs, copied, err)) {
        free(rel); free(dst); free(child); free(name);
        ok = 0; break;
      }
    } else {
      path_mkdirs(base);
      if (path_exists(dst)) {
        char *bk = mods_join3(mods_data("backup"), installId, NULL);
        char *rd = rel_between(root, dst);
        if (rd) {
          char *bp = path_join(bk, rd);
          char *bd = path_dirname(bp);
          path_mkdirs(bd);
          MoveFileExW(u8_to_w(dst), u8_to_w(bp), MOVEFILE_REPLACE_EXISTING);
          free(bp); free(bd); free(rd);
        }
        free(bk);
      }
      if (!CopyFileW(u8_to_w(child), u8_to_w(dst), FALSE)) {
        if (err) *err = mods_dup("写文件失败（文件被占用或没有权限）");
        free(rel); free(dst); free(child); free(name);
        ok = 0; break;
      }
      char *rr = rel_between(root, dst);
      if (rr) {
        cJSON *f = cJSON_CreateObject();
        cJSON_AddStringToObject(f, "rel", rr);
        cJSON_AddNumberToObject(f, "size", (double)(((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow));
        cJSON_AddItemToArray(files, f);
        sl_add(copied, rr);
        free(rr);
      }
    }
    free(rel); free(dst); free(child); free(name);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return ok;
}

static void scan_guids(const char *root, cJSON *files, cJSON *out) {
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, files) {
    const char *rel = mods_jstr(it, "rel", "");
    if (!mods_ends_ci(rel, ".dll")) continue;
    char *full = path_join(root, rel);
    char *data = NULL; size_t n = 0;
    if (file_read_all(full, &data, &n) && data && n > 0) {
      for (size_t i = 0; i + 11 < n; i++) {
        if (memcmp(data + i, "BepInPlugin", 11)) continue;
        size_t j = i + 11;
        while (j < n && data[j] != '"') j++;
        if (j >= n) break;
        size_t a = j + 1, b = a;
        while (b < n && data[b] != '"' && b - a < 160) b++;
        if (b < n && b > a) {
          char g[192];
          size_t gl = b - a; if (gl > 180) gl = 180;
          memcpy(g, data + a, gl); g[gl] = 0;
          int printable = 1;
          for (size_t k = 0; k < gl; k++) if ((unsigned char)g[k] < 32) printable = 0;
          if (printable && !mod_str_in_array(out, g)) cJSON_AddItemToArray(out, cJSON_CreateString(g));
        }
        i = b;
      }
      free(data);
    }
    free(full);
  }
}

static void scan_bethesda(const char *root, cJSON *files, cJSON *masters_out) {
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, files) {
    const char *rel = mods_jstr(it, "rel", "");
    if (!mods_ends_ci(rel, ".esp") && !mods_ends_ci(rel, ".esm") && !mods_ends_ci(rel, ".esl")) continue;
    char *full = path_join(root, rel);
    FILE *fp = _wfopen(u8_to_w(full), L"rb");
    if (fp) {
      unsigned char hdr[24];
      if (fread(hdr, 1, 24, fp) == 24 && !memcmp(hdr, "TES4", 4)) {
        unsigned int dsize = rd32(hdr + 4);
        if (dsize > 8 * 1024 * 1024) dsize = 8 * 1024 * 1024;
        long pos = 24; long end = 24 + (long)dsize;
        while (pos + 6 <= end) {
          unsigned char sh[6];
          if (fseek(fp, pos, SEEK_SET) != 0 || fread(sh, 1, 6, fp) != 6) break;
          unsigned int sz = rd16(sh + 4);
          if (!memcmp(sh, "MAST", 4) && sz < 512) {
            char m[512];
            if (fread(m, 1, sz, fp) == sz) {
              m[sz] = 0;
              if (!mod_str_in_array(masters_out, m)) cJSON_AddItemToArray(masters_out, cJSON_CreateString(m));
            }
          }
          pos += 6 + sz;
        }
      }
      fclose(fp);
    }
    free(full);
  }
}

static void scan_modinfo(const char *root, cJSON *files, cJSON *out) {
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, files) {
    const char *rel = mods_jstr(it, "rel", "");
    if (!mods_ends_ci(rel, "mod.info")) continue;
    char *full = path_join(root, rel);
    char *t = file_read_text(full);
    if (t) {
      const char *name = NULL, *author = NULL;
      char nameBuf[256] = "", authorBuf[256] = "";
      const char *lt = strstr(t, "<name>");
      if (lt) {
        lt += 6; const char *le = strstr(lt, "</name>");
        if (le && le - lt < 255) { memcpy(nameBuf, lt, (size_t)(le - lt)); nameBuf[le - lt] = 0; name = nameBuf; }
      }
      if (!name) {
        char *p = strstr(t, "name");
        char *eq = p ? strchr(p, '=') : NULL;
        if (eq) {
          eq++;
          while (*eq == ' ' || *eq == '\t') eq++;
          size_t i = 0;
          while (eq[i] && eq[i] != '\r' && eq[i] != '\n' && i < 255) { nameBuf[i] = eq[i]; i++; }
          nameBuf[i] = 0; name = nameBuf;
        }
      }
      const char *au = strstr(t, "<author>");
      if (au) {
        au += 8; const char *ae = strstr(au, "</author>");
        if (ae && ae - au < 255) { memcpy(authorBuf, au, (size_t)(ae - au)); authorBuf[ae - au] = 0; author = authorBuf; }
      }
      if (name && *name) cJSON_AddStringToObject(out, "name", name);
      if (author && *author) cJSON_AddStringToObject(out, "author", author);
      free(t);
    }
    free(full);
    break;
  }
}

static char *top_component(const char *rel) {
  const char *p = rel;
  while (*p && *p != '\\' && *p != '/') p++;
  size_t n = (size_t)(p - rel);
  char *o = (char *)xmalloc(n + 1);
  memcpy(o, rel, n); o[n] = 0;
  return o;
}

static cJSON *load_installed(const char *gameId) {
  char *p = mods_game_file("installed", gameId);
  cJSON *r = mods_read_json(p);
  free(p);
  if (!cJSON_IsObject(r)) {
    if (r) cJSON_Delete(r);
    r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "schemaVersion", MODS_SCHEMA);
    cJSON_AddStringToObject(r, "gameId", gameId);
    cJSON_AddItemToObject(r, "items", cJSON_CreateArray());
  }
  if (!cJSON_IsArray(mods_json_get(r, "items"))) {
    cJSON_DeleteItemFromObjectCaseSensitive(r, "items");
    cJSON_AddItemToObject(r, "items", cJSON_CreateArray());
  }
  return r;
}

cJSON *installed_records(const char *gameId) { return load_installed(gameId); }

static void save_installed(const char *gameId, cJSON *r) {
  char *p = mods_game_file("installed", gameId);
  mods_write_json(p, r);
  free(p);
}

/* ---------------- 安装一个压缩包 ---------------- */
static int install_archive(ModTask *t, const char *zip, const char *source, const char *pkgId,
                           const char *version, cJSON *pkg, char **err) {
  if (err) *err = NULL;
  char *root = NULL; const char *mode = "mod-dir"; char *terr = NULL;
  cJSON *groot = games_root();
  cJSON *gj = games_find(groot, t->gameId);
  if (!gj) { cJSON_Delete(groot); if (err) *err = mods_dup("游戏不存在"); return 0; }
  GameInfo g; game_info(gj, &g);
  cJSON_Delete(groot);
  if (!mods_target(&g, &root, &mode, &terr)) {
    if (err) *err = mods_dup(terr ? terr : "没有 MOD 目录");
    free(terr);
    return 0;
  }
  free(terr);

  char *stage = mods_join3(mods_data("staging"), t->taskId, NULL);
  remove_tree(stage);
  path_mkdirs(stage);
  int is_zip = mods_ends_ci(zip, ".zip");
  if (is_zip && !zip_check(zip, err)) { free(stage); free(root); return 0; }
  task_set(t, "extracting", "");
  if (!mods_extract_zip(zip, stage, err)) { remove_tree(stage); free(stage); free(root); return 0; }

  /* 不折叠顶层目录：game-root 要保留 BepInEx/，mod-dir 要保留 <ModName>/ */
  char *content = xstrdup(stage);

  /* 决定落点：base 是“往哪合并”，root 是记录清单时的根 */
  char *base = NULL;
  const char *recordRoot = root;
  char *pkgName = mods_safe_name(pkgId);
  char *hasBep = path_join(content, "BepInEx");
  char *hasData = path_join(content, "Data");
  if (!strcmp(mode, "game-root")) {
    base = xstrdup(root);
  } else if (!strcmp(mode, "data-root")) {
    if (path_exists(hasData)) { base = xstrdup(root); recordRoot = root; }
    else { base = xstrdup(g.modDir); recordRoot = g.modDir; }
  } else {
    /* mod-dir：单目录 -> 直接放进 modDir；否则放进 modDir\<包名> */
    int single = 0;
    {
      char *pat = path_join(content, "*");
      wchar_t *wp = u8_to_w(pat);
      WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wp, &fd);
      free(wp); free(pat);
      int nd = 0, nf = 0;
      if (h != INVALID_HANDLE_VALUE) {
        do {
          if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
          if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) nd++; else nf++;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
      }
      single = (nd == 1 && nf == 0);
    }
    if (single) { base = xstrdup(g.modDir); recordRoot = g.modDir; }
    else {
      base = mods_join3(g.modDir, pkgName, NULL);
      recordRoot = g.modDir;
    }
  }
  free(hasBep); free(hasData);
  path_mkdirs(base);

  char installId[48];
  snprintf(installId, sizeof(installId), "ins_%ld_%ld", (long)GetCurrentProcessId(), (long)InterlockedIncrement(&g_taskseq));
  snprintf(t->installId, sizeof(t->installId), "%s", installId);

  cJSON *files = cJSON_CreateArray();
  cJSON *dirs = cJSON_CreateArray();
  /* 包名子目录也要记进 dirs，卸载后才能删干净 */
  if (strcmp(base, recordRoot)) {
    char *br = rel_between(recordRoot, base);
    if (br) { cJSON_AddItemToArray(dirs, cJSON_CreateString(br)); free(br); }
  }
  StrList copied = { 0 };
  ilock();
  task_set(t, "installing", "");
  int ok = copy_tree(content, base, recordRoot, installId, files, dirs, &copied, err);
  if (ok) {
    /* 校验：所有目标都在 recordRoot 下 */
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, files) {
      const char *rel = mods_jstr(it, "rel", "");
      char *full = path_join(recordRoot, rel);
      if (!mods_path_within(recordRoot, full)) { ok = 0; if (err) *err = mods_dup("安装路径越界"); free(full); break; }
      free(full);
    }
  }
  if (!ok) {
    /* 回滚：删掉这次写进去的文件；覆盖过的从 backup 还原 */
    char *bkdir = mods_join3(mods_data("backup"), installId, NULL);
    for (int i = 0; i < copied.n; i++) {
      char *full = path_join(recordRoot, copied.files[i]);
      char *bkp = path_join(bkdir, copied.files[i]);
      file_delete(full);
      if (path_exists(bkp)) {
        char *bd = path_dirname(full);
        path_mkdirs(bd);
        CopyFileW(u8_to_w(bkp), u8_to_w(full), FALSE);
        free(bd);
      }
      free(full); free(bkp);
    }
    free(bkdir);
    cJSON_Delete(files); cJSON_Delete(dirs); sl_free(&copied);
    iunlock();
    remove_tree(stage); free(stage); free(content); free(base); free(root); free(pkgName);
    return 0;
  }

  cJSON *guids = cJSON_CreateArray();
  scan_guids(recordRoot, files, guids);
  cJSON *masters = cJSON_CreateArray();
  scan_bethesda(recordRoot, files, masters);
  cJSON *modinfo = cJSON_CreateObject();
  scan_modinfo(recordRoot, files, modinfo);
  if (!cJSON_GetArraySize(modinfo)) { cJSON_Delete(modinfo); modinfo = cJSON_CreateNull(); }

  cJSON *rec = cJSON_CreateObject();
  cJSON_AddStringToObject(rec, "installId", installId);
  cJSON_AddStringToObject(rec, "source", source ? source : "manual");
  cJSON_AddStringToObject(rec, "packageId", pkgId ? pkgId : "");
  cJSON_AddStringToObject(rec, "version", version ? version : "");
  cJSON_AddStringToObject(rec, "root", recordRoot);
  cJSON_AddStringToObject(rec, "mode", mode);
  cJSON_AddNumberToObject(rec, "installedAt", (double)now_ms());
  cJSON_AddBoolToObject(rec, "enabled", 1);
  cJSON_AddStringToObject(rec, "archive", zip);
  cJSON_AddItemToObject(rec, "files", files);
  cJSON_AddItemToObject(rec, "dirs", dirs);
  cJSON_AddItemToObject(rec, "guids", guids);
  cJSON_AddItemToObject(rec, "masters", masters);
  cJSON_AddItemToObject(rec, "modInfo", modinfo);
  cJSON *deps = cJSON_CreateArray();
  cJSON *vers = mods_json_get(pkg, "versions");
  cJSON *v = NULL;
  cJSON_ArrayForEach(v, vers) {
    if (!strcmp(mods_jstr(v, "version", ""), version ? version : "")) {
      cJSON *d = mods_json_get(v, "dependencies");
      if (cJSON_IsArray(d)) { cJSON_Delete(deps); deps = cJSON_Duplicate(d, 1); }
      break;
    }
  }
  cJSON_AddItemToObject(rec, "dependencies", deps);
  cJSON_AddBoolToObject(rec, "unmanaged", 0);
  cJSON *grec = load_installed(t->gameId);
  cJSON_AddItemToArray(mods_json_get(grec, "items"), rec);
  save_installed(t->gameId, grec);
  cJSON_Delete(grec);
  iunlock();

  remove_tree(stage);
  free(stage); free(content); free(base); free(root); free(pkgName);
  return 1;
}

/* ---------------- 线程 ---------------- */
static void *task_thread(void *p) {
  ModTask *t = (ModTask *)p;
  char *zip = NULL;
  int ok = 0;
  char *err = NULL;

  qlock();
  int stopped = t->stop;
  int canceled = !strcmp(t->state, "canceled");
  qunlock();
  if (stopped) {
    task_set(t, canceled ? "canceled" : "paused", "");
    qlock(); t->running = 0; queue_save_locked(); task_emit(t); qunlock();
    queue_pump();
    return 0;
  }

  qlock(); snprintf(t->state, sizeof(t->state), "downloading"); qunlock();
  task_set(t, "downloading", "");

  if (!strcmp(t->mode, "manual")) {
    zip = xstrdup(t->file);
    task_set(t, "verifying", "");
  } else {
    char *fname = (char *)xmalloc(strlen(t->taskId) + 8);
    sprintf(fname, "%s.zip", t->taskId);
    char *dest = path_join(mods_data("downloads"), fname);
    free(fname);
    if (http_download(t, dest)) {
      zip = dest;
      task_set(t, "verifying", "");
    } else {
      qlock();
      int isCanceled = !strcmp(t->state, "canceled");
      if (t->stop) snprintf(t->state, sizeof(t->state), isCanceled ? "canceled" : "paused");
      else snprintf(t->state, sizeof(t->state), "error");
      task_emit(t);
      queue_save_locked();
      qunlock();
      free(dest);
      goto done;
    }
  }

  if (!strcmp(t->mode, "folder")) {
    task_set(t, "done", "");
    goto done;
  }

  /* 找目录里的包信息（只用于记录依赖/workshopId） */
  cJSON *pkg = NULL;
  {
    CatalogRef ref = catalog_load(t->gameId, t->source, t->gameKey, NULL);
    if (ref.index) {
      cJSON *found = catalog_find(ref.index, t->packageId);
      if (found) pkg = cJSON_Duplicate(found, 1);
    }
  }
  if (!install_archive(t, zip, t->source, t->packageId, t->version, pkg, &err)) {
    task_set(t, "error", err ? err : "安装失败");
    free(err);
    cJSON_Delete(pkg);
    goto done;
  }
  cJSON_Delete(pkg);
  task_set(t, "done", "");
  installed_changed(t->gameId, t->installId, "install");
  ok = 1;

done:
  if (zip && strcmp(t->mode, "manual")) {
    int keep = 0;
    cJSON *s = mods_settings();
    keep = json_bool(s, "keepArchive", 0);
    cJSON_Delete(s);
    if (!keep && ok) file_delete(zip);
  }
  free(zip);
  qlock(); t->running = 0; queue_save_locked(); task_emit(t); qunlock();
  queue_pump();
  return 0;
}

/* ============================================================
 *  队列 API
 * ============================================================ */
char *queue_start(const char *gameId, const char *source, const char *gameKey,
                  const char *packageId, const char *version, const char *mode,
                  int confirmed, char **err) {
  if (err) *err = NULL;
  if (!gameId || !*gameId || !packageId || !*packageId) {
    if (err) *err = mods_dup("缺少游戏或模组 id");
    return NULL;
  }
  if (!strcmp(source, "smods")) {
    if (err) *err = mods_dup("Smods 快照不提供自动下载；请用「打开来源页」或拖入安装包");
    return NULL;
  }
  if (strcmp(mode, "folder") && strcmp(mode, "install")) mode = "install";

  CatalogRef ref = catalog_load(gameId, source, gameKey, err);
  if (!ref.index) { if (err && !*err) *err = mods_dup("目录还没同步"); return NULL; }
  cJSON *pkg = catalog_find(ref.index, packageId);
  if (!pkg) { if (err) *err = mods_dup("目录里没有这个包，请刷新后重试"); return NULL; }
  char *url = NULL; int64_t size = 0;
  if (!thunderstore_resolve(gameKey, pkg, version, &url, &size, err)) return NULL;

  if (!strcmp(mode, "install")) {
    cJSON *groot = games_root();
    cJSON *gj = games_find(groot, gameId);
    if (!gj) { cJSON_Delete(groot); free(url); if (err) *err = mods_dup("游戏不存在"); return NULL; }
    GameInfo g; game_info(gj, &g); cJSON_Delete(groot);
    char *root = NULL; char *terr = NULL;
    if (!mods_target(&g, &root, NULL, &terr)) {
      free(url);
      if (err) *err = mods_dup(terr ? terr : "还没有 MOD 目录");
      free(terr);
      return NULL;
    }
    free(root); free(terr);
  }

  ModTask *t = (ModTask *)xcalloc(1, sizeof(ModTask));
  char *id = new_task_id("dl");
  snprintf(t->taskId, sizeof(t->taskId), "%s", id);
  free(id);
  snprintf(t->gameId, sizeof(t->gameId), "%s", gameId);
  snprintf(t->source, sizeof(t->source), "%s", source);
  snprintf(t->gameKey, sizeof(t->gameKey), "%s", gameKey);
  snprintf(t->packageId, sizeof(t->packageId), "%s", packageId);
  snprintf(t->version, sizeof(t->version), "%s", version ? version : "");
  snprintf(t->mode, sizeof(t->mode), "%s", mode);
  snprintf(t->state, sizeof(t->state), "queued");
  snprintf(t->url, sizeof(t->url), "%s", url);
  t->total = size;
  t->createdAt = now_ms();
  t->confirmed = confirmed;
  free(url);

  qlock();
  t->next = g_tasks; g_tasks = t;
  queue_save_locked();
  task_emit(t);
  qunlock();
  queue_pump();
  return mods_dup(t->taskId);
}

char *import_start(const char *gameId, const char *path, char **err) {
  if (err) *err = NULL;
  if (!gameId || !*gameId) { if (err) *err = mods_dup("缺少 gameId"); return NULL; }
  if (!path || !path_exists(path)) { if (err) *err = mods_dup("文件不存在"); return NULL; }
  cJSON *groot = games_root();
  cJSON *gj = games_find(groot, gameId);
  if (!gj) { cJSON_Delete(groot); if (err) *err = mods_dup("游戏不存在"); return NULL; }
  GameInfo g; game_info(gj, &g); cJSON_Delete(groot);
  char *root = NULL; char *terr = NULL;
  if (!mods_target(&g, &root, NULL, &terr)) {
    if (err) *err = mods_dup(terr ? terr : "还没有 MOD 目录");
    free(terr); return NULL;
  }
  free(root); free(terr);

  ModTask *t = (ModTask *)xcalloc(1, sizeof(ModTask));
  char *id = new_task_id("imp");
  snprintf(t->taskId, sizeof(t->taskId), "%s", id); free(id);
  snprintf(t->gameId, sizeof(t->gameId), "%s", gameId);
  snprintf(t->source, sizeof(t->source), "manual");
  snprintf(t->packageId, sizeof(t->packageId), "%s", path_basename(path));
  snprintf(t->version, sizeof(t->version), "local");
  snprintf(t->mode, sizeof(t->mode), "manual");
  snprintf(t->state, sizeof(t->state), "queued");
  snprintf(t->file, sizeof(t->file), "%s", path);
  t->createdAt = now_ms();
  qlock(); t->next = g_tasks; g_tasks = t; queue_save_locked(); task_emit(t); qunlock();
  queue_pump();
  return mods_dup(t->taskId);
}

cJSON *queue_json(void) {
  qlock();
  cJSON *arr = cJSON_CreateArray();
  for (ModTask *t = g_tasks; t; t = t->next) cJSON_AddItemToArray(arr, task_json(t));
  qunlock();
  cJSON *o = cJSON_CreateObject();
  cJSON_AddItemToObject(o, "tasks", arr);
  return o;
}

cJSON *queue_action(const char *taskId, const char *action, char **err) {
  if (err) *err = NULL;
  if (!taskId || !action) { if (err) *err = mods_dup("缺少任务或动作"); return NULL; }
  qlock();
  ModTask *t = task_find(taskId);
  if (!t) { qunlock(); if (err) *err = mods_dup("没有这个任务"); return NULL; }
  if (!strcmp(action, "pause")) {
    if (!strcmp(t->state, "downloading")) t->stop = 1;
    else if (!strcmp(t->state, "queued")) snprintf(t->state, sizeof(t->state), "paused");
  } else if (!strcmp(action, "cancel")) {
    t->stop = 1;
    snprintf(t->state, sizeof(t->state), "canceled");
    if (strcmp(t->mode, "manual")) {
      char *base = mods_data("downloads");
      char *zip = (char *)xmalloc(strlen(t->taskId) + 8);
      char *part = (char *)xmalloc(strlen(t->taskId) + 16);
      sprintf(zip, "%s.zip", t->taskId);
      sprintf(part, "%s.zip.part", t->taskId);
      char *f1 = path_join(base, zip), *f2 = path_join(base, part);
      file_delete(f1); file_delete(f2);
      free(f1); free(f2); free(zip); free(part); free(base);
    }
  } else if (!strcmp(action, "resume")) {
    if (!strcmp(t->state, "paused") || !strcmp(t->state, "error") || !strcmp(t->state, "canceled")) {
      t->stop = 0;
      snprintf(t->state, sizeof(t->state), "queued");
      t->error[0] = 0;
    }
  } else if (!strcmp(action, "retry")) {
    t->stop = 0;
    snprintf(t->state, sizeof(t->state), "queued");
    t->error[0] = 0;
    t->received = 0;
  } else if (!strcmp(action, "remove")) {
    if (t->running) { qunlock(); if (err) *err = mods_dup("任务正在运行，不能移除"); return NULL; }
    /* 保留节点（线程可能还握着指针），只标成 removed */
    snprintf(t->state, sizeof(t->state), "removed");
  } else {
    qunlock(); if (err) *err = mods_dup("不支持的动作"); return NULL;
  }
  cJSON *o = task_json(t);
  queue_save_locked();
  qunlock();
  queue_pump();
  return o;
}

/* ============================================================
 *  已安装
 * ============================================================ */
static int64_t dir_size(const char *path, int depth) {
  if (depth > 12) return 0;
  char *pat = path_join(path, "*");
  wchar_t *wp = u8_to_w(pat);
  WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wp, &fd);
  free(wp); free(pat);
  if (h == INVALID_HANDLE_VALUE) return file_size(path);
  int64_t total = 0;
  do {
    if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
    char *child = path_join(path, w_to_u8(fd.cFileName));
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) total += dir_size(child, depth + 1);
    else total += ((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    free(child);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return total;
}

cJSON *installed_find(const char *gameId, const char *installId) {
  (void)gameId; (void)installId;
  return NULL; /* 由调用方遍历 */
}

cJSON *installed_json(const char *gameId) {
  cJSON *out = cJSON_CreateObject();
  cJSON *itemsOut = cJSON_CreateArray();
  cJSON *grec = load_installed(gameId);
  cJSON *items = mods_json_get(grec, "items");
  int managed = 0, enabled = 0;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, items) {
    cJSON *o = cJSON_Duplicate(it, 1);
    int64_t sz = 0;
    cJSON *fs = mods_json_get(it, "files");
    cJSON *f = NULL;
    cJSON_ArrayForEach(f, fs) sz += mods_jint(f, "size", 0);
    cJSON_AddNumberToObject(o, "size", (double)sz);
    cJSON_AddBoolToObject(o, "unmanaged", 0);
    cJSON_AddBoolToObject(o, "toggleable",
                          !strcmp(mods_jstr(it, "mode", ""), "mod-dir"));
    const char *root = mods_jstr(it, "root", "");
    const char *rel = "";
    cJSON *first = cJSON_GetArrayItem(fs, 0);
    if (first) rel = mods_jstr(first, "rel", "");
    char *top = rel && *rel ? top_component(rel) : mods_safe_name(mods_jstr(it, "packageId", "mod"));
    char *path = top ? path_join(root, top) : xstrdup(root);
    if (top && !json_bool(it, "enabled", 1)) {
      char *pd = (char *)xmalloc(strlen(path) + 10);
      sprintf(pd, "%s.disabled", path);
      if (!path_exists(path) && path_exists(pd)) { free(path); path = pd; }
      else free(pd);
    }
    cJSON_AddStringToObject(o, "path", path);
    free(path); free(top);
    cJSON_AddItemToArray(itemsOut, o);
    managed++;
    if (json_bool(it, "enabled", 1)) enabled++;
  }

  /* 扫描未纳入清单的本地项 */
  int unmanaged = 0;
  cJSON *groot = games_root();
  cJSON *gj = games_find(groot, gameId);
  if (gj) {
    GameInfo g; game_info(gj, &g);
    if (g.modDir[0] && path_is_dir(g.modDir)) {
      char *pat = path_join(g.modDir, "*");
      wchar_t *wp = u8_to_w(pat);
      WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(wp, &fd);
      free(wp); free(pat);
      if (h != INVALID_HANDLE_VALUE) {
        do {
          if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
          char *name = w_to_u8(fd.cFileName);
          if (name[0] == '.') { free(name); continue; }
          int known = 0;
          char baseName[512];
          snprintf(baseName, sizeof(baseName), "%s", name);
          if (mods_ends_ci(baseName, ".disabled")) baseName[strlen(baseName) - 9] = 0;
          cJSON *m = NULL;
          cJSON_ArrayForEach(m, itemsOut) {
            const char *p = mods_jstr(m, "path", "");
            char pb[512];
            snprintf(pb, sizeof(pb), "%s", p ? path_basename(p) : "");
            if (mods_ends_ci(pb, ".disabled")) pb[strlen(pb) - 9] = 0;
            if (pb[0] && !_stricmp(pb, baseName)) { known = 1; break; }
          }
          if (!known) {
            cJSON *o = cJSON_CreateObject();
            char disp[512]; snprintf(disp, sizeof(disp), "%s", name);
            int disabled = mods_ends_ci(disp, ".disabled");
            if (disabled) disp[strlen(disp) - 9] = 0;
            cJSON_AddStringToObject(o, "installId", "");
            cJSON_AddStringToObject(o, "source", "local");
            cJSON_AddStringToObject(o, "packageId", disp);
            cJSON_AddStringToObject(o, "version", "");
            cJSON_AddStringToObject(o, "root", g.modDir);
            cJSON_AddStringToObject(o, "mode", "mod-dir");
            cJSON_AddStringToObject(o, "packageName", disp);
            cJSON_AddBoolToObject(o, "enabled", disabled ? 0 : 1);
            cJSON_AddBoolToObject(o, "toggleable", (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0);
            char *full = path_join(g.modDir, name);
            int64_t sz = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? dir_size(full, 0)
                          : (((int64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
            cJSON_AddNumberToObject(o, "size", (double)sz);
            cJSON_AddStringToObject(o, "path", full);
            cJSON_AddBoolToObject(o, "unmanaged", 1);
            cJSON_AddItemToArray(itemsOut, o);
            free(full);
            unmanaged++;
          }
          free(name);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
      }
    }
  }
  cJSON_Delete(groot);
  cJSON_Delete(grec);

  cJSON_AddItemToObject(out, "items", itemsOut);
  cJSON *counts = cJSON_CreateObject();
  cJSON_AddNumberToObject(counts, "managed", managed);
  cJSON_AddNumberToObject(counts, "unmanaged", unmanaged);
  cJSON_AddNumberToObject(counts, "enabled", enabled);
  cJSON_AddNumberToObject(counts, "total", managed + unmanaged);
  cJSON_AddItemToObject(out, "counts", counts);
  return out;
}

int installed_toggle(const char *gameId, const char *installId, int on, char **err) {
  if (err) *err = NULL;
  cJSON *grec = load_installed(gameId);
  cJSON *items = mods_json_get(grec, "items");
  cJSON *it = NULL;
  int ok = 0;
  cJSON_ArrayForEach(it, items) {
    if (strcmp(mods_jstr(it, "installId", ""), installId)) continue;
    if (strcmp(mods_jstr(it, "mode", ""), "mod-dir")) {
      if (err) *err = mods_dup("这种安装方式不支持一键停用");
      break;
    }
    cJSON *fs = mods_json_get(it, "files");
    cJSON *f = cJSON_GetArrayItem(fs, 0);
    if (!f) { if (err) *err = mods_dup("安装记录里没有文件"); break; }
    char *top = top_component(mods_jstr(f, "rel", ""));
    char *p = path_join(mods_jstr(it, "root", ""), top);
    char *pd = (char *)xmalloc(strlen(p) + 10);
    sprintf(pd, "%s.disabled", p);
    int pExists = path_exists(p), pdExists = path_exists(pd);
    if (pExists && pdExists) {
      if (err) *err = mods_dup("同时存在启用/停用两个目录，请先在资源管理器里处理掉一个");
      free(p); free(pd); free(top);
      break;
    }
    if (on) {
      if (pExists) { ok = 1; }                 /* 已经启用 */
      else if (pdExists) ok = MoveFileExW(u8_to_w(pd), u8_to_w(p), MOVEFILE_REPLACE_EXISTING) ? 1 : 0;
    } else {
      if (!pExists && pdExists) { ok = 1; }    /* 已经停用 */
      else if (pExists) ok = MoveFileExW(u8_to_w(p), u8_to_w(pd), MOVEFILE_REPLACE_EXISTING) ? 1 : 0;
    }
    if (!ok && err && !*err) *err = mods_dup("改名失败（文件被占用或目录不存在）");
    if (ok) {
      json_set_bool(it, "enabled", on ? 1 : 0);
      save_installed(gameId, grec);
      installed_changed(gameId, installId, "toggle");
    }
    free(p); free(pd); free(top);
    break;
  }
  cJSON_Delete(grec);
  if (!ok && err && !*err) *err = mods_dup("没有找到这条安装记录");
  return ok;
}

int installed_uninstall(const char *gameId, const char *installId, char **err) {
  if (err) *err = NULL;
  cJSON *grec = load_installed(gameId);
  cJSON *items = mods_json_get(grec, "items");
  cJSON *it = NULL;
  int found = 0, failed = 0;
  char rootCopy[1024] = "";
  cJSON *dirsAll = cJSON_CreateArray();
  for (int i = 0; i < cJSON_GetArraySize(items); i++) {
    it = cJSON_GetArrayItem(items, i);
    if (strcmp(mods_jstr(it, "installId", ""), installId)) continue;
    found = 1;
    const char *root = mods_jstr(it, "root", "");
    snprintf(rootCopy, sizeof(rootCopy), "%s", root);
    cJSON *fs = mods_json_get(it, "files");
    /* 停用状态（目录带 .disabled）先改回正常名字，后面按清单删 */
    cJSON *first = cJSON_GetArrayItem(fs, 0);
    if (first) {
      char *top = top_component(mods_jstr(first, "rel", ""));
      char *normal = path_join(root, top);
      char *dis = (char *)xmalloc(strlen(normal) + 10);
      sprintf(dis, "%s.disabled", normal);
      if (!path_exists(normal) && path_exists(dis)) MoveFileExW(u8_to_w(dis), u8_to_w(normal), MOVEFILE_REPLACE_EXISTING);
      free(normal); free(dis); free(top);
    }
    cJSON *f = NULL;
    cJSON_ArrayForEach(f, fs) {
      const char *rel = mods_jstr(f, "rel", "");
      char *full = path_join(root, rel);
      if (!mods_path_within(root, full)) { free(full); failed++; continue; }
      if (path_exists(full) && !file_delete(full)) failed++;
      free(full);
    }
    cJSON *ds = mods_json_get(it, "dirs");
    cJSON *d = NULL;
    cJSON_ArrayForEach(d, ds) if (cJSON_IsString(d)) cJSON_AddItemToArray(dirsAll, cJSON_CreateString(d->valuestring));
    break;
  }
  /* 删空目录：深的先删，删不掉（非空）就跳过 */
  if (found && rootCopy[0] && cJSON_GetArraySize(dirsAll) > 0) {
    int dn = cJSON_GetArraySize(dirsAll);
    char **dirs = (char **)xcalloc((size_t)dn, sizeof(char *));
    for (int i = 0; i < dn; i++) {
      cJSON *dv = cJSON_GetArrayItem(dirsAll, i);
      dirs[i] = path_join(rootCopy, (cJSON_IsString(dv) && dv->valuestring) ? dv->valuestring : "");
    }
    for (int i = 0; i < dn; i++) {
      for (int j = i + 1; j < dn; j++) {
        if (strlen(dirs[j]) > strlen(dirs[i])) { char *t = dirs[i]; dirs[i] = dirs[j]; dirs[j] = t; }
      }
    }
    for (int i = 0; i < dn; i++) { RemoveDirectoryW(u8_to_w(dirs[i])); free(dirs[i]); }
    free(dirs);
  }
  if (found) {
    cJSON *keep = cJSON_CreateArray();
    cJSON_ArrayForEach(it, items) {
      if (strcmp(mods_jstr(it, "installId", ""), installId))
        cJSON_AddItemToArray(keep, cJSON_Duplicate(it, 1));
    }
    cJSON_DeleteItemFromObjectCaseSensitive(grec, "items");
    cJSON_AddItemToObject(grec, "items", keep);
    save_installed(gameId, grec);
    installed_changed(gameId, installId, "uninstall");
  }
  cJSON_Delete(dirsAll);
  cJSON_Delete(grec);
  if (!found) { if (err) *err = mods_dup("没有找到这条安装记录"); return 0; }
  if (failed) { if (err) *err = mods_dup("有文件没能删除（可能被游戏占用）"); return 0; }
  return 1;
}

void installed_changed(const char *gameId, const char *installId, const char *action) {
  cJSON *ev = cJSON_CreateObject();
  cJSON_AddStringToObject(ev, "gameId", gameId ? gameId : "");
  cJSON_AddStringToObject(ev, "installId", installId ? installId : "");
  cJSON_AddStringToObject(ev, "action", action ? action : "");
  mods_emit("installed", ev);
  mods_emit_json("conflict", "{}");
}
