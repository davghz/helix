#include "HelixLibhooker.h"
#include "HelixSubstrate.h"

const char *LHStrError(enum LIBHOOKER_ERR err) {
    switch (err) {
        case LIBHOOKER_OK: return "No errors took place";
        case LIBHOOKER_ERR_SELECTOR_NOT_FOUND: return "Objective-C selector not found";
        case LIBHOOKER_ERR_SHORT_FUNC: return "Function is too short";
        case LIBHOOKER_ERR_BAD_INSN_AT_START: return "Unsupported instruction at function entry";
        case LIBHOOKER_ERR_VM: return "Virtual memory operation failed";
        case LIBHOOKER_ERR_NO_SYMBOL: return "Missing symbol";
        default: return "Unknown error";
    }
}

struct libhooker_image *LHOpenImage(const char *path) {
    return MSGetImageByName(path);
}

void LHCloseImage(struct libhooker_image *image) {
    MSCloseImage(image);
}

bool LHFindSymbols(struct libhooker_image *image, const char **names, void **results, size_t count) {
    if (count && !results) return false;
    bool foundAll = image != NULL;
    for (size_t i = 0; i < count; ++i) {
        results[i] = image && names ? MSFindSymbol(image, names[i]) : NULL;
        if (!results[i]) foundAll = false;
    }
    return foundAll;
}
