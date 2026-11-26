/* ============================================================
 * 拾光集 · MOD 模块 (mods.dll)
 * ------------------------------------------------------------
 * 官方「模组」插件：在线目录（Thunderstore / Smods 快照）、下载安装、
 * 已安装管理、冲突预警。游戏库与 MOD 目录仍归 games.dll，这里只读。
 *
 * 约定：
 *   · 频道前缀 mods:
 *   · 事件前缀 mod:mods:  （preload.js 只放行 mod: / plugin:）
 *   · invoke 必须快返回；网络 / 解压 / 安装都在工作线程
 * ============================================================ */
#include "mods.h"

static const char *g_manifest = NULL;
static const char *g_js = NULL;
static SgjModule g_mod;
static int g_inited = 0;

/* ============================================================
 *  基础工具
 * ============================================================ */
static CRITICAL_SECTION g_cs;
static int g_cs_init = 0;

void mods_enter(void) { EnterCriticalSection(&g_cs); }
void mods_leave(void) { LeaveCriticalSection(&g_cs); }

void mods_lock_init(void) {
  if (!g_cs_init) { InitializeCriticalSection(&g_cs); g_cs_init = 1; }
}

/* 事件必须是 mod:mods:*（preload.js 只放行 mod: / plugin: 前缀） */
void mods_emit(const char *suffix, cJSON *payload) {
  char ch[128];
  snprintf(ch, sizeof(ch), "mod:mods:%s", suffix ? suffix : "event");
  mod_emit(ch, payload);
}

void mods_emit_json(const char *suffix, const char *json) {
  char ch[128];
  snprintf(ch, sizeof(ch), "mod:mods:%s", suffix ? suffix : "event");
  mod_emit_json(ch, json ? json : "null");
}

char *mods_dup(const char *s) {
  if (!s) return NULL;
  size_t n = strlen(s);
  char *p = (char *)malloc(n + 1);
  if (p) memcpy(p, s, n + 1);
  return p;
}

char *mods_join3(const char *a, const char *b, const char *c) {
  Buf buf; buf_init(&buf);
  if (a && *a) buf_adds(&buf, a);
  if (b && *b) {
    if (buf.len && buf.p[buf.len - 1] != '\\' && buf.p[buf.len - 1] != '/') buf_addc(&buf, '\\');
    buf_adds(&buf, b);
  }
  if (c && *c) {
    if (buf.len && buf.p[buf.len - 1] != '\\' && buf.p[buf.len - 1] != '/') buf_addc(&buf, '\\');
    buf_adds(&buf, c);
  }
  return buf_take(&buf);
}

char *mods_game_file(const char *kind, const char *id) {
  char *dir = mods_data(kind);
  char *name = (char *)xmalloc(strlen(id) + 6);
  sprintf(name, "%s.json", id);
  char *p = path_join(dir, name);
  free(dir); free(name);
  return p;
}

char *mods_data(const char *sub) {
  char *base = mods_join3(mod_data_dir(), "mods", sub);
  return base;
}

char *mods_norm(const char *p) {
  if (!p) return xstrdup("");
  char *q = xstrdup(p);
  for (char *s = q; *s; s++) if (*s == '/') *s = '\\';
  size_t n = strlen(q);
  while (n > 3 && (q[n - 1] == '\\' || q[n - 1] == '/')) q[--n] = 0;
  return q;
}

int mods_starts_ci(const char *s, const char *prefix) {
  if (!s || !prefix) return 0;
  size_t n = strlen(prefix);
  if (strlen(s) < n) return 0;
  for (size_t i = 0; i < n; i++) if (tolower((unsigned char)s[i]) != tolower((unsigned char)prefix[i])) return 0;
  return 1;
}

int mods_ends_ci(const char *s, const char *suffix) {
  if (!s || !suffix) return 0;
  size_t n = strlen(s), m = strlen(suffix);
  if (n < m) return 0;
  return mods_starts_ci(s + n - m, suffix);
}

int mods_path_within(const char *root, const char *child) {
  if (!root || !*root || !child || !*child) return 0;
  char *r = mods_norm(root), *c = mods_norm(child);
  size_t n = strlen(r);
  int ok = mods_starts_ci(c, r) && (c[n] == 0 || c[n] == '\\');
  free(r); free(c);
  return ok;
}

char *mods_safe_name(const char *s) {
  if (!s || !*s) return xstrdup("mod");
  char *o = (char *)malloc(96);
  if (!o) return NULL;
  int j = 0;
  for (const char *p = s; *p && j < 80; p++) {
    unsigned char c = (unsigned char)*p;
    if (c < 32 || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
        c == '"' || c == '<' || c == '>' || c == '|') o[j++] = '_';
    else o[j++] = (char)c;
  }
  while (j > 0 && (o[j - 1] == ' ' || o[j - 1] == '.')) j--;
  if (j == 0) o[j++] = 'm';
  o[j] = 0;
  return o;
}

int64_t mods_now(void) { return now_ms(); }

char *mods_read_text(const char *path) { return file_read_text(path); }

int mods_write_json(const char *path, const cJSON *v) {
  char *t = cJSON_PrintUnformatted(v);
  if (!t) return 0;
  int ok = file_write_text_atomic(path, t);
  cJSON_free(t);
  return ok;
}

cJSON *mods_read_json(const char *path) {
  char *t = file_read_text(path);
  if (!t) return NULL;
  cJSON *v = cJSON_Parse(t);
  free(t);
  return v;
}

cJSON *mods_json_get(cJSON *o, const char *k) {
  return (o && cJSON_IsObject(o)) ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL;
}

const char *mods_jstr(cJSON *o, const char *k, const char *d) { return json_str(o, k, d); }

int64_t mods_jint(cJSON *o, const char *k, int64_t d) {
  cJSON *v = mods_json_get(o, k);
  if (cJSON_IsNumber(v)) return (int64_t)v->valuedouble;
  if (cJSON_IsString(v) && v->valuestring) return (int64_t)strtoll(v->valuestring, NULL, 10);
  return d;
}

int mods_start_worker(void *(*fn)(void *), void *arg) {
  HANDLE h = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)fn, arg, 0, NULL);
  if (!h) return 0;
  CloseHandle(h);
  return 1;
}

int64_t mods_disk_free(const char *dir) {
  char *d = mods_norm(dir);
  wchar_t *w = u8_to_w(d);
  ULARGE_INTEGER freeBytes;
  freeBytes.QuadPart = 0;
  int ok = GetDiskFreeSpaceExW(w, &freeBytes, NULL, NULL) ? 1 : 0;
  free(w); free(d);
  return ok ? (int64_t)freeBytes.QuadPart : 0;
}

/* ============================================================
 *  游戏库（只读）
 * ============================================================ */
cJSON *games_root(void) {
  cJSON *g = mod_store_get("games");
  if (!cJSON_IsObject(g)) {
    if (g) cJSON_Delete(g);
    g = cJSON_CreateObject();
    cJSON_AddItemToObject(g, "list", cJSON_CreateArray());
  }
  return g;
}

cJSON *games_find(cJSON *root, const char *id) {
  cJSON *list = mods_json_get(root, "list");
  if (!cJSON_IsArray(list) || !id || !*id) return NULL;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, list) {
    if (cJSON_IsObject(it) && !strcmp(mods_jstr(it, "id", ""), id)) return it;
  }
  return NULL;
}

int game_info(cJSON *g, GameInfo *out) {
  if (!g || !out) return 0;
  memset(out, 0, sizeof(*out));
  snprintf(out->id, sizeof(out->id), "%s", mods_jstr(g, "id", ""));
  if (!out->id[0]) return 0;
  snprintf(out->name, sizeof(out->name), "%s", mods_jstr(g, "name", ""));
  snprintf(out->appid, sizeof(out->appid), "%s", mods_jstr(g, "appid", ""));
  snprintf(out->platform, sizeof(out->platform), "%s", mods_jstr(g, "platform", "local"));
  snprintf(out->path, sizeof(out->path), "%s", mods_jstr(g, "path", ""));
  snprintf(out->exe, sizeof(out->exe), "%s", mods_jstr(g, "exe", ""));
  snprintf(out->modDir, sizeof(out->modDir), "%s", mods_jstr(g, "modDir", ""));
  snprintf(out->cover, sizeof(out->cover), "%s", mods_jstr(g, "cover", ""));
  out->installed = json_int(g, "installed", 1) ? 1 : 0;
  out->hasModDir = out->modDir[0] ? 1 : 0;
  out->hidden = json_bool(g, "hidden", 0) ? 1 : 0;
  cJSON *cats = mods_json_get(g, "categories");
  if (cJSON_IsArray(cats)) {
    cJSON *c = NULL;
    cJSON_ArrayForEach(c, cats) {
      if (cJSON_IsString(c) && (!strcmp(c->valuestring, "18+") || !strcmp(c->valuestring, "隐藏"))) out->hidden = 1;
    }
  }
  return 1;
}

/* ============================================================
 *  设置 / 绑定
 * ============================================================ */
static cJSON *store_defaults(void) {
  cJSON *r = cJSON_CreateObject();
  cJSON_AddNumberToObject(r, "schemaVersion", MODS_SCHEMA);
  cJSON *s = cJSON_CreateObject();
  cJSON_AddBoolToObject(s, "autoSync", 1);
  cJSON_AddNumberToObject(s, "syncTtlDays", 7);
  cJSON_AddNumberToObject(s, "maxConcurrent", 2);
  cJSON_AddBoolToObject(s, "keepArchive", 0);
  cJSON_AddBoolToObject(s, "includeNsfw", 0);
  cJSON_AddStringToObject(s, "rulesUrl", "");
  cJSON_AddItemToObject(r, "settings", s);
  cJSON_AddItemToObject(r, "bindings", cJSON_CreateObject());
  cJSON_AddStringToObject(r, "lastGameId", "");
  return r;
}

cJSON *mods_store_root(void) {
  cJSON *r = mod_store_get("mods");
  if (!cJSON_IsObject(r)) {
    if (r) cJSON_Delete(r);
    r = store_defaults();
  } else {
    if (!cJSON_IsObject(mods_json_get(r, "settings"))) {
      cJSON *d = store_defaults();
      cJSON *s = cJSON_DetachItemFromObject(d, "settings");
      cJSON_AddItemToObject(r, "settings", s);
      cJSON_Delete(d);
    }
    if (!cJSON_IsObject(mods_json_get(r, "bindings"))) {
      cJSON_DeleteItemFromObjectCaseSensitive(r, "bindings");
      cJSON_AddItemToObject(r, "bindings", cJSON_CreateObject());
    }
  }
  return r;
}

void mods_store_save(cJSON *root) {
  if (!root) return;
  mod_store_set("mods", root);
  cJSON_Delete(root);
}

cJSON *mods_settings(void) {
  cJSON *r = mods_store_root();
  cJSON *s = cJSON_Duplicate(mods_json_get(r, "settings"), 1);
  cJSON_Delete(r);
  return cJSON_IsObject(s) ? s : cJSON_CreateObject();
}

const char *binding_key(cJSON *bindings, const char *gameId, const char *source) {
  if (!bindings || !gameId || !source) return NULL;
  cJSON *b = mods_json_get(bindings, gameId);
  const char *v = mods_jstr(b, source, "");
  return v[0] ? v : NULL;
}

/* 游戏名归一化：小写、去空格与标点、只留字母数字和 CJK */
static void norm_name(const char *in, char *out, size_t n) {
  size_t j = 0;
  for (const char *p = in; *p && j + 1 < n; p++) {
    unsigned char c = (unsigned char)*p;
    if (c >= 0x80) { out[j++] = (char)c; continue; }
    if (isalnum(c)) out[j++] = (char)tolower(c);
  }
  out[j] = 0;
}

typedef struct {
  const char *ts;
  const char *smods;
  const char *aliases[8];
} GameMap;

static const GameMap GAME_MAP[] = {
  { "lethal-company", NULL, { "lethalcompany", "致命公司", NULL } },
  { "riskofrain2", NULL, { "riskofrain2", "雨中冒险", "雨中冒險", NULL } },
  { "valheim", NULL, { "valheim", "英灵神殿", NULL } },
  { "v-rising", NULL, { "vrising", "夜族崛起", NULL } },
  { "rounds", NULL, { "rounds", NULL } },
  { "brotato", NULL, { "brotato", NULL } },
  { "content-warning", NULL, { "contentwarning", "内容警告", NULL } },
  { "sonsoftheforest", NULL, { "sonsoftheforest", "森林之子", NULL } },
  { "peak", NULL, { "peak", NULL } },
  { "repo", NULL, { "repo", "回收", NULL } },
  { NULL, "cities-skylines", { "citiesskylines", "城市天际线", "天际线", NULL } },
};

static const GameMap *map_find(const GameInfo *g) {
  char name[256]; norm_name(g->name, name, sizeof(name));
  if (!name[0]) return NULL;
  for (size_t i = 0; i < sizeof(GAME_MAP) / sizeof(GAME_MAP[0]); i++) {
    const GameMap *m = &GAME_MAP[i];
    for (int a = 0; m->aliases[a]; a++) {
      char al[128]; norm_name(m->aliases[a], al, sizeof(al));
      if (!al[0]) continue;
      if (!strcmp(name, al)) return m;
      size_t la = strlen(al);
      if (la >= 6 && strstr(name, al)) return m;
    }
  }
  return NULL;
}

const char *map_thunderstore(const GameInfo *g) {
  const GameMap *m = map_find(g);
  return m ? m->ts : NULL;
}

const char *map_smods(const GameInfo *g) {
  const GameMap *m = map_find(g);
  return m ? m->smods : NULL;
}

typedef struct { cJSON *arr; } SrcList;

static void src_push(cJSON *arr, const char *id, const char *label, const char *key, const char *bound) {
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "id", id);
  cJSON_AddStringToObject(o, "label", label);
  cJSON_AddStringToObject(o, "key", key);
  cJSON_AddStringToObject(o, "bound", bound);
  if (!strcmp(id, "thunderstore")) {
    cJSON_AddStringToObject(o, "kind", "community");
    cJSON_AddBoolToObject(o, "download", 1);
  } else if (!strcmp(id, "smods")) {
    cJSON_AddStringToObject(o, "kind", "dataset");
    cJSON_AddBoolToObject(o, "download", 0);
  } else {
    cJSON_AddStringToObject(o, "kind", "community");
    cJSON_AddBoolToObject(o, "download", 0);
  }
  cJSON_AddItemToArray(arr, o);
}

cJSON *sources_for_game(GameInfo *g, cJSON *bindings) {
  cJSON *arr = cJSON_CreateArray();
  const char *ts = binding_key(bindings, g->id, "thunderstore");
  if (ts) src_push(arr, "thunderstore", "Thunderstore", ts, "user");
  else {
    const char *m = map_thunderstore(g);
    if (m) src_push(arr, "thunderstore", "Thunderstore", m, "auto");
  }
  const char *sm = binding_key(bindings, g->id, "smods");
  if (sm) src_push(arr, "smods", "Smods 快照", sm, "user");
  else {
    const char *m = map_smods(g);
    if (m) src_push(arr, "smods", "Smods 快照", m, "auto");
  }
  return arr;
}

/* ============================================================
 *  游戏元信息（给界面合并用）
 * ============================================================ */
static cJSON *installed_summary(const char *gameId) {
  cJSON *o = cJSON_CreateObject();
  cJSON_AddNumberToObject(o, "managed", 0);
  cJSON_AddNumberToObject(o, "unmanaged", 0);
  cJSON_AddNumberToObject(o, "updates", 0);
  char *p = mods_game_file("installed", gameId);
  cJSON *r = mods_read_json(p);
  free(p);
  cJSON *items = mods_json_get(r, "items");
  if (cJSON_IsArray(items)) {
    json_set_int(o, "managed", cJSON_GetArraySize(items));
  }
  if (r) cJSON_Delete(r);
  return o;
}

static cJSON *conflict_summary_cached(const char *gameId) {
  cJSON *o = cJSON_CreateObject();
  cJSON_AddNumberToObject(o, "block", 0);
  cJSON_AddNumberToObject(o, "warn", 0);
  cJSON_AddNumberToObject(o, "info", 0);
  char *p = mods_game_file("conflicts", gameId);
  cJSON *r = mods_read_json(p);
  free(p);
  cJSON *s = mods_json_get(r, "summary");
  if (cJSON_IsObject(s)) {
    cJSON_ReplaceItemInObjectCaseSensitive(o, "block", cJSON_CreateNumber(mods_jint(s, "block", 0)));
    cJSON_ReplaceItemInObjectCaseSensitive(o, "warn", cJSON_CreateNumber(mods_jint(s, "warn", 0)));
    cJSON_ReplaceItemInObjectCaseSensitive(o, "info", cJSON_CreateNumber(mods_jint(s, "info", 0)));
  }
  cJSON_AddNumberToObject(o, "checkedAt", mods_jint(r, "checkedAt", 0));
  if (r) cJSON_Delete(r);
  return o;
}

cJSON *games_meta_json(void) {
  cJSON *root = games_root();
  cJSON *list = mods_json_get(root, "list");
  cJSON *store = mods_store_root();
  cJSON *bindings = mods_json_get(store, "bindings");
  cJSON *out = cJSON_CreateObject();
  cJSON_AddNumberToObject(out, "schemaVersion", MODS_SCHEMA);
  cJSON *games = cJSON_CreateObject();
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, list) {
    GameInfo g;
    if (!game_info(it, &g)) continue;
    if (g.hidden) continue;                       /* 隐藏空间的游戏不出现在模组页 */
    cJSON *gm = cJSON_CreateObject();
    cJSON *sources = sources_for_game(&g, bindings);
    cJSON_AddItemToObject(gm, "sources", sources);

    /* 目录信息 */
    char *troot = NULL; const char *tmode = "mod-dir"; char *terr = NULL;
    int tok = mods_target(&g, &troot, &tmode, &terr);
    cJSON *target = cJSON_CreateObject();
    cJSON_AddStringToObject(target, "dir", g.modDir);
    cJSON_AddBoolToObject(target, "ready", tok ? 1 : 0);
    cJSON_AddStringToObject(target, "mode", tmode ? tmode : "mod-dir");
    if (terr) cJSON_AddStringToObject(target, "error", terr);
    cJSON_AddItemToObject(gm, "target", target);
    free(troot); free(terr);

    /* 各源同步状态 */
    cJSON *cats = cJSON_CreateObject();
    cJSON *src = NULL;
    cJSON_ArrayForEach(src, sources) {
      const char *sid = mods_jstr(src, "id", "");
      const char *key = mods_jstr(src, "key", "");
      cJSON *cm = cJSON_CreateObject();
      catalog_meta_info(sid, key, cm);
      cJSON_AddItemToObject(cats, sid, cm);
    }
    cJSON_AddItemToObject(gm, "catalog", cats);
    cJSON_AddItemToObject(gm, "installed", installed_summary(g.id));
    cJSON_AddItemToObject(gm, "conflicts", conflict_summary_cached(g.id));
    cJSON_AddItemToObject(games, g.id, gm);
  }
  cJSON_AddItemToObject(out, "games", games);
  cJSON_Delete(root);
  cJSON_Delete(store);
  return out;
}

/* ============================================================
 *  频道分发
 * ============================================================ */
/* 从 args 对象里找 gameId */
static const char *opt_game_id(cJSON *o) { return mods_jstr(o, "gameId", ""); }
static const char *opt_source(cJSON *o) { return mods_jstr(o, "source", ""); }

static int resolve_source_key(const char *gameId, const char *source, char *key, size_t kn, char **err) {
  cJSON *root = games_root();
  cJSON *g = games_find(root, gameId);
  if (!g) { cJSON_Delete(root); if (err) *err = mods_dup("游戏不存在"); return 0; }
  GameInfo gi; game_info(g, &gi);
  cJSON *store = mods_store_root();
  cJSON *bindings = mods_json_get(store, "bindings");
  cJSON *sources = sources_for_game(&gi, bindings);
  const char *found = NULL;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, sources) {
    if (!strcmp(mods_jstr(it, "id", ""), source)) { found = mods_jstr(it, "key", ""); break; }
  }
  if (found) snprintf(key, kn, "%s", found);
  int ok = found && *found;
  if (!ok && err) {
    char m[256];
    snprintf(m, sizeof(m), "这款游戏还没有绑定 %s 源", source && *source ? source : "该");
    *err = mods_dup(m);
  }
  cJSON_Delete(sources);
  cJSON_Delete(store);
  cJSON_Delete(root);
  return ok;
}

static int mods_invoke(const char *channel, const char *args_json, char **out_json, char **out_error) {
  cJSON *args = mod_parse_args(args_json);
  cJSON *res = NULL;
  int rc = 0;
  cJSON *o = mod_arg_obj(args, 0);

  if (!strcmp(channel, "mods:status")) {
    res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "version", "1.2.0");
    cJSON_AddNumberToObject(res, "schemaVersion", MODS_SCHEMA);
    cJSON_AddStringToObject(res, "dataDir", mods_data(""));
    cJSON *providers = cJSON_CreateArray();
    const char *ids[] = { "thunderstore", "smods", "manual" };
    const char *labels[] = { "Thunderstore", "Smods 快照", "本地导入" };
    for (int i = 0; i < 3; i++) {
      cJSON *p = cJSON_CreateObject();
      cJSON_AddStringToObject(p, "id", ids[i]);
      cJSON_AddStringToObject(p, "label", labels[i]);
      cJSON_AddBoolToObject(p, "browse", i < 2);
      cJSON_AddBoolToObject(p, "download", i == 0);
      cJSON_AddItemToArray(providers, p);
    }
    cJSON_AddItemToObject(res, "providers", providers);
    cJSON *settings = mods_settings();
    cJSON_AddItemToObject(res, "settings", settings);
  } else if (!strcmp(channel, "mods:gamesMeta")) {
    res = games_meta_json();
  } else if (!strcmp(channel, "mods:sources")) {
    res = cJSON_CreateArray();
    const char *ids[] = { "thunderstore", "smods" };
    const char *labels[] = { "Thunderstore", "Smods 快照" };
    const char *kinds[] = { "community", "dataset" };
    for (int i = 0; i < 2; i++) {
      cJSON *p = cJSON_CreateObject();
      cJSON_AddStringToObject(p, "id", ids[i]);
      cJSON_AddStringToObject(p, "label", labels[i]);
      cJSON_AddStringToObject(p, "kind", kinds[i]);
      cJSON *cap = cJSON_CreateObject();
      cJSON_AddBoolToObject(cap, "browse", 1);
      cJSON_AddBoolToObject(cap, "search", 1);
      cJSON_AddBoolToObject(cap, "versions", i == 0);
      cJSON_AddBoolToObject(cap, "dependencies", i == 0);
      cJSON_AddBoolToObject(cap, "directDownload", i == 0);
      cJSON_AddItemToObject(p, "capabilities", cap);
      cJSON_AddItemToArray(res, p);
    }
  } else if (!strcmp(channel, "mods:bind")) {
    const char *gameId = opt_game_id(o);
    const char *source = opt_source(o);
    const char *key = mods_jstr(o, "key", "");
    if (!gameId[0] || !source[0]) { rc = -1; *out_error = mod_ret_error("缺少 gameId / source"); }
    else {
      cJSON *root = games_root();
      cJSON *g = games_find(root, gameId);
      if (!g) { rc = -1; *out_error = mod_ret_error("游戏不存在"); }
      else {
        cJSON *store = mods_store_root();
        cJSON *bindings = mods_json_get(store, "bindings");
        cJSON *bg = mods_json_get(bindings, gameId);
        if (!cJSON_IsObject(bg)) { bg = cJSON_CreateObject(); cJSON_AddItemToObject(bindings, gameId, bg); }
        if (key && *key) json_set_str(bg, source, key);
        else cJSON_DeleteItemFromObjectCaseSensitive(bg, source);
        mods_store_save(store);
        GameInfo gi; game_info(g, &gi);
        cJSON *store2 = mods_store_root();
        cJSON *bind2 = mods_json_get(store2, "bindings");
        res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", 1);
        cJSON_AddItemToObject(res, "sources", sources_for_game(&gi, bind2));
        cJSON_Delete(store2);
      }
      cJSON_Delete(root);
    }
  } else if (!strcmp(channel, "mods:unbind")) {
    const char *gameId = opt_game_id(o);
    const char *source = opt_source(o);
    cJSON *store = mods_store_root();
    cJSON *bindings = mods_json_get(store, "bindings");
    cJSON *bg = mods_json_get(bindings, gameId);
    if (cJSON_IsObject(bg) && source[0]) cJSON_DeleteItemFromObjectCaseSensitive(bg, source);
    mods_store_save(store);
    res = cJSON_CreateObject();
    cJSON_AddBoolToObject(res, "ok", 1);
  } else if (!strcmp(channel, "mods:sync")) {
    const char *gameId = opt_game_id(o);
    const char *source = opt_source(o);
    int force = o ? json_bool(o, "force", 0) : 0;
    char key[192] = ""; char *err = NULL;
    if (!gameId[0] || !source[0]) { rc = -1; *out_error = mod_ret_error("缺少 gameId / source"); }
    else if (!strcmp(source, "smods")) {
      rc = -1; *out_error = mod_ret_error("Smods 是本地快照，请用「导入快照」更新");
    } else if (!resolve_source_key(gameId, source, key, sizeof(key), &err)) {
      rc = -1; *out_error = mod_ret_error("%s", err ? err : "没有可用的源"); free(err);
    } else {
      char *tid = sync_start(gameId, source, key, force, &err);
      if (!tid) { rc = -1; *out_error = mod_ret_error("%s", err ? err : "同步启动失败"); free(err); }
      else {
        res = cJSON_CreateObject();
        cJSON_AddStringToObject(res, "taskId", tid);
        free(tid);
      }
    }
  } else if (!strcmp(channel, "mods:syncStatus")) {
    res = sync_status(opt_game_id(o), opt_source(o));
  } else if (!strcmp(channel, "mods:list")) {
    const char *gameId = opt_game_id(o);
    const char *source = opt_source(o);
    char key[192] = ""; char *err = NULL;
    if (!gameId[0] || !source[0]) { rc = -1; *out_error = mod_ret_error("缺少 gameId / source"); }
    else if (!resolve_source_key(gameId, source, key, sizeof(key), &err)) {
      rc = -1; *out_error = mod_ret_error("%s", err ? err : "没有可用的源"); free(err);
    } else {
      CatalogRef ref = catalog_load(gameId, source, key, &err);
      if (!ref.index) {
        res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", 1);
        cJSON_AddBoolToObject(res, "synced", 0);
        cJSON_AddNumberToObject(res, "total", 0);
        cJSON_AddItemToObject(res, "items", cJSON_CreateArray());
        if (err) { cJSON_AddStringToObject(res, "error", err); free(err); }
      } else {
        res = catalog_list(ref, o);
      }
    }
  } else if (!strcmp(channel, "mods:categories")) {
    const char *gameId = opt_game_id(o);
    const char *source = opt_source(o);
    char key[192] = ""; char *err = NULL;
    if (!resolve_source_key(gameId, source, key, sizeof(key), &err)) {
      rc = -1; *out_error = mod_ret_error("%s", err ? err : "没有可用的源"); free(err);
    } else {
      CatalogRef ref = catalog_load(gameId, source, key, &err);
      if (!ref.index) { res = cJSON_CreateArray(); free(err); }
      else res = catalog_categories(ref);
    }
  } else if (!strcmp(channel, "mods:detail")) {
    const char *gameId = opt_game_id(o);
    const char *source = opt_source(o);
    const char *pkg = mods_jstr(o, "packageId", "");
    char key[192] = ""; char *err = NULL;
    if (!resolve_source_key(gameId, source, key, sizeof(key), &err)) {
      rc = -1; *out_error = mod_ret_error("%s", err ? err : "没有可用的源"); free(err);
    } else {
      CatalogRef ref = catalog_load(gameId, source, key, &err);
      cJSON *d = ref.index ? catalog_detail(ref, pkg) : NULL;
      if (!d) { rc = -1; *out_error = mod_ret_error("目录里没有这个包：%s", pkg); free(err); }
      else {
        cJSON *chk = conflict_check_plan(gameId, source, pkg, "");
        cJSON_AddItemToObject(d, "check", chk ? chk : cJSON_CreateNull());
        res = d;
      }
    }
  } else if (!strcmp(channel, "mods:checkInstall")) {
    res = conflict_check_plan(opt_game_id(o), opt_source(o),
                              mods_jstr(o, "packageId", ""), mods_jstr(o, "version", ""));
  } else if (!strcmp(channel, "mods:download")) {
    const char *gameId = opt_game_id(o);
    const char *source = opt_source(o);
    const char *pkg = mods_jstr(o, "packageId", "");
    const char *ver = mods_jstr(o, "version", "");
    const char *mode = mods_jstr(o, "mode", "install");
    int confirmed = o ? json_bool(o, "confirmed", 0) : 0;
    char key[192] = ""; char *err = NULL;
    if (!resolve_source_key(gameId, source, key, sizeof(key), &err)) {
      rc = -1; *out_error = mod_ret_error("%s", err ? err : "没有可用的源"); free(err);
    } else {
      char *tid = queue_start(gameId, source, key, pkg, ver, mode, confirmed, &err);
      if (!tid) { rc = -1; *out_error = mod_ret_error("%s", err ? err : "无法开始下载"); free(err); }
      else { res = cJSON_CreateObject(); cJSON_AddStringToObject(res, "taskId", tid); free(tid); }
    }
  } else if (!strcmp(channel, "mods:queue")) {
    res = queue_json();
  } else if (!strcmp(channel, "mods:queueAction")) {
    char *err = NULL;
    res = queue_action(mods_jstr(o, "taskId", ""), mods_jstr(o, "action", ""), &err);
    if (err) { cJSON_Delete(res); res = NULL; rc = -1; *out_error = mod_ret_error("%s", err); free(err); }
  } else if (!strcmp(channel, "mods:installed")) {
    res = installed_json(opt_game_id(o));
  } else if (!strcmp(channel, "mods:toggle")) {
    char *err = NULL;
    if (!installed_toggle(opt_game_id(o), mods_jstr(o, "installId", ""),
                          o ? json_bool(o, "on", 1) : 1, &err)) {
      rc = -1; *out_error = mod_ret_error("%s", err ? err : "操作失败"); free(err);
    } else { res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "ok", 1); }
  } else if (!strcmp(channel, "mods:uninstall")) {
    char *err = NULL;
    if (!installed_uninstall(opt_game_id(o), mods_jstr(o, "installId", ""), &err)) {
      rc = -1; *out_error = mod_ret_error("%s", err ? err : "卸载失败"); free(err);
    } else { res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "ok", 1); }
  } else if (!strcmp(channel, "mods:import")) {
    const char *gameId = opt_game_id(o);
    const char *path = mods_jstr(o, "path", "");
    char *picked = NULL;
    if (!path[0]) {
      picked = g_host && g_host->pick_file ? g_host->pick_file("*.zip", 0, "") : NULL;
      path = picked;
    }
    if (!path || !*path) { res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "canceled", 1); }
    else {
      char *err = NULL;
      char *tid = import_start(gameId, path, &err);
      if (!tid) { rc = -1; *out_error = mod_ret_error("%s", err ? err : "导入失败"); free(err); }
      else { res = cJSON_CreateObject(); cJSON_AddStringToObject(res, "taskId", tid); free(tid); }
    }
    if (picked) g_host->dealloc(picked);
  } else if (!strcmp(channel, "mods:importSmods")) {
    const char *gameId = opt_game_id(o);
    const char *path = mods_jstr(o, "path", "");
    char *picked = NULL;
    if (!path[0]) {
      picked = g_host && g_host->pick_file ? g_host->pick_file("*.json", 0, "") : NULL;
      path = picked;
    }
    if (!path || !*path) { res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "canceled", 1); }
    else {
      char *err = NULL;
      char *tid = smods_import_start(gameId, path, &err);
      if (!tid) { rc = -1; *out_error = mod_ret_error("%s", err ? err : "导入失败"); free(err); }
      else { res = cJSON_CreateObject(); cJSON_AddStringToObject(res, "taskId", tid); free(tid); }
    }
    if (picked) g_host->dealloc(picked);
  } else if (!strcmp(channel, "mods:conflicts")) {
    res = conflict_check(opt_game_id(o));
  } else if (!strcmp(channel, "mods:rules")) {
    cJSON *r = rules_root();
    res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "version", mods_jstr(r, "version", "builtin-0"));
    cJSON_AddNumberToObject(res, "count", cJSON_GetArraySize(mods_json_get(r, "entries")));
    cJSON_AddNumberToObject(res, "updatedAt", mods_jint(r, "updatedAt", 0));
    cJSON_Delete(r);
  } else if (!strcmp(channel, "mods:rulesImport")) {
    char *pick = (g_host && g_host->pick_file) ? g_host->pick_file("*.json", 0, "") : NULL;
    if (!pick || !*pick) { res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "canceled", 1); }
    else {
      char *err = NULL;
      cJSON *rules = rules_import_file(pick, &err);
      if (!rules) { rc = -1; *out_error = mod_ret_error("%s", err ? err : "规则文件无效"); free(err); }
      else {
        rules_save(rules);
        res = cJSON_CreateObject();
        cJSON_AddBoolToObject(res, "ok", 1);
        cJSON_AddNumberToObject(res, "count", cJSON_GetArraySize(mods_json_get(rules, "entries")));
        cJSON_AddStringToObject(res, "version", mods_jstr(rules, "version", ""));
        cJSON_Delete(rules);
      }
      if (pick) g_host->dealloc(pick);
    }
  } else if (!strcmp(channel, "mods:rulesExport")) {
    char *pick = (g_host && g_host->pick_file) ? g_host->pick_file("*.json", 1, "mods-rules.json") : NULL;
    if (!pick || !*pick) { res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "canceled", 1); }
    else {
      char *err = NULL;
      if (!rules_export_file(pick, &err)) { rc = -1; *out_error = mod_ret_error("%s", err ? err : "导出失败"); free(err); }
      else { res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "ok", 1); cJSON_AddStringToObject(res, "path", pick); }
      g_host->dealloc(pick);
    }
  } else if (!strcmp(channel, "mods:rulesReset")) {
    char *p = mods_join3(mods_data("rules"), "rules.json", NULL);
    file_delete(p);
    free(p);
    res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "ok", 1);
  } else if (!strcmp(channel, "mods:setSettings")) {
    cJSON *patch = o;
    cJSON *store = mods_store_root();
    cJSON *s = mods_json_get(store, "settings");
    if (cJSON_IsObject(patch)) json_deep_merge(s, patch);
    mods_store_save(store);
    res = mods_settings();
  } else if (!strcmp(channel, "mods:openUrl")) {
    const char *u = mods_jstr(o, "url", "");
    if (!mods_starts_ci(u, "http://") && !mods_starts_ci(u, "https://")) {
      rc = -1; *out_error = mod_ret_error("只允许 http(s) 地址");
    } else {
      open_url(u);
      res = cJSON_CreateObject(); cJSON_AddBoolToObject(res, "ok", 1);
    }
  } else {
    rc = -1;
    *out_error = mod_ret_error("MOD 模块还没有这个方法：%s", channel);
  }

  if (rc == 0 && !res) res = cJSON_CreateNull();
  if (rc == 0 && res) *out_json = mod_ret_json(res);
  cJSON_Delete(args);
  return rc;
}

/* ============================================================
 *  入口
 * ============================================================ */
static int mods_init(const SgjHostApi *h) {
  mod_set_host(h);
  mods_lock_init();
  const char *subs[] = { "", "catalog", "catalog\\thunderstore", "catalog\\smods",
                         "downloads", "staging", "backup", "installed", "rules", "conflicts", "cache" };
  for (size_t i = 0; i < sizeof(subs) / sizeof(subs[0]); i++) {
    char *p = mods_data(subs[i]);
    if (p) { path_mkdirs(p); free(p); }
  }
  queue_init();
  g_inited = 1;
  return 0;
}

static void mods_shutdown(void) { }

SGJ_MODULE_EXPORT const SgjModule *sgj_module_entry(void) {
  if (!g_manifest) {
    g_manifest = mod_res_dup(L"MANIFEST");
    g_js = mod_res_dup(L"UI_JS");
  }
  g_mod.abi = SGJ_ABI;
  g_mod.id = "mods";
  g_mod.manifest_json = g_manifest;
  g_mod.renderer_js = g_js;
  g_mod.style_css = NULL;
  g_mod.init = mods_init;
  g_mod.shutdown = mods_shutdown;
  g_mod.invoke = mods_invoke;
  return &g_mod;
}
