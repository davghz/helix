#ifndef HX_VALIDATE_H
#define HX_VALIDATE_H

#include <limits.h>
#include <stdint.h>
#include <sys/stat.h>

typedef struct {
    struct stat identity;
    uint8_t uuid[16];
    uint8_t digest[32];     /* SHA-256 of the file if UUID is absent */
    char installName[PATH_MAX];
} HXMachO;

/* 1 for a valid header, 0 for an invalid candidate, -1 for an incomplete
 * check (I/O, allocation, or changed file). Incomplete checks set errno
 * and abort preparation. Both failure outcomes supply a static reason. */
int hxValidate(const char *path, HXMachO *info, const char **reason);
int hxSameFile(const struct stat *a, const struct stat *b);

#endif
