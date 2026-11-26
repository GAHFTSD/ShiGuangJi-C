/* ============================================================
 * 拾光集 · 冲突检查（L1 + 文件证据）
 * ------------------------------------------------------------
 * 结论 = 证据 + 规则，绝不给“可能冲突”这种不可行动的话。
 * ============================================================ */
#include "mods.h"

/* ---------------- 规则库 ---------------- */
cJSON *rules_root(void) {
  char *p = mods_join3(mods_data("rules"), "rules.json", NULL);
  cJSON *r = mods_read_json(p);
  free(p);
  if (!cJSON_IsObject(r)) {
    if (r) cJSON_Delete(r);
    r = cJSON_CreateObject();
    cJSON_AddNumberToObject(r, "schemaVersion", MODS_SCHEMA);
    cJSON_AddStringToObject(r, "version", "builtin-0");
    cJSON_AddNumberToObject(r, "updatedAt", 0);
    cJSON_AddItemToObject(r, "entries", cJSON_CreateArray());
  }
  if (!cJSON_IsArray(mods_json_get(r, "entries"))) {
    cJSON_DeleteItemFromObjectCaseSensitive(r, "entries");
    cJSON_AddItemToObject(r, "entries", cJSON_CreateArray());
  }
  return r;
}

int rules_save(cJSON *rules) {
  if (!rules) return 0;
  json_set_int(rules, "schemaVersion", MODS_SCHEMA);
  if (!mods_json_get(rules, "updatedAt")) json_set_int(rules, "updatedAt", now_ms());
  char *p = mods_join3(mods_data("rules"), "rules.json", NULL);
  int ok = mods_write_json(p, rules);
  free(p);
  return ok;
}

cJSON *rules_import_file(const char *path, char **err) {
  if (err) *err = NULL;
  cJSON *r = mods_read_json(path);
  if (!r) { if (err) *err = mods_dup("不是合法的 JSON"); return NULL; }
  cJSON *entries = mods_json_get(r, "entries");
  if (!cJSON_IsArray(entries)) { cJSON_Delete(r); if (err) *err = mods_dup("规则文件缺少 entries 数组"); return NULL; }
  if (!mods_json_get(r, "version")) cJSON_AddStringToObject(r, "version", "imported");
  cJSON_AddNumberToObject(r, "updatedAt", (double)now_ms());
  return r;
}

int rules_export_file(const char *path, char **err) {
  if (err) *err = NULL;
  cJSON *r = rules_root();
  int ok = mods_write_json(path, r);
  cJSON_Delete(r);
  if (!ok && err) *err = mods_dup("写文件失败");
  return ok;
}

/* ---------------- 小工具 ---------------- */
static cJSON *mk_finding(const char *code, const char *severity, const char *title,
                         const char *detail, cJSON *packages, cJSON *evidence,
                         const char *suggestion, const char *source, const char *ruleId) {
  cJSON *f = cJSON_CreateObject();
  cJSON_AddStringToObject(f, "id", code);
  cJSON_AddStringToObject(f, "code", code);
  cJSON_AddStringToObject(f, "severity", severity);
  cJSON_AddStringToObject(f, "title", title);
  cJSON_AddStringToObject(f, "detail", detail);
  cJSON_AddItemToObject(f, "packages", packages ? packages : cJSON_CreateArray());
  cJSON_AddItemToObject(f, "evidence", evidence ? evidence : cJSON_CreateArray());
  if (suggestion) cJSON_AddStringToObject(f, "suggestion", suggestion);
  cJSON_AddStringToObject(f, "source", source ? source : "meta");
  if (ruleId) cJSON_AddStringToObject(f, "ruleId", ruleId); else cJSON_AddItemToObject(f, "ruleId", cJSON_CreateNull());
  return f;
}

static cJSON *ev_obj(const char *kind, const char *value, const char *path) {
  cJSON *e = cJSON_CreateObject();
  cJSON_AddStringToObject(e, "kind", kind ? kind : "");
  cJSON_AddStringToObject(e, "value", value ? value : "");
  if (path && *path) cJSON_AddStringToObject(e, "path", path); else cJSON_AddItemToObject(e, "path", cJSON_CreateNull());
  return e;
}

static cJSON *str_arr(const char *a, const char *b) {
  cJSON *arr = cJSON_CreateArray();
  if (a && *a) cJSON_AddItemToArray(arr, cJSON_CreateString(a));
  if (b && *b) cJSON_AddItemToArray(arr, cJSON_CreateString(b));
  return arr;
}

static int dep_satisfied(const char *dep, cJSON *items, cJSON **hit, int *hitDisabled) {
  if (hit) *hit = NULL;
  if (hitDisabled) *hitDisabled = 0;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, items) {
    const char *pkg = mods_jstr(it, "packageId", "");
    const char *ver = mods_jstr(it, "version", "");
    if (!pkg[0]) continue;
    int match = !_stricmp(dep, pkg);
    if (!match && ver[0]) {
      size_t n = strlen(pkg) + strlen(ver) + 2;
      char *full = (char *)xmalloc(n);
      snprintf(full, n, "%s-%s", pkg, ver);
      match = !_stricmp(dep, full);
      free(full);
    }
    if (!match && mods_starts_ci(dep, pkg) && dep[strlen(pkg)] == '-') {
      char c = dep[strlen(pkg) + 1];
      if (c >= '0' && c <= '9') match = 1;
    }
    if (match) {
      if (hit) *hit = it;
      if (hitDisabled) *hitDisabled = json_bool(it, "enabled", 1) ? 0 : 1;
      return 1;
    }
  }
  return 0;
}

static int item_has_file(const cJSON *item, const char *suffix, char *found, size_t n) {
  cJSON *files = mods_json_get((cJSON *)item, "files");
  cJSON *f = NULL;
  cJSON_ArrayForEach(f, files) {
    const char *rel = mods_jstr(f, "rel", "");
    if (suffix && !mods_ends_ci(rel, suffix)) continue;
    if (found && n) snprintf(found, n, "%s", rel);
    return 1;
  }
  return 0;
}

/* ---------------- 规则匹配 ---------------- */
static int match_cond(cJSON *cond, cJSON *item) {
  if (!cJSON_IsObject(cond)) return 0;
  cJSON *v;
  v = mods_json_get(cond, "packageId");
  if (v && cJSON_IsString(v) && _stricmp(v->valuestring, mods_jstr(item, "packageId", ""))) return 0;
  v = mods_json_get(cond, "source");
  if (v && cJSON_IsString(v) && _stricmp(v->valuestring, mods_jstr(item, "source", ""))) return 0;
  v = mods_json_get(cond, "workshopId");
  if (v && cJSON_IsString(v) && strcmp(v->valuestring, mods_jstr(item, "workshopId", ""))) return 0;
  v = mods_json_get(cond, "modInfoName");
  if (v && cJSON_IsString(v)) {
    cJSON *mi = mods_json_get(item, "modInfo");
    if (!mi || strcmp(v->valuestring, mods_jstr(mi, "name", ""))) return 0;
  }
  v = mods_json_get(cond, "pluginGuid");
  if (v && cJSON_IsString(v)) {
    cJSON *guids = mods_json_get(item, "guids");
    if (!mod_str_in_array(guids, v->valuestring)) return 0;
  }
  v = mods_json_get(cond, "fileName");
  if (v && cJSON_IsString(v)) {
    char found[512] = "";
    if (!item_has_file(item, v->valuestring, found, sizeof(found))) return 0;
  }
  v = mods_json_get(cond, "folderName");
  if (v && cJSON_IsString(v)) {
    cJSON *files = mods_json_get(item, "files");
    cJSON *f = cJSON_GetArrayItem(files, 0);
    const char *rel = f ? mods_jstr(f, "rel", "") : "";
    const char *bar = strchr(rel, '\\');
    size_t n = bar ? (size_t)(bar - rel) : strlen(rel);
    if (strlen(v->valuestring) != n || _strnicmp(rel, v->valuestring, n)) return 0;
  }
  v = mods_json_get(cond, "namePattern");
  if (v && cJSON_IsString(v)) {
    char *a = str_lower(mods_jstr(item, "packageId", ""));
    char *b = str_lower(v->valuestring);
    int hit = strstr(a, b) ? 1 : 0;
    free(a); free(b);
    if (!hit) return 0;
  }
  return 1;
}

static int rule_match(cJSON *cond, cJSON *item) {
  if (!cJSON_IsObject(cond)) return 0;
  cJSON *any = mods_json_get(cond, "any");
  if (cJSON_IsArray(any)) {
    cJSON *c = NULL;
    cJSON_ArrayForEach(c, any) if (match_cond(c, item)) return 1;
    return 0;
  }
  return match_cond(cond, item);
}

/* ---------------- 检查 ---------------- */
static void add_summary(cJSON *summary, const char *sev) {
  const char *key = !strcmp(sev, "block") ? "block" : (!strcmp(sev, "warn") ? "warn" : "info");
  cJSON *v = mods_json_get(summary, key);
  json_set_int(summary, key, (int)mods_jint(summary, key, 0) + 1);
  (void)v;
}

static void add_cache_summary(const char *gameId, cJSON *summary) {
  cJSON *p = cJSON_CreateObject();
  cJSON_AddNumberToObject(p, "schemaVersion", MODS_SCHEMA);
  cJSON_AddNumberToObject(p, "checkedAt", (double)now_ms());
  cJSON_AddItemToObject(p, "summary", cJSON_Duplicate(summary, 1));
  char *path = mods_game_file("conflicts", gameId);
  mods_write_json(path, p);
  free(path);
  cJSON_Delete(p);
}

static void evidence_scan_stats(cJSON *items, int *files, int *dlls, int *modInfos, int *guids) {
  *files = 0; *dlls = 0; *modInfos = 0; *guids = 0;
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, items) {
    cJSON *fs = mods_json_get(it, "files");
    *files += cJSON_GetArraySize(fs);
    cJSON *f = NULL;
    cJSON_ArrayForEach(f, fs) {
      const char *rel = mods_jstr(f, "rel", "");
      if (mods_ends_ci(rel, ".dll")) (*dlls)++;
      if (mods_ends_ci(rel, "mod.info")) (*modInfos)++;
    }
    *guids += cJSON_GetArraySize(mods_json_get(it, "guids"));
  }
}

cJSON *conflict_check(const char *gameId) {
  cJSON *out = cJSON_CreateObject();
  cJSON *findings = cJSON_CreateArray();
  cJSON *summary = cJSON_CreateObject();
  cJSON_AddNumberToObject(summary, "block", 0);
  cJSON_AddNumberToObject(summary, "warn", 0);
  cJSON_AddNumberToObject(summary, "info", 0);

  cJSON *recs = installed_records(gameId);
  cJSON *items = mods_json_get(recs, "items");
  cJSON *rules = rules_root();
  cJSON *entries = mods_json_get(rules, "entries");
  int n = cJSON_GetArraySize(items);
  int files = 0, dlls = 0, modInfos = 0, guids = 0;
  evidence_scan_stats(items, &files, &dlls, &modInfos, &guids);

  /* 1) 缺依赖 / 依赖被停用 */
  for (int i = 0; i < n; i++) {
    cJSON *it = cJSON_GetArrayItem(items, i);
    cJSON *deps = mods_json_get(it, "dependencies");
    cJSON *d = NULL;
    cJSON_ArrayForEach(d, deps) {
      if (!cJSON_IsString(d) || !d->valuestring[0]) continue;
      cJSON *hit = NULL; int disabled = 0;
      if (dep_satisfied(d->valuestring, items, &hit, &disabled)) {
        if (disabled) {
          char t[512], det[600];
          snprintf(t, sizeof(t), "前置被停用：%s", mods_jstr(hit, "packageId", ""));
          snprintf(det, sizeof(det), "「%s」依赖的 %s 已安装但被停用，启用后才能一起工作。",
                   mods_jstr(it, "packageId", ""), d->valuestring);
          cJSON *pk = str_arr(mods_jstr(it, "packageId", ""), mods_jstr(hit, "packageId", ""));
          cJSON *ev = cJSON_CreateArray();
          cJSON_AddItemToArray(ev, ev_obj("dependency", d->valuestring, NULL));
          cJSON *f = mk_finding("disabled-dependency", "warn", t, det, pk, ev,
                                "启用这个前置", "meta", NULL);
          cJSON_AddItemToArray(findings, f);
          add_summary(summary, "warn");
        }
      } else {
        char t[512], det[700];
        snprintf(t, sizeof(t), "缺少前置：%s", d->valuestring);
        snprintf(det, sizeof(det), "「%s」依赖 %s，但当前没有安装。先装前置，否则游戏会报错。",
                 mods_jstr(it, "packageId", ""), d->valuestring);
        cJSON *pk = str_arr(mods_jstr(it, "packageId", ""), NULL);
        cJSON *ev = cJSON_CreateArray();
        cJSON_AddItemToArray(ev, ev_obj("dependency", d->valuestring, NULL));
        cJSON *f = mk_finding("missing-dependency", "block", t, det, pk, ev,
                              "一起安装前置（或在目录里搜索它）", "meta", NULL);
        cJSON_AddItemToArray(findings, f);
        add_summary(summary, "block");
      }
    }
  }

  /* 2) 同包重复安装 */
  for (int i = 0; i < n; i++) {
    cJSON *a = cJSON_GetArrayItem(items, i);
    for (int j = i + 1; j < n; j++) {
      cJSON *b = cJSON_GetArrayItem(items, j);
      if (_stricmp(mods_jstr(a, "packageId", ""), mods_jstr(b, "packageId", ""))) continue;
      char det[600];
      snprintf(det, sizeof(det), "「%s」已经装了 %s，这次又装了 %s。同一个包装两份会互相覆盖。",
               mods_jstr(a, "packageId", ""), mods_jstr(a, "version", ""), mods_jstr(b, "version", ""));
      cJSON *ev = cJSON_CreateArray();
      cJSON_AddItemToArray(ev, ev_obj("install", mods_jstr(a, "installId", ""), NULL));
      cJSON_AddItemToArray(ev, ev_obj("install", mods_jstr(b, "installId", ""), NULL));
      cJSON *f = mk_finding("duplicate-package", "info",
                            "同一个模组装了两次",
                            det, str_arr(mods_jstr(a, "packageId", ""), NULL), ev,
                            "卸载其中一个版本", "meta", NULL);
      cJSON_AddItemToArray(findings, f);
      add_summary(summary, "info");
    }
  }

  /* 3) 文件覆盖：同一相对路径被两个安装写入 */
  typedef struct { const char *rel; const char *installId; const char *pkg; } FileRef;
  int cap = files > 0 ? files : 1;
  FileRef *refs = (FileRef *)xmalloc(sizeof(FileRef) * (size_t)cap);
  int nr = 0;
  for (int i = 0; i < n; i++) {
    cJSON *it = cJSON_GetArrayItem(items, i);
    cJSON *fs = mods_json_get(it, "files");
    cJSON *f = NULL;
    cJSON_ArrayForEach(f, fs) {
      if (nr >= cap) break;
      refs[nr].rel = mods_jstr(f, "rel", "");
      refs[nr].installId = mods_jstr(it, "installId", "");
      refs[nr].pkg = mods_jstr(it, "packageId", "");
      nr++;
    }
  }
  /* 按 rel 排序后相邻比较 */
  for (int i = 0; i < nr; i++) {
    for (int j = i + 1; j < nr; j++) {
      if (_stricmp(refs[j].rel, refs[i].rel) < 0) { FileRef t = refs[i]; refs[i] = refs[j]; refs[j] = t; }
    }
  }
  for (int i = 0; i < nr; ) {
    int j = i + 1;
    while (j < nr && !_stricmp(refs[j].rel, refs[i].rel)) j++;
    if (j - i >= 2) {
      int distinct = 0;
      for (int k = i + 1; k < j; k++) if (strcmp(refs[k].installId, refs[i].installId)) distinct = 1;
      if (distinct) {
        char t[512], det[800];
        snprintf(t, sizeof(t), "文件被多个模组覆盖：%s", path_basename(refs[i].rel));
        snprintf(det, sizeof(det), "「%s」和「%s」都会写 %s。后装的会覆盖先装的，通常是版本冲突或重复安装。",
                 refs[i].pkg, refs[j - 1].pkg, refs[i].rel);
        cJSON *ev = cJSON_CreateArray();
        cJSON_AddItemToArray(ev, ev_obj("file", refs[i].rel, refs[i].rel));
        cJSON *f = mk_finding("file-overwrite", "block", t, det,
                              str_arr(refs[i].pkg, refs[j - 1].pkg), ev,
                              "卸载/停用其中一个包", "file", NULL);
        cJSON_AddItemToArray(findings, f);
        add_summary(summary, "block");
      }
    }
    i = j;
  }
  free(refs);

  /* 4) 插件 GUID 重复（BepInEx） */
  for (int i = 0; i < n; i++) {
    cJSON *a = cJSON_GetArrayItem(items, i);
    cJSON *ga = mods_json_get(a, "guids");
    cJSON *g = NULL;
    cJSON_ArrayForEach(g, ga) {
      if (!cJSON_IsString(g)) continue;
      for (int j = i + 1; j < n; j++) {
        cJSON *b = cJSON_GetArrayItem(items, j);
        cJSON *gb = mods_json_get(b, "guids");
        if (!mod_str_in_array(gb, g->valuestring)) continue;
        char t[512], det[700];
        snprintf(t, sizeof(t), "插件 GUID 重复：%s", g->valuestring);
        snprintf(det, sizeof(det), "「%s」与「%s」都注册 %s，BepInEx 只会加载一个。",
                 mods_jstr(a, "packageId", ""), mods_jstr(b, "packageId", ""), g->valuestring);
        cJSON *ev = cJSON_CreateArray();
        cJSON_AddItemToArray(ev, ev_obj("guid", g->valuestring, NULL));
        cJSON *f = mk_finding("plugin-guid-duplicate", "block", t, det,
                              str_arr(mods_jstr(a, "packageId", ""), mods_jstr(b, "packageId", "")),
                              ev, "只保留一个版本", "file", NULL);
        cJSON_AddItemToArray(findings, f);
        add_summary(summary, "block");
      }
    }
  }

  /* 5) 天际线 mod.info 同名 */
  for (int i = 0; i < n; i++) {
    cJSON *a = cJSON_GetArrayItem(items, i);
    cJSON *mia = mods_json_get(a, "modInfo");
    const char *na = mia ? mods_jstr(mia, "name", "") : "";
    if (!na[0]) continue;
    for (int j = i + 1; j < n; j++) {
      cJSON *b = cJSON_GetArrayItem(items, j);
      cJSON *mib = mods_json_get(b, "modInfo");
      const char *nb = mib ? mods_jstr(mib, "name", "") : "";
      if (!nb[0] || _stricmp(na, nb)) continue;
      char det[600];
      snprintf(det, sizeof(det), "两个 MOD 的 mod.info 都叫「%s」，游戏里会分不清（常见于同一 MOD 的手动版 + 工坊版）。", na);
      cJSON *ev = cJSON_CreateArray();
      cJSON_AddItemToArray(ev, ev_obj("modinfo", na, NULL));
      cJSON *f = mk_finding("modinfo-name-duplicate", "warn", "同名 MOD", det,
                            str_arr(mods_jstr(a, "packageId", ""), mods_jstr(b, "packageId", "")),
                            ev, "只保留一个来源", "file", NULL);
      cJSON_AddItemToArray(findings, f);
      add_summary(summary, "warn");
    }
  }

  /* 6) 规则库：声明不兼容 / 前置 */
  cJSON *rule = NULL;
  cJSON_ArrayForEach(rule, entries) {
    if (!cJSON_IsObject(rule)) continue;
    const char *rid = mods_jstr(rule, "id", "");
    cJSON *gameKeys = mods_json_get(rule, "gameKeys");
    if (cJSON_IsArray(gameKeys) && cJSON_GetArraySize(gameKeys) > 0) {
      int gameOk = 0;
      cJSON *gk = NULL;
      cJSON_ArrayForEach(gk, gameKeys) {
        if (!cJSON_IsString(gk)) continue;
        if (!strcmp(gk->valuestring, "*") ||
            !strcmp(gk->valuestring, gameId)) { gameOk = 1; break; }
      }
      if (!gameOk) continue;
    }
    cJSON *match = mods_json_get(rule, "match");
    cJSON *cw = mods_json_get(rule, "conflictsWith");
    cJSON *req = mods_json_get(rule, "requires");
    const char *sev = mods_jstr(rule, "severity", "warn");
    const char *code = mods_jstr(rule, "code", "incompatible-declared");
    const char *reason = mods_jstr(rule, "reason", "");
    for (int i = 0; i < n; i++) {
      cJSON *it = cJSON_GetArrayItem(items, i);
      if (!rule_match(match, it)) continue;
      if (cw) {
        for (int j = 0; j < n; j++) {
          if (j == i) continue;
          cJSON *other = cJSON_GetArrayItem(items, j);
          if (!rule_match(cw, other)) continue;
          char t[512], det[900];
          snprintf(t, sizeof(t), "规则声明不兼容：%s ↔ %s",
                   mods_jstr(it, "packageId", ""), mods_jstr(other, "packageId", ""));
          snprintf(det, sizeof(det), "%s", reason[0] ? reason : "规则库声明这两个模组不能同时启用。");
          cJSON *ev = cJSON_CreateArray();
          cJSON_AddItemToArray(ev, ev_obj("rule", rid, NULL));
          cJSON *f = mk_finding(code, sev, t, det,
                                str_arr(mods_jstr(it, "packageId", ""), mods_jstr(other, "packageId", "")),
                                ev, "按规则停用一个", "rule", rid);
          cJSON_AddItemToArray(findings, f);
          add_summary(summary, sev);
        }
      }
      if (req) {
        int satisfied = 0;
        for (int j = 0; j < n; j++) {
          if (j == i) continue;
          if (rule_match(req, cJSON_GetArrayItem(items, j))) { satisfied = 1; break; }
        }
        if (!satisfied) {
          char t[512], det[900];
          snprintf(t, sizeof(t), "规则要求的前置没装：%s", mods_jstr(it, "packageId", ""));
          snprintf(det, sizeof(det), "%s", reason[0] ? reason : "规则库声明这个模组需要另一个前置。");
          cJSON *ev = cJSON_CreateArray();
          cJSON_AddItemToArray(ev, ev_obj("rule", rid, NULL));
          cJSON *f = mk_finding("missing-dependency", sev, t, det,
                                str_arr(mods_jstr(it, "packageId", ""), NULL), ev,
                                "按规则安装前置", "rule", rid);
          cJSON_AddItemToArray(findings, f);
          add_summary(summary, sev);
        }
      }
    }
  }

  cJSON_AddNumberToObject(out, "schemaVersion", MODS_SCHEMA);
  cJSON_AddStringToObject(out, "gameId", gameId);
  cJSON_AddNumberToObject(out, "checkedAt", (double)now_ms());
  cJSON_AddItemToObject(out, "summary", summary);
  cJSON_AddItemToObject(out, "findings", findings);

  cJSON *cov = cJSON_CreateObject();
  cJSON *checks = cJSON_CreateArray();
  const char *ck[] = { "duplicate-package", "missing-dependency", "file-overwrite",
                       "plugin-guid-duplicate", "modinfo-name-duplicate", "declared-incompatible" };
  for (int i = 0; i < 6; i++) cJSON_AddItemToArray(checks, cJSON_CreateString(ck[i]));
  cJSON_AddItemToObject(cov, "checks", checks);
  cJSON *skipped = cJSON_CreateArray();
  cJSON *sk = cJSON_CreateObject();
  cJSON_AddStringToObject(sk, "check", "bethesda-record-override");
  cJSON_AddStringToObject(sk, "reason", "v1 未实现记录级分析");
  cJSON_AddItemToArray(skipped, sk);
  cJSON *sk2 = cJSON_CreateObject();
  cJSON_AddStringToObject(sk2, "check", "missing-master");
  cJSON_AddStringToObject(sk2, "reason", "v1 只记录 master，不做缺失判定");
  cJSON_AddItemToArray(skipped, sk2);
  cJSON_AddItemToObject(cov, "skipped", skipped);
  cJSON *rulesMeta = cJSON_CreateObject();
  cJSON_AddStringToObject(rulesMeta, "version", mods_jstr(rules, "version", ""));
  cJSON_AddNumberToObject(rulesMeta, "count", cJSON_GetArraySize(entries));
  cJSON_AddItemToObject(cov, "rules", rulesMeta);
  cJSON *scanned = cJSON_CreateObject();
  cJSON_AddNumberToObject(scanned, "installed", n);
  cJSON_AddNumberToObject(scanned, "files", files);
  cJSON_AddNumberToObject(scanned, "dlls", dlls);
  cJSON_AddNumberToObject(scanned, "modInfos", modInfos);
  cJSON_AddNumberToObject(scanned, "guids", guids);
  cJSON_AddItemToObject(cov, "scanned", scanned);
  cJSON_AddItemToObject(out, "coverage", cov);

  add_cache_summary(gameId, summary);
  cJSON_Delete(rules);
  cJSON_Delete(recs);
  return out;
}

/* ---------------- 安装前检查 ---------------- */
cJSON *conflict_check_plan(const char *gameId, const char *source, const char *packageId,
                           const char *version) {
  cJSON *out = cJSON_CreateObject();
  cJSON *findings = cJSON_CreateArray();
  cJSON *summary = cJSON_CreateObject();
  cJSON_AddNumberToObject(summary, "block", 0);
  cJSON_AddNumberToObject(summary, "warn", 0);
  cJSON_AddNumberToObject(summary, "info", 0);

  cJSON *recs = installed_records(gameId);
  cJSON *items = mods_json_get(recs, "items");

  /* 目录目标 */
  int needTarget = 0; char *suggest = NULL;
  {
    cJSON *groot = games_root();
    cJSON *gj = games_find(groot, gameId);
    if (gj) {
      GameInfo g; game_info(gj, &g);
      char *root = NULL; char *err = NULL;
      if (!mods_target(&g, &root, NULL, &err)) { needTarget = 1; suggest = mods_dup(g.modDir); }
      free(root); free(err);
    } else needTarget = 1;
    cJSON_Delete(groot);
  }

  /* 目录里的包信息 */
  cJSON *pkg = NULL;
  {
    char key[192] = "";
    cJSON *groot = games_root();
    cJSON *gj = games_find(groot, gameId);
    if (gj) {
      GameInfo g; game_info(gj, &g);
      cJSON *store = mods_store_root();
      cJSON *bindings = mods_json_get(store, "bindings");
      cJSON *srcs = sources_for_game(&g, bindings);
      cJSON *s = NULL;
      cJSON_ArrayForEach(s, srcs) if (!strcmp(mods_jstr(s, "id", ""), source)) {
        snprintf(key, sizeof(key), "%s", mods_jstr(s, "key", ""));
        break;
      }
      cJSON_Delete(srcs); cJSON_Delete(store);
    }
    cJSON_Delete(groot);
    if (key[0]) {
      CatalogRef ref = catalog_load(gameId, source, key, NULL);
      cJSON *p = ref.index ? catalog_find(ref.index, packageId) : NULL;
      if (p) pkg = cJSON_Duplicate(p, 1);
    }
  }

  cJSON *deps = NULL;
  if (pkg) {
    cJSON *vers = mods_json_get(pkg, "versions");
    cJSON *v = NULL;
    cJSON_ArrayForEach(v, vers) {
      if (!version || !*version || !strcmp(mods_jstr(v, "version", ""), version)) {
        deps = mods_json_get(v, "dependencies");
        break;
      }
    }
    if (!deps) {
      cJSON *latest = cJSON_GetArrayItem(vers, 0);
      deps = mods_json_get(latest, "dependencies");
    }
  }

  if (deps) {
    cJSON *d = NULL;
    cJSON_ArrayForEach(d, deps) {
      if (!cJSON_IsString(d) || !d->valuestring[0]) continue;
      cJSON *hit = NULL; int disabled = 0;
      if (!dep_satisfied(d->valuestring, items, &hit, &disabled)) {
        char t[512], det[700];
        snprintf(t, sizeof(t), "缺少前置：%s", d->valuestring);
        snprintf(det, sizeof(det), "「%s」依赖 %s，当前没有安装。", packageId ? packageId : "", d->valuestring);
        cJSON *ev = cJSON_CreateArray();
        cJSON_AddItemToArray(ev, ev_obj("dependency", d->valuestring, NULL));
        cJSON *f = mk_finding("missing-dependency", "block", t, det,
                              str_arr(packageId, NULL), ev, "一起安装前置", "meta", NULL);
        cJSON_AddItemToArray(findings, f);
        add_summary(summary, "block");
      } else if (disabled) {
        char det[700];
        snprintf(det, sizeof(det), "前置 %s 已安装但被停用。", d->valuestring);
        cJSON *ev = cJSON_CreateArray();
        cJSON_AddItemToArray(ev, ev_obj("dependency", d->valuestring, NULL));
        cJSON *f = mk_finding("disabled-dependency", "warn", "前置被停用", det,
                              str_arr(packageId, mods_jstr(hit, "packageId", "")), ev,
                              "启用前置", "meta", NULL);
        cJSON_AddItemToArray(findings, f);
        add_summary(summary, "warn");
      }
    }
  }

  /* 同包已装 */
  cJSON *it = NULL;
  cJSON_ArrayForEach(it, items) {
    if (_stricmp(mods_jstr(it, "packageId", ""), packageId ? packageId : "")) continue;
    char det[600];
    snprintf(det, sizeof(det), "「%s」已经装了 %s；这次会再装 %s。",
             packageId ? packageId : "", mods_jstr(it, "version", ""), version && *version ? version : "最新版");
    cJSON *ev = cJSON_CreateArray();
    cJSON_AddItemToArray(ev, ev_obj("install", mods_jstr(it, "installId", ""), NULL));
    cJSON *f = mk_finding("duplicate-package", "info", "这个包已经装过", det,
                          str_arr(packageId, NULL), ev, "先卸载旧版本，或确认要覆盖", "meta", NULL);
    cJSON_AddItemToArray(findings, f);
    add_summary(summary, "info");
  }

  /* 规则：声明不兼容 */
  cJSON *rules = rules_root();
  cJSON *entries = mods_json_get(rules, "entries");
  cJSON *rule = NULL;
  cJSON_ArrayForEach(rule, entries) {
    if (!cJSON_IsObject(rule)) continue;
    cJSON *match = mods_json_get(rule, "match");
    /* 计划包的“虚拟条目” */
    cJSON *tmp = cJSON_CreateObject();
    cJSON_AddStringToObject(tmp, "packageId", packageId ? packageId : "");
    cJSON_AddStringToObject(tmp, "source", source ? source : "");
    if (!rule_match(match, tmp)) { cJSON_Delete(tmp); continue; }
    cJSON *cw = mods_json_get(rule, "conflictsWith");
    if (cw) {
      cJSON *other = NULL;
      cJSON_ArrayForEach(other, items) {
        if (!rule_match(cw, other)) continue;
        const char *sev = mods_jstr(rule, "severity", "warn");
        char t[512], det[900];
        snprintf(t, sizeof(t), "规则声明不兼容：%s ↔ %s", packageId ? packageId : "",
                 mods_jstr(other, "packageId", ""));
        snprintf(det, sizeof(det), "%s", mods_jstr(rule, "reason", "规则库声明这两个模组不能同时启用。"));
        cJSON *ev = cJSON_CreateArray();
        cJSON_AddItemToArray(ev, ev_obj("rule", mods_jstr(rule, "id", ""), NULL));
        cJSON *f = mk_finding(mods_jstr(rule, "code", "incompatible-declared"), sev, t, det,
                              str_arr(packageId, mods_jstr(other, "packageId", "")), ev,
                              "按规则停用一个", "rule", mods_jstr(rule, "id", ""));
        cJSON_AddItemToArray(findings, f);
        add_summary(summary, sev);
      }
    }
    cJSON_Delete(tmp);
  }
  cJSON_Delete(rules);

  int block = (int)mods_jint(summary, "block", 0);
  int warn = (int)mods_jint(summary, "warn", 0);
  cJSON_AddBoolToObject(out, "canInstall", block == 0);
  cJSON_AddBoolToObject(out, "needConfirm", block == 0 && warn > 0);
  cJSON_AddBoolToObject(out, "needTarget", needTarget);
  if (suggest) cJSON_AddStringToObject(out, "suggest", suggest); else cJSON_AddStringToObject(out, "suggest", "");
  free(suggest);
  cJSON_AddItemToObject(out, "summary", summary);
  cJSON_AddItemToObject(out, "findings", findings);
  cJSON *cov = cJSON_CreateObject();
  cJSON *checks = cJSON_CreateArray();
  const char *ck[] = { "missing-dependency", "disabled-dependency", "duplicate-package", "declared-incompatible" };
  for (int i = 0; i < 4; i++) cJSON_AddItemToArray(checks, cJSON_CreateString(ck[i]));
  cJSON_AddItemToObject(cov, "checks", checks);
  cJSON *skipped = cJSON_CreateArray();
  cJSON *sk = cJSON_CreateObject();
  cJSON_AddStringToObject(sk, "check", "file-overwrite");
  cJSON_AddStringToObject(sk, "reason", "要等解压后才知道文件清单");
  cJSON_AddItemToArray(skipped, sk);
  cJSON_AddItemToObject(cov, "skipped", skipped);
  cJSON_AddItemToObject(out, "coverage", cov);
  cJSON_Delete(pkg);
  cJSON_Delete(recs);
  return out;
}
