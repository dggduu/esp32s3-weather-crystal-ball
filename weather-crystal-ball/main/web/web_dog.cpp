// Dog mode web module: trigger model actions and list available ones.
// Registers the "狗狗互动" page and /api/dog. The page is tagged with
// mode = "dog", so /api/modules only lists it while the dog model is active.

#include <cstdio>
#include <cstring>

#include "app.hpp"
#include "json_lite.hpp"
#include "model.hpp"
#include "web.hpp"

extern "C" {
extern const char dog_html_start[] asm("_binary_dog_html_start");
extern const char dog_html_end[] asm("_binary_dog_html_end");
}

namespace {

esp_err_t handleDogGet(httpd_req_t *req) {
  char out[1024];
  web::JsonBuf j(out, sizeof(out));
  const app::Model *m = app::findModel(app::dogModelName());
  const char *mood = (m && m->moodName()[0]) ? m->moodName() : "calm";
  const char *behavior = (m && m->behaviorName()[0]) ? m->behaviorName() : "idle";
  const char *posture = (m && m->postureName()[0]) ? m->postureName() : "stand";
  const char *location = (m && m->locationName()[0]) ? m->locationName() : "outside";
  const char *action = (m && m->currentAction()[0]) ? m->currentAction() : "none";
  j.add("{\"ok\":true,\"model\":\"%s\",\"mood\":\"%s\",\"behavior\":\"%s\","
        "\"posture\":\"%s\",\"location\":\"%s\",\"action\":\"%s\",\"actions\":[",
        app::dogModelName(), mood, behavior, posture, location, action);
  const int n = app::dogActionCount();
  for (int i = 0; i < n; i++) {
    if (i) j.add(",");
    j.add("\"%s\"", app::dogActionName(i));
  }
  j.add("]}");
  return web::sendJson(req, HTTPD_200, out);
}

esp_err_t handleDogPost(httpd_req_t *req) {
  char body[256];
  json_lite::Document *doc = nullptr;
  if (!web::parseBody(req, body, sizeof(body), &doc)) {
    return web::sendErrorJson(req, HTTPD_400, "invalid JSON body");
  }
  const char *act = doc->string(doc->get(doc->root, "action"), nullptr);
  char name[32] = {};
  if (act) std::snprintf(name, sizeof(name), "%s", act);
  delete doc;
  if (!name[0] || !app::dogAction(name)) {
    return web::sendErrorJson(req, HTTPD_400, "unknown action");
  }
  return web::sendJson(req, HTTPD_200, "{\"ok\":true}");
}

const web::Route kRoutes[] = {
    {"/api/dog", HTTP_GET, handleDogGet},
    {"/api/dog", HTTP_POST, handleDogPost},
};

}  // namespace

void registerDogWebModule() {
  web::Module m = {};
  m.id = "dog";
  m.title = "狗狗互动";
  m.html = dog_html_start;
  m.mode = "dog";
  m.routes = kRoutes;
  m.routeCount = (int)(sizeof(kRoutes) / sizeof(kRoutes[0]));
  web::registerModule(m);
}
