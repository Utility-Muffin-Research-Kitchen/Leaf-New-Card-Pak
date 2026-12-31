/* Commands, the order of work, and talking to the app. */
#include "nc.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/fs.h>

volatile sig_atomic_t nc_stop;
const char *nc_tools = ".", *nc_state = "/tmp";

static FILE *log_file;
static double began;
static char mount_dir[64], table_file[64], saturn_file[64], lease[80];
static bool mounted;
static int loop_fd = -1;
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;

double nc_now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

char *nc_path(char *out, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, size, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= size) nc_fail("internal", "path too long");
    return out;
}

void nc_say(const char *fmt, ...) {
    va_list ap;
    pthread_mutex_lock(&out_lock);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
    if (log_file && (strncmp(fmt, "step", 4) == 0 || strncmp(fmt, "skip", 4) == 0)) {
        fprintf(log_file, "%9.1f  ", nc_now() - began);
        va_start(ap, fmt);
        vfprintf(log_file, fmt, ap);
        va_end(ap);
        fputc('\n', log_file);
        fflush(log_file);
    }
    pthread_mutex_unlock(&out_lock);
}

void nc_log(const char *fmt, ...) {
    if (!log_file) return;
    va_list ap;
    pthread_mutex_lock(&out_lock);
    fprintf(log_file, "%9.1f  ", nc_now() - began);
    va_start(ap, fmt);
    vfprintf(log_file, fmt, ap);
    va_end(ap);
    fputc('\n', log_file);
    fflush(log_file);
    pthread_mutex_unlock(&out_lock);
}

#ifdef NEWCARD_TEST
void nc_cut(const char *where) {
    const char *cut = getenv("NC_CUT");
    if (cut && strcmp(cut, where) == 0) kill(getpid(), SIGKILL);
}
#endif

static bool let_go(void) {
    bool ok = true;
    if (mounted) {
        sync();
        for (int i = 0; i < 50 && mounted; i++) {
            if (umount2(mount_dir, 0) == 0) mounted = false;
            else usleep(200000);
        }
        ok = !mounted;
        if (!mounted) rmdir(mount_dir);
    }
    if (loop_fd >= 0) {
        fsync(loop_fd);
        close(loop_fd); /* detaches by itself */
        loop_fd = -1;
    }
    return ok;
}

static void clean_up(void) {
    nc_copy_abandon();
    let_go();
    if (table_file[0]) unlink(table_file);
    if (saturn_file[0]) unlink(saturn_file);
    if (lease[0]) {
        char ask[200], reply[1024];
        snprintf(ask, sizeof ask, "{\"type\":\"suspend-inhibit-release\",\"token\":\"%s\"}", lease);
        lease[0] = '\0';
        nc_ask_leaf(ask, reply, sizeof reply);
    }
}

void nc_fail(const char *code, const char *fmt, ...) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;
    static volatile sig_atomic_t failing;
    static pthread_t who;
    char detail[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(detail, sizeof detail, fmt, ap);
    va_end(ap);
    if (failing && pthread_equal(who, pthread_self())) _exit(1);
    pthread_mutex_lock(&one); /* the other thread waits here for the end */
    failing = 1;
    who = pthread_self();
    nc_log("error %s: %s", code, detail);
    clean_up();
    nc_say("error\t%s\t%s", code, detail);
    _exit(1);
}

void nc_check_stop(void) {
    if (nc_stop) nc_fail("stopped", "stopped by the user");
}

static void on_stop(int sig) {
    (void)sig;
    nc_stop = 1;
}

/* The bar: work is counted in the seconds it should take, and the time left
 * follows how the card really does. */
static double planned, worked, planned_at, last_said;

void nc_plan(double seconds) {
    if (planned == 0) planned_at = nc_now();
    planned += seconds;
}

static int slow = 1;

void nc_worked(double seconds) {
    if (planned <= 0) return; /* a download has a bar of its own */
    worked += seconds;
    double now = nc_now();
    if (now - last_said < 0.5) return;
    last_said = now;
    double pace = worked > 20 ? (now - planned_at) / worked : slow;
    double left = planned > worked ? (planned - worked) * pace : 0;
    nc_say("progress\t%d\t%d", (int)(1000 * (worked < planned ? worked / planned : 1)), (int)left);
}

bool nc_read_text(const char *path, char *out, size_t size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, out, size - 1);
    close(fd);
    if (n < 0) return false;
    out[n] = '\0';
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == ' ')) out[--n] = '\0';
    return true;
}

static int power_number(const char *what) {
    char path[512], text[32];
    nc_path(path, sizeof path, "%s/class/power_supply/%s", NC_SYS, what);
    return nc_read_text(path, text, sizeof text) ? atoi(text) : -1;
}

/* A charger to start with. After that, wait while the battery is low. */
void nc_power(bool starting) {
    bool charging = power_number("ac/online") == 1 || power_number("usb/online") == 1;
    if (starting) {
        if (!charging) nc_fail("charger", "no charger connected");
        return;
    }
    for (bool said = false;; said = true) {
        int level = power_number("battery/capacity");
        charging = power_number("ac/online") == 1 || power_number("usb/online") == 1;
        if (charging || level < 0 || level >= 20) {
            if (said) nc_say("resume");
            return;
        }
        if (!said) {
            nc_log("waiting: battery at %d%%", level);
            nc_say("pause\tbattery");
        }
        if (nc_stop) return; /* the copy ends its other thread first */
        sleep(2);
    }
}

int nc_run(const char *const argv[], const char *input, char *out, size_t out_size) {
    int in[2], from[2];
    if (pipe2(in, O_CLOEXEC) || pipe2(from, O_CLOEXEC)) nc_fail("internal", "pipe: %s", strerror(errno));
    pid_t pid = fork();
    if (pid < 0) nc_fail("internal", "fork: %s", strerror(errno));
    if (pid == 0) {
        int nowhere = -1;
        /* A stop asks the engine, which finishes what the tool is doing */
        setpgid(0, 0);
        dup2(in[0], 0);
        if (!log_file) nowhere = open("/dev/null", O_WRONLY | O_CLOEXEC);
        /* a pipe only when it is read: stock's exFAT helper stays behind */
        dup2(out ? from[1] : log_file ? fileno(log_file) : nowhere, 1);
        dup2(log_file ? fileno(log_file) : nowhere, 2);
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(in[0]);
    close(from[1]);
    if (input && write(in[1], input, strlen(input)) < 0) nc_log("%s: input: %s", argv[0], strerror(errno));
    close(in[1]);
    size_t len = 0;
    char drop[512];
    for (;;) {
        bool room = out && len + 1 < out_size;
        ssize_t n = read(from[0], room ? out + len : drop, room ? out_size - 1 - len : sizeof drop);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        if (room) len += (size_t)n;
    }
    if (out && out_size) out[len] = '\0';
    close(from[0]);
    int status;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    nc_log("%s: %d", argv[0], code);
    return code;
}

static void hex(const unsigned char *md, char out[65]) {
    for (int i = 0; i < 32; i++) sprintf(out + 2 * i, "%02x", md[i]);
}

/* Whether a file is the one it should be, as the card gives it back */
bool nc_hash_is(const char *path, long long size, const char *sha) {
    static unsigned char buf[1 << 20];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0) return false;
    if (fstat(fd, &st) || st.st_size != size) return close(fd), false;
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    unsigned char md[32];
    char got[65];
    EVP_DigestInit_ex(c, EVP_sha256(), NULL);
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        EVP_DigestUpdate(c, buf, (size_t)n);
        nc_worked((double)n / RATE_CHECK);
        nc_check_stop();
    }
    EVP_DigestFinal_ex(c, md, NULL);
    EVP_MD_CTX_free(c);
    close(fd);
    hex(md, got);
    return n == 0 && strcmp(got, sha) == 0;
}

static void read_pair(const char *file, nc_payload *image, nc_payload *leaf) {
    FILE *f = fopen(file, "r");
    if (!f) nc_fail("internal", "no %s", file);
    char line[1024], kind[16];
    memset(image, 0, sizeof *image);
    memset(leaf, 0, sizeof *leaf);
    while (fgets(line, sizeof line, f)) {
        nc_payload p = {0};
        if (sscanf(line, "%15[^\t]\t%127[^\t]\t%511[^\t]\t%lld\t%64[0-9a-f]\t%lld", kind, p.name, p.url, &p.size, p.sha,
                   &p.unpacked) != 6) continue;
        if (strcmp(kind, "image") == 0) *image = p;
        if (strcmp(kind, "leaf") == 0) *leaf = p;
    }
    fclose(f);
    if (!image->size || !leaf->size) nc_fail("internal", "%s is incomplete", file);
}

static bool find_payload(nc_payload *p, const char *leaf_root) {
    struct stat st;
    const char *places[] = {nc_state, leaf_root};
    for (size_t i = 0; i < 2; i++) {
        nc_path(p->path, sizeof p->path, "%s/%s", places[i], p->name);
        if (stat(p->path, &st) == 0 && st.st_size == p->size) return true;
    }
    return false;
}

/* In the app's own folder: New Card got it there, and may take it away */
static bool downloaded(const nc_payload *p) {
    size_t n = strlen(nc_state);
    return strncmp(p->path, nc_state, n) == 0 && p->path[n] == '/';
}

static void check_payload(const nc_payload *p) {
    if (nc_hash_is(p->path, p->size, p->sha)) return;
    if (downloaded(p) && unlink(p->path) == 0) nc_fail("download", "%s is damaged", p->name);
    nc_fail("files", "%s is damaged", p->name);
}

/* What an earlier run left, so this one can go on with it */
typedef struct { char card[192], image[65], body[65], from[64], leaf[64], copy[4], done[192]; } job; /* done: its id then */

static void job_file(char *path, size_t size) { nc_path(path, size, "%s/job", nc_state); }

static bool job_read(job *j) {
    char path[1024], line[512];
    job_file(path, sizeof path);
    memset(j, 0, sizeof *j);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = '\0';
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = '\0';
#define FIELD(n) if (strcmp(line, #n) == 0) snprintf(j->n, sizeof j->n, "%s", v)
        FIELD(card); FIELD(image); FIELD(body); FIELD(from); FIELD(leaf); FIELD(copy); FIELD(done);
#undef FIELD
    }
    fclose(f);
    return j->card[0] != '\0';
}

static void job_write(const job *j) {
    char path[1024], tmp[1024];
    job_file(path, sizeof path);
    nc_path(tmp, sizeof tmp, "%s.new", path);
    FILE *f = fopen(tmp, "w");
    if (!f) nc_fail("oldcard", "can't write %s: %s", tmp, strerror(errno));
    fprintf(f, "card=%s\nimage=%s\nbody=%s\nfrom=%s\nleaf=%s\ncopy=%s\ndone=%s\n", j->card, j->image, j->body, j->from, j->leaf,
            j->copy, j->done);
    if (fflush(f) || fsync(fileno(f)) || fclose(f) || rename(tmp, path))
        nc_fail("oldcard", "can't write %s: %s", path, strerror(errno));
}

/* card: what is in the second slot, or why there is nothing to write to */
static int say_card(const char *leaf_root) {
    nc_card card;
    const char *why = NULL;
    char holds[32];
    unsigned long long used = 0;
    if (!nc_find_card(leaf_root, &card, &why)) {
        nc_say("none\t%s", why);
        return 0;
    }
    nc_describe_card(&card, holds, sizeof holds, &used);
    job j;
    bool keep = false; /* what an unfinished one was for */
    if (job_read(&j) && nc_same_card(j.card, &card)) {
        if (strcmp(j.done, card.id) == 0) snprintf(holds, sizeof holds, "finished");
        else if (!j.done[0] && strcmp(holds, "blank") == 0) {
            snprintf(holds, sizeof holds, "unfinished");
            keep = strcmp(j.copy, "0") == 0;
        }
    }
    nc_say("card\t%s\t%llu\t%s\t%s\t%llu\t%d\t%d", card.id, card.sectors * 512, card.name, holds, used, card.slow, keep);
    return 0;
}

static unsigned long long leaf_room(unsigned long long len_sectors) {
    /* exFAT's own tables: 4 bytes and a bit per cluster, and 2 MiB of lead */
    unsigned long long bytes = len_sectors * 512;
    return bytes - bytes / NC_CLUSTER * 5 - 4 * MIB;
}

static unsigned long long needed(const nc_list *list, const nc_payload *leaf) {
    unsigned long long n = list->room + (unsigned long long)leaf->size + (unsigned long long)leaf->unpacked;
    return n + n / 20;
}

/* The smallest card with that much room. LEAF starts at 2384 MiB and is a whole
 * number of them, with the table's copy after it */
static unsigned long long card_for(unsigned long long bytes) {
    return 2386 * MIB + ((bytes + 4 * MIB) / (NC_CLUSTER - 5) + 1) * NC_CLUSTER;
}

static double seconds(const nc_list *l) {
    return (double)l->bytes / RATE_COPY + (double)l->n / RATE_FILES + (double)l->bytes / RATE_CHECK;
}

/* size: what a copy takes, for the screen that offers it, how many files Keep
 * adds to the old card, which save states come to nothing, and how many bytes
 * of the missing files there are to download, and how many are here already */
static int say_size(const char *leaf_root, const char *pair) {
    nc_list list = {0};
    nc_payload image, leaf;
    read_pair(pair, &image, &leaf);
    nc_list_folders(&list, leaf_root);
    nc_list own = {0}, keep = {0}, moved = {0};
    int lost = nc_lost_states(&list, leaf_root);
    nc_list_own(&own, leaf_root, false);
    nc_list_own(&keep, leaf_root, true);
    nc_list_moved(&moved, &list, NULL);
    size_t to_old = moved.n;
    nc_list_drastic(&moved, &list, leaf_root);
    nc_list_join(&list, &moved);
    nc_list_join(&list, &own);
    const nc_payload *const files[] = {&image, &leaf};
    bool have[2], can = true;
    unsigned long long get = 0, got = 0;
    for (int i = 0; i < 2; i++) {
        have[i] = find_payload(i ? &leaf : &image, leaf_root);
        if (have[i]) continue;
        can = can && strncmp(files[i]->url, "https://", 8) == 0;
        get += (unsigned long long)files[i]->size;
        got += nc_fetched(files[i]);
    }
    nc_say("size\t%zu\t%llu\t%llu\t%llu\t%d\t%d\t%d\t%d\t%zu\t%d\t%llu\t%llu", list.n, list.bytes, card_for(needed(&list, &leaf)),
           card_for(needed(&keep, &leaf)), (int)((double)image.unpacked / RATE_IMAGE + (double)image.unpacked / RATE_BACK + 30 + seconds(&keep)),
           (int)(seconds(&list) - seconds(&keep)),
           have[0], have[1], to_old, lost, can ? get : 0, can ? got : 0);
    return 0;
}

static void stay_awake(const char *why) {
    char ask[200], reply[2048];
    snprintf(ask, sizeof ask, "{\"type\":\"suspend-inhibit-acquire\",\"scope\":\"block-suspend\",\"reason\":\"%s\"}", why);
    if (nc_ask_leaf(ask, reply, sizeof reply)) {
        char *t = strstr(reply, "\"token\":\"");
        if (t) sscanf(t + 9, "%79[0-9a-fA-F]", lease);
    }
    if (!lease[0]) nc_fail("leaf", "Leaf didn't promise to stay awake");
}

/* fetch: what is missing of the two files, from where they were released */
static int fetch_files(const char *leaf_root, const char *pair) {
    nc_payload image, leaf;
    read_pair(pair, &image, &leaf);
    if (!find_payload(&image, leaf_root)) image.path[0] = '\0';
    if (!find_payload(&leaf, leaf_root)) leaf.path[0] = '\0';
    /* Leaf's own list first, as for its updates: stock's libcurl may name one that isn't there */
    const char *launcher = getenv("UMRK_LAUNCHER_PATH");
    char lists[3][1024] = {"", "", "/etc/ssl/certs/ca-certificates.crt"};
    if (launcher && launcher[0]) nc_path(lists[0], sizeof lists[0], "%s/res/certs/cacert.pem", launcher);
    nc_path(lists[1], sizeof lists[1], "%s/.system/leaf/platforms/mlp1/launcher/res/certs/cacert.pem", leaf_root);
    int list = 0;
    while (list < 2 && (!lists[list][0] || access(lists[list], R_OK))) list++;
    stay_awake("Downloading Leaf 1.0");
    nc_fetch(&image, &leaf, lists[list]);
    clean_up();
    nc_log("fetched");
    nc_say("done");
    return 0;
}

static void mount_leaf(const char *loop, bool read_only) {
    if (!mount_dir[0]) snprintf(mount_dir, sizeof mount_dir, "/tmp/newcard-leaf-%d", (int)getpid());
    if (mkdir(mount_dir, 0700) && errno != EEXIST) nc_fail("internal", "mkdir %s: %s", mount_dir, strerror(errno));
    /* stock 1.3 has exFAT only through its FUSE helper, which mount(8) finds */
    const char *const argv[] = {"mount", "-t", "exfat", "-o", read_only ? "ro" : "rw", loop, mount_dir, NULL};
    if (nc_run(argv, NULL, NULL, 0) != 0) nc_fail("newcard", "couldn't open the new card's games partition");
    mounted = true;
}

static void unmount_leaf(void) {
    sync();
    for (int i = 0; i < 50; i++) {
        if (umount2(mount_dir, 0) == 0) {
            mounted = false;
            fsync(loop_fd);
            return;
        }
        usleep(200000);
    }
    nc_fail("newcard", "couldn't close the new card's games partition: %s", strerror(errno));
}

/* Leaf turns off only once it could make its own card read-only, and that
 * fails while anything on it is open for writing: the app's log is our stderr,
 * and what else the app had open came along. Keeps stdout, for one last line */
static void close_all_but(int disk) {
    int nothing = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (nothing >= 0) {
        dup2(nothing, 0);
        dup2(nothing, 2);
    }
    for (int fd = 3, last = (int)sysconf(_SC_OPEN_MAX); fd < (last > 0 && last < 65536 ? last : 65536); fd++)
        if (fd != disk) close(fd);
}

static void drop_caches(int disk) {
    sync();
    ioctl(loop_fd, BLKFLSBUF, 0);
    ioctl(disk, BLKFLSBUF, 0);
    int fd = open("/proc/sys/vm/drop_caches", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (write(fd, "3", 1) < 0) nc_log("drop_caches: %s", strerror(errno));
        close(fd);
    }
}

static bool tool(const char *name, const char *a, const char *b, const char *c, const char *d, const char *e) {
    char path[1024];
    const char *argv[] = {nc_path(path, sizeof path, "%s/%s", nc_tools, name), a, b, c, d, e, NULL};
    return nc_run(argv, NULL, NULL, 0) == 0;
}

static void add_file(nc_list *list, const char *src, const char *dst) {
    struct stat st;
    if (stat(src, &st)) nc_fail("oldcard", "%s: %s", src, strerror(errno));
    nc_list_add(list, src, dst, st.st_size, st.st_mtime);
}

static int make_card(const char *leaf_root, const char *id, const char *pair, bool copy, const char *extra) {
    nc_payload image, leaf;
    read_pair(pair, &image, &leaf);
    nc_power(true);

    /* 1. Both files here and right, and everything known before the card is touched */
    nc_say("step\tprepare");
    if (!find_payload(&image, leaf_root)) nc_fail("files", "%s isn't there", image.name);
    if (!find_payload(&leaf, leaf_root)) nc_fail("files", "%s isn't there", leaf.name);
    nc_list list = {0};
    nc_list games = {0}, moved = {0};
    nc_list_folders(&games, leaf_root);
    nc_path(saturn_file, sizeof saturn_file, "/tmp/newcard-saturn-%d", (int)getpid()); /* the old card may be full */
    nc_list_moved(&moved, &games, saturn_file);
    if (copy) {
        nc_list_drastic(&moved, &games, leaf_root);
        nc_list_join(&list, &games);
        nc_list_join(&list, &moved);
    }
    nc_list_own(&list, leaf_root, !copy);
    if (extra) nc_list_read(&list, extra);
    nc_list_twins(&list);
    unsigned long long need = needed(&list, &leaf); /* as in say_size: the zip isn't in the list yet */
    char empty[1024];
    nc_path(empty, sizeof empty, "%s/empty", nc_state);
    int fd = open(empty, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) nc_fail("oldcard", "can't write %s: %s", empty, strerror(errno));
    close(fd);
    add_file(&list, empty, ".metadata_never_index"); /* xylem makes one only on a LEAF it formats */
    add_file(&list, leaf.path, leaf.name);
    double copying = (double)list.bytes / RATE_COPY + (double)list.n / RATE_FILES;
    double checking = (double)list.bytes / RATE_CHECK + (double)list.n / 400;
    double raw = (double)image.unpacked;
    nc_plan((double)(image.size + leaf.size) / RATE_CHECK + raw / RATE_IMAGE + raw / RATE_BACK + 10 + copying + checking);
    check_payload(&image);
    check_payload(&leaf);
    unsigned char *head = nc_buffer(NC_HEAD);
    nc_image_head(image.path, head);
    nc_card card;
    const char *why = NULL;
    if (!nc_find_card(leaf_root, &card, &why)) nc_fail("card", "%s", why);
    slow = card.slow;
    unsigned long long start, len;
    nc_path(table_file, sizeof table_file, "/tmp/newcard-table-%d", (int)getpid());
    if (card.sectors * 512 < (unsigned long long)image.unpacked + 1024 * MIB) nc_fail("small", "the card is too small");
    nc_table(head, card.sectors, table_file, &start, &len);
    if (leaf_room(len) < need) nc_fail("small", "%llu bytes needed, %llu there", need, leaf_room(len));
    nc_cut("prepared");
    nc_check_stop();

    /* 2 and 3. Awake, then the card to ourselves, and blank */
    stay_awake("Making a new card");
    int disk = nc_take(leaf_root, id, &card); /* checks the card again */
    char disk_path[512];
    nc_path(disk_path, sizeof disk_path, "%s/%s", NC_DEV, card.dev);
    nc_log("card %s, %llu sectors, games from %llu, %llu sectors; %zu files, %llu bytes", card.dev, card.sectors, start, len,
           list.n, list.bytes);
    nc_cut("cleared");

    /* 4. The image from 16 MiB on, or what an earlier run wrote of it */
    job j, now = {0};
    char journal[1024], sha[65];
    struct statvfs vs;
    nc_path(journal, sizeof journal, "%s/files", nc_state);
    snprintf(now.card, sizeof now.card, "%s", card.id);
    snprintf(now.image, sizeof now.image, "%s", image.sha);
    snprintf(now.from, sizeof now.from, "%s", card.from);
    snprintf(now.leaf, sizeof now.leaf, "%llu+%llu", start, len);
    snprintf(now.copy, sizeof now.copy, "%d", copy);
    bool go_on = job_read(&j) && nc_same_card(j.card, &card) && strcmp(j.image, now.image) == 0 && j.body[0] &&
                 strcmp(j.from, now.from) == 0 && strcmp(j.leaf, now.leaf) == 0;
    if (go_on) {
        nc_say("step\tcontinue");
        nc_image_hash(disk, (unsigned long long)image.unpacked, sha);
        go_on = strcmp(sha, j.body) == 0;
        nc_log("earlier image: %s", go_on ? "still there" : "changed");
        if (go_on) nc_worked(raw / RATE_IMAGE);
        else nc_plan(raw / RATE_BACK);
    }
    char loop[64];
    if (go_on) {
        snprintf(now.body, sizeof now.body, "%s", j.body);
        loop_fd = nc_loop(disk_path, start * 512, len * 512, loop, sizeof loop);
        /* 0: clean, 1: repaired */
        char path[1024];
        const char *fsck[] = {nc_path(path, sizeof path, "%s/fsck.exfat", nc_tools), "-y", loop, NULL};
        go_on = nc_run(fsck, NULL, NULL, 0) <= 1;
        if (go_on) job_write(&now); /* the choice may be another one */
        else {
            close(loop_fd);
            loop_fd = -1;
        }
    } else {
        job_write(&now); /* no body yet: nothing to go on with */
        nc_say("step\timage");
        nc_image_write(image.path, disk, (unsigned long long)image.unpacked, sha);
        nc_cut("image");
        nc_say("step\tcheck-image");
        char back[65];
        nc_image_hash(disk, (unsigned long long)image.unpacked, back);
        if (strcmp(sha, back) != 0) nc_fail("newcard", "the card doesn't give back what was written to it");
        snprintf(now.body, sizeof now.body, "%s", sha);
    }

    /* 5 and 6. LEAF, through a loop device: no partitions for stock to mount */
    if (!go_on) {
        nc_say("step\tformat");
        unlink(journal);
        loop_fd = nc_loop(disk_path, start * 512, len * 512, loop, sizeof loop);
        if (!tool("mkfs.exfat", "-c", "32K", "-L", "LEAF", loop)) nc_fail("newcard", "couldn't format the new card");
        fsync(loop_fd);
        job_write(&now);
    }
    nc_cut("formatted");
    nc_worked(5);
    mount_leaf(loop, false);
    /* What the volume really has, now that there is one */
    if (statvfs(mount_dir, &vs)) nc_fail("newcard", "%s", strerror(errno));
    nc_log("games partition: %llu bytes free", (unsigned long long)vs.f_bavail * vs.f_frsize);
    if (go_on) nc_prune(&list, mount_dir);
    nc_say("step\tcopy");
    nc_copy(&list, mount_dir, loop_fd, journal, go_on);
    nc_cut("copied");

    /* 7. Everything back past the cache; what is wrong goes over once more */
    for (int round = 0;; round++) {
        unmount_leaf();
        nc_say("step\tcheck");
        if (!tool("fsck.exfat", "-n", loop, NULL, NULL, NULL)) nc_fail("newcard", "the new card's games partition is damaged");
        drop_caches(disk);
        mount_leaf(loop, true);
        size_t bad = nc_check(&list, mount_dir);
        unmount_leaf();
        if (!bad) break;
        nc_log("%zu files didn't come back right", bad);
        if (round == 1) nc_fail("newcard", "%zu files don't come back as they were written", bad);
        mount_leaf(loop, false);
        nc_say("step\tcopy");
        nc_copy(&list, mount_dir, loop_fd, journal, false);
    }
    if (!let_go()) nc_fail("newcard", "couldn't let go of the new card");
    nc_cut("checked");
    nc_check_stop();
    if (nc_has_partitions(card.dev) || nc_mounts(card.dev, false)) nc_fail("newcard", "something else opened the new card");

    /* With Keep, 1.0 looks for the games' saves on the old card */
    size_t skipped = copy ? 0 : nc_add_to_old(&moved, leaf_root);
    nc_cut("moved");

    /* 8. The start of the card. From here on a stop waits */
    nc_say("step\tfinish");
    nc_commit(disk, head, table_file, card.sectors);
    nc_card made;
    if (nc_find_card(leaf_root, &made, &why)) snprintf(now.done, sizeof now.done, "%s", made.id);
    job_write(&now);
    unlink(journal);
    unlink(empty);
    if (downloaded(&image)) unlink(image.path);
    if (downloaded(&leaf)) unlink(leaf.path);
    size_t files = list.n - 2;
    for (size_t i = 0; i < list.n; i++) {
        skipped += list.v[i].skipped;
        files -= list.v[i].skipped;
    }
    signal(SIGTERM, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    clean_up();
    nc_log("done, %zu files left out", skipped);
    fclose(log_file);
    log_file = NULL;
    if (chdir("/")) {}
    mlockall(MCL_CURRENT); /* the old card may come out first, with this program on it */
    close_all_but(disk);   /* before the app can offer to turn off */
    nc_say("progress\t1000\t0");
    nc_say("done\t%zu\t%zu", files, skipped);
    close(1);
    /* Keep the lock until the card comes out or the unit goes off: stock would
     * mount the new card's partitions, boot partition included. */
    for (;;) {
        char path[512], cid[64];
        nc_path(path, sizeof path, "%s/block/%s/device/cid", NC_SYS, card.dev);
        if (!nc_read_text(path, cid, sizeof cid) || strcmp(cid, card.cid) != 0) return 0;
        sleep(1);
    }
}

int main(int argc, char **argv) {
    const char *leaf_root = getenv("SDCARD_PATH"), *id = NULL, *pair = NULL, *extra = NULL;
    bool copy = false;
    const char *command = argc > 1 ? argv[1] : "";
    began = nc_now();
    for (int i = 2; i < argc; i++) {
        const char *value = i + 1 < argc ? argv[i + 1] : NULL;
        if (strcmp(argv[i], "--copy") == 0) copy = true;
        else if (value && strcmp(argv[i], "--leaf") == 0) leaf_root = value, i++;
        else if (value && strcmp(argv[i], "--id") == 0) id = value, i++;
        else if (value && strcmp(argv[i], "--pair") == 0) pair = value, i++;
        else if (value && strcmp(argv[i], "--state") == 0) nc_state = value, i++;
        else if (value && strcmp(argv[i], "--tools") == 0) nc_tools = value, i++;
        else if (value && strcmp(argv[i], "--list") == 0) extra = value, i++;
        else return fprintf(stderr, "newcard-engine: unknown option %s\n", argv[i]), 2;
    }
    signal(SIGPIPE, SIG_IGN);
    struct sigaction stop = {.sa_handler = on_stop};
    sigaction(SIGTERM, &stop, NULL);
    sigaction(SIGINT, &stop, NULL);
    sigaction(SIGHUP, &stop, NULL);
    if (!leaf_root || !leaf_root[0]) return fprintf(stderr, "newcard-engine: --leaf is needed\n"), 2;
    if (strcmp(command, "card") == 0) return say_card(leaf_root);
    if (strcmp(command, "size") == 0 && pair) return say_size(leaf_root, pair);
    bool fetching = strcmp(command, "fetch") == 0;
    if (pair && (fetching || (strcmp(command, "make") == 0 && id))) {
        /* The app going away is a stop */
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        char path[1024];
        /* Going on adds to the log of the run before */
        struct stat st;
        nc_path(path, sizeof path, "%s/engine.log", nc_state);
        log_file = fopen(path, stat(path, &st) == 0 && st.st_size < 256 * 1024 ? "ae" : "we");
        if (!log_file) nc_fail("oldcard", "can't write %s: %s", path, strerror(errno));
        nc_log("newcard-engine %s%s", command, copy ? " --copy" : "");
        if (fetching) return fetch_files(leaf_root, pair);
        return make_card(leaf_root, id, pair, copy, extra);
    }
    fprintf(stderr,
            "newcard-engine card --leaf CARD [--state DIR]\n"
            "newcard-engine size --leaf CARD --pair FILE [--state DIR]\n"
            "newcard-engine fetch --leaf CARD --pair FILE --state DIR --tools DIR\n"
            "newcard-engine make --leaf CARD --id ID --pair FILE --state DIR --tools DIR [--copy] [--list FILE]\n");
    return 2;
}
