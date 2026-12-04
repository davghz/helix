// Alternate initializer. Link HelixLoader.c without HX_WITH_CONSTRUCTOR.
#include "HXLoad.h"

__attribute__((constructor))
static void helix_boot(void) { hxLoaderRunFromAddress(&helix_boot); }
