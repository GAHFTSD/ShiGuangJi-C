/* ============================================================
 * 拾光集 · MOD 模块内部头文件
 * ------------------------------------------------------------
 * 只给 src/modules/mods 下的 .c 用；对外契约仍在 docs/模组插件设计.md。
 * 字符串一律 UTF-8；路径用 Win32 反斜杠。
 * ============================================================ */
#ifndef SGJ_MODS_INTERNAL_H
#define SGJ_MODS_INTERNAL_H

#include "../module_common.h"
#include <winhttp.h>

#define MODS_SCHEMA 1
#define MODS_MAX 1024
#define MODS_UA "ShiGuangJi/1.0 (mods; +https://github.com/luoyupan/ShiGuangJi)"

/* ---------------- 小工具 ---------------- */
void mods_lock_init(void);
void mods_enter(void);
void mods_leave(void);
void mods_emit(const char *suffix, cJSON *payload);          /* -> mod:mods:<suffix>，转移所有权 */
void mods_emit_json(const char *suffix, const char *json);
char *mods_join3(const char *a, const char *b, const char *c);
char *mods_data(const char *sub);
char *mods_game_file(const char *kind, const char *id);                            /* <data>/mods[/sub] */
char *mods_norm(const char *p);                              /* 反斜杠 + 去尾部分隔符 */
int mods_starts_ci(const char *s, const char *prefix);
int mods_ends_ci(const char *s, const char *suffix);
int mods_path_within(const char *root, const char *child);   /* child 规范化后是否在 root 下 */
char *mods_safe_name(const char *s);                         /* 文件名/目录名净化 */
int64_t mods_now(void);
char *mods_read_text(const char *path);
int mods_write_json(const char *path, const cJSON *v);
cJSON *mods_read_json(const char *path);
cJSON *mods_json_get(cJSON *o, const char *k);
const char *mods_jstr(cJSON *o, const char *k, const char *d);
int64_t mods_jint(cJSON *o, const char *k, int64_t d);
char *mods_dup(const char *s);

/* ---------------- 游戏库（只读 games 命名空间） ---------------- */
typedef struct {
  char id[64];
  char name[192];
  char appid[32];
  char platform[32];
  char path[1024];
  char exe[1024];
  char modDir[1024];
  char cover[1024];
  int installed;
  int hidden;
  int hasModDir;
} GameInfo;

cJSON *games_root(void);                                     /* 深拷贝，调用方 delete */
cJSON *games_find(cJSON *root, const char *id);
int game_info(cJSON *g, GameInfo *out);
cJSON *games_meta_json(void);

/* ---------------- 绑定 / 源 ---------------- */
cJSON *mods_store_root(void);
void mods_store_save(cJSON *root);                           /* 转移所有权 */
cJSON *mods_settings(void);
const char *binding_key(cJSON *bindings, const char *gameId, const char *source);
const char *map_thunderstore(const GameInfo *g);
const char *map_smods(const GameInfo *g);                    /* 非空表示这个游戏有 smods 源 */
cJSON *sources_for_game(GameInfo *g, cJSON *bindings);

/* ---------------- 目录（分片 JSON） ---------------- */
typedef struct {
  cJSON *index;
  int64_t loadedAt;
} CatalogRef;

char *catalog_path(const char *source, const char *key);
char *catalog_meta_path(const char *source, const char *key);
CatalogRef catalog_load(const char *gameId, const char *source, const char *key, char **err);
void catalog_invalidate(void);
int catalog_save(const char *source, const char *key, cJSON *index, cJSON *meta);
cJSON *catalog_find(cJSON *index, const char *packageId);
cJSON *catalog_list(CatalogRef ref, cJSON *opts);
cJSON *catalog_categories(CatalogRef ref);
cJSON *catalog_detail(CatalogRef ref, const char *packageId);
void catalog_meta_info(const char *source, const char *key, cJSON *out);
int smods_import_file(const char *gameId, const char *path, int *count, char **err);

/* ---------------- Provider ---------------- */
typedef struct {
  char *body;
  char *error;
  int status;
} ModHttp;

int http_get_text(const char *url, int timeout_ms, ModHttp *out);
void http_free(ModHttp *r);
int thunderstore_sync(const char *community, const char *gameKey, int *count, char **err);
int thunderstore_detail(const char *community, const char *packageId, cJSON **out, char **err);
int thunderstore_resolve(const char *community, cJSON *pkg, const char *version,
                         char **url, int64_t *size, char **err);
char *sync_start(const char *gameId, const char *source, const char *key, int force, char **err);
cJSON *sync_status(const char *gameId, const char *source);
char *smods_import_start(const char *gameId, const char *path, char **err);
int mods_target(const GameInfo *g, char **root, const char **mode, char **err);
char *import_start(const char *gameId, const char *path, char **err);

/* ---------------- 队列 / 下载 / 安装 ---------------- */
typedef struct ModTask {
  char taskId[48];
  char gameId[64];
  char source[32];
  char gameKey[160];
  char packageId[160];
  char version[64];
  char mode[16];
  char state[24];
  char url[2048];
  char file[1024];
  char error[512];
  char installId[48];
  int64_t received;
  int64_t total;
  int64_t createdAt;
  int confirmed;
  int keepArchive;
  volatile LONG stop;
  int running;
  struct ModTask *next;
} ModTask;

void queue_init(void);
char *queue_start(const char *gameId, const char *source, const char *gameKey,
                  const char *packageId, const char *version, const char *mode,
                  int confirmed, char **err);
cJSON *queue_json(void);
cJSON *queue_action(const char *taskId, const char *action, char **err);
void queue_pump(void);

cJSON *installed_json(const char *gameId);
 cJSON *installed_records(const char *gameId);
cJSON *installed_find(const char *gameId, const char *installId);
int installed_toggle(const char *gameId, const char *installId, int on, char **err);
int installed_uninstall(const char *gameId, const char *installId, char **err);
void installed_changed(const char *gameId, const char *installId, const char *action);

/* ---------------- 冲突 ---------------- */
cJSON *conflict_check(const char *gameId);
cJSON *conflict_check_plan(const char *gameId, const char *source, const char *packageId,
                           const char *version);
cJSON *rules_root(void);
int rules_save(cJSON *rules);
cJSON *rules_import_file(const char *path, char **err);
int rules_export_file(const char *path, char **err);

/* ---------------- 杂项 ---------------- */
int mods_start_worker(void *(*fn)(void *), void *arg);
int mods_extract_zip(const char *zip, const char *dest, char **err);
int mods_hash_set_add(void **set, const char *s);
int64_t mods_disk_free(const char *dir);

#endif
