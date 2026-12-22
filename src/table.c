/* The final partition table, made with the steps xylem's own first boot uses
 * (etc/init.d/storage: create, add_rootb), so that boot finds nothing to do.
 * And the commit: the start of the card, which makes it one that boots. */
#include "nc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ALIGN 8192ull
#define ROOT 2097152ull /* sectors: 1 GiB, root A's and so root B's */
#define UBOOT (8 * MIB)
#define LOADER 32768ull
#define TABLE 32768u /* the primary table and what follows it, up to the loader */

static bool entry(const char *dump, const char *name, unsigned long long *start, unsigned long long *size) {
    char want[64], line[1024];
    snprintf(want, sizeof want, "name=\"%s\"", name);
    for (const char *l = dump; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        snprintf(line, sizeof line, "%.*s", (int)strcspn(l, "\n"), l);
        char *a = strstr(line, "start="), *b = strstr(line, "size=");
        if (a && b && strstr(line, want)) return sscanf(a, "start= %llu", start) == 1 && sscanf(b, "size= %llu", size) == 1;
    }
    return false;
}

static void sfdisk(const char *option, const char *value, const char *file, const char *input) {
    char tool[1024];
    const char *argv[] = {nc_path(tool, sizeof tool, "%s/sfdisk", nc_tools), "-q", option, value ? value : file, value ? file : NULL, NULL};
    if (nc_run(argv, input, NULL, 0) != 0) nc_fail("internal", "sfdisk %s failed", option);
}

static void dump(const char *file, char *out, size_t size) {
    char tool[1024];
    const char *argv[] = {nc_path(tool, sizeof tool, "%s/sfdisk", nc_tools), "-d", file, NULL};
    if (nc_run(argv, NULL, out, size) != 0) nc_fail("files", "the xylem image has no partition table");
}

void nc_table(const unsigned char *head, unsigned long long sectors, const char *file, unsigned long long *start,
              unsigned long long *len) {
    char text[8192], line[512];
    if (memcmp(head + 512, "EFI PART", 8) != 0 || memcmp(head + UBOOT, "\xd0\x0d\xfe\xed", 4) != 0)
        nc_fail("files", "the xylem image has another layout");
    int fd = open(file, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0 || pwrite(fd, head, NC_HEAD, 0) != (ssize_t)NC_HEAD || ftruncate(fd, (off_t)(sectors * 512)))
        nc_fail("internal", "%s: %s", file, strerror(errno));
    close(fd);
    unsigned long long at, n, end;
    dump(file, text, sizeof text);
    if (!entry(text, "rootfs", &at, &n) || n != ROOT || !entry(text, "data", &at, &n)) nc_fail("files", "the xylem image has another layout");
    end = at + n;
    sfdisk("--relocate", "gpt-bak-std", file, NULL);
    snprintf(line, sizeof line,
             "start=%llu, size=%llu, type=0FC63DAF-8483-4772-8E79-3D69D8477DE4, "
             "uuid=d1a638c0-13cc-57e7-bd9c-35d7ee3fd1e0, name=rootfs_b, attrs=\"GUID:62,63\"\n", end, ROOT);
    sfdisk("--append", NULL, file, line);
    snprintf(line, sizeof line, "start=%llu, type=EBD0A0A2-B9E5-4433-87C0-68B6B72699C7, name=games\n",
             (end + ROOT + ALIGN - 1) / ALIGN * ALIGN);
    sfdisk("--append", NULL, file, line);
    dump(file, text, sizeof text);
    /* LEAF's size is what sfdisk made of it: a whole number of MiB. A volume
     * made to the last free sector fails xylem's fsck.exfat. */
    if (!entry(text, "games", start, len) || *start * 512 < NC_HEAD || (*start + *len) > sectors - 33)
        nc_fail("internal", "no games partition in the table");
}

static bool same(int fd, const unsigned char *want, size_t len, unsigned long long at, unsigned char *back) {
    nc_disk_read(fd, back, len, at);
    return memcmp(want, back, len) == 0;
}

/* The order matters when power goes in between. A unit with an eMMC starts
 * U-Boot from the card when there is a valid one 8 MiB in; one without starts
 * the loader at 32 KiB first. So the 4 KiB that make U-Boot valid go last, the
 * partition table right before them, and everything else is checked by then. */
void nc_commit(int fd, const unsigned char *head, const char *table, unsigned long long sectors) {
    size_t tail_len = 33 * 512;
    unsigned long long tail_at = (sectors - 33) * 512;
    unsigned char *start = nc_buffer(NC_HEAD), *tail = nc_buffer(tail_len), *back = nc_buffer(NC_HEAD), *zero = nc_buffer(NC_HEAD);
    int f = open(table, O_RDONLY | O_CLOEXEC);
    if (f < 0 || pread(f, start, NC_HEAD, 0) != (ssize_t)NC_HEAD || pread(f, tail, tail_len, (off_t)tail_at) != (ssize_t)tail_len)
        nc_fail("internal", "%s: %s", table, strerror(errno));
    close(f);
    if (memcmp(start + MIB, head + MIB, NC_HEAD - MIB) != 0) nc_fail("internal", "the table changed U-Boot");

    nc_disk_write(fd, tail, tail_len, tail_at);
    fsync(fd);
    nc_cut("commit-tail");
    nc_disk_write(fd, start + LOADER, UBOOT - LOADER, LOADER);
    nc_disk_write(fd, start + UBOOT + 4096, NC_HEAD - UBOOT - 4096, UBOOT + 4096);
    fsync(fd);
    nc_cut("commit-loader");
    bool ok = same(fd, tail, tail_len, tail_at, back) && same(fd, start + LOADER, UBOOT - LOADER, LOADER, back) &&
              same(fd, start + UBOOT + 4096, NC_HEAD - UBOOT - 4096, UBOOT + 4096, back);
    if (ok) {
        nc_disk_write(fd, start, TABLE, 0);
        fsync(fd);
        nc_cut("commit-table");
        nc_disk_write(fd, start + UBOOT, 4096, UBOOT);
        ok = fsync(fd) == 0;
        ok = ok && same(fd, start, NC_HEAD, 0, back);
    }
    if (!ok) {
        nc_disk_write(fd, zero, NC_HEAD, 0);
        fsync(fd);
        nc_fail("newcard", "the start of the card doesn't come back as it was written");
    }
    free(start);
    free(tail);
    free(back);
    free(zero);
}
