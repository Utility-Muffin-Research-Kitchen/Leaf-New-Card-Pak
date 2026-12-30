/* The files: what goes over, copying it, and checking it back.
 *
 * The journal is one line per file that reached the card, with the hash of
 * what was read from the old one. It is a hint, never proof: the check reads
 * every file on the new card, whichever run wrote it. */
#include "nc.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCK (1u << 20)
#define BLOCKS 24

void nc_list_add(nc_list *l, const char *src, const char *dst, long long size, long long mtime) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 1024;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
        if (!l->v) nc_fail("internal", "out of memory");
    }
    nc_item *it = &l->v[l->n++];
    *it = (nc_item){.src = strdup(src), .dst = strdup(dst), .size = size, .mtime = mtime};
    if (!it->src || !it->dst) nc_fail("internal", "out of memory");
    l->bytes += (unsigned long long)size;
    l->room += ((unsigned long long)size + NC_CLUSTER - 1) / NC_CLUSTER * NC_CLUSTER;
}

/* What moves as it is. The app's docs page names the same folders. */
static const char *const FOLDERS[] = {"Roms",  "Images", "BIOS",        "Saves",     "States", "Cheats",
                                      "Themes", "Music", "Videos", "Screenshots", "Recordings"};
/* Port scripts carry blocks that only work on stock, and PICO-8's settings
 * hold stock's paths */
static const char *const LEFT_BEHIND[] = {"Roms/PORTS", ".userdata/mlp1/pico8/config.txt"};

static bool left_behind(const char *rel) {
    for (size_t i = 0; i < sizeof LEFT_BEHIND / sizeof *LEFT_BEHIND; i++)
        if (strcasecmp(rel, LEFT_BEHIND[i]) == 0) return true;
    return false;
}

void nc_list_tree(nc_list *l, const char *root, const char *rel) {
    char path[PATH_MAX], sub[PATH_MAX];
    DIR *d = opendir(nc_path(path, sizeof path, "%s/%s", root, rel));
    if (!d) {
        if (errno != ENOENT) nc_say("skip\t%s\t%s", rel, strerror(errno));
        return;
    }
    size_t before = l->n;
    struct dirent *e;
    while ((e = readdir(d))) {
        struct stat st;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0 || strncmp(e->d_name, "._", 2) == 0 ||
            strcmp(e->d_name, ".DS_Store") == 0) continue;
        if (snprintf(sub, sizeof sub, "%s/%s", rel, e->d_name) >= (int)sizeof sub || left_behind(sub)) continue;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW)) nc_say("skip\t%s\t%s", sub, strerror(errno));
        else if (S_ISDIR(st.st_mode)) nc_list_tree(l, root, sub);
        else if (S_ISREG(st.st_mode)) nc_list_add(l, nc_path(path, sizeof path, "%s/%s", root, sub), sub, st.st_size, st.st_mtime);
        nc_check_stop();
    }
    closedir(d);
    if (l->n > before) {
        l->dirs++;
        l->room += NC_CLUSTER;
    }
}

void nc_list_folders(nc_list *l, const char *root) {
    for (size_t i = 0; i < sizeof FOLDERS / sizeof *FOLDERS; i++) nc_list_tree(l, root, FOLDERS[i]);
}

/* Lines of "source<TAB>destination", for what a plain copy doesn't cover */
void nc_list_read(nc_list *l, const char *file) {
    FILE *f = fopen(file, "r");
    if (!f) nc_fail("internal", "no %s", file);
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        struct stat st;
        line[strcspn(line, "\n")] = '\0';
        char *dst = strchr(line, '\t');
        if (!dst) continue;
        *dst++ = '\0';
        if (stat(line, &st) || !S_ISREG(st.st_mode)) nc_say("skip\t%s\t%s", dst, "can't be read");
        else nc_list_add(l, line, dst, st.st_size, st.st_mtime);
    }
    free(line);
    fclose(f);
}

/* exFAT keeps the case of a name, but doesn't tell names apart by it */
static int by_dst(const void *a, const void *b) { return strcasecmp((*(nc_item *const *)a)->dst, (*(nc_item *const *)b)->dst); }

static int by_dst_and_case(const void *a, const void *b) {
    int c = by_dst(a, b);
    return c ? c : strcmp((*(nc_item *const *)a)->dst, (*(nc_item *const *)b)->dst);
}

/* What goes over, for find() */
static nc_item **sorted(const nc_list *l, size_t *n) {
    nc_item **s = malloc((l->n + 1) * sizeof *s);
    if (!s) nc_fail("internal", "out of memory");
    *n = 0;
    for (size_t i = 0; i < l->n; i++)
        if (!l->v[i].skipped) s[(*n)++] = &l->v[i];
    qsort(s, *n, sizeof *s, by_dst_and_case);
    return s;
}

void nc_list_twins(nc_list *l) {
    size_t n;
    nc_item **s = sorted(l, &n);
    for (size_t i = 1, kept = 0; i < n; i++) {
        if (by_dst(&s[kept], &s[i]) != 0) kept = i;
        else {
            s[i]->skipped = true;
            nc_say("skip\t%s\tits name differs from %s only in upper and lower case", s[i]->dst, s[kept]->dst);
        }
    }
    free(s);
}

static nc_item *find(nc_item **s, size_t n, const char *dst) {
    nc_item key = {.dst = (char *)dst}, *k = &key;
    nc_item **hit = bsearch(&k, s, n, sizeof *s, by_dst);
    return hit ? *hit : NULL;
}

static void read_journal(nc_list *l, const char *journal, const char *to) {
    FILE *f = fopen(journal, "r");
    if (!f) return;
    size_t items;
    nc_item **s = sorted(l, &items);
    char *line = NULL, path[PATH_MAX], sha[65];
    size_t cap = 0, kept = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        long long size, mtime;
        int at = 0;
        if (line[n - 1] != '\n') break; /* cut off while writing */
        line[n - 1] = '\0';
        if (sscanf(line, "%64[0-9a-f] %lld %lld %n", sha, &size, &mtime, &at) != 3 || !at) continue;
        nc_item *it = find(s, items, line + at);
        struct stat st;
        if (!it || it->have || it->size != size || it->mtime != mtime) continue;
        if (stat(nc_path(path, sizeof path, "%s/%s", to, it->dst), &st) || st.st_size != size) continue;
        memcpy(it->sha, sha, sizeof it->sha);
        it->have = true;
        kept++;
        nc_worked((double)size / RATE_COPY + 1 / RATE_FILES);
    }
    free(line);
    free(s);
    fclose(f);
    nc_log("%zu files are there from an earlier run", kept);
}

static void prune(nc_item **s, size_t n, const char *to, const char *rel) {
    char path[PATH_MAX], sub[PATH_MAX];
    DIR *d = opendir(nc_path(path, sizeof path, "%s/%s", to, rel));
    struct dirent *e;
    while (d && (e = readdir(d))) {
        struct stat st;
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        nc_path(sub, sizeof sub, "%s%s%s", rel, rel[0] ? "/" : "", e->d_name);
        nc_path(path, sizeof path, "%s/%s", to, sub);
        if (lstat(path, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            prune(s, n, to, sub);
            rmdir(path); /* goes only when empty */
        } else if (!find(s, n, sub)) unlink(path);
    }
    if (d) closedir(d);
}

void nc_prune(const nc_list *l, const char *to) {
    size_t n;
    nc_item **s = sorted(l, &n);
    prune(s, n, to, "");
    free(s);
}

typedef struct { unsigned char *data; size_t len; nc_item *it; bool first, last, bad, end; } block;
static block ring[BLOCKS];
static int first, count;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t moved = PTHREAD_COND_INITIALIZER;
typedef struct { const char *to; int loop; FILE *journal; } target;
static int out = -1; /* the file open on the new card, which would keep it mounted */

void nc_copy_abandon(void) {
    if (out >= 0) close(out);
    out = -1;
}

static block *next_free(void) {
    pthread_mutex_lock(&lock);
    while (count == BLOCKS) pthread_cond_wait(&moved, &lock);
    block *b = &ring[(first + count) % BLOCKS];
    pthread_mutex_unlock(&lock);
    return b;
}

static void push(void) {
    pthread_mutex_lock(&lock);
    count++;
    pthread_cond_broadcast(&moved);
    pthread_mutex_unlock(&lock);
}

static void new_card_error(const char *what, const char *path) {
    int e = errno;
    nc_fail(e == ENOSPC ? "full" : "newcard", "%s %s: %s", what, path, strerror(e));
}

static void folders(char *path, size_t from) {
    for (char *s = path + from + 1; *s; s++)
        if (*s == '/') {
            *s = '\0';
            if (mkdir(path, 0755) && errno != EEXIST) new_card_error("mkdir", path);
            *s = '/';
        }
}

static void settle(const target *t) {
    int dir = open(t->to, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir >= 0) {
        if (syncfs(dir)) new_card_error("sync", t->to);
        close(dir);
    }
    /* On 1.3 the files go through FUSE, and syncfs stops there */
    if (fsync(t->loop)) new_card_error("sync", t->to);
    fflush(t->journal);
}

static void *writer(void *arg) {
    target *t = arg;
    char path[PATH_MAX];
    unsigned long long since = 0, all = 0;
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!count) pthread_cond_wait(&moved, &lock);
        block *b = &ring[first];
        pthread_mutex_unlock(&lock);
        if (b->end) {
            settle(t);
            return NULL;
        }
        if (b->first) {
            nc_path(path, sizeof path, "%s/%s", t->to, b->it->dst);
            out = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            if (out < 0 && errno == ENOENT) {
                folders(path, strlen(t->to));
                out = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
            }
            if (out < 0) new_card_error("create", path);
        }
        for (size_t done = 0; done < b->len;) {
            ssize_t n = write(out, b->data + done, b->len - done);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0) new_card_error("write", path);
            done += (size_t)n;
        }
        since += b->len;
        all += b->len;
        nc_worked((double)b->len / RATE_COPY);
        if (all > 8 * MIB) nc_cut("half-copy");
        if (b->last) {
            struct timespec when[2] = {{.tv_sec = b->it->mtime}, {.tv_sec = b->it->mtime}};
            futimens(out, when);
            if (close(out)) new_card_error("close", path);
            out = -1;
            if (b->bad) unlink(path);
            else {
                b->it->have = true;
                fprintf(t->journal, "%s %lld %lld %s\n", b->it->sha, b->it->size, b->it->mtime, b->it->dst);
            }
            nc_worked(1 / RATE_FILES);
        }
        if (since > 64 * MIB) {
            settle(t);
            since = 0;
        }
        pthread_mutex_lock(&lock);
        first = (first + 1) % BLOCKS;
        count--;
        pthread_cond_broadcast(&moved);
        pthread_mutex_unlock(&lock);
    }
}

void nc_copy(nc_list *l, const char *to, int loop, const char *journal, bool go_on) {
    if (go_on) read_journal(l, journal, to);
    FILE *j = fopen(journal, "ae");
    if (!j) nc_fail("oldcard", "can't write %s: %s", journal, strerror(errno));
    target t = {.to = to, .loop = loop, .journal = j};
    for (int i = 0; i < BLOCKS; i++)
        if (!ring[i].data) ring[i].data = nc_buffer(BLOCK);
    first = count = 0;
    pthread_t w;
    if (pthread_create(&w, NULL, writer, &t)) nc_fail("internal", "no thread");
    size_t done = 0;
    double asked = 0, told = 0;
    for (size_t i = 0; i < l->n && !nc_stop; i++) {
        nc_item *it = &l->v[i];
        done++;
        if (it->have || it->skipped) continue;
        double now = nc_now();
        if (now - asked > 10) {
            nc_power(false);
            asked = now;
        }
        if (now - told > 0.5) {
            nc_say("file\t%zu\t%zu\t%s", done, l->n, it->dst);
            told = now;
        }
        int in = open(it->src, O_RDONLY | O_CLOEXEC);
        if (in < 0) {
            nc_say("skip\t%s\t%s", it->dst, strerror(errno));
            nc_log("left out %s: %s", it->dst, strerror(errno));
            it->skipped = true;
            continue;
        }
        EVP_MD_CTX *c = EVP_MD_CTX_new();
        EVP_DigestInit_ex(c, EVP_sha256(), NULL);
        long long size = 0;
        for (bool start = true;; start = false) {
            block *b = next_free();
            ssize_t n = nc_stop ? 0 : read(in, b->data, BLOCK);
            *b = (block){.data = b->data, .len = n > 0 ? (size_t)n : 0, .it = it, .first = start, .last = n <= 0, .bad = n < 0 || nc_stop};
            if (n < 0) {
                nc_say("skip\t%s\t%s", it->dst, strerror(errno));
                nc_log("left out %s: %s", it->dst, strerror(errno));
                it->skipped = true;
            }
            EVP_DigestUpdate(c, b->data, b->len);
            size += (long long)b->len;
            if (b->last) {
                unsigned char md[32];
                EVP_DigestFinal_ex(c, md, NULL);
                for (int k = 0; k < 32; k++) sprintf(it->sha + 2 * k, "%02x", md[k]);
                it->size = size;
            }
            bool last = b->last;
            push();
            if (last) break;
        }
        EVP_MD_CTX_free(c);
        posix_fadvise(in, 0, 0, POSIX_FADV_DONTNEED);
        close(in);
    }
    block *b = next_free();
    *b = (block){.data = b->data, .end = true};
    push();
    pthread_join(w, NULL);
    fclose(j);
    nc_check_stop();
}

size_t nc_check(nc_list *l, const char *to) {
    static unsigned char buf[BLOCK];
    char path[PATH_MAX], got[65];
    size_t bad = 0;
    double told = 0;
    for (size_t i = 0; i < l->n; i++) {
        nc_item *it = &l->v[i];
        if (it->skipped) continue;
        if (nc_now() - told > 0.5) {
            nc_say("file\t%zu\t%zu\t%s", i + 1, l->n, it->dst);
            told = nc_now();
        }
        out = open(nc_path(path, sizeof path, "%s/%s", to, it->dst), O_RDONLY | O_CLOEXEC);
        EVP_MD_CTX *c = EVP_MD_CTX_new();
        unsigned char md[32];
        long long size = 0;
        ssize_t n = -1;
        EVP_DigestInit_ex(c, EVP_sha256(), NULL);
        while (out >= 0 && (n = read(out, buf, sizeof buf)) > 0) {
            EVP_DigestUpdate(c, buf, (size_t)n);
            size += n;
            nc_worked((double)n / RATE_CHECK);
            nc_check_stop();
        }
        EVP_DigestFinal_ex(c, md, NULL);
        EVP_MD_CTX_free(c);
        for (int k = 0; k < 32; k++) sprintf(got + 2 * k, "%02x", md[k]);
        nc_copy_abandon();
        nc_worked(1.0 / 400);
        if (n < 0 || size != it->size || strcmp(got, it->sha) != 0) {
            nc_log("not right on the new card: %s", it->dst);
            it->have = false;
            bad++;
        }
    }
    return bad;
}
