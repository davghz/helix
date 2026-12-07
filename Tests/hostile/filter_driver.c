#include "HXFilter.h"
#include <stdio.h>
int main(int c,char**v){
  const char *img = "SpringBoard", *bid="com.apple.springboard";
  for(int i=1;i<c;i++){
    const char*reason=NULL; struct stat id;
    int r=hxFilterMatch(v[i],img,bid,&reason,&id);
    printf("r=%-2d %-42s %s\n",r,reason?reason:"-",v[i]);
  }
  return 0;
}
