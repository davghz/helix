#include "HXValidate.h"
#include <stdio.h>
int main(int argc, char **argv){
  for(int i=1;i<argc;i++){
    HXMachO info; const char *reason="(null)";
    int r = hxValidate(argv[i], &info, &reason);
    printf("r=%d reason=%-40s %s\n", r, reason?reason:"(ok)", argv[i]);
  }
  return 0;
}
