/* ============================================================
 * 拾光集 · MOD 目录（分片 JSON）+ Smods 快照导入
 * ============================================================ */
#include "mods.h"

/* ---------------- 目录缓存 ---------------- */
typedef struct {
  char key[256];
  cJSON *index;
  LONG epoch;
} CatCache;

static CatCache g_cat[4];
static volatile LONG g_epoch = 1;

void catalog_invalidate(void) { InterlockedIncrement(&g_epoch); }

static void cat_key(char *out, size_t n, const char *gameId, const char *source, const char *key) {
  snprintf(out, n, "%s|%s|%s", gameId ? gameId : "", source ? source : "", key ? key : "");
}

char *catalog_path(const char *source, const char *key) {
  char *dir = mods_join3(mods_data("catalog"), mods_safe_name(source), mods_safe_name(key));
  char *p = path_join(dir, "index.json");
  free(dir);
  return p;
}

char *catalog_meta_path(const char *source, const char *key) {
  char *dir = mods_join3(mods_data("catalog"), mods_safe_name(source), mods_safe_name(key));
  char *p = path_join(dir, "meta.json");
  free(dir);
  return p;
}

CatalogRef catalog_load(const char *gameId, const char *source, const char *key, char **err) {
  CatalogRef ref = { NULL, 0 };
  if (err) *err = NULL;
  char ck[256]; cat_key(ck, sizeof(ck), gameId, source, key);
  LONG ep = g_epoch;
  mods_enter();
  for (int i = 0; i < 4; i++) {
    if (g_cat[i].index && g_cat[i].epoch == ep && !strcmp(g_cat[i].key, ck)) {
      ref.index = g_cat[i].index;
      ref.loadedAt = now_ms();
      mods_leave();
      return ref;
    }
  }
  mods_leave();

  char *path = catalog_path(source, key);
  cJSON *index = mods_read_json(path);
  if (!index) {
    free(path);
    return ref;
  }
  if (!cJSON_IsObject(index) || !cJSON_IsArray(mods_json_get(index, "packages"))) {
    cJSON_Delete(index);
    free(path);
    if (err) *err = mods_dup("目录文件损坏，请重新同步");
    return ref;
  }
  free(path);

  mods_enter();
  int slot = -1;
  for (int i = 0; i < 4; i++) {
    if (!g_cat[i].index) { slot = i; break; }
  }
  if (slot < 0) {
    /* 换掉最旧的一个 */
    slot = 0;
    int64_t oldest = (int64_t)0x7fffffffffffffffLL;
    for (int i = 0; i < 4; i++) {
      if (g_cat[i].epoch < ep && g_cat[i].epoch < oldest) { oldest = g_cat[i].epoch; slot = i; }
    }
    cJSON_Delete(g_cat[slot].index);
    g_cat[slot].index = NULL;
  }
  if (slot >= 0) {
    snprintf(g_cat[slot].key, sizeof(g_cat[slot].key), "%s", ck);
    g_cat[slot].index = index;
    g_cat[slot].epoch = ep;
  }
  mods_leave();
  ref.index = index;
  ref.loadedAt = now_ms();
  return ref;
}

int catalog_save(const char *source, const char *key, cJSON *index, cJSON *meta) {
  char *ip = catalog_path(source, key);
  char *mp = catalog_meta_path(source, key);
  int ok = mods_write_json(ip, index);
  if (ok && meta) ok = mods_write_json(mp, meta);
  free(ip); free(mp);
  catalog_invalidate();
  return ok;
}

cJSON *catalog_find(cJSON *index, const char *packageId) {
  cJSON *arr = mods_json_get(index, "packages");
  if (!cJSON_IsArray(arr) || !packageId) return NULL;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, arr) {
    if (cJSON_IsObject(it) && !strcmp(mods_jstr(it, "packageId", ""), packageId)) return it;
  }
  /* 再试不区分大小写 */
  cJSON_ArrayForEach(it, arr) {
    if (cJSON_IsObject(it) && !_stricmp(mods_jstr(it, "packageId", ""), packageId)) return it;
  }
  return NULL;
}

void catalog_meta_info(const char *source, const char *key, cJSON *out) {
  cJSON_AddNumberToObject(out, "count", 0);
  cJSON_AddNumberToObject(out, "syncedAt", 0);
  cJSON_AddBoolToObject(out, "stale", 1);
  cJSON_AddStringToObject(out, "source", source ? source : "");
  if (!source || !key || !*key) return;
  char *p = catalog_meta_path(source, key);
  cJSON *m = mods_read_json(p);
  free(p);
  if (!m) return;
  int64_t at = mods_jint(m, "syncedAt", 0);
  cJSON_ReplaceItemInObjectCaseSensitive(out, "count", cJSON_CreateNumber(mods_jint(m, "count", 0)));
  cJSON_ReplaceItemInObjectCaseSensitive(out, "syncedAt", cJSON_CreateNumber(at));
  int64_t ttl = 7LL * 24 * 3600 * 1000;
  cJSON_ReplaceItemInObjectCaseSensitive(out, "stale", cJSON_CreateBool(at <= 0 || now_ms() - at > ttl));
  cJSON_Delete(m);
}

/* ---------------- 列表 ---------------- */
static int g_sort = 0; /* 0 downloads,1 updated,2 name,3 size */

static int cmp_pkg(const void *a, const void *b) {
  cJSON *x = *(cJSON **)a, *y = *(cJSON **)b;
  if (g_sort == 2) return _stricmp(mods_jstr(x, "name", ""), mods_jstr(y, "name", ""));
  if (g_sort == 3) {
    double sx = (double)mods_jint(mods_json_get(x, "latest"), "fileSize", 0);
    double sy = (double)mods_jint(mods_json_get(y, "latest"), "fileSize", 0);
    return sx < sy ? -1 : (sx > sy ? 1 : 0);
  }
  if (g_sort == 1) return strcmp(mods_jstr(y, "updatedAt", ""), mods_jstr(x, "updatedAt", ""));
  double dx = (double)mods_jint(x, "downloads", 0), dy = (double)mods_jint(y, "downloads", 0);
  return dx < dy ? 1 : (dx > dy ? -1 : 0);
}

static int pkg_matches(cJSON *p, const char *q, const char *cat, int nsfw, int deprecated) {
  if (!nsfw && json_bool(p, "nsfw", 0)) return 0;
  if (!deprecated && json_bool(p, "deprecated", 0)) return 0;
  if (cat && *cat) {
    cJSON *cats = mods_json_get(p, "categories");
    if (!mod_str_in_array(cats, cat)) return 0;
  }
  if (q && *q) {
    char *ql = str_lower(q);
    char *hay = NULL;
    const char *name = mods_jstr(p, "name", ""), *owner = mods_jstr(p, "owner", ""),
               *desc = mods_jstr(p, "description", "");
    size_t n = strlen(name) + strlen(owner) + strlen(desc) + 4;
    hay = (char *)xmalloc(n);
    snprintf(hay, n, "%s %s %s", name, owner, desc);
    char *hl = str_lower(hay);
    int hit = strstr(hl, ql) ? 1 : 0;
    free(hay); free(hl); free(ql);
    if (!hit) return 0;
  }
  return 1;
}

cJSON *catalog_list(CatalogRef ref, cJSON *opts) {
  cJSON *arr = mods_json_get(ref.index, "packages");
  int total_all = cJSON_GetArraySize(arr);
  const char *q = mods_jstr(opts, "q", "");
  const char *cat = mods_jstr(opts, "category", "");
  const char *sort = mods_jstr(opts, "sort", "downloads");
  int page = (int)mods_jint(opts, "page", 1);
  int pageSize = (int)mods_jint(opts, "pageSize", 40);
  int nsfw = opts ? json_bool(opts, "includeNsfw", 0) : 0;
  int deprecated = opts ? json_bool(opts, "includeDeprecated", 1) : 1;
  if (page < 1) page = 1;
  if (pageSize < 1 || pageSize > 200) pageSize = 40;

  g_sort = !strcmp(sort, "updated") ? 1 : (!strcmp(sort, "name") ? 2 : (!strcmp(sort, "size") ? 3 : 0));

  cJSON **hits = (cJSON **)xmalloc(sizeof(cJSON *) * (size_t)(total_all > 0 ? total_all : 1));
  int n = 0;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, arr) {
    if (cJSON_IsObject(it) && pkg_matches(it, q, cat, nsfw, deprecated)) hits[n++] = it;
  }
  if (g_sort != 0 && n > 1) qsort(hits, (size_t)n, sizeof(cJSON *), cmp_pkg);

  cJSON *out = cJSON_CreateObject();
  cJSON_AddBoolToObject(out, "ok", 1);
  cJSON_AddBoolToObject(out, "synced", 1);
  cJSON_AddNumberToObject(out, "total", n);
  cJSON_AddNumberToObject(out, "page", page);
  cJSON_AddNumberToObject(out, "pageSize", pageSize);
  cJSON *items = cJSON_CreateArray();
  int start = (page - 1) * pageSize;
  for (int i = start; i < n && i < start + pageSize; i++) {
    cJSON *p = hits[i];
    cJSON *o = cJSON_CreateObject();
    const char *keys[] = { "packageId", "name", "owner", "description", "pageUrl", "latestVersion",
                           "downloads", "rating", "updatedAt", "deprecated", "nsfw", "source", "gameKey" };
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
      cJSON *v = mods_json_get(p, keys[k]);
      if (v) cJSON_AddItemToObject(o, keys[k], cJSON_Duplicate(v, 1));
    }
    cJSON *icon = mods_json_get(p, "icon");
    if (icon) cJSON_AddItemToObject(o, "icon", cJSON_Duplicate(icon, 1));
    cJSON *cats = mods_json_get(p, "categories");
    if (cats) cJSON_AddItemToObject(o, "categories", cJSON_Duplicate(cats, 1));
    cJSON *latest = mods_json_get(p, "latest");
    if (latest) cJSON_AddItemToObject(o, "latest", cJSON_Duplicate(latest, 1));
    cJSON_AddItemToArray(items, o);
  }
  cJSON_AddItemToObject(out, "items", items);
  free(hits);
  cJSON_AddNumberToObject(out, "catalogCount", total_all);
  return out;
}

cJSON *catalog_categories(CatalogRef ref) {
  cJSON *arr = mods_json_get(ref.index, "packages");
  cJSON *out = cJSON_CreateArray();
  const char *keys[128]; int counts[128]; int n = 0;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, arr) {
    cJSON *cats = mods_json_get(it, "categories");
    cJSON *c = NULL;
    cJSON_ArrayForEach(c, cats) {
      if (!cJSON_IsString(c) || !c->valuestring[0]) continue;
      int found = -1;
      for (int i = 0; i < n; i++) if (!strcmp(keys[i], c->valuestring)) { found = i; break; }
      if (found >= 0) counts[found]++;
      else if (n < 128) { keys[n] = c->valuestring; counts[n] = 1; n++; }
    }
  }
  /* 冒泡取前 60 */
  for (int i = 0; i < n; i++) {
    for (int j = i + 1; j < n; j++) {
      if (counts[j] > counts[i]) {
        int tc = counts[i]; counts[i] = counts[j]; counts[j] = tc;
        const char *tk = keys[i]; keys[i] = keys[j]; keys[j] = tk;
      }
    }
  }
  if (n > 60) n = 60;
  for (int i = 0; i < n; i++) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "key", keys[i]);
    cJSON_AddStringToObject(o, "label", keys[i]);
    cJSON_AddNumberToObject(o, "count", counts[i]);
    cJSON_AddItemToArray(out, o);
  }
  return out;
}

cJSON *catalog_detail(CatalogRef ref, const char *packageId) {
  cJSON *p = catalog_find(ref.index, packageId);
  if (!p) return NULL;
  cJSON *o = cJSON_Duplicate(p, 1);
  cJSON_AddStringToObject(o, "sourceUrl", mods_jstr(p, "pageUrl", ""));
  return o;
}

/* ============================================================
 *  Smods / 天际线快照导入
 * ============================================================ */
/* 判断 UTF-8 字符串里有没有 CJK 汉字（U+4E00–U+9FFF） */
static int has_cjk(const wchar_t *w) {
  for (; w && *w; w++) if (*w >= 0x4E00 && *w <= 0x9FFF) return 1;
  return 0;
}

/* 经典乱码还原：把“UTF-8 字节被当成 GBK 解码”后的字符串还原。
   做法：UTF-8→UTF-16→CP936 字节→按 UTF-8 解码。
   合法的中文用 CP936 编出来通常不是合法 UTF-8，会解码失败 → 保持原样；
   再要求结果更短且含汉字，避免误伤。 */
static char *fix_text(const char *s) {
  if (!s || !*s) return xstrdup("");
  int ascii = 1;
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) if (*p >= 0x80) { ascii = 0; break; }
  if (ascii) return xstrdup(s);
  wchar_t *w = u8_to_w(s);
  if (!w) return xstrdup(s);
  int nb = WideCharToMultiByte(936, 0, w, -1, NULL, 0, NULL, NULL);
  if (nb <= 1) { free(w); return xstrdup(s); }
  char *bytes = (char *)xmalloc((size_t)nb);
  if (!WideCharToMultiByte(936, 0, w, -1, bytes, nb, NULL, NULL)) {
    free(bytes); free(w); return xstrdup(s);
  }
  int nw = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, -1, NULL, 0);
  if (nw <= 1) { free(bytes); free(w); return xstrdup(s); }
  wchar_t *w2 = (wchar_t *)xmalloc(sizeof(wchar_t) * (size_t)nw);
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, -1, w2, nw)) {
    free(w2); free(bytes); free(w); return xstrdup(s);
  }
  char *out = w_to_u8(w2);
  int ok = out && strlen(out) > 0 && strlen(out) < strlen(s) && has_cjk(w2);
  free(w2); free(bytes); free(w);
  if (!ok) { free(out); return xstrdup(s); }
  return out;
}

static cJSON *entry_get(cJSON *e, const char *k1, const char *k2, const char *k3) {
  cJSON *v = cJSON_GetObjectItemCaseSensitive(e, k1);
  if (v) return v;
  if (k2) { v = cJSON_GetObjectItemCaseSensitive(e, k2); if (v) return v; }
  if (k3) { v = cJSON_GetObjectItemCaseSensitive(e, k3); if (v) return v; }
  /* 键本身也可能是乱码：逐个修键再比 */
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, e) {
    if (!it->string) continue;
    char *fk = fix_text(it->string);
    int hit = (k2 && !strcmp(fk, k2)) || (k3 && !strcmp(fk, k3)) || !strcmp(fk, k1);
    free(fk);
    if (hit) return it;
  }
  return NULL;
}

static char *entry_str(cJSON *e, const char *k1, const char *k2, const char *k3) {
  cJSON *v = entry_get(e, k1, k2, k3);
  if (cJSON_IsString(v) && v->valuestring) return fix_text(v->valuestring);
  if (cJSON_IsNumber(v)) {
    char b[64]; snprintf(b, sizeof(b), "%.0f", v->valuedouble); return xstrdup(b);
  }
  return NULL;
}

static int64_t parse_size_bytes(cJSON *e) {
  cJSON *v = entry_get(e, "size_mb", "size", "文件大小");
  if (cJSON_IsNumber(v)) return (int64_t)(v->valuedouble * 1048576.0);
  if (cJSON_IsString(v) && v->valuestring) {
    char *s = fix_text(v->valuestring);
    double n = atof(s);
    double mult = 1048576.0;
    if (strstr(s, "KB") || strstr(s, "kb")) mult = 1024.0;
    else if (strstr(s, "GB") || strstr(s, "gb")) mult = 1073741824.0;
    free(s);
    return (int64_t)(n * mult);
  }
  return 0;
}

static void extract_workshop_id(const char *url, char *out, size_t n) {
  out[0] = 0;
  if (!url) return;
  const char *p = NULL;
  const char *q = strstr(url, "id=");
  if (q) p = q + 3;
  if (!p) {
    /* /workshop/filedetails/12345 或纯数字 */
    q = strrchr(url, '/');
    if (q && q[1]) p = q + 1;
  }
  if (!p) return;
  size_t i = 0;
  while (p[i] && isdigit((unsigned char)p[i]) && i + 1 < n) { out[i] = p[i]; i++; }
  out[i] = 0;
}

/* 简单字符串集合（去重用） */
typedef struct { char **slot; int cap, n; } StrSet;

static unsigned int shash(const char *s) {
  unsigned int h = 2166136261u;
  for (; *s; s++) { h ^= (unsigned char)*s; h *= 16777619u; }
  return h;
}

static int set_has(StrSet *s, const char *k) {
  if (!s->cap) return 0;
  unsigned int i = shash(k) & (unsigned int)(s->cap - 1);
  while (s->slot[i]) {
    if (!strcmp(s->slot[i], k)) return 1;
    i = (i + 1) & (unsigned int)(s->cap - 1);
  }
  return 0;
}

static void set_add(StrSet *s, const char *k) {
  if (!s->cap || s->n * 10 >= s->cap * 7) {
    int ncap = s->cap ? s->cap * 2 : 1024;
    char **ns = (char **)xcalloc((size_t)ncap, sizeof(char *));
    for (int i = 0; i < s->cap; i++) {
      if (!s->slot[i]) continue;
      unsigned int j = shash(s->slot[i]) & (unsigned int)(ncap - 1);
      while (ns[j]) j = (j + 1) & (unsigned int)(ncap - 1);
      ns[j] = s->slot[i];
    }
    free(s->slot);
    s->slot = ns; s->cap = ncap;
  }
  unsigned int i = shash(k) & (unsigned int)(s->cap - 1);
  while (s->slot[i]) {
    if (!strcmp(s->slot[i], k)) return;
    i = (i + 1) & (unsigned int)(s->cap - 1);
  }
  s->slot[i] = xstrdup(k);
  s->n++;
}

static void set_free(StrSet *s) {
  for (int i = 0; i < s->cap; i++) free(s->slot[i]);
  free(s->slot);
  memset(s, 0, sizeof(*s));
}

int smods_import_file(const char *gameId, const char *path, int *count, char **err) {
  if (err) *err = NULL;
  char *text = file_read_text(path);
  if (!text) { if (err) *err = mods_dup("读不到这个文件"); return 0; }
  cJSON *root = cJSON_Parse(text);
  free(text);
  if (!root) { if (err) *err = mods_dup("不是合法的 JSON"); return 0; }
  cJSON *arr = cJSON_IsArray(root) ? root : mods_json_get(root, "data");
  if (!cJSON_IsArray(arr)) { cJSON_Delete(root); if (err) *err = mods_dup("JSON 里没有模组数组"); return 0; }

  cJSON *index = cJSON_CreateObject();
  cJSON_AddNumberToObject(index, "schemaVersion", MODS_SCHEMA);
  cJSON_AddStringToObject(index, "source", "smods");
  cJSON_AddStringToObject(index, "gameKey", gameId);
  cJSON *packages = cJSON_CreateArray();
  StrSet seen = { 0 };
  int total = 0, kept = 0;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, arr) {
    total++;
    if (!cJSON_IsObject(it)) continue;
    char *name = entry_str(it, "name", "模组名称（英）", "modname");
    if (!name || !*name) { free(name); continue; }
    char *steam = entry_str(it, "steam", "Steam商店链接", "steamlink");
    char *download = entry_str(it, "download", "下载链接", "downloadurl");
    char *page = entry_str(it, "link", "模组链接", "modlink");
    char *image = entry_str(it, "image", "模组图片", "modimg");
    char *category = entry_str(it, "category", "模组属性", "modattr");
    char *published = entry_str(it, "published", "上传日期", "publishdate");
    char *updated = entry_str(it, "updated", "更新日期", "upgradedate");
    char *job = entry_str(it, "id", "编号", NULL);
    char wid[64]; extract_workshop_id(steam, wid, sizeof(wid));
    if (!wid[0]) extract_workshop_id(download, wid, sizeof(wid));
    char pkgId[128];
    if (wid[0]) snprintf(pkgId, sizeof(pkgId), "smods-%s", wid);
    else if (job && *job) snprintf(pkgId, sizeof(pkgId), "smods-%s", job);
    else snprintf(pkgId, sizeof(pkgId), "smods-%d", total);

    char dedup[512];
    if (wid[0]) snprintf(dedup, sizeof(dedup), "w:%s", wid);
    else snprintf(dedup, sizeof(dedup), "n:%s", name);
    if (set_has(&seen, dedup)) {
      free(name); free(steam); free(download); free(page); free(image);
      free(category); free(published); free(updated); free(job);
      continue;
    }
    set_add(&seen, dedup);

    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "packageId", pkgId);
    cJSON_AddStringToObject(p, "name", name);
    cJSON_AddStringToObject(p, "owner", "Smods");
    cJSON_AddStringToObject(p, "description", category ? category : "");
    const char *page_url = (page && *page) ? page : ((steam && *steam) ? steam : (download ? download : ""));
    cJSON_AddStringToObject(p, "pageUrl", page_url);
    cJSON_AddStringToObject(p, "latestVersion", "snapshot");
    cJSON_AddNumberToObject(p, "downloads", 0);
    cJSON_AddNumberToObject(p, "rating", 0);
    cJSON_AddStringToObject(p, "updatedAt", (updated && *updated) ? updated : (published ? published : ""));
    cJSON_AddStringToObject(p, "createdAt", published ? published : "");
    cJSON_AddStringToObject(p, "source", "smods");
    cJSON_AddStringToObject(p, "gameKey", gameId);
    cJSON_AddBoolToObject(p, "deprecated", 0);
    cJSON_AddBoolToObject(p, "nsfw", 0);
    cJSON *icon = cJSON_CreateObject();
    cJSON_AddStringToObject(icon, "remote", image ? image : "");
    cJSON_AddStringToObject(icon, "local", "");
    cJSON_AddItemToObject(p, "icon", icon);
    cJSON *cats = cJSON_CreateArray();
    if (category && *category) cJSON_AddItemToArray(cats, cJSON_CreateString(category));
    cJSON_AddItemToObject(p, "categories", cats);
    cJSON *versions = cJSON_CreateArray();
    cJSON *v = cJSON_CreateObject();
    cJSON_AddStringToObject(v, "version", "snapshot");
    cJSON_AddStringToObject(v, "fullName", pkgId);
    cJSON_AddStringToObject(v, "downloadUrl", download ? download : "");
    cJSON_AddNumberToObject(v, "fileSize", (double)parse_size_bytes(it));
    cJSON_AddStringToObject(v, "dateCreated", published ? published : "");
    cJSON_AddItemToObject(v, "dependencies", cJSON_CreateArray());
    cJSON_AddStringToObject(v, "websiteUrl", steam ? steam : "");
    cJSON_AddBoolToObject(v, "active", 1);
    cJSON_AddItemToArray(versions, v);
    cJSON_AddItemToObject(p, "versions", versions);
    cJSON *latest = cJSON_CreateObject();
    cJSON_AddStringToObject(latest, "version", "snapshot");
    cJSON_AddNumberToObject(latest, "fileSize", (double)parse_size_bytes(it));
    cJSON_AddStringToObject(latest, "icon", image ? image : "");
    cJSON_AddItemToObject(p, "latest", latest);
    cJSON_AddItemToArray(packages, p);

    free(name); free(steam); free(download); free(page); free(image);
    free(category); free(published); free(updated); free(job);
    kept++;
  }
  set_free(&seen);
  cJSON_AddItemToObject(index, "packages", packages);
  cJSON_AddStringToObject(index, "workshopIdKey", "steam");
  cJSON *meta = cJSON_CreateObject();
  cJSON_AddNumberToObject(meta, "schemaVersion", MODS_SCHEMA);
  cJSON_AddStringToObject(meta, "source", "smods");
  cJSON_AddStringToObject(meta, "gameKey", gameId);
  cJSON_AddNumberToObject(meta, "count", kept);
  cJSON_AddNumberToObject(meta, "syncedAt", (double)now_ms());
  cJSON_AddNumberToObject(meta, "imported", total);
  int ok = catalog_save("smods", gameId, index, meta);
  cJSON_Delete(meta);
  cJSON_Delete(index);
  cJSON_Delete(root);
  if (!ok) { if (err) *err = mods_dup("写目录失败（磁盘/权限）"); return 0; }
  if (count) *count = kept;
  return 1;
}
