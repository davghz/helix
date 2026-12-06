// tfp: can an unprivileged (mobile) process get a task port for its own child? (task_for_pid, entitlements variable)
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
int main(int c, char **v) { mach_port_t t = 0; kern_return_t kr = task_for_pid(mach_task_self(), atoi(v[1]), &t); printf("task_for_pid(%s) kr=%d (%s) port=0x%x\n", v[1], kr, mach_error_string(kr), t); return 0; }
