#include "model.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace app {

namespace {
constexpr int kMaxModels = 16;
constexpr int kMaxId = 32;
constexpr int kMaxTitle = 64;
ModelDescriptor g_models[kMaxModels] = {};
char g_ids[kMaxModels][kMaxId] = {};
char g_titles[kMaxModels][kMaxTitle] = {};
int g_count = 0;
const ModelDescriptor *g_compiled = nullptr;
BubbleDrawFn g_bubble_drawer = nullptr;
}  // namespace

void setCompiledModel(const ModelDescriptor *desc) { g_compiled = desc; }
const ModelDescriptor *compiledModel() { return g_compiled; }
void setBubbleDrawer(BubbleDrawFn fn) { g_bubble_drawer = fn; }
BubbleDrawFn bubbleDrawer() { return g_bubble_drawer; }

bool registerModel(const ModelDescriptor &desc) {
  if (!desc.id || !*desc.id || !desc.create) return false;
  for (int i = 0; i < g_count; i++) {
    if (!std::strcmp(g_models[i].id, desc.id)) return false;  // already registered
  }
  if (g_count >= kMaxModels) return false;
  // Copy id/title so descriptors may come from runtime data (littlefs model
  // manifests) instead of static string literals.
  std::snprintf(g_ids[g_count], sizeof(g_ids[0]), "%s", desc.id);
  std::snprintf(g_titles[g_count], sizeof(g_titles[0]), "%s",
                desc.title && *desc.title ? desc.title : desc.id);
  g_models[g_count] = ModelDescriptor{g_ids[g_count], g_titles[g_count], desc.create};
  g_count++;
  return true;
}

void clearModels() { g_count = 0; }

int modelCount() { return g_count; }

const ModelDescriptor *modelDescriptorAt(int index) {
  if (index < 0 || index >= g_count) return nullptr;
  return &g_models[index];
}

const Model *modelAt(int index) {
  if (index < 0 || index >= g_count) return nullptr;
  return g_models[index].create();
}

const Model *findModel(const char *nameOrIndex) {
  if (!nameOrIndex || !*nameOrIndex) return nullptr;
  char *end = nullptr;
  const long n = std::strtol(nameOrIndex, &end, 10);
  if (end && *end == '\0') return modelAt((int)n);
  for (int i = 0; i < g_count; i++) {
    const ModelDescriptor &d = g_models[i];
    if (!std::strcmp(d.id, nameOrIndex) ||
        (d.title && !std::strcmp(d.title, nameOrIndex))) {
      return d.create();
    }
  }
  return nullptr;
}

}  // namespace app
