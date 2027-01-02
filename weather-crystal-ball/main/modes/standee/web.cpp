// Standee mode web slice: registers the standee resource panel shown on the
// "模型与文件" page (/api/resources). The image -> .sst converter is a
// standalone browser PWA (repo folder standee-maker/) and is not compiled into
// the firmware: the device only stores and displays the uploaded .sst assets.

#include <cstdio>
#include <cstring>

#include "app.hpp"
#include "model.hpp"
#include "storage.hpp"
#include "web.hpp"

namespace {

using app::Model;

constexpr int kMaxAssets = 32;

const Model *findStandeeModel() {
  for (int i = 0; i < app::modelCount(); i++) {
    const Model *m = app::modelAt(i);
    if (m && !std::strcmp(m->id(), "standee")) return m;
  }
  return nullptr;
}

int listStandeePanel(web::ResourceItem *out, int max, char *activeId,
                     size_t activeCap) {
  if (activeId && activeCap) activeId[0] = 0;
  char files[kMaxAssets][storage::kMaxName];
  const int fileCount = storage::listFiles("/standee", ".sst", files, kMaxAssets);
  const Model *standee = findStandeeModel();

  char activeName[64] = {};
  if (standee && standee->imageIndex() >= 0) {
    std::snprintf(activeName, sizeof(activeName), "%s", standee->imageName());
  }
  if (!activeName[0]) {
    char selFile[storage::kMaxName] = {};
    storage::getSelection("standee", selFile, sizeof(selFile), "");
    for (int i = 0; i < fileCount; i++) {
      if (!std::strcmp(files[i], selFile)) {
        std::snprintf(activeName, sizeof(activeName), "%s", files[i]);
        break;
      }
    }
  }

  int count = 0;
  for (int i = 0; i < fileCount && count < max; i++) {
    const char *display =
        (standee && i < standee->imageCount()) ? standee->imageNameAt(i) : files[i];
    web::ResourceItem &it = out[count++];
    it = web::ResourceItem{};
    std::snprintf(it.id, sizeof(it.id), "%s", display);
    std::snprintf(it.name, sizeof(it.name), "%s", display);
    std::snprintf(it.file, sizeof(it.file), "/standee/%s", files[i]);
    it.active = !std::strcmp(display, activeName) || !std::strcmp(files[i], activeName);
  }
  if (activeId && activeCap) {
    std::snprintf(activeId, activeCap, "%s", activeName);
  }
  return count;
}

bool selectStandeePanel(const char *id) {
  if (!id || !*id) return false;
  const Model *standee = findStandeeModel();
  if (!standee) return false;
  for (int i = 0; i < standee->imageCount(); i++) {
    if (!std::strcmp(standee->imageNameAt(i), id)) {
      return app::requestResourceSelect(app::ResourceKind::Standee, id);
    }
  }
  return false;
}

const web::ResourcePanel kStandeePanel = {
    "standee",
    "立牌模型资源（/standee/*.sst）",
    "用浏览器打开仓库里的 standee-maker 网页应用（可离线 PWA）或运行 "
    "tools/img2standee.py 生成 .sst 文件；上传后点击“使用”切换当前立牌图片。",
    listStandeePanel,
    selectStandeePanel,
};

}  // namespace

void registerStandeeWebModule() {
  web::registerResourcePanel(kStandeePanel);
}
