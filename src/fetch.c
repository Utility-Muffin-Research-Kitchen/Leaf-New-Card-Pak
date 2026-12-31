/* The files a card is made from, out of their releases and over Wi-Fi.
 *
 * newcard-get adds to NAME.part in the app's own folder, so a later run goes on
 * where this one ends. A file only gets its name once its hash is right. */
#include "nc.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

static unsigned long long total, before; /* bytes of all the files, and of those that are whole */

static unsigned long long size_of(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (unsigned long long)st.st_size : 0;
}

static char *part_of(const nc_payload *p, char *path, size_t size) {
    return nc_path(path, size, "%s/%s.part", nc_state, p->name);
}

unsigned long long nc_fetched(const nc_payload *p) {
    char part[1024];
    unsigned long long n = size_of(part_of(p, part, sizeof part));
    return n <= (unsigned long long)p->size ? n : 0;
}

/* got BYTES TOTAL SECONDS-LEFT, about once a second. -1: too early to say */
static void tell(unsigned long long part) {
    static double at, speed;
    static unsigned long long last;
    static int times;
    double now = nc_now();
    unsigned long long got = before + part;
    if (at > 0 && now - at < 1) return;
    if (at > 0 && got >= last) {
        double s = (double)(got - last) / (now - at);
        speed = times++ ? 0.85 * speed + 0.15 * s : s;
    }
    at = now;
    last = got;
    nc_say("got\t%llu\t%llu\t%d", got, total, times > 3 && speed > 1000 ? (int)((double)(total - got) / speed) : -1);
}

static int get(const nc_payload *p, const char *part, const char *certificates, bool *waiting, char *said, size_t size) {
    char tool[1024], bytes[32];
    int from[2];
    nc_path(tool, sizeof tool, "%s/newcard-get", nc_tools);
    snprintf(bytes, sizeof bytes, "%lld", p->size);
    const char *argv[] = {tool, p->url, part, bytes, certificates, NULL};
    unsigned long long start = size_of(part);
    if (pipe2(from, O_CLOEXEC)) nc_fail("internal", "pipe: %s", strerror(errno));
    pid_t pid = fork();
    if (pid < 0) nc_fail("internal", "fork: %s", strerror(errno));
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL); /* two of them would write to one file */
        dup2(from[1], 1);
        execv(tool, (char *const *)argv);
        _exit(127);
    }
    close(from[1]);
    int status;
    while (waitpid(pid, &status, WNOHANG) == 0) {
        if (nc_stop) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            nc_check_stop();
        }
        unsigned long long n = size_of(part);
        if (*waiting && n > start) {
            nc_say("resume");
            *waiting = false;
        }
        tell(n);
        usleep(100000);
    }
    ssize_t n = read(from[0], said, size - 1);
    close(from[0]);
    said[n > 0 ? n : 0] = '\0';
    said[strcspn(said, "\n")] = '\0';
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static void fetch(const nc_payload *p, const char *certificates) {
    char part[1024], path[1024], said[512] = "";
    int failed = 0, wrong = 0;
    bool came = false, waiting = false;
    part_of(p, part, sizeof part);
    nc_say("step\tdownload");
    for (;;) {
        unsigned long long start = size_of(part);
        int r = start == (unsigned long long)p->size ? GET_DONE : get(p, part, certificates, &waiting, said, sizeof said);
        unsigned long long n = size_of(part);
        if (n > start) came = true, failed = 0;
        if (r == GET_DONE && n < (unsigned long long)p->size) r = GET_NETWORK; /* cut short */
        if (r == GET_DONE) {
            nc_say("step\tcheck-files");
            if (nc_hash_is(part, p->size, p->sha)) break;
            r = GET_WRONG;
            snprintf(said, sizeof said, "not the file it should be");
        }
        nc_log("%s: %llu of %lld bytes, %d: %s", p->name, n, p->size, r, said);
        if (r == GET_UNSAFE) nc_fail("unsafe", "%s", said);
        if (r == GET_GONE) nc_fail("gone", "%s: %s", p->name, said);
        if (r == GET_FULL) nc_fail("room", "%s", said);
        if (r == GET_WRITE) nc_fail("oldcard", "%s", said);
        if (r == GET_WRONG) { /* once more, from nothing */
            unlink(part);
            if (wrong++) nc_fail("download", "%s: %s", p->name, said);
            nc_say("step\tdownload");
            continue;
        }
        if (r != GET_NETWORK) nc_fail("internal", "newcard-get: %d %s", r, said);
        /* Without a byte so far there is most likely no Wi-Fi at all */
        if (++failed > (came ? 5 : 2)) nc_fail("network", "%s", said);
        if (!waiting) nc_say("pause\tnetwork");
        waiting = true;
        for (int i = 0; i < 20 << (failed < 3 ? failed - 1 : 2); i++) { /* 2, 4, then 8 seconds */
            nc_check_stop();
            usleep(100000);
        }
    }
    if (waiting) nc_say("resume");
    if (rename(part, nc_path(path, sizeof path, "%s/%s", nc_state, p->name))) nc_fail("oldcard", "%s: %s", path, strerror(errno));
    int dir = open(nc_state, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        fsync(dir);
        close(dir);
    }
    before += (unsigned long long)p->size;
}

static bool ends_in(const char *name, const char *end) {
    size_t n = strlen(name), e = strlen(end);
    return n > e && strcmp(name + n - e, end) == 0;
}

/* What an earlier New Card downloaded, for another xylem or Leaf */
static void drop_others(const char *image, const char *leaf) {
    const char *keep[] = {image, leaf};
    DIR *d = opendir(nc_state);
    for (struct dirent *e; d && (e = readdir(d));) {
        if (!ends_in(e->d_name, ".part") && !ends_in(e->d_name, ".img.xz") && !ends_in(e->d_name, ".zip")) continue;
        bool ours = false;
        for (int i = 0; i < 2; i++) {
            size_t n = strlen(keep[i]);
            ours |= strncmp(e->d_name, keep[i], n) == 0 && (!e->d_name[n] || strcmp(e->d_name + n, ".part") == 0);
        }
        char path[1024];
        if (!ours && unlink(nc_path(path, sizeof path, "%s/%s", nc_state, e->d_name)) == 0) nc_log("removed %s", e->d_name);
    }
    if (d) closedir(d);
}

void nc_fetch(const nc_payload *image, const nc_payload *leaf, const char *certificates) {
    const nc_payload *files[2];
    size_t n = 0;
    unsigned long long have = 0;
    struct statvfs vs;
    if (!image->path[0]) files[n++] = image;
    if (!leaf->path[0]) files[n++] = leaf;
    drop_others(image->name, leaf->name);
    for (size_t i = 0; i < n; i++) {
        total += (unsigned long long)files[i]->size;
        have += nc_fetched(files[i]);
    }
    if (statvfs(nc_state, &vs)) nc_fail("oldcard", "%s: %s", nc_state, strerror(errno));
    unsigned long long room = (unsigned long long)vs.f_bavail * vs.f_frsize;
    if (room < total - have + 64 * MIB) /* and some for the saves that Keep adds */
        nc_fail("room", "%llu bytes to get, %llu free", total - have, room);
    for (size_t i = 0; i < n; i++) fetch(files[i], certificates);
}
