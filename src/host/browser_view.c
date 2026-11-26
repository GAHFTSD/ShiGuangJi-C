/* ============================================================
 * 系统浏览器版“浏览器画布”
 * ------------------------------------------------------------
 * 轻量版不再创建第二个 WebView2。浏览器模块的标签 / 地址栏 / 书签 /
 * 历史继续可用，但网页本身交给系统默认浏览器打开：
 *   · viewShow 只记录地址（界面 resize 时不会反复弹浏览器）
 *   · viewNavigate 才真正 open_url
 *   · 返回状态里 external=true，界面据此显示“已在系统浏览器打开”
 * ============================================================ */
#include "browser_view.h"

static char g_url[2048] = {0};

void browser_view_init(HWND parent) {
  (void)parent;
  g_url[0] = 0;
}

void browser_view_show(int x, int y, int w, int h, double dpr, const char *url) {
  (void)x; (void)y; (void)w; (void)h; (void)dpr;
  if (url && *url) {
    snprintf(g_url, sizeof(g_url), "%s", url);
  }
}

void browser_view_hide(void) { }

void browser_view_navigate(const char *url) {
  if (!url || !*url) return;
  if (str_starts(url, "http://") || str_starts(url, "https://")) {
    snprintf(g_url, sizeof(g_url), "%s", url);
    open_url(url);
  }
}

void browser_view_back(void) { }
void browser_view_forward(void) { }
void browser_view_reload(void) {
  if (g_url[0]) open_url(g_url);
}
void browser_view_stop(void) { }

cJSON *browser_view_state(void) {
  cJSON *o = cJSON_CreateObject();
  cJSON_AddStringToObject(o, "url", g_url);
  cJSON_AddStringToObject(o, "title", "");
  cJSON_AddBoolToObject(o, "canBack", 0);
  cJSON_AddBoolToObject(o, "canForward", 0);
  cJSON_AddBoolToObject(o, "canStop", 0);
  cJSON_AddBoolToObject(o, "loading", 0);
  cJSON_AddBoolToObject(o, "external", 1);
  return o;
}

int browser_view_exists(void) { return 0; }
