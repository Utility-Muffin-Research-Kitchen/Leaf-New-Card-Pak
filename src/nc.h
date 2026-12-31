/* New Card's engine: writes an xylem card with Leaf on it from stock LoongOS.
 *
 * The rule every step follows: nothing is believed because an earlier step
 * said so. The card is picked by what it is, not where it sits, and looked at
 * again right before the first write; everything written is read back past the
 * cache. That is also all there is to going on after an interruption.
 *
 * The start of the card is written last (commit.c). Until then the card is
 * blank to every device, so half a card never boots.
 *
 * Talks to the app in lines on stdout, fields separated by tabs. */
#ifndef NC_H
#define NC_H
#define _GNU_SOURCE
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define MIB (1024ull * 1024ull)
#define NC_HEAD (16 * MIB) /* loader, U-Boot and table: written last */
/* What a card needs, measured on Black (stock 1.3), in bytes or files a second */
#define RATE_IMAGE 24e6
#define RATE_BACK 45e6
#define RATE_COPY 16e6
#define RATE_FILES 100.0
#define RATE_CHECK 55e6
#define NC_CLUSTER 32768ull

#ifdef NEWCARD_TEST /* test builds only: a made-up /sys, and dying on cue */
#include <stdlib.h>
#define NC_SYS (getenv("NC_SYS") ? getenv("NC_SYS") : "/sys")
#define NC_DEV (getenv("NC_DEV") ? getenv("NC_DEV") : "/dev")
void nc_cut(const char *where);
#else
#define NC_SYS "/sys"
#define NC_DEV "/dev"
#define nc_cut(where) ((void)0)
#endif

typedef struct {
    char dev[64];  /* "mmcblk3" */
    char cid[64];
    char name[64];
    char from[64]; /* the card Leaf runs from, by its card id */
    unsigned long long sectors;
    int slow;      /* how many times longer than on Black's fast second slot */
    char id[192];  /* cid-sectors-signature: what the user confirmed */
} nc_card;

typedef struct {
    char *src;     /* absolute */
    char *dst;     /* relative to the new card */
    long long size;
    long long mtime;
    char sha[65];
    bool have;     /* on the card, with this hash read from the source */
    bool skipped;  /* the old card couldn't give it */
    bool over;     /* takes the place of the file that is there */
} nc_item;

typedef struct {
    nc_item *v;
    size_t n, cap, dirs;
    unsigned long long bytes, room; /* room: in clusters, folders included */
} nc_list;

/* The xylem image and the Leaf zip this app was tested with */
typedef struct {
    char name[128], url[512], sha[65];
    long long size, unpacked;
    char path[1024];
} nc_payload;

/* How newcard-get ends */
enum { GET_DONE = 0, GET_NETWORK = 10, GET_UNSAFE, GET_GONE, GET_FULL, GET_WRITE, GET_WRONG };

/* main.c */
extern volatile sig_atomic_t nc_stop;
extern const char *nc_tools, *nc_state;
void nc_say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void nc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Report, undo mounts and locks, and leave. The card stays blank. */
void nc_fail(const char *code, const char *fmt, ...) __attribute__((format(printf, 2, 3), noreturn));
void nc_check_stop(void);
/* Expected seconds of work, for the bar and the time left. */
void nc_plan(double seconds);
void nc_worked(double seconds);
double nc_now(void);
void nc_power(bool starting);
int nc_run(const char *const argv[], const char *input, char *out, size_t out_size);
char *nc_path(char *out, size_t size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
bool nc_read_text(const char *path, char *out, size_t size);
bool nc_hash_is(const char *path, long long size, const char *sha);

/* card.c */
bool nc_find_card(const char *leaf_root, nc_card *card, const char **why);
void nc_describe_card(const nc_card *card, char *holds, size_t size, unsigned long long *used);
int nc_mounts(const char *dev, bool unmount); /* how many are left */
bool nc_has_partitions(const char *dev);
bool nc_same_card(const char *id, const nc_card *card); /* ignores the signature */

/* disk.c */
int nc_take(const char *leaf_root, const char *id, nc_card *card); /* locked and cleared */
void nc_disk_write(int fd, const void *data, size_t len, unsigned long long at);
void nc_disk_read(int fd, void *data, size_t len, unsigned long long at);
void *nc_buffer(size_t len);
int nc_loop(const char *disk, unsigned long long at, unsigned long long len, char *out, size_t out_size);
void nc_drop_stale_loops(const char *disk);

/* image.c */
void nc_image_head(const char *xz, unsigned char *head);
void nc_image_write(const char *xz, int fd, unsigned long long raw, char sha[65]);
void nc_image_hash(int fd, unsigned long long raw, char sha[65]);

/* table.c */
void nc_table(const unsigned char *head, unsigned long long sectors, const char *file, unsigned long long *start,
              unsigned long long *len);
void nc_commit(int fd, const unsigned char *head, const char *table, unsigned long long sectors);

/* copy.c */
void nc_list_add(nc_list *list, const char *src, const char *dst, long long size, long long mtime);
void nc_list_tree(nc_list *list, const char *root, const char *folder);
void nc_list_folders(nc_list *list, const char *root);
void nc_list_read(nc_list *list, const char *file);
void nc_list_twins(nc_list *list); /* leaves out the second of two names that are one on the new card */
void nc_copy(nc_list *list, const char *to, int loop, const char *journal, bool go_on);
void nc_copy_abandon(void);
size_t nc_check(nc_list *list, const char *to);
void nc_prune(const nc_list *list, const char *to); /* what an earlier run left and this one has no use for */

/* saves.c */
void nc_list_moved(nc_list *list, nc_list *card, const char *file);
void nc_list_drastic(nc_list *list, const nc_list *card, const char *root);
void nc_list_own(nc_list *list, const char *root, bool keep);
void nc_list_join(nc_list *list, const nc_list *more);
int nc_lost_states(const nc_list *card, const char *root);
size_t nc_add_to_old(const nc_list *moved, const char *root);

/* fetch.c */
unsigned long long nc_fetched(const nc_payload *p); /* bytes an earlier run left */
void nc_fetch(const nc_payload *image, const nc_payload *leaf, const char *certificates); /* those without a path */

/* ipc.c */
bool nc_ask_leaf(const char *json, char *reply, size_t size);

#endif
