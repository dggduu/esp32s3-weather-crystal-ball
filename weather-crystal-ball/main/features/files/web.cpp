// Model / resource / littlefs file management web module.
// Registers the "模型与文件" page and the /api/files*, /api/resources* routes.
//
// Files live on the littlefs partition mounted at /littlefs (see
// main/services/storage). Uploads are streamed straight to flash (raw request body,
// path in the query string) so no large RAM buffer is needed.
//
// This module is mode-agnostic: the littlefs file manager and the diorama
// model list are core; every other resource group (standee assets, text
// scripts, timed-text resources, ...) is a web::ResourcePanel registered by
// the mode that owns it, so the page and the API only ever expose panels of
// compiled modes.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "app.hpp"
#include "json_lite.hpp"
#include "model.hpp"
#include "storage.hpp"
#include "web.hpp"

extern "C" {
extern const char files_html_start[] asm("_binary_files_html_start");
extern const char files_html_end[] asm("_binary_files_html_end");
}

namespace {

int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool urlDecode(const char *in, char *out, size_t cap) {
  if (!in || !out || cap == 0) return false;
  size_t o = 0;
  for (size_t i = 0; in[i]; i++) {
    char c = in[i];
    if (c == '%' && in[i + 1] && in[i + 2]) {
      const int h1 = hexVal(in[i + 1]);
      const int h2 = hexVal(in[i + 2]);
      if (h1 >= 0 && h2 >= 0) {
        c = (char)((h1 << 4) | h2);
        i += 2;
      }
    } else if (c == '+') {
      c = ' ';
    }
    if (o + 1 >= cap) return false;
    out[o++] = c;
  }
  out[o] = 0;
  return true;
}

bool queryParam(httpd_req_t *req, const char *key, char *out, size_t cap) {
  char qs[512] = {};
  char raw[256] = {};
  out[0] = 0;
  if (httpd_req_get_url_query_str(req, qs, sizeof(qs)) != ESP_OK) return false;
  if (httpd_query_key_value(qs, key, raw, sizeof(raw)) != ESP_OK) return false;
  return urlDecode(raw, out, cap);
}

// Normalize a relative path from a query/body (must start with "/", no "..").
bool cleanPath(const char *in, char *out, size_t cap) {
  if (!in) return false;
  char tmp[192];
  std::snprintf(tmp, sizeof(tmp), "%s", in);
  // Strip trailing slash except root.
  size_t n = std::strlen(tmp);
  while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
  if (n == 0 || tmp[0] != '/') {
    if (n + 2 > sizeof(tmp)) return false;
    std::memmove(tmp + 1, tmp, n + 1);
    tmp[0] = '/';
  }
  char full[256];
  if (!storage::pathOf(tmp, full, sizeof(full))) return false;
  std::snprintf(out, cap, "%s", tmp);
  return true;
}

const char *baseName(const char *path) {
  const char *s = std::strrchr(path, '/');
  return s ? s + 1 : path;
}

bool validResourceId(const char *id) {
  if (!id || !*id) return false;
  if (std::strstr(id, "..") || std::strchr(id, '/') || std::strchr(id, '\\')) {
    return false;
  }
  return std::strlen(id) < storage::kMaxName;
}

const app::Model *findModelByDescriptorId(const char *id, int *indexOut = nullptr) {
  for (int i = 0; i < app::modelCount(); i++) {
    const app::ModelDescriptor *d = app::modelDescriptorAt(i);
    if (d && d->id && !std::strcmp(d->id, id)) {
      if (indexOut) *indexOut = i;
      return app::modelAt(i);
    }
  }
  return nullptr;
}

esp_err_t handleFilesList(httpd_req_t *req) {
  char path[192] = "/";
  char raw[192] = {};
  if (queryParam(req, "path", raw, sizeof(raw))) {
    if (!cleanPath(raw, path, sizeof(path))) {
      return web::sendErrorJson(req, HTTPD_400, "无效路径");
    }
  }
  storage::Entry entries[48];
  const int n = storage::listDir(path, entries, 48);
  if (n < 0) return web::sendErrorJson(req, HTTPD_404, "目录不存在");
  const size_t cap = 10240;
  char *buf = (char *)std::malloc(cap);
  if (!buf) return web::sendErrorJson(req, HTTPD_500, "out of memory");
  web::JsonBuf j(buf, cap);
  j.add("{\"ok\":true,\"path\":\"");
  j.addEscaped(path);
  j.add("\",\"entries\":[");
  for (int i = 0; i < n; i++) {
    const storage::Entry &e = entries[i];
    if (i) j.add(",");
    j.add("{\"name\":\"");
    j.addEscaped(e.name);
    j.add("\",\"path\":\"%s%s%s\",\"dir\":%s,\"size\":%u,\"mtime\":%u}",
          path, std::strcmp(path, "/") ? "/" : "", e.name,
          e.isDir ? "true" : "false", (unsigned)e.size, (unsigned)e.mtime);
  }
  j.add("],\"storage\":{\"total\":%u,\"used\":%u}}",
        (unsigned)storage::totalBytes(), (unsigned)storage::usedBytes());
  const esp_err_t err =
      j.ok ? web::sendJson(req, HTTPD_200, buf)
           : web::sendErrorJson(req, HTTPD_500, "response too large");
  std::free(buf);
  return err;
}

esp_err_t handleFileDownload(httpd_req_t *req) {
  char raw[192] = {};
  char path[192] = {};
  if (!queryParam(req, "path", raw, sizeof(raw)) ||
      !cleanPath(raw, path, sizeof(path))) {
    return web::sendErrorJson(req, HTTPD_400, "无效路径");
  }
  bool dir = false;
  uint32_t size = 0;
  if (!storage::statPath(path, &dir, &size, nullptr) || dir) {
    return web::sendErrorJson(req, HTTPD_404, "文件不存在");
  }
  char full[256];
  if (!storage::pathOf(path, full, sizeof(full))) {
    return web::sendErrorJson(req, HTTPD_400, "无效路径");
  }
  FILE *f = std::fopen(full, "rb");
  if (!f) return web::sendErrorJson(req, HTTPD_500, "无法打开文件");
  char disp[128];
  std::snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", baseName(path));
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Content-Disposition", disp);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  uint8_t chunk[2048];
  size_t got = 0;
  while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
    const esp_err_t err = httpd_resp_send_chunk(req, (const char *)chunk, (ssize_t)got);
    if (err != ESP_OK) {
      std::fclose(f);
      return err;
    }
  }
  std::fclose(f);
  return httpd_resp_send_chunk(req, nullptr, 0);
}

esp_err_t handleFileUpload(httpd_req_t *req) {
  char raw[192] = {};
  char path[192] = {};
  if (!queryParam(req, "path", raw, sizeof(raw)) ||
      !cleanPath(raw, path, sizeof(path)) || !std::strcmp(path, "/")) {
    return web::sendErrorJson(req, HTTPD_400, "无效路径");
  }
  if (storage::isDir(path)) {
    return web::sendErrorJson(req, HTTPD_400, "目标是一个目录");
  }
  if (std::strlen(baseName(path)) >= storage::kMaxName) {
    return web::sendErrorJson(req, HTTPD_400, "文件名过长（最多 63 字节）");
  }
  if (req->content_len <= 0) {
    return web::sendErrorJson(req, HTTPD_400, "空文件");
  }
  const size_t freeBytes =
      storage::totalBytes() > storage::usedBytes()
          ? storage::totalBytes() - storage::usedBytes()
          : 0;
  if ((size_t)req->content_len > freeBytes) {
    return web::sendErrorJson(req, "507 Insufficient Storage", "存储空间不足");
  }
  // Make sure the parent directory exists.
  char parent[192];
  std::snprintf(parent, sizeof(parent), "%s", path);
  char *slash = std::strrchr(parent, '/');
  if (slash && slash != parent) {
    *slash = 0;
    storage::makeDir(parent);
  }
  char tmpRel[224];
  std::snprintf(tmpRel, sizeof(tmpRel), "%s.part", path);
  char tmpFull[256];
  if (!storage::pathOf(tmpRel, tmpFull, sizeof(tmpFull))) {
    return web::sendErrorJson(req, HTTPD_400, "无效路径");
  }
  FILE *f = std::fopen(tmpFull, "wb");
  if (!f) return web::sendErrorJson(req, HTTPD_500, "无法创建文件");
  uint8_t buf[2048];
  size_t total = 0;
  bool ok = true;
  while (total < (size_t)req->content_len) {
    const size_t want = (size_t)req->content_len - total;
    const int r = httpd_req_recv(req, (char *)buf, want < sizeof(buf) ? want : sizeof(buf));
    if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (r <= 0) {
      ok = false;
      break;
    }
    if (std::fwrite(buf, 1, (size_t)r, f) != (size_t)r) {
      ok = false;
      break;
    }
    total += (size_t)r;
  }
  if (std::fclose(f) != 0) ok = false;
  if (!ok) {
    char full[256];
    if (storage::pathOf(tmpRel, full, sizeof(full))) std::remove(full);
    return web::sendErrorJson(req, HTTPD_500, "写入失败（空间不足或文件损坏）");
  }
  if (!storage::renamePath(tmpRel, path)) {
    char full[256];
    if (storage::pathOf(tmpRel, full, sizeof(full))) std::remove(full);
    return web::sendErrorJson(req, HTTPD_500, "保存文件失败");
  }
  char out[320];
  web::JsonBuf j(out, sizeof(out));
  j.add("{\"ok\":true,\"path\":\"");
  j.addEscaped(path);
  j.add("\",\"size\":%u}", (unsigned)total);
  return web::sendJson(req, HTTPD_200, out);
}

esp_err_t handleFileMkdir(httpd_req_t *req) {
  char body[512];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "请求内容格式错误");
  }
  const char *rawPath = doc->string(doc->get(doc->root, "path"), "");
  char path[192] = {};
  const bool okPath = cleanPath(rawPath, path, sizeof(path));
  delete doc;
  if (!okPath || !storage::makeDir(path)) {
    return web::sendErrorJson(req, HTTPD_400, "创建目录失败");
  }
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

esp_err_t handleFileDelete(httpd_req_t *req) {
  char body[512];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "请求内容格式错误");
  }
  const char *rawPath = doc->string(doc->get(doc->root, "path"), "");
  char path[192] = {};
  const bool okPath = cleanPath(rawPath, path, sizeof(path));
  delete doc;
  if (!okPath || !std::strcmp(path, "/")) {
    return web::sendErrorJson(req, HTTPD_400, "无效路径");
  }
  if (!storage::removePath(path)) {
    return web::sendErrorJson(req, HTTPD_400, "删除失败（目录非空或文件不存在）");
  }
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

esp_err_t handleResourcesGet(httpd_req_t *req) {
  const size_t cap = 16384;
  char *buf = (char *)std::malloc(cap);
  if (!buf) return web::sendErrorJson(req, HTTPD_500, "out of memory");
  web::JsonBuf j(buf, cap);

  char modelSel[32] = {};
  storage::getSelection("model", modelSel, sizeof(modelSel), "");
  if (!modelSel[0]) std::snprintf(modelSel, sizeof(modelSel), "%s", app::dogModelName());

  // Built-in diorama model list (a snowglobe-level resource, not mode-owned).
  j.add("{\"ok\":true,\"models\":[");
  for (int i = 0; i < app::modelCount(); i++) {
    const app::ModelDescriptor *d = app::modelDescriptorAt(i);
    if (!d) continue;
    if (i) j.add(",");
    j.add("{\"id\":\"%s\",\"title\":\"", d->id);
    j.addEscaped(d->title ? d->title : d->id);
    j.add("\",\"active\":%s}", !std::strcmp(d->id, modelSel) ? "true" : "false");
  }
  j.add("],\"panels\":[");

  // Mode-owned resource panels: only the modes compiled into this firmware
  // registered theirs (see modes/<mode>/web.cpp), so pages/resources of other
  // modes never appear here.
  web::ResourceItem *items = (web::ResourceItem *)std::malloc(
      sizeof(web::ResourceItem) * web::kMaxResourceItems);
  const int panelCount = web::resourcePanelCount();
  bool firstPanel = true;
  for (int p = 0; p < panelCount; p++) {
    const web::ResourcePanel *panel = web::resourcePanelAt(p);
    if (!panel || !panel->kind) continue;
    char activeId[64] = {};
    int n = 0;
    if (items && panel->list) {
      n = panel->list(items, web::kMaxResourceItems, activeId, sizeof(activeId));
      if (n < 0) n = 0;
      if (n > web::kMaxResourceItems) n = web::kMaxResourceItems;
    }
    if (!firstPanel) j.add(",");
    firstPanel = false;
    j.add("{\"kind\":\"%s\",\"title\":\"", panel->kind);
    j.addEscaped(panel->title ? panel->title : panel->kind);
    j.add("\",\"hint\":\"");
    j.addEscaped(panel->hint ? panel->hint : "");
    j.add("\",\"items\":[");
    for (int i = 0; i < n; i++) {
      const web::ResourceItem &it = items[i];
      if (i) j.add(",");
      j.add("{\"id\":\"");
      j.addEscaped(it.id);
      j.add("\",\"name\":\"");
      j.addEscaped(it.name);
      j.add("\",\"file\":\"");
      j.addEscaped(it.file);
      j.add("\",\"active\":%s}", it.active ? "true" : "false");
    }
    j.add("]}");
  }
  std::free(items);
  j.add("],\"storage\":{\"total\":%u,\"used\":%u,\"mounted\":%s}}",
        (unsigned)storage::totalBytes(), (unsigned)storage::usedBytes(),
        storage::mounted() ? "true" : "false");
  const esp_err_t err =
      j.ok ? web::sendJson(req, HTTPD_200, buf)
           : web::sendErrorJson(req, HTTPD_500, "response too large");
  std::free(buf);
  return err;
}

esp_err_t handleResourcesSelect(httpd_req_t *req) {
  char body[512];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "请求内容格式错误");
  }
  const char *kind = doc->string(doc->get(doc->root, "kind"), "");
  const char *id = doc->string(doc->get(doc->root, "id"), "");
  char k[24] = {}, rid[64] = {};
  std::snprintf(k, sizeof(k), "%s", kind ? kind : "");
  std::snprintf(rid, sizeof(rid), "%s", id ? id : "");
  delete doc;
  if (!validResourceId(rid)) {
    return web::sendErrorJson(req, HTTPD_400, "无效的资源名称");
  }
  if (!std::strcmp(k, "model")) {
    if (!findModelByDescriptorId(rid)) {
      return web::sendErrorJson(req, HTTPD_400, "模型不存在");
    }
    storage::setSelection("model", rid);
    app::requestResourceSelect(app::ResourceKind::Model, rid);
    return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
  }
  // Every other kind belongs to a mode-owned resource panel.
  const web::ResourcePanel *panel = web::findResourcePanel(k);
  if (!panel || !panel->select) {
    return web::sendErrorJson(req, HTTPD_400, "未知资源类型");
  }
  if (!panel->select(rid)) {
    return web::sendErrorJson(req, HTTPD_400, "资源不存在");
  }
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

const web::Route kRoutes[] = {
    {"/api/files", HTTP_GET, handleFilesList},
    {"/api/files/download", HTTP_GET, handleFileDownload},
    {"/api/files/upload", HTTP_POST, handleFileUpload},
    {"/api/files/mkdir", HTTP_POST, handleFileMkdir},
    {"/api/files/delete", HTTP_POST, handleFileDelete},
    {"/api/resources", HTTP_GET, handleResourcesGet},
    {"/api/resources/select", HTTP_POST, handleResourcesSelect},
};

}  // namespace

void registerFilesWebModule() {
  web::Module m = {};
  m.id = "files";
  m.title = "模型与文件";
  m.html = files_html_start;
  m.routes = kRoutes;
  m.routeCount = (int)(sizeof(kRoutes) / sizeof(kRoutes[0]));
  web::registerModule(m);
}
