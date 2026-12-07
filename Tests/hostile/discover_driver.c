#include "HXDiscover.h"
#include <stdio.h>
#include <errno.h>
#include <string.h>
int main(int c,char**v){
  HXDiscovery out;
  const char *r2 = c>2 && v[2][0] ? v[2] : NULL;
  int r = hxDiscover(v[1], r2, &out);
  if (r){ printf("  hxDiscover FAIL errno=%d (%s)\n", errno, strerror(errno)); return 0; }
  printf("  count=%zu\n", out.count);
  for(size_t i=0;i<out.count;i++){
    HXCandidate*it=&out.items[i];
    printf("  [%zu] stem=%-12s fIssue=%-40s pIssue=%s\n", i, it->stem,
           it->filterIssue?it->filterIssue:"-", it->partnerIssue?it->partnerIssue:"-");
  }
  hxDiscoverFree(&out);
  return 0;
}
