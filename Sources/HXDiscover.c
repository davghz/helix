#include "HXDiscover.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Tests can compile the two default paths into an owned fixture. */
#ifndef HX_PACKAGE_OWNER
#define HX_PACKAGE_OWNER 0
#endif

enum { maxCandidates = 4096 };

typedef struct {
    const char *entry;
    char path[PATH_MAX];
    struct stat st;
    uid_t owner;
} Root;

static int sameNode(const struct stat *a, const struct stat *b) {
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino;
}

static int trusted(const struct stat *st, uid_t owner) {
    return !(st->st_mode & (S_IWGRP | S_IWOTH)) &&
           (st->st_uid == 0 || st->st_uid == owner);
}

/* The system roots additionally require a protected canonical ancestry.
 * Explicit roots are caller-selected trust anchors (including mobile's
 * private fixtures beneath the device temporary directory). */
static int protectedAncestry(char *path) {
    char *end = path;
    while ((end = strchr(end + 1, '/')) != NULL) {
        *end = 0;
        struct stat parent;
        int ok = stat(path, &parent) == 0 && S_ISDIR(parent.st_mode) && trusted(&parent, 0);
        *end = '/';
        if (!ok) return 0;
    }
    return 1;
}

static int join(char *out, const char *dir, const char *name, const char *ext) {
    int length = snprintf(out, PATH_MAX, "%s/%s%s", dir, name, ext);
    if (length >= 0 && length < PATH_MAX) return 0;
    errno = ENAMETOOLONG;
    return -1;
}

/* A missing/bad entry is a skip. Resource and I/O errors invalidate the scan. */
static const char *lookupFailure(int *fatal) {
    switch (errno) {
        case ENOENT: case ENOTDIR: case ELOOP: case ENAMETOOLONG: case EACCES: case EPERM:
            return "absent or inaccessible package entry";
        default:
            *fatal = errno;
            return "cannot inspect package entry";
    }
}

/* The caller supplies the trust anchors. Check every directory below the
 * selected anchor, including symlink destinations in the other package root. */
static const char *resolve(const char *entry, char *path, struct stat *st,
                           const Root *roots, size_t count, int *fatal) {
    char target[PATH_MAX];
    if (!realpath(entry, target)) return lookupFailure(fatal);
    for (size_t i = 0; i < count; ++i) {
        size_t length = strlen(roots[i].path);
        if (strncmp(target, roots[i].path, length) || target[length] != '/')
            continue;
        char *end = target + length;
        do {
            char saved = *end;
            *end = 0;
            struct stat parent;
            if (stat(target, &parent)) return lookupFailure(fatal);
            *end = saved;
            if (!S_ISDIR(parent.st_mode) || !trusted(&parent, roots[i].owner))
                return "untrusted package directory";
        } while ((end = strchr(end + 1, '/')) != NULL);
        if (stat(target, st)) return lookupFailure(fatal);
        if (!S_ISREG(st->st_mode)) return "not a regular package file";
        if (!trusted(st, roots[i].owner)) return "untrusted package file";
        strcpy(path, target);
        return NULL;
    }
    return "package entry resolves outside tweak roots";
}

static int addEntry(HXDiscovery *out, size_t *capacity, const Root *root,
                    const Root *roots, size_t count, const char *name, size_t stemLen) {
    if (stemLen > NAME_MAX) { errno = ENAMETOOLONG; return -1; }
    if (out->count == *capacity) {
        if (out->count >= maxCandidates) { errno = E2BIG; return -1; }
        size_t next = *capacity ? *capacity * 2 : 8;
        HXCandidate *items = realloc(out->items, next * sizeof *items);
        if (!items) return -1;
        out->items = items;
        *capacity = next;
    }
    HXCandidate *c = &out->items[out->count++];
    memset(c, 0, sizeof *c);
    memcpy(c->stem, name, stemLen);
    if (join(c->plistEntry, root->entry, name, "") ||
        join(c->partnerEntry, root->entry, c->stem, ".dylib")) return -1;
    int fatal = 0;
    c->filterIssue = resolve(c->plistEntry, c->plist, &c->plistIdentity, roots, count, &fatal);
    if (fatal) return -1;
    struct stat entry;
    if (lstat(c->partnerEntry, &entry)) {
        if (errno != ENOENT) {
            c->partnerIssue = lookupFailure(&fatal);
            return fatal ? -1 : 0;
        }
        if (join(c->partnerEntry, root->entry, c->stem, "")) return -1;
        if (lstat(c->partnerEntry, &entry)) {
            c->partnerIssue = lookupFailure(&fatal);
            return fatal ? -1 : 0;
        }
        if (!S_ISREG(entry.st_mode)) {
            c->partnerIssue = "no regular .dylib or extensionless partner";
            return 0;
        }
    }
    c->partnerIssue = resolve(c->partnerEntry, c->partner, &c->identity, roots, count, &fatal);
    return fatal ? -1 : 0;
}

static int scan(const Root *root, const Root *roots, size_t nRoots,
                HXDiscovery *out, size_t *capacity) {
    DIR *dir = opendir(root->path);
    if (!dir) return -1;
    struct stat opened;
    int err = 0;
    if (fstat(dirfd(dir), &opened)) err = errno;
    else if (!sameNode(&root->st, &opened)) err = ESTALE;
    while (!err) {
        errno = 0;
        struct dirent *de = readdir(dir);
        if (!de) { err = errno; break; }
        size_t length = strlen(de->d_name);
        if (de->d_name[0] == '.' || length <= 6 || strcmp(de->d_name + length - 6, ".plist"))
            continue;
        if (addEntry(out, capacity, root, roots, nRoots, de->d_name, length - 6))
            err = errno;
    }
    struct stat after;
    if (!err) {
        if (fstat(dirfd(dir), &after)) err = errno;
        else if (after.st_ctimespec.tv_sec != opened.st_ctimespec.tv_sec ||
                 after.st_ctimespec.tv_nsec != opened.st_ctimespec.tv_nsec) err = ESTALE;
    }
    if (closedir(dir) && !err) err = errno;
    if (err) { errno = err; return -1; }
    return 0;
}

static int order(const void *a, const void *b) {
    const HXCandidate *x = a, *y = b;
    int cmp = strcmp(x->stem, y->stem);
    if (!cmp) cmp = strcmp(x->plist, y->plist);
    if (!cmp) cmp = strcmp(x->plistEntry, y->plistEntry);
    return cmp;
}

void hxDiscoverFree(HXDiscovery *out) {
    for (size_t i = 0; i < out->count; ++i) free(out->items[i].conflict);
    free(out->items);
    *out = (HXDiscovery){0};
}

static int duplicates(HXDiscovery *out) {
    /* Each directory contributes at most one plist of a given stem. */
    size_t kept = 0;
    for (size_t i = 0; i < out->count; ++i) {
        HXCandidate *c = &out->items[i];
        HXCandidate *prev = kept ? &out->items[kept - 1] : NULL;
        if (prev && !strcmp(prev->stem, c->stem)) {
            if (!prev->filterIssue && !c->filterIssue && !prev->partnerIssue && !c->partnerIssue &&
                sameNode(&prev->plistIdentity, &c->plistIdentity) && sameNode(&prev->identity, &c->identity))
                continue;
            if (asprintf(&prev->conflict, "conflicting stem at %s and %s", prev->plistEntry, c->plistEntry) < 0)
                return -1;
            prev->filterIssue = c->filterIssue = prev->conflict;
        }
        if (kept != i) {
            out->items[kept] = *c;
            c->conflict = NULL;
        }
        ++kept;
    }
    out->count = kept;
    return 0;
}

int hxDiscover(const char *first, const char *second, HXDiscovery *out) {
    if (!out) { errno = EINVAL; return -1; }
    *out = (HXDiscovery){0};
    if (!first || !*first) { errno = EINVAL; return -1; }
    const char *paths[] = {first, second};
    Root roots[2];
    size_t count = 0;
    for (size_t i = 0; i < 2 && paths[i]; ++i) {
        Root *r = &roots[count];
        r->entry = paths[i];
        if (!realpath(r->entry, r->path)) {
            if (errno == ENOENT) {
                /* A present but dangling root is an incomplete inventory. */
                struct stat link;
                if (lstat(r->entry, &link) && errno == ENOENT) continue;
                errno = ENOENT;
            }
            return -1;
        }
        if (stat(r->path, &r->st)) return -1;
        if (!S_ISDIR(r->st.st_mode)) { errno = ENOTDIR; return -1; }
        int systemRoot = !strcmp(r->entry, HX_TWEAK_DIR) || !strcmp(r->entry, HX_TWEAK_DIR_ALT);
        r->owner = systemRoot ? HX_PACKAGE_OWNER : geteuid();
        if (!trusted(&r->st, r->owner) ||
            (systemRoot && r->owner == 0 && !protectedAncestry(r->path))) {
            errno = EPERM;
            return -1;
        }
        if (count && sameNode(&roots[0].st, &r->st)) continue;
        ++count;
    }
    size_t capacity = 0;
    for (size_t i = 0; i < count; ++i)
        if (scan(&roots[i], roots, count, out, &capacity)) goto fail;
    if (out->count > 1) {
        qsort(out->items, out->count, sizeof *out->items, order);
        if (duplicates(out)) goto fail;
    }
    return 0;
fail: {
    int err = errno;
    hxDiscoverFree(out);
    errno = err;
    return -1;
}
}
