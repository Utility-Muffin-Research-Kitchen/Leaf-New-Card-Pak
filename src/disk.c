/* The disk itself: taking it, clearing it, and reading and writing past the
 * cache, so that what is read back comes from the card. */
#include "nc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define CHUNK (4 * MIB)

void *nc_buffer(size_t len) {
    void *p;
    if (posix_memalign(&p, 4096, len)) nc_fail("internal", "out of memory");
    memset(p, 0, len);
    return p;
}

void nc_disk_write(int fd, const void *data, size_t len, unsigned long long at) {
    for (size_t done = 0; done < len;) {
        ssize_t n = pwrite(fd, (const char *)data + done, len - done, (off_t)(at + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) nc_fail("newcard", "write at %llu: %s", at + done, n ? strerror(errno) : "nothing written");
        done += (size_t)n;
    }
}

void nc_disk_read(int fd, void *data, size_t len, unsigned long long at) {
    for (size_t done = 0; done < len;) {
        ssize_t n = pread(fd, (char *)data + done, len - done, (off_t)(at + done));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) nc_fail("newcard", "read at %llu: %s", at + done, n ? strerror(errno) : "nothing there");
        done += (size_t)n;
    }
}

/* Loop devices over this disk from a run that was killed, and their mounts */
void nc_drop_stale_loops(const char *disk) {
    DIR *d = opendir("/sys/block");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        char path[PATH_MAX], file[PATH_MAX], line[4096], where[1024], from[1024];
        if (strncmp(e->d_name, "loop", 4) != 0) continue;
        nc_path(path, sizeof path, "/sys/block/%s/loop/backing_file", e->d_name);
        if (!nc_read_text(path, file, sizeof file) || strcmp(file, disk) != 0) continue;
        nc_log("%s is left from an earlier run", e->d_name);
        nc_path(path, sizeof path, "/dev/%s", e->d_name);
        FILE *f = fopen("/proc/self/mountinfo", "r");
        while (f && fgets(line, sizeof line, f)) {
            char *rest = strstr(line, " - ");
            if (!rest || sscanf(rest, " - %*s %1023s", from) != 1 || strcmp(from, path) != 0) continue;
            if (sscanf(line, "%*d %*d %*s %*s %1023s", where) == 1 && umount2(where, 0) == 0) rmdir(where);
        }
        if (f) fclose(f);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            ioctl(fd, LOOP_CLR_FD, 0);
            close(fd);
        }
    }
    if (d) closedir(d);
}

int nc_take(const char *leaf_root, const char *id, nc_card *card) {
    const char *why = NULL;
    char path[PATH_MAX], reply[2048];
    if (!nc_find_card(leaf_root, card, &why)) nc_fail("card", "%s", why);
    if (strcmp(card->id, id) != 0) nc_fail("changed", "not the card that was confirmed");
    nc_path(path, sizeof path, "%s/%s", NC_DEV, card->dev);
    nc_drop_stale_loops(path);

    /* Leaf's own unmount also stops services that use the card */
    if (nc_mounts(card->dev, false) &&
        !nc_ask_leaf("{\"type\":\"storage-action\",\"source\":\"secondary_sd\",\"action\":\"safe-unmount\"}", reply, sizeof reply))
        nc_log("safe unmount: %s", reply);

    /* udev and usbmount leave a locked disk alone */
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) nc_fail("newcard", "%s: %s", path, strerror(errno));
    for (int i = 0; flock(fd, LOCK_EX | LOCK_NB); i++) {
        if (i == 50) nc_fail("busy", "something else holds the new card");
        nc_check_stop();
        usleep(100000);
    }
    /* What was opened is what was picked, and nobody swapped it meanwhile */
    struct stat st;
    char number[32], want[32];
    nc_card again;
    if (fstat(fd, &st) || !S_ISBLK(st.st_mode)) nc_fail("card", "not a disk");
    snprintf(want, sizeof want, "%u:%u", major(st.st_rdev), minor(st.st_rdev));
    nc_path(path, sizeof path, "%s/block/%s/dev", NC_SYS, card->dev);
    if (!nc_read_text(path, number, sizeof number) || strcmp(number, want) != 0) nc_fail("changed", "the disk's number changed");
    if (!nc_find_card(leaf_root, &again, &why) || strcmp(again.id, id) != 0 || strcmp(again.dev, card->dev) != 0)
        nc_fail("changed", "not the card that was confirmed");
    unsigned long long bytes = 0;
    if (ioctl(fd, BLKGETSIZE64, &bytes) || bytes != card->sectors * 512) nc_fail("changed", "the disk's size changed");

    /* Unmounted before the first byte. On 1.3 the safe unmount itself makes
     * stock mount an exFAT card again, so look after taking the lock. */
    for (int i = 0; nc_mounts(card->dev, true); i++) {
        if (i == 25) nc_fail("busy", "something still uses the new card");
        nc_check_stop();
        usleep(200000);
    }
    nc_check_stop();
    void *zero = nc_buffer(CHUNK);
    for (unsigned long long at = 0; at < NC_HEAD; at += CHUNK) nc_disk_write(fd, zero, CHUNK, at);
    nc_disk_write(fd, zero, MIB, bytes - MIB);
    free(zero);
    if (fsync(fd)) nc_fail("newcard", "clearing: %s", strerror(errno));
    /* jawakad doesn't look at the lock: it mounts any partition the kernel
     * still knows, so make the kernel forget them */
    for (int i = 0;; i++) {
        if (ioctl(fd, BLKRRPART) == 0 && !nc_has_partitions(card->dev) && !nc_mounts(card->dev, false)) break;
        if (i == 25) nc_fail("busy", "the old partitions are still in use");
        usleep(200000);
        nc_mounts(card->dev, true);
    }
    int flags = fcntl(fd, F_GETFL);
    if (fcntl(fd, F_SETFL, flags | O_DIRECT)) nc_log("no direct access: %s", strerror(errno));
    return fd;
}

int nc_loop(const char *disk, unsigned long long at, unsigned long long len, char *out, size_t out_size) {
    int control = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    if (control < 0) nc_fail("internal", "no loop devices: %s", strerror(errno));
    int back = open(disk, O_RDWR | O_CLOEXEC);
    if (back < 0) nc_fail("newcard", "%s: %s", disk, strerror(errno));
    for (int i = 0; i < 20; i++) {
        int n = ioctl(control, LOOP_CTL_GET_FREE);
        if (n < 0) break;
        nc_path(out, out_size, "/dev/loop%d", n);
        if (access(out, F_OK)) mknod(out, S_IFBLK | 0600, makedev(7, (unsigned)n));
        int fd = open(out, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        if (ioctl(fd, LOOP_SET_FD, back)) { /* somebody else took it */
            close(fd);
            continue;
        }
        /* gone with its last user, so a killed run leaves none behind */
        struct loop_info64 info = {.lo_offset = at, .lo_sizelimit = len, .lo_flags = LO_FLAGS_AUTOCLEAR};
        snprintf((char *)info.lo_file_name, sizeof info.lo_file_name, "%.63s", disk);
        unsigned long long size = 0;
        if (ioctl(fd, LOOP_SET_STATUS64, &info) || ioctl(fd, BLKGETSIZE64, &size) || size != len) {
            ioctl(fd, LOOP_CLR_FD, 0);
            close(fd);
            nc_fail("internal", "loop device: %s", strerror(errno));
        }
        close(back);
        close(control);
        return fd;
    }
    nc_fail("internal", "no free loop device");
}
