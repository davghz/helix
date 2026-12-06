#include <stdio.h>
#include <unistd.h>
int main(void) { setvbuf(stdout, 0, _IONBF, 0); printf("sleeper pid=%d\n", getpid()); for (int i = 0; i < 8; i++) sleep(1); printf("sleeper exit\n"); return 0; }
