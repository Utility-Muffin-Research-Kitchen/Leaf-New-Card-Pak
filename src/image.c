/* The xylem image, straight from its .xz. The first 16 MiB are kept back for
 * the commit; the rest goes to the card and is read back from it. */
#include "nc.h"

#include <errno.h>
#include <fcntl.h>
#include <lzma.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK (4 * MIB)
#define BLOCKS 6

typedef struct {
    int file;
    lzma_stream z;
    unsigned char in[1 << 16];
    bool ended;
} source;

static source *open_xz(const char *path) {
    source *s = calloc(1, sizeof *s);
    if (!s) nc_fail("internal", "out of memory");
    s->file = open(path, O_RDONLY | O_CLOEXEC);
    s->z = (lzma_stream)LZMA_STREAM_INIT;
    if (s->file < 0 || lzma_stream_decoder(&s->z, 256 * MIB, 0) != LZMA_OK) nc_fail("files", "%s: can't be read", path);
    return s;
}

static size_t read_xz(source *s, unsigned char *out, size_t len) {
    s->z.next_out = out;
    s->z.avail_out = len;
    while (s->z.avail_out && !s->ended) {
        lzma_action act = LZMA_RUN;
        if (s->z.avail_in == 0) {
            ssize_t n = read(s->file, s->in, sizeof s->in);
            if (n < 0) nc_fail("files", "the xylem image: %s", strerror(errno));
            s->z.next_in = s->in;
            s->z.avail_in = (size_t)n;
            if (n == 0) act = LZMA_FINISH;
        }
        lzma_ret r = lzma_code(&s->z, act);
        if (r == LZMA_STREAM_END) s->ended = true;
        else if (r != LZMA_OK) nc_fail("files", "the xylem image is damaged (%d)", (int)r);
    }
    return len - s->z.avail_out;
}

static void close_xz(source *s) {
    lzma_end(&s->z);
    close(s->file);
    free(s);
}

void nc_image_head(const char *xz, unsigned char *head) {
    source *s = open_xz(xz);
    if (read_xz(s, head, NC_HEAD) != NC_HEAD) nc_fail("files", "the xylem image is too short");
    close_xz(s);
}

/* One thread unpacks and hashes, the other writes */
typedef struct { unsigned char *data; size_t len; } block;
static block ring[BLOCKS];
static int first, count;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t moved = PTHREAD_COND_INITIALIZER;

static void *writer(void *arg) {
    int fd = *(int *)arg;
    unsigned long long at = NC_HEAD;
    for (;;) {
        pthread_mutex_lock(&lock);
        while (!count) pthread_cond_wait(&moved, &lock);
        block *b = &ring[first];
        pthread_mutex_unlock(&lock);
        if (!b->len) return NULL;
        nc_disk_write(fd, b->data, b->len, at);
        at += b->len;
        nc_worked((double)b->len / RATE_IMAGE);
        if (at > NC_HEAD + 512 * MIB) nc_cut("half-image");
        pthread_mutex_lock(&lock);
        first = (first + 1) % BLOCKS;
        count--;
        pthread_cond_broadcast(&moved);
        pthread_mutex_unlock(&lock);
    }
}

static void finish(EVP_MD_CTX *c, char sha[65]) {
    unsigned char md[32];
    EVP_DigestFinal_ex(c, md, NULL);
    EVP_MD_CTX_free(c);
    for (int i = 0; i < 32; i++) sprintf(sha + 2 * i, "%02x", md[i]);
}

void nc_image_write(const char *xz, int fd, unsigned long long raw, char sha[65]) {
    if (raw % 4096 || raw <= NC_HEAD) nc_fail("files", "the xylem image has an odd size");
    source *s = open_xz(xz);
    unsigned char *head = nc_buffer(NC_HEAD);
    read_xz(s, head, NC_HEAD);
    free(head);
    for (int i = 0; i < BLOCKS; i++) ring[i].data = nc_buffer(BLOCK);
    first = count = 0;
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    EVP_DigestInit_ex(c, EVP_sha256(), NULL);
    pthread_t t;
    if (pthread_create(&t, NULL, writer, &fd)) nc_fail("internal", "no thread");
    unsigned long long total = NC_HEAD;
    for (;;) {
        pthread_mutex_lock(&lock);
        while (count == BLOCKS) pthread_cond_wait(&moved, &lock);
        block *b = &ring[(first + count) % BLOCKS];
        pthread_mutex_unlock(&lock);
        b->len = nc_stop ? 0 : read_xz(s, b->data, BLOCK);
        EVP_DigestUpdate(c, b->data, b->len);
        total += b->len;
        pthread_mutex_lock(&lock);
        count++;
        pthread_cond_broadcast(&moved);
        pthread_mutex_unlock(&lock);
        if (!b->len) break;
    }
    pthread_join(t, NULL);
    nc_check_stop();
    for (int i = 0; i < BLOCKS; i++) free(ring[i].data);
    close_xz(s);
    finish(c, sha);
    if (total != raw) nc_fail("files", "the xylem image unpacks to %llu bytes, not %llu", total, raw);
    if (fsync(fd)) nc_fail("newcard", "%s", strerror(errno));
}

void nc_image_hash(int fd, unsigned long long raw, char sha[65]) {
    unsigned char *data = nc_buffer(BLOCK);
    EVP_MD_CTX *c = EVP_MD_CTX_new();
    EVP_DigestInit_ex(c, EVP_sha256(), NULL);
    for (unsigned long long at = NC_HEAD; at < raw; at += BLOCK) {
        size_t n = raw - at < BLOCK ? (size_t)(raw - at) : (size_t)BLOCK;
        nc_disk_read(fd, data, n, at);
        EVP_DigestUpdate(c, data, n);
        nc_worked((double)n / RATE_BACK);
        nc_check_stop();
    }
    free(data);
    finish(c, sha);
}
