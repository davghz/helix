// Public libhooker ABI subset. These routines operate in the calling process.
#ifndef HELIX_LIBHOOKER_H
#define HELIX_LIBHOOKER_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum LIBHOOKER_ERR {
    LIBHOOKER_OK = 0,
    LIBHOOKER_ERR_SELECTOR_NOT_FOUND = 1,
    LIBHOOKER_ERR_SHORT_FUNC = 2,
    LIBHOOKER_ERR_BAD_INSN_AT_START = 3,
    LIBHOOKER_ERR_VM = 4,
    LIBHOOKER_ERR_NO_SYMBOL = 5
};

struct libhooker_image;
const char *LHStrError(enum LIBHOOKER_ERR err);
// The caller keeps its dylib loaded for the lifetime of this borrowed image.
struct libhooker_image *LHOpenImage(const char *path);
void LHCloseImage(struct libhooker_image *image);
// Look up public exports in image. Each miss writes NULL; success requires every match.
bool LHFindSymbols(struct libhooker_image *image, const char **names, void **results, size_t count);

#ifdef __cplusplus
}
#endif

#endif
