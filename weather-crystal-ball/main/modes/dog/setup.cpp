// Mode setup: registers the dog model and its bubble overlay drawer.
#include "model.hpp"
#include "model_dog.hpp"

#if defined(CONFIG_SNOWGLOBE_DOG_BUBBLE) && CONFIG_SNOWGLOBE_DOG_BUBBLE
#include "dog_bubble.hpp"
#endif

void registerDogMode() {
  app::setCompiledModel(&app::dogModelDescriptor());
#if defined(CONFIG_SNOWGLOBE_DOG_BUBBLE) && CONFIG_SNOWGLOBE_DOG_BUBBLE
  app::setBubbleDrawer(&app::DogBubble::draw);
#endif
}
