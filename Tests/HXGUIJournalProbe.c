#include "HXJournal.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uuid/uuid.h>

// Only the test build redirects the legacy journal's linkat call here. Mark
// its existing sequence file immutable, invoke the real syscall, and restore
// its flags. All journal operations before and after that call are unmodified.
#undef linkat
extern int linkat(int, const char *, int, const char *, int);
static int links;

int hxProbeLinkAt(int srcDir, const char *src, int dstDir, const char *dst, int flags) {
    links++;
    if (strcmp(src, "00000000000000000001.bin") || strcmp(dst, ".latest") || flags) {
        fprintf(stderr, "unexpected linkat arguments\n");
        _exit(2);
    }
    int fd = openat(srcDir, src, O_RDONLY | O_NOFOLLOW);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || fchflags(fd, st.st_flags | UF_IMMUTABLE)) {
        perror("fixture fchflags");
        _exit(2);
    }
    int rc = linkat(srcDir, src, dstDir, dst, flags);
    int error = rc < 0 ? errno : 0;
    if (fchflags(fd, st.st_flags) || close(fd)) {
        perror("fixture restore");
        _exit(2);
    }
    printf("simulated restriction: linkat(dir, \"%s\", dir, \"%s\", %d) = %d errno=%d (%s)\n",
           src, dst, flags, rc, error, strerror(error));
    errno = error;
    return rc;
}

int main(int argc, char **argv) {
    if (argc != 3 || (strcmp(argv[1], "legacy") && strcmp(argv[1], "gui"))) return 2;
    bool gui = !strcmp(argv[1], "gui");
    HXLogIdentity identity = gui ?
        (HXLogIdentity){"SpringBoard", "com.apple.springboard", "/Fixture/SpringBoard.app/SpringBoard", "/Fixture/Loader"} :
        (HXLogIdentity){"JournalProbe", NULL, "/Fixture/JournalProbe", "/Fixture/Loader"};
    uuid_t uuid;
    uuid_generate(uuid);
    HXJournalCandidate candidate = {.stem="Fixture", .plistPath="/Fixture/Fixture.plist",
        .partnerPath="/Fixture/Fixture.dylib", .reason="matched", .accepted=true, .uuid=uuid};
    HXJournal *journal = hxJournalPrepare(argv[2], &identity, &candidate, 1, NULL, 1);
    if (!gui) {
        int error = errno;
        bool unexpected = journal != NULL || error != EPERM || links != 1;
        hxJournalClose(journal);
        return unexpected;
    }
    if (!journal || hxJournalRecord(journal, HX_JOURNAL_BEGIN, 0, uuid, 0) ||
        hxJournalRecord(journal, HX_JOURNAL_RETURNED, 0, uuid, 0)) {
        perror("GUI journal");
        hxJournalClose(journal);
        return 1;
    }
    hxJournalClose(journal);
    printf("GUI publication: pid=%d linkat_calls=%d\n", getpid(), links);
    return links != 0;
}
