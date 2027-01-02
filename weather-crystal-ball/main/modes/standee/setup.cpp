// Mode setup: registers the mode's diorama model with the application core.
#include "model.hpp"
#include "model_standee.hpp"

void registerStandeeMode() { app::setCompiledModel(&app::standeeModelDescriptor()); }
