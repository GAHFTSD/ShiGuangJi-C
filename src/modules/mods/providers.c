/* ============================================================
 * 拾光集 · 源适配：Thunderstore / Smods 快照 / 同步状态
 * ============================================================ */
#include "mods.h"

/* ---------------- HTTP ---------------- */
int http_get_text(const char *url, int timeout_ms, ModHttp *out) {
  memset(out, 0, sizeof(*out));
  if (!g_host || !g_host->http_request) { out->error = mods_dup("宿主没有 HTTP 能力"); return 0; }
  size_t len = 0;
  int status = 0;
  char headers[256];
  snprintf(headers, sizeof(headers), "User-Agent: %s\r\nAccept: application/json\r\n", MODS_UA);
  char *body = g_host->http_request("GET", url, headers, NULL, 0, timeout_ms, &status, &len);
  out->status = status;
  if (!body) { out->error = mods_dup("网络请求失败（超时/DNS/TLS）"); return 0; }
  out->body = body;
  if (status >= 400) {
    char m[128];
    snprintf(m, sizeof(m), "服务器返回 HTTP %d", status);
    out->error = mods_dup(m);
    return 0;
  }
  return 1;
}

void http_free(ModHttp *r) {
  if (!r) return;
  if (r->body && g_host && g_host->dealloc) g_host->dealloc(r->body);
  free(r->error);
  memset(r, 0, sizeof(*r));
}

/* ---------------- 同步状态 ---------------- */
typedef struct {
  char key[256];
  int active;
  char phase[24];
  int count;
  char error[512];
  int64_t syncedAt;
} SyncSlot;

static SyncSlot g_sync[8];

static SyncSlot *sync_slot_find(const char *key, int create) {
  for (int i = 0; i < 8; i++) if (g_sync[i].key[0] && !strcmp(g_sync[i].key, key)) return &g_sync[i];
  if (!create) return NULL;
  for (int i = 0; i < 8; i++) {
    if (!g_sync[i].active && !g_sync[i].key[0]) {
      snprintf(g_sync[i].key, sizeof(g_sync[i].key), "%s", key);
      return &g_sync[i];
    }
  }
  for (int i = 0; i < 8; i++) if (!g_sync[i].active) {
    snprintf(g_sync[i].key, sizeof(g_sync[i].key), "%s", key);
    memset(&g_sync[i].phase, 0, sizeof(g_sync[i].phase));
    g_sync[i].count = 0; g_sync[i].error[0] = 0; g_sync[i].syncedAt = 0;
    return &g_sync[i];
  }
  return NULL;
}

static void sync_set(const char *key, int active, const char *phase, int count, const char *error) {
  mods_enter();
  SyncSlot *s = sync_slot_find(key, 1);
  if (s) {
    s->active = active;
    if (phase) snprintf(s->phase, sizeof(s->phase), "%s", phase);
    if (count >= 0) s->count = count;
    if (error) snprintf(s->error, sizeof(s->error), "%s", error);
    if (!active) s->syncedAt = now_ms();
  }
  mods_leave();
}

static void sync_emit(const char *gameId, const char *source, const char *key, const char *phase,
                      int count, const char *error) {
  cJSON *ev = cJSON_CreateObject();
  cJSON_AddStringToObject(ev, "gameId", gameId);
  cJSON_AddStringToObject(ev, "source", source);
  cJSON_AddStringToObject(ev, "phase", phase);
  cJSON_AddNumberToObject(ev, "count", count);
  if (error) cJSON_AddStringToObject(ev, "error", error);
  mods_emit("sync", ev);
  (void)key;
}

cJSON *sync_status(const char *gameId, const char *source) {
  cJSON *o = cJSON_CreateObject();
  char key[256]; snprintf(key, sizeof(key), "%s|%s", gameId ? gameId : "", source ? source : "");
  int active = 0, count = 0; char phase[24] = "idle", error[512] = ""; int64_t at = 0;
  mods_enter();
  SyncSlot *s = sync_slot_find(key, 0);
  if (s) {
    active = s->active; count = s->count; at = s->syncedAt;
    snprintf(phase, sizeof(phase), "%s", s->phase[0] ? s->phase : "idle");
    snprintf(error, sizeof(error), "%s", s->error);
  }
  mods_leave();
  cJSON_AddBoolToObject(o, "active", active);
  cJSON_AddStringToObject(o, "phase", phase);
  cJSON_AddNumberToObject(o, "count", count);
  cJSON_AddStringToObject(o, "error", error);
  cJSON_AddNumberToObject(o, "syncedAt", (double)at);
  return o;
}

/* ---------------- Thunderstore ---------------- */
static const char *jstr(cJSON *o, const char *k, const char *d) { return json_str(o, k, d); }

typedef struct { cJSON *v; const char *date; } VerRef;

static int cmp_ver(const void *a, const void *b) {
  const VerRef *x = (const VerRef *)a, *y = (const VerRef *)b;
  return strcmp(y->date ? y->date : "", x->date ? x->date : "");
}

static cJSON *normalize_package(cJSON *p, const char *gameKey) {
  const char *full = jstr(p, "full_name", "");
  if (!full[0]) return NULL;
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "packageId", full);
  cJSON_AddStringToObject(o, "name", jstr(p, "name", full));
  cJSON_AddStringToObject(o, "owner", jstr(p, "owner", ""));
  cJSON_AddStringToObject(o, "pageUrl", jstr(p, "package_url", ""));
  cJSON_AddStringToObject(o, "source", "thunderstore");
  cJSON_AddStringToObject(o, "gameKey", gameKey);
  cJSON_AddStringToObject(o, "updatedAt", jstr(p, "date_updated", ""));
  cJSON_AddStringToObject(o, "createdAt", jstr(p, "date_created", ""));
  cJSON_AddNumberToObject(o, "rating", json_num(p, "rating_score", 0));
  cJSON_AddBoolToObject(o, "deprecated", json_bool(p, "is_deprecated", 0));
  cJSON_AddBoolToObject(o, "nsfw", json_bool(p, "has_nsfw_content", 0));
  cJSON *cats = cJSON_GetObjectItemCaseSensitive(p, "categories");
  cJSON_AddItemToObject(o, "categories", cJSON_IsArray(cats) ? cJSON_Duplicate(cats, 1) : cJSON_CreateArray());

  cJSON *vers = cJSON_GetObjectItemCaseSensitive(p, "versions");
  int nv = cJSON_IsArray(vers) ? cJSON_GetArraySize(vers) : 0;
  VerRef *refs = (VerRef *)xmalloc(sizeof(VerRef) * (size_t)(nv > 0 ? nv : 1));
  int nr = 0;
  cJSON *v = NULL;
  cJSON_ArrayForEach(v, vers) {
    if (!cJSON_IsObject(v)) continue;
    if (!json_bool(v, "is_active", 1)) continue;
    refs[nr].v = v;
    refs[nr].date = jstr(v, "date_created", "");
    nr++;
  }
  if (nr == 0) {
    /* 全部被标成 inactive（极少见）：至少留一个，别让条目消失 */
    cJSON_ArrayForEach(v, vers) {
      if (!cJSON_IsObject(v)) continue;
      refs[nr].v = v; refs[nr].date = jstr(v, "date_created", ""); nr++;
      if (nr >= 1) break;
    }
  }
  if (nr > 1) qsort(refs, (size_t)nr, sizeof(VerRef), cmp_ver);
  const char *desc = nr > 0 ? jstr(refs[0].v, "description", "") : jstr(p, "description", "");

  cJSON *outv = cJSON_CreateArray();
  cJSON *latest = cJSON_CreateObject();
  for (int i = 0; i < nr && i < 8; i++) {
    cJSON *src = refs[i].v;
    cJSON *nv2 = cJSON_CreateObject();
    const char *vn = jstr(src, "version_number", "");
    cJSON_AddStringToObject(nv2, "version", vn);
    cJSON_AddStringToObject(nv2, "fullName", jstr(src, "full_name", ""));
    cJSON_AddStringToObject(nv2, "downloadUrl", jstr(src, "download_url", ""));
    cJSON_AddNumberToObject(nv2, "fileSize", json_num(src, "file_size", 0));
    cJSON_AddStringToObject(nv2, "dateCreated", jstr(src, "date_created", ""));
    cJSON *deps = cJSON_GetObjectItemCaseSensitive(src, "dependencies");
    cJSON_AddItemToObject(nv2, "dependencies", cJSON_IsArray(deps) ? cJSON_Duplicate(deps, 1) : cJSON_CreateArray());
    cJSON_AddStringToObject(nv2, "websiteUrl", jstr(src, "website_url", ""));
    cJSON_AddBoolToObject(nv2, "active", json_bool(src, "is_active", 1));
    cJSON_AddItemToArray(outv, nv2);
    if (i == 0) {
      cJSON_AddStringToObject(latest, "version", vn);
      cJSON_AddStringToObject(latest, "downloadUrl", jstr(src, "download_url", ""));
      cJSON_AddNumberToObject(latest, "fileSize", json_num(src, "file_size", 0));
      cJSON_AddStringToObject(latest, "icon", jstr(src, "icon", ""));
      cJSON_AddStringToObject(latest, "dateCreated", jstr(src, "date_created", ""));
      cJSON_AddNumberToObject(latest, "downloads", json_num(src, "downloads", 0));
    }
  }
  free(refs);
  cJSON_AddItemToObject(o, "versions", outv);
  cJSON_AddItemToObject(o, "latest", latest);
  cJSON_AddStringToObject(o, "latestVersion", jstr(latest, "version", ""));
  cJSON_AddNumberToObject(o, "downloads", json_num(latest, "downloads", 0));
  cJSON_AddStringToObject(o, "description", desc);
  cJSON *icon = cJSON_CreateObject();
  cJSON_AddStringToObject(icon, "remote", jstr(latest, "icon", ""));
  cJSON_AddStringToObject(icon, "local", "");
  cJSON_AddItemToObject(o, "icon", icon);
  cJSON *req = cJSON_CreateArray();
  cJSON *lvd = cJSON_GetObjectItemCaseSensitive(latest, "version");
  (void)lvd;
  cJSON *firstv = cJSON_GetArrayItem(outv, 0);
  cJSON *firstdeps = mods_json_get(firstv, "dependencies");
  if (cJSON_IsArray(firstdeps)) {
    cJSON *d = NULL;
    cJSON_ArrayForEach(d, firstdeps) if (cJSON_IsString(d)) cJSON_AddItemToArray(req, cJSON_CreateString(d->valuestring));
  }
  cJSON_AddItemToObject(o, "requires", req);
  cJSON_AddItemToObject(o, "conflictsWith", cJSON_CreateArray());
  cJSON_AddItemToObject(o, "loadAfter", cJSON_CreateArray());
  cJSON_AddItemToObject(o, "loadBefore", cJSON_CreateArray());
  cJSON_AddItemToObject(o, "gameVersionRange", cJSON_CreateNull());
  cJSON_AddItemToObject(o, "installLayout", cJSON_CreateNull());
  return o;
}

int thunderstore_sync(const char *community, const char *gameKey, int *count, char **err) {
  if (err) *err = NULL;
  char *enc = url_encode(community);
  char url[1024];
  snprintf(url, sizeof(url), "https://thunderstore.io/c/%s/api/v1/package/", enc ? enc : community);
  free(enc);
  ModHttp r;
  if (!http_get_text(url, 90000, &r)) {
    if (err) *err = mods_dup(r.error ? r.error : "同步失败");
    http_free(&r);
    return 0;
  }
  cJSON *arr = cJSON_Parse(r.body);
  http_free(&r);
  if (!cJSON_IsArray(arr)) {
    if (arr) cJSON_Delete(arr);
    if (err) *err = mods_dup("Thunderstore 返回的不是包列表（接口可能变了）");
    return 0;
  }
  cJSON *index = cJSON_CreateObject();
  cJSON_AddNumberToObject(index, "schemaVersion", MODS_SCHEMA);
  cJSON_AddStringToObject(index, "source", "thunderstore");
  cJSON_AddStringToObject(index, "gameKey", gameKey);
  cJSON *packages = cJSON_CreateArray();
  cJSON *p = NULL;
  int kept = 0;
  cJSON_ArrayForEach(p, arr) {
    cJSON *n = normalize_package(p, gameKey);
    if (n) { cJSON_AddItemToArray(packages, n); kept++; }
  }
  cJSON_AddItemToObject(index, "packages", packages);
  cJSON *meta = cJSON_CreateObject();
  cJSON_AddNumberToObject(meta, "schemaVersion", MODS_SCHEMA);
  cJSON_AddStringToObject(meta, "source", "thunderstore");
  cJSON_AddStringToObject(meta, "gameKey", gameKey);
  cJSON_AddNumberToObject(meta, "count", kept);
  cJSON_AddNumberToObject(meta, "syncedAt", (double)now_ms());
  int ok = catalog_save("thunderstore", gameKey, index, meta);
  cJSON_Delete(meta);
  cJSON_Delete(index);
  cJSON_Delete(arr);
  if (!ok) { if (err) *err = mods_dup("写目录失败（磁盘/权限）"); return 0; }
  if (count) *count = kept;
  return 1;
}

int thunderstore_detail(const char *community, const char *packageId, cJSON **out, char **err) {
  (void)community;
  if (err) *err = NULL;
  if (!packageId || !*packageId) { if (err) *err = mods_dup("缺少包 id"); return 0; }
  const char *dash = strchr(packageId, '-');
  if (!dash) { if (err) *err = mods_dup("包 id 格式应为 owner-name"); return 0; }
  char owner[128]; size_t on = (size_t)(dash - packageId);
  if (on >= sizeof(owner)) on = sizeof(owner) - 1;
  memcpy(owner, packageId, on); owner[on] = 0;
  char *eo = url_encode(owner), *en = url_encode(dash + 1);
  char url[1024];
  snprintf(url, sizeof(url), "https://thunderstore.io/api/experimental/package/%s/%s/", eo, en);
  free(eo); free(en);
  ModHttp r;
  if (!http_get_text(url, 30000, &r)) {
    if (err) *err = mods_dup(r.error ? r.error : "详情请求失败");
    http_free(&r);
    return 0;
  }
  cJSON *v = cJSON_Parse(r.body);
  http_free(&r);
  if (!cJSON_IsObject(v)) { if (v) cJSON_Delete(v); if (err) *err = mods_dup("详情格式不对"); return 0; }
  *out = v;
  return 1;
}

int thunderstore_resolve(const char *community, cJSON *pkg, const char *version,
                         char **url, int64_t *size, char **err) {
  (void)community;
  *url = NULL; if (size) *size = 0;
  if (err) *err = NULL;
  cJSON *vers = mods_json_get(pkg, "versions");
  cJSON *pick = NULL;
  cJSON *v = NULL;
  cJSON_ArrayForEach(v, vers) {
    if (!cJSON_IsObject(v)) continue;
    if (!version || !*version || !strcmp(jstr(v, "version", ""), version)) { pick = v; break; }
  }
  if (!pick) {
    if (err) *err = mods_dup("这个版本已经不在目录里了，请刷新后重试");
    return 0;
  }
  const char *u = jstr(pick, "downloadUrl", "");
  if (!mods_starts_ci(u, "https://") && !mods_starts_ci(u, "http://")) {
    if (err) *err = mods_dup("这条没有可用的下载地址");
    return 0;
  }
  *url = mods_dup(u);
  if (size) *size = (int64_t)json_num(pick, "fileSize", 0);
  return 1;
}

/* ---------------- 同步线程 ---------------- */
typedef struct {
  char gameId[64];
  char source[32];
  char key[192];
  int force;
} SyncJob;

static void *sync_thread(void *arg) {
  SyncJob *job = (SyncJob *)arg;
  char skey[256]; snprintf(skey, sizeof(skey), "%s|%s", job->gameId, job->source);
  sync_set(skey, 1, "fetch", -1, "");
  sync_emit(job->gameId, job->source, job->key, "fetch", -1, NULL);

  /* TTL：非强制时，7 天内不重复拉 */
  int fresh = 0; int metaCount = 0;
  if (!job->force) {
    char *mp = catalog_meta_path("thunderstore", job->key);
    cJSON *m = mods_read_json(mp);
    free(mp);
    if (m) {
      int64_t at = mods_jint(m, "syncedAt", 0);
      metaCount = (int)mods_jint(m, "count", 0);
      int64_t ttl = 7LL * 24 * 3600 * 1000;
      fresh = at > 0 && now_ms() - at < ttl;
      cJSON_Delete(m);
    }
  }
  if (fresh) {
    char phase[24];
    sync_set(skey, 0, "done", metaCount, "");
    sync_emit(job->gameId, job->source, job->key, "done", metaCount, NULL);
    snprintf(phase, sizeof(phase), "done");
    free(job);
    return NULL;
  }

  int count = 0; char *err = NULL;
  int ok = thunderstore_sync(job->key, job->key, &count, &err);
  if (ok) {
    sync_set(skey, 0, "done", count, "");
    sync_emit(job->gameId, job->source, job->key, "done", count, NULL);
  } else {
    sync_set(skey, 0, "error", -1, err ? err : "同步失败");
    sync_emit(job->gameId, job->source, job->key, "error", -1, err ? err : "同步失败");
  }
  free(err);
  free(job);
  return NULL;
}

char *sync_start(const char *gameId, const char *source, const char *key, int force, char **err) {
  if (err) *err = NULL;
  if (strcmp(source, "thunderstore")) { if (err) *err = mods_dup("这个源不支持同步"); return NULL; }
  char skey[256]; snprintf(skey, sizeof(skey), "%s|%s", gameId, source);
  mods_enter();
  SyncSlot *s = sync_slot_find(skey, 1);
  if (s && s->active) { mods_leave(); if (err) *err = mods_dup("这个源正在同步"); return NULL; }
  if (s) { s->active = 1; snprintf(s->phase, sizeof(s->phase), "queued"); s->error[0] = 0; }
  mods_leave();

  SyncJob *job = (SyncJob *)xcalloc(1, sizeof(SyncJob));
  snprintf(job->gameId, sizeof(job->gameId), "%s", gameId);
  snprintf(job->source, sizeof(job->source), "%s", source);
  snprintf(job->key, sizeof(job->key), "%s", key);
  job->force = force;
  if (!mods_start_worker(sync_thread, job)) {
    free(job);
    sync_set(skey, 0, "error", -1, "无法创建同步线程");
    if (err) *err = mods_dup("无法创建同步线程");
    return NULL;
  }
  static volatile LONG seq = 0;
  char *tid = (char *)xmalloc(48);
  snprintf(tid, 48, "sync_%ld_%ld", (long)GetCurrentProcessId(), (long)InterlockedIncrement(&seq));
  return tid;
}

/* ---------------- Smods 导入线程 ---------------- */
typedef struct {
  char gameId[64];
  char path[1024];
} SmodsJob;

static void *smods_thread(void *arg) {
  SmodsJob *job = (SmodsJob *)arg;
  char skey[256]; snprintf(skey, sizeof(skey), "%s|smods", job->gameId);
  sync_set(skey, 1, "importing", -1, "");
  sync_emit(job->gameId, "smods", job->gameId, "importing", -1, NULL);
  int count = 0; char *err = NULL;
  int ok = smods_import_file(job->gameId, job->path, &count, &err);
  if (ok) {
    /* 自动把这款游戏绑定到刚导入的快照 */
    cJSON *store = mods_store_root();
    cJSON *bindings = mods_json_get(store, "bindings");
    cJSON *bg = mods_json_get(bindings, job->gameId);
    if (!cJSON_IsObject(bg)) { bg = cJSON_CreateObject(); cJSON_AddItemToObject(bindings, job->gameId, bg); }
    json_set_str(bg, "smods", job->gameId);
    mods_store_save(store);
    sync_set(skey, 0, "done", count, "");
    sync_emit(job->gameId, "smods", job->gameId, "done", count, NULL);
  } else {
    sync_set(skey, 0, "error", -1, err ? err : "导入失败");
    sync_emit(job->gameId, "smods", job->gameId, "error", -1, err ? err : "导入失败");
  }
  free(err);
  free(job);
  return NULL;
}

char *smods_import_start(const char *gameId, const char *path, char **err) {
  if (err) *err = NULL;
  if (!gameId || !*gameId) { if (err) *err = mods_dup("缺少 gameId"); return NULL; }
  if (!path || !*path) { if (err) *err = mods_dup("没有选择快照文件"); return NULL; }
  if (!path_exists(path)) { if (err) *err = mods_dup("快照文件不存在"); return NULL; }
  char skey[256]; snprintf(skey, sizeof(skey), "%s|smods", gameId);
  mods_enter();
  SyncSlot *s = sync_slot_find(skey, 1);
  if (s && s->active) { mods_leave(); if (err) *err = mods_dup("正在导入，请稍候"); return NULL; }
  if (s) { s->active = 1; snprintf(s->phase, sizeof(s->phase), "importing"); s->error[0] = 0; }
  mods_leave();

  SmodsJob *job = (SmodsJob *)xcalloc(1, sizeof(SmodsJob));
  snprintf(job->gameId, sizeof(job->gameId), "%s", gameId);
  snprintf(job->path, sizeof(job->path), "%s", path);
  if (!mods_start_worker(smods_thread, job)) {
    free(job); sync_set(skey, 0, "error", -1, "无法创建导入线程");
    if (err) *err = mods_dup("无法创建导入线程");
    return NULL;
  }
  static volatile LONG seq2 = 0;
  char *tid = (char *)xmalloc(48);
  snprintf(tid, 48, "imp_%ld_%ld", (long)GetCurrentProcessId(), (long)InterlockedIncrement(&seq2));
  return tid;
}
