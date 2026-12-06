#include "HXLog.h"

#include <errno.h>
#include <fcntl.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *value(const char *s) {
    return s && *s ? s : "-";
}

bool hxLogIsGUI(const HXLogIdentity *id) {
    if (!id) return false;
    const char *path = value(id->executablePath);
    return strstr(path, ".app/") || strstr(path, ".appex/") ||
           !strcmp(value(id->image), "SpringBoard") ||
           !strcmp(value(id->image), "Preferences");
}

// The log is evidence, so nobody but its owner may rewrite it: mode 0644,
// owned by mobile. A root process that creates it (or meets a legacy
// root-owned one) hands it to mobile, so GUI processes keep appending to the
// main log; root can always append. A mobile process repairs a legacy 0666 log.
static void ownLog(int fd, const struct stat *st, bool created) {
    if (geteuid() == 0 && (created || st->st_uid == 0))
        (void)fchown(fd, HX_LOG_OWNER_UID, HX_LOG_OWNER_UID);
    if (created || ((st->st_uid == geteuid() || geteuid() == 0) && (st->st_mode & 07777) != 0644))
        (void)fchmod(fd, 0644);
}

static int openLogFile(int dir, const char *name) {
    int flags = O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
    int fd = openat(dir, name, flags | O_CREAT | O_EXCL, 0644);
    bool created = fd >= 0;
    if (!created && errno == EEXIST) fd = openat(dir, name, flags);
    if (fd < 0) return -1;
    struct stat st;
    int rc = fstat(fd, &st);
    if (!rc && (!S_ISREG(st.st_mode) || st.st_nlink != 1)) {
        errno = EINVAL;
        rc = -1;
    }
    if (!rc) ownLog(fd, &st, created);
    if (!rc) return fd;
    int error = errno;
    close(fd);
    errno = error;
    return -1;
}

static int logDirectory(const char *path) {
    int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
    int dir = open(path, flags);
    if (dir >= 0 || errno != ENOENT) return dir;
    bool created = !mkdir(path, 0755);
    if (!created && errno != EEXIST) return -1;
    dir = open(path, flags);
    // A root process must not leave mobile's state directory root-owned:
    // hx_attrib, hx_state and the pane all write there as mobile.
    if (dir >= 0 && created && geteuid() == 0) (void)fchown(dir, HX_LOG_OWNER_UID, HX_LOG_OWNER_UID);
    if (dir >= 0 && created && fchmod(dir, 0755)) {
        int error = errno;
        close(dir);
        errno = error;
        return -1;
    }
    return dir;
}

// Serialize rotators of the same inode without waiting on other processes.
// A process with append access alone can still log when directory updates fail.
static int rotateIfLarge(int dir, const char *name, int fd) {
    struct stat st, current;
    if (fstat(fd, &st) || st.st_size < 262144 || flock(fd, LOCK_EX | LOCK_NB)) return fd;
    char *backup = NULL;
    if (!fstatat(dir, name, &current, AT_SYMLINK_NOFOLLOW) &&
        st.st_dev == current.st_dev && st.st_ino == current.st_ino &&
        asprintf(&backup, "%s.1", name) >= 0 && !renameat(dir, name, dir, backup)) {
        int next = openLogFile(dir, name);
        if (next >= 0) {
            close(fd);
            fd = next;
        }
    }
    free(backup);
    flock(fd, LOCK_UN);
    return fd;
}

static int appendLine(const char *path, const char *line, size_t length) {
    char *parts = strdup(path);
    if (!parts) return -1;
    char *slash = strrchr(parts, '/');
    const char *parent = ".", *name = parts;
    if (slash) {
        *slash = 0;
        name = slash + 1;
        parent = *parts ? parts : "/";
    }
    int dir = logDirectory(parent);
    int fd = dir < 0 ? -1 : openLogFile(dir, name);
    if (fd >= 0) fd = rotateIfLarge(dir, name, fd);
    int error = errno;
    if (dir >= 0) close(dir);
    free(parts);
    if (fd < 0) { errno = error; return -1; }
    int rc = 0;
    while (!rc && length) {
        ssize_t n = write(fd, line, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (!n) errno = EIO;
            rc = -1;
        } else {
            line += n;
            length -= (size_t)n;
        }
    }
    error = errno;
    if (close(fd) && !rc) return -1;
    errno = error;
    return rc;
}

int hxLogWrite(const char *logPath, const HXLogIdentity *id, const char *fmt, ...) {
    if (!id || !fmt) { errno = EINVAL; return 0; }
    char *message = NULL, *line = NULL;
    va_list ap;
    va_start(ap, fmt);
    int length = vasprintf(&message, fmt, ap);
    va_end(ap);
    if (length >= 0)
        length = asprintf(&line, "%lld pid=%d image=%s bundle=%s executable=%s loader=%s %s\n",
                          (long long)time(NULL), getpid(), value(id->image),
                          value(id->bundleID), value(id->executablePath),
                          value(id->loaderPath), message);
    free(message);
    if (length < 0) {
        os_log_error(OS_LOG_DEFAULT, "Helix: cannot format loader event for %{public}s, loader=%{public}s",
                     value(id->image), value(id->loaderPath));
        return HX_LOG_SYSTEM;
    }
    for (int i = 0; i < length - 1; i++)
        if ((unsigned char)line[i] < 32 || line[i] == 127) line[i] = '?';
    int sinks = 0;
    if (!appendLine(logPath ? logPath : HX_LOG_PATH, line, (size_t)length)) sinks = HX_LOG_FILE;
    int fileError = sinks ? 0 : errno;
    // A GUI process runs as mobile and cannot append to a root-owned legacy log.
    // This device has no `log` binary, so os_log alone would make SpringBoard a
    // silent blank in the record. Fall back to a sibling file this process can
    // create for itself. The main log is retried on every later event.
    if (!sinks && logPath == NULL) {
        char fallback[512];
        snprintf(fallback, sizeof fallback, "%s/loader-mobile.log", HX_LOG_DIR);
        if (!appendLine(fallback, line, (size_t)length)) sinks = HX_LOG_FILE;
    }
    // A sandboxed app (App Store / containerized) may be denied both Helix log
    // paths. Its own container's tmp directory is always writable, so the
    // loader's decisions for that app stay inspectable (root reads it there).
    if (!sinks && logPath == NULL) {
        const char *home = getenv("HOME");
        if (home && strstr(home, "/Containers/Data/")) {
            char containerLog[1024];
            snprintf(containerLog, sizeof containerLog, "%s/tmp/helix-loader.log", home);
            if (!appendLine(containerLog, line, (size_t)length)) sinks = HX_LOG_FILE;
        }
    }
    if (fileError || hxLogIsGUI(id)) {
        line[length - 1] = 0;
        if (fileError)
            os_log_error(OS_LOG_DEFAULT, "Helix: log append errno=%d %{public}s", fileError, line);
        else
            os_log(OS_LOG_DEFAULT, "Helix: %{public}s", line);
        sinks |= HX_LOG_SYSTEM;
    }
    free(line);
    return sinks;
}
