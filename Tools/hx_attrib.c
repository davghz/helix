#include "HelixFlight.h"
#include "HXAttribute.h"
#include "HelixPreferences.h"
#include "HXSpool.h"
#include <copyfile.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

static int finish(int fd, int rc) {
    int error = errno;
    int closed = close(fd);
    if (!rc) return closed;
    errno = error;
    return rc;
}

/* Keep the append inode in place: a GUI process may hold it across dlopen.
 * A crash between publishing the snapshot and truncation leaves both copies. */
static int rotate(int dir, int fd) {
    const char *temp = "." HX_SPOOL_NAME ".tmp";
    if (unlinkat(dir, temp, 0) && errno != ENOENT) return -1;
    int out = openat(dir, temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (out < 0) return -1;
    int rc = fchmod(out, 0600);
    if (!rc) rc = fcopyfile(fd, out, NULL, COPYFILE_DATA);
    if (!rc) rc = fsync(out);
    rc = finish(out, rc);
    if (!rc) rc = renameat(dir, temp, dir, HX_SPOOL_PREVIOUS);
    if (rc) {
        int error = errno;
        unlinkat(dir, temp, 0);
        errno = error;
        return -1;
    }
    if (fsync(dir) || ftruncate(fd, 0) || fsync(fd)) return -1;
    return 0;
}

static int maintainFile(int dir) {
    const int flags = O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = openat(dir, HX_SPOOL_NAME, flags | O_CREAT | O_EXCL, 0600);
    if (fd >= 0) {
        if (fchmod(fd, 0600)) return finish(fd, -1);
    } else if (errno == EEXIST) {
        fd = openat(dir, HX_SPOOL_NAME, flags);
    }
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st)) return finish(fd, -1);
    if (!S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_nlink != 1 ||
        (st.st_mode & 07777) != 0600) {
        errno = EPERM;
        return finish(fd, -1);
    }
    if (st.st_size < HX_SPOOL_ROTATE_BYTES) return close(fd);
    if (flock(fd, LOCK_EX | LOCK_NB))
        return finish(fd, errno == EWOULDBLOCK ? 0 : -1);
    /* A competing observer may already have rotated before we got the lock. */
    if (fstat(fd, &st)) return finish(fd, -1);
    if (st.st_size < HX_SPOOL_ROTATE_BYTES) return close(fd);
    return finish(fd, rotate(dir, fd));
}

static int maintainSpool(const char *path) {
    if (mkdir(path, 0755) && errno != EEXIST) return -1;
    int dir = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) return -1;
    struct stat st;
    if (fstat(dir, &st)) return finish(dir, -1);
    if (st.st_uid != geteuid() || (st.st_mode & 0022)) {
        errno = EPERM;
        return finish(dir, -1);
    }
    return finish(dir, maintainFile(dir));
}

int main(int argc, char **argv) {
    const char *path = HX_STATE_DIR;
    if (argc == 3 && !strcmp(argv[1], "--state-dir")) path = argv[2];
    else if (argc != 1) { fputs("usage: hx_attrib [--state-dir DIRECTORY]\n", stderr); return 2; }
    // A manual administrator run still sweeps legacy flights. Provision the
    // GUI file only under the same mobile identity as the scheduled job.
    int spoolError = geteuid() == HX_SPOOL_MOBILE_UID ? maintainSpool(path) : 0;
    if (spoolError) perror("hx_attrib GUI spool");
    unsigned threshold = 0;
    int invalid = hxSavedThreshold(&threshold);
    if (invalid) {
        fputs("Cannot read CrashThreshold as an integer from 1 through 5. Using the active threshold. Check Helix settings.\n", stderr);
        threshold = 0;
    }
    if (hxFlightCheck(path, threshold)) { perror("hx_attrib"); return 1; }
    // Deaths inside a v3 BEGIN window feed pair quarantine (HXAttribute.h).
    int attributionError = hxAttributeJournals(path);
    if (attributionError) perror("hx_attrib attribution");
    return invalid || spoolError || attributionError ? 1 : 0;
}
