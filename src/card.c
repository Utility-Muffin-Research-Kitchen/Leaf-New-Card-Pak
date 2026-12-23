/* Picking the card. Mount points and mmcblk numbers decide nothing, since
 * stock swaps them between boots, and neither does size. A candidate is an SD
 * card that is neither the card Leaf runs from nor the disk root is on, and
 * there has to be exactly one. Anything unclear is a no. */
#include "nc.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

/* The whole disk a device number is on: "mmcblk1" for mmcblk1p1 too */
static bool disk_of(dev_t dev, char *out, size_t size) {
    char path[PATH_MAX], real[PATH_MAX];
    nc_path(path, sizeof path, "%s/dev/block/%u:%u", NC_SYS, major(dev), minor(dev));
    if (!realpath(path, real)) return false;
    nc_path(path, sizeof path, "%s/partition", real);
    if (access(path, F_OK) == 0) *strrchr(real, '/') = '\0';
    char *name = strrchr(real, '/');
    if (!name || !name[1] || strlen(name + 1) >= size) return false;
    snprintf(out, size, "%s", name + 1);
    return true;
}

static bool attribute(const char *disk, const char *what, char *out, size_t size) {
    char path[PATH_MAX];
    return nc_read_text(nc_path(path, sizeof path, "%s/block/%s/%s", NC_SYS, disk, what), out, size);
}

/* Bytes that tell two cards with the same card id apart (copies have one) and
 * that mounting doesn't change: volume serials, the MBR's and the GPT's id */
static uint64_t signature(const char *disk) {
    unsigned char s[1024] = {0};
    char path[PATH_MAX];
    int fd = open(nc_path(path, sizeof path, "%s/%s", NC_DEV, disk), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (pread(fd, s, sizeof s, 0) != sizeof s) memset(s, 0, sizeof s);
        close(fd);
    }
    const int from[][2] = {{39, 43}, {67, 71}, {100, 104}, {440, 510}, {568, 584}};
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < 5; i++)
        for (int b = from[i][0]; b < from[i][1]; b++) h = (h ^ s[b]) * 1099511628211ull;
    return h;
}

static int slowness(const char *dev);

bool nc_find_card(const char *leaf_root, nc_card *card, const char **why) {
    char leaf[64], root[64], type[32], text[64], path[PATH_MAX];
    struct stat st;
    memset(card, 0, sizeof *card);
    if (stat(leaf_root, &st) || !disk_of(st.st_dev, leaf, sizeof leaf)) return *why = "unknown-leaf", false;
    if (stat("/", &st)) return *why = "unknown-root", false;
    if (!disk_of(st.st_dev, root, sizeof root)) return *why = "unknown-root", false;
    if (attribute(root, "device/type", type, sizeof type) && strcmp(type, "SD") == 0) return *why = "sd-root", false;
    if (!attribute(leaf, "device/cid", card->from, sizeof card->from)) return *why = "unknown-leaf", false;

    DIR *d = opendir(nc_path(path, sizeof path, "%s/block", NC_SYS));
    if (!d) return *why = "no-card", false;
    int found = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || strcmp(e->d_name, leaf) == 0 || strcmp(e->d_name, root) == 0) continue;
        if (!attribute(e->d_name, "device/type", type, sizeof type) || strcmp(type, "SD") != 0) continue;
        if (!attribute(e->d_name, "size", text, sizeof text) || strtoull(text, NULL, 10) == 0) continue;
        if (++found > 1) continue;
        snprintf(card->dev, sizeof card->dev, "%.63s", e->d_name);
        card->sectors = strtoull(text, NULL, 10);
    }
    closedir(d);
    if (found == 0) return *why = "no-card", false;
    if (found > 1) return *why = "several", false;
    if (attribute(card->dev, "ro", text, sizeof text) && strcmp(text, "0") != 0) return *why = "read-only", false;
    if (!attribute(card->dev, "device/cid", card->cid, sizeof card->cid)) return *why = "no-card", false;
    if (!attribute(card->dev, "device/name", card->name, sizeof card->name)) card->name[0] = '\0';
    for (char *c = card->name; *c; c++)
        if (!isprint((unsigned char)*c)) *c = '?';
    if (card->sectors * 512 < 14ull * 1000 * 1000 * 1000) return *why = "small", false;
    snprintf(card->id, sizeof card->id, "%s-%llu-%016llx", card->cid, card->sectors,
             (unsigned long long)signature(card->dev));
    card->slow = slowness(card->dev);
    return true;
}

/* Stock can leave a card at 50 MHz, also one that ran faster at another start.
 * Everything then takes about twice as long. */
static int slowness(const char *dev) {
    char path[PATH_MAX], real[PATH_MAX], text[1024];
    if (!realpath(nc_path(path, sizeof path, "%s/block/%s/device", NC_SYS, dev), real)) return 1;
    char *address = strrchr(real, '/') + 1; /* "mmc3:0001" */
    address[strcspn(address, ":")] = '\0';
    if (!nc_read_text(nc_path(path, sizeof path, "%s/kernel/debug/%s/ios", NC_SYS, address), text, sizeof text)) return 1;
    long hz = 0;
    return sscanf(text, "clock: %ld", &hz) == 1 && hz > 0 && hz <= 50000000 ? 2 : 1;
}

bool nc_same_card(const char *id, const nc_card *card) {
    const char *end = strrchr(card->id, '-');
    size_t n = (size_t)(end - card->id) + 1;
    return strncmp(id, card->id, n) == 0;
}

static void unescape(char *s) {
    char *out = s;
    for (; *s; s++) {
        if (s[0] == '\\' && s[1] && s[2] && s[3]) {
            *out++ = (char)strtol((char[]){s[1], s[2], s[3], 0}, NULL, 8);
            s += 3;
        } else *out++ = *s;
    }
    *out = '\0';
}

/* Everything mounted from this disk. With unmount set, unmounts it first. */
static int each_mount(const char *dev, bool unmount, void (*look)(const char *, void *), void *arg) {
    FILE *f = fopen("/proc/self/mountinfo", "r");
    if (!f) nc_fail("internal", "no mountinfo");
    char line[4096], where[1024], disk[64];
    unsigned maj, min;
    int left = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%*d %*d %u:%u %*s %1023s", &maj, &min, where) != 3) continue;
        if (!disk_of(makedev(maj, min), disk, sizeof disk) || strcmp(disk, dev) != 0) continue;
        unescape(where);
        if (look) look(where, arg);
        if (unmount && umount2(where, 0) == 0) {
            nc_log("unmounted %s", where);
            continue;
        }
        left++;
    }
    fclose(f);
    return left;
}

int nc_mounts(const char *dev, bool unmount) { return each_mount(dev, unmount, NULL, NULL); }

bool nc_has_partitions(const char *dev) {
    char path[PATH_MAX];
    DIR *d = opendir(nc_path(path, sizeof path, "%s/block/%s", NC_SYS, dev));
    if (!d) return false;
    struct dirent *e;
    bool any = false;
    while ((e = readdir(d)))
        if (strncmp(e->d_name, dev, strlen(dev)) == 0) any = true;
    closedir(d);
    return any;
}

typedef struct { bool leaf, games, files; unsigned long long used; } contents;

static bool has_entries(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    bool any = false;
    while (!any && (e = readdir(d))) any = e->d_name[0] != '.';
    closedir(d);
    return any;
}

static void look_inside(const char *where, void *arg) {
    contents *c = arg;
    char path[PATH_MAX];
    struct statvfs vs;
    if (statvfs(where, &vs) == 0) c->used += (unsigned long long)(vs.f_blocks - vs.f_bfree) * vs.f_frsize;
    if (access(nc_path(path, sizeof path, "%s/.system/leaf", where), F_OK) == 0) c->leaf = true;
    DIR *d = opendir(where);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || strcasecmp(e->d_name, "System Volume Information") == 0) continue;
        c->files = true;
        if (strcasecmp(e->d_name, "Roms") != 0) continue;
        DIR *r = opendir(nc_path(path, sizeof path, "%s/%s", where, e->d_name));
        struct dirent *s;
        while (r && !c->games && (s = readdir(r)))
            if (s->d_name[0] != '.') {
                char sub[PATH_MAX];
                c->games = has_entries(nc_path(sub, sizeof sub, "%s/%s", path, s->d_name));
            }
        if (r) closedir(r);
    }
    closedir(d);
}

static bool partition_named(const char *dev, const char *name) {
    char path[PATH_MAX], text[1024], want[64];
    DIR *d = opendir(nc_path(path, sizeof path, "%s/block/%s", NC_SYS, dev));
    if (!d) return false;
    snprintf(want, sizeof want, "PARTNAME=%s", name);
    struct dirent *e;
    bool found = false;
    while (!found && (e = readdir(d))) {
        if (strncmp(e->d_name, dev, strlen(dev)) != 0) continue;
        if (!nc_read_text(nc_path(path, sizeof path, "%s/block/%s/%s/uevent", NC_SYS, dev, e->d_name), text, sizeof text))
            continue;
        for (char *l = strtok(text, "\n"); l; l = strtok(NULL, "\n")) found |= strcmp(l, want) == 0;
    }
    closedir(d);
    return found;
}

static bool mounted(const char *number) {
    FILE *f = fopen("/proc/self/mountinfo", "r");
    char line[4096], n[32];
    bool found = false;
    while (f && !found && fgets(line, sizeof line, f)) found = sscanf(line, "%*d %*d %31s", n) == 1 && strcmp(n, number) == 0;
    if (f) fclose(f);
    return found;
}

/* A partition stock didn't mount, exFAT on 1.3 say: what is on it, nobody saw */
static bool hides_something(const char *dev) {
    char path[PATH_MAX], text[64];
    DIR *d = opendir(nc_path(path, sizeof path, "%s/block/%s", NC_SYS, dev));
    if (!d) return true;
    struct dirent *e;
    bool hidden = false;
    while (!hidden && (e = readdir(d))) {
        if (strncmp(e->d_name, dev, strlen(dev)) != 0) continue;
        nc_path(path, sizeof path, "%s/block/%s/%s/size", NC_SYS, dev, e->d_name);
        if (nc_read_text(path, text, sizeof text) && strtoull(text, NULL, 10) < 32768) continue; /* 16 MiB: a boot loader's */
        nc_path(path, sizeof path, "%s/block/%s/%s/dev", NC_SYS, dev, e->d_name);
        hidden = !nc_read_text(path, text, sizeof text) || (text[strcspn(text, "\n")] = '\0', !mounted(text));
    }
    closedir(d);
    return hidden;
}

/* used: 0 when not all of it could be seen */
void nc_describe_card(const nc_card *card, char *holds, size_t size, unsigned long long *used) {
    contents c = {0};
    int mounts = each_mount(card->dev, false, look_inside, &c);
    unsigned char s[512] = {1};
    char path[PATH_MAX];
    int fd = open(nc_path(path, sizeof path, "%s/%s", NC_DEV, card->dev), O_RDONLY | O_CLOEXEC);
    bool blank = fd >= 0 && pread(fd, s, sizeof s, 0) == sizeof s;
    if (fd >= 0) close(fd);
    for (size_t i = 0; blank && i < sizeof s; i++) blank = s[i] == 0;
    bool hidden = hides_something(card->dev);
    *used = hidden ? 0 : c.used;
    snprintf(holds, size, "%s",
             blank ? "blank"
             : partition_named(card->dev, "xylem-boot") ? "xylem"
             : c.leaf ? "leaf"
             : c.games ? "games"
             : c.files ? "files"
             : mounts && !hidden ? "empty"
                      : "unknown");
}
