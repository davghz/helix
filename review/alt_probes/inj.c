#include <stdio.h>
#include <mach-o/dyld.h>
__attribute__((constructor)) static void ctor(void) { printf("inj: constructor ran in %s\n", _dyld_get_image_name(0)); }
