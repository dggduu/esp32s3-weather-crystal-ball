// Mode setup: registers the mode's diorama model with the application core.
#include "model.hpp"
#include "model_house.hpp"

void registerHouseMode() { app::setCompiledModel(&app::houseModelDescriptor()); }
