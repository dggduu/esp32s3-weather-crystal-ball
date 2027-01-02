// Mode setup: registers the mode's diorama model with the application core.
#include "model.hpp"
#include "model_tree.hpp"

void registerTreeMode() { app::setCompiledModel(&app::treeModelDescriptor()); }
