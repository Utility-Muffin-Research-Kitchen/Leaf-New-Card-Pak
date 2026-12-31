/* Saves that Leaf 1.0 looks for in another place than Leaf 0.14 put them, by
 * the rules of its guide (leaf.game, Moving from Leaf 0.14).
 *
 * They go to the new place as well, under a name that is still free: a file
 * that is there already always wins. Only the Saturn's one file for all games
 * gets put together from two. */
#include "nc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The name of a file that is right in this folder */
static const char *in(const char *dst, const char *folder) {
    size_t n = strlen(folder);
    return strncasecmp(dst, folder, n) == 0 && dst[n] == '/' && !strchr(dst + n + 1, '/') ? dst + n + 1 : NULL;
}

static bool ends(const char *name, const char *with) {
    size_t n = strlen(name), w = strlen(with);
    return n > w && strcasecmp(name + n - w, with) == 0;
}

static nc_item *there(const nc_list *l, const char *dst) {
    for (size_t i = 0; i < l->n; i++)
        if (strcasecmp(l->v[i].dst, dst) == 0) return &l->v[i];
    return NULL;
}

static void also(nc_list *to, const nc_list *card, const nc_item *it, const char *folder, const char *name) {
    char dst[PATH_MAX];
    nc_path(dst, sizeof dst, "%s/%s", folder, name);
    if (there(card, dst) || there(to, dst)) nc_log("%s is there already, so %s stays only where it is", dst, it->dst);
    else nc_list_add(to, it->src, dst, it->size, it->mtime);
}

/* ── Saves and states that aren't in a folder ─────────────────────────── */

/* Early versions of Leaf put them there. Who wrote them: legacy_flat_core in
 * 0.14's systems.json, as the folder it has in cores.json, for every name a
 * system's games folder may have. Without a folder: Leaf 1.0 has no such core. */
static const struct { const char *core, *games; } OWNERS[] = {
    {"Genesis Plus GX", "|32X|SEGA32X|THIRTYTWOX|GG|GAMEGEAR|MD|GENESIS|MEGADRIVE|GEN|MD32X|MS|MASTERSYSTEM|SMS|SEGACD|SCD|MEGACD|"},
    {"Stella 2014", "|ATARI2600|2600|A2600|ATARI|TWENTYSIXHUNDRED|"},
    {"DOSBox-pure", "|DOS|MSDOS|DOSBOX|"},
    {"EasyRPG Player", "|EASYRPG|RPGMAKER|"},
    {"FCEUmm", "|FC|FAMICOM|NES|FDS|FAMICOMDISK|"},
    {"mGBA", "|GBA|AGB|GAMEBOYADVANCE|MGBA|"},
    {"Game & Watch", "|GW|GAMEANDWATCH|"},
    {"Handy", "|LYNX|ATARILYNX|"},
    {"MAME 2003-Plus", "|MAME2003|"},
    {"MAME 2010", "|MAME2010|"},
    {"Mupen64Plus-Next", "|N64|NINTENDO64|"},
    {"Beetle NeoPop", "|NGP|NEOGEOPOCKET|NGC|NGPC|NEOGEOPOCKETCOLOR|"},
    {"Beetle PCE Fast", "|PCE|PCENGINE|TURBOGRAFX|TURBOGRAFX16|TG16|PCECD|PCENGINECD|TURBOGRAFXCD|"},
    {"fake-08", "|PICO8|PICO|P8|FAKE08|"},
    {"ProSystem", "|SEVENTYEIGHTHUNDRED|ATARI7800|A7800|PROSYSTEM|"},
    {"Snes9x", "|SFC|SNES|SUPERFAMICOM|SUPERNES|SFC_JP|SUPERFAMICOM_JP|SUPA|"},
    {"Beetle WonderSwan", "|WS|WONDERSWAN|WSC|WONDERSWANC|WONDERSWANCOLOR|"},
};

static const char *owner(const char *folder, size_t len) {
    char key[64];
    if (len + 3 > sizeof key) return NULL;
    snprintf(key, sizeof key, "|%.*s|", (int)len, folder);
    for (size_t i = 0; i < sizeof OWNERS / sizeof *OWNERS; i++)
        if (strcasestr(OWNERS[i].games, key)) return OWNERS[i].core;
    return NULL;
}

/* How long the game's name is in "Game.srm", or 0 */
static size_t save_of(const char *name) {
    static const char *const ENDS[] = {".srm", ".sav", ".rtc", ".eep", ".fla", ".sra", ".mcd"};
    for (size_t i = 0; i < sizeof ENDS / sizeof *ENDS; i++)
        if (ends(name, ENDS[i])) return strlen(name) - strlen(ENDS[i]);
    return 0;
}

/* The same in "Game.state", "Game.state3" and "Game.state.auto", or a picture of one */
static size_t state_of(const char *name) {
    size_t n = strlen(name);
    if (ends(name, ".png")) n -= 4;
    if (n > 5 && strncasecmp(name + n - 5, ".auto", 5) == 0) n -= 5;
    else while (n && name[n - 1] >= '0' && name[n - 1] <= '9') n--;
    return n > 6 && strncasecmp(name + n - 6, ".state", 6) == 0 ? n - 6 : 0;
}

/* The core that wrote a file for the game of this name. As in 0.14, two games
 * of that name with different cores leave it open */
static const char *who_wrote(const nc_list *card, const char *name, size_t len) {
    const char *core = NULL;
    for (size_t i = 0; i < card->n; i++) {
        const char *dst = card->v[i].dst, *base = strrchr(dst, '/') + 1, *dot = strrchr(base, '.');
        size_t n = dot && dot > base ? (size_t)(dot - base) : strlen(base);
        if (n != len || strncasecmp(base, name, n) != 0 || strncasecmp(dst, "Roms/", 5) != 0 || dst + 5 == base) continue;
        const char *own = owner(dst + 5, strcspn(dst + 5, "/"));
        if (!own || (core && core != own)) return NULL;
        core = own;
    }
    return core;
}

static void loose(nc_list *to, const nc_list *card, const char *folder, size_t (*game_of)(const char *)) {
    char dir[PATH_MAX];
    for (size_t i = 0; i < card->n; i++) {
        const nc_item *it = &card->v[i];
        const char *name = in(it->dst, folder), *core;
        size_t len = name ? game_of(name) : 0;
        if (!len) continue;
        if ((core = who_wrote(card, name, len))) also(to, card, it, nc_path(dir, sizeof dir, "%s/%s", folder, core), name);
        else nc_log("%s stays only where it is: no telling which game it belongs to", it->dst);
    }
}

/* ── The Saturn's memory ──────────────────────────────────────────────── */

/* YabaSanshiro has every game's saves in one file, 4 MiB of memory with a byte
 * of it at every second place, in blocks of 64. A save starts with 0x80 0 0 0,
 * then its name (11), language, comment (10), date and size (4 each), the
 * numbers of its other blocks up to a 0, and the data. The other blocks begin
 * with four bytes of their own. src/bios.c of YabaSanshiro. */
#define SATURN_FILE (8 * MIB)
#define SATURN_BLOCKS 65536u
#define NAME 4
#define DATE 26
#define SIZE 30
#define TABLE 34

static unsigned char *at(unsigned char *m, unsigned block, unsigned i) { return &m[(block * 64 + i) * 2 + 1]; }
static bool starts(unsigned char *m, unsigned block) { return *at(m, block, 0) & 0x80; }

static unsigned long number(unsigned char *m, unsigned block, unsigned i) {
    unsigned long n = 0;
    for (int k = 0; k < 4; k++) n = n << 8 | *at(m, block, i + k);
    return n;
}

/* The blocks of the save that starts here. 0: it makes no sense */
static unsigned blocks_of(unsigned char *m, unsigned block, uint16_t *v) {
    unsigned n = 1, from = 0, i = TABLE;
    v[0] = (uint16_t)block;
    for (;;) {
        unsigned next = 0;
        for (int k = 0; k < 2; k++) {
            if (from >= n) return 0;
            next = next << 8 | *at(m, v[from], i++);
            if (i == 64) from++, i = 4;
        }
        if (!next) break;
        if (next < 2 || n == SATURN_BLOCKS) return 0;
        v[n++] = (uint16_t)next;
    }
    return n == (number(m, block, SIZE) + 29 + 57) / 58 ? n : 0;
}

static bool read_saturn(const char *path, unsigned char *m) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    ssize_t n;
    while (fd >= 0 && got < SATURN_FILE && (n = read(fd, m + got, SATURN_FILE - got)) > 0) got += (size_t)n;
    if (fd >= 0) close(fd);
    for (unsigned i = 0; i < 16 && got == SATURN_FILE; i++)
        if (*at(m, 0, i) != "BackUpRam Format"[i]) got = 0;
    return got == SATURN_FILE;
}

/* As YabaSanshiro compares them: what comes after a 0 is left over from something else */
static bool same_name(unsigned char *a, unsigned i, unsigned char *b, unsigned j) {
    for (unsigned k = NAME; k < NAME + 11; k++) {
        if (*at(a, i, k) != *at(b, j, k)) return false;
        if (!*at(a, i, k)) break;
    }
    return true;
}

/* Puts the saves of `from` that `into` lacks, or has an older one of, in `into` */
static bool put_together(unsigned char *into, unsigned char *from) {
    bool *used = calloc(SATURN_BLOCKS, 1), fine = used != NULL;
    uint16_t *v = malloc(SATURN_BLOCKS * sizeof *v), *to = malloc(SATURN_BLOCKS * sizeof *to);
    fine = fine && v && to;
    for (unsigned b = 2; fine && b < SATURN_BLOCKS; b++) {
        if (!starts(into, b)) continue;
        unsigned n = blocks_of(into, b, v);
        fine = n > 0;
        for (unsigned i = 0; i < n; i++) used[v[i]] = true;
    }
    for (unsigned b = 2; fine && b < SATURN_BLOCKS; b++) {
        unsigned n = starts(from, b) ? blocks_of(from, b, v) : 0, old = 2, free = 2, i = 0;
        if (!n) continue;
        while (old < SATURN_BLOCKS && !(starts(into, old) && same_name(into, old, from, b))) old++;
        if (old < SATURN_BLOCKS && number(from, b, DATE) <= number(into, old, DATE)) continue;
        for (; i < n && free < SATURN_BLOCKS; free++)
            if (!used[free]) to[i++] = (uint16_t)free;
        if (i < n) continue; /* full */
        for (; old < SATURN_BLOCKS; old++) /* a game loads the first of its name. The blocks stay unused */
            if (starts(into, old) && same_name(into, old, from, b)) *at(into, old, 0) = 0;
        for (i = 0; i < n; i++) {
            memcpy(at(into, to[i], 0) - 1, at(from, v[i], 0) - 1, 128);
            for (unsigned k = 0; i && k < 4; k++) *at(into, to[i], k) = 0; /* only the first block starts a save */
            used[to[i]] = true;
        }
        for (unsigned k = 1, where = 0, p = TABLE; k < n; k++)
            for (int shift = 8; shift >= 0; shift -= 8) {
                *at(into, to[where], p++) = (unsigned char)(to[k] >> shift);
                if (p == 64) where++, p = 4;
            }
    }
    free(used);
    free(v);
    free(to);
    return fine;
}

/* 0.14's two YabaSanshiros each had a file. The one that 1.0 still has reads
 * the upper one. With both there, the file written last is the base */
static void saturn(nc_list *to, nc_list *card, const char *file) {
    nc_item *mine = there(card, "Saves/YabaSanshiro/backup.bin"), *core = there(card, "Saves/YabaSanshiro/yabasanshiro/backup.bin");
    if (!core) return;
    if (!mine) {
        also(to, card, core, "Saves/YabaSanshiro", "backup.bin");
        return;
    }
    unsigned char *a = malloc(SATURN_FILE), *b = malloc(SATURN_FILE);
    if (!a || !b) nc_fail("internal", "out of memory");
    if (mine->size != (long long)SATURN_FILE || core->size != mine->size || !read_saturn(mine->src, a) || !read_saturn(core->src, b)) {
        nc_log("two Saturn memories, and one can't be read: both stay as they are");
    } else if (memcmp(a, b, SATURN_FILE) != 0) {
        bool mine_last = mine->mtime >= core->mtime;
        unsigned char *all = mine_last ? a : b, *was = malloc(SATURN_FILE);
        if (!was) nc_fail("internal", "out of memory");
        memcpy(was, a, SATURN_FILE);
        if (!put_together(all, mine_last ? b : a)) nc_log("the Saturn memory written last makes no sense: both stay as they are");
        else if (memcmp(all, was, SATURN_FILE) != 0) {
            if (file) {
                int fd = open(file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                size_t done = 0;
                ssize_t n = 0;
                while (fd >= 0 && done < SATURN_FILE && (n = write(fd, all + done, SATURN_FILE - done)) > 0) done += (size_t)n;
                if (fd < 0 || done < SATURN_FILE || close(fd)) nc_fail("internal", "can't write %s: %s", file, strerror(errno));
                nc_log("two Saturn memories, put together in one");
            }
            /* The time is now, so an earlier run's copy of it doesn't pass for this one */
            nc_list_add(to, file ? file : "", mine->dst, (long long)SATURN_FILE, (long long)time(NULL));
            to->v[to->n - 1].over = true;
        }
        free(was);
    }
    free(a);
    free(b);
}

/* ── The Dreamcast's memory cards ─────────────────────────────────────── */

/* 128 KiB in blocks of 512. The last block says where the list of files is,
 * which goes down from there, with 16 files of 32 bytes to a block */
static bool vmu_has_saves(const char *path) {
    static unsigned char m[256 * 512 + 1];
    const unsigned char *root = m + 255 * 512;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    ssize_t n;
    while (fd >= 0 && got < sizeof m && (n = read(fd, m + got, sizeof m - got)) > 0) got += (size_t)n;
    if (fd >= 0) close(fd);
    if (got != sizeof m - 1 || root[0] != 0x55) return false;
    unsigned first = root[0x4a] | root[0x4b] << 8, blocks = root[0x4c] | root[0x4d] << 8;
    for (unsigned b = 0; first < 256 && b < blocks && b <= first; b++)
        for (unsigned i = 0; i < 16; i++)
            if (m[(first - b) * 512 + i * 32]) return true;
    return false;
}

/* 0.14's standalone Flycast had its own, and its RetroArch cores shared others.
 * An emulator makes an empty one as soon as it starts, so the newest isn't
 * always the one with the saves */
static void vmus(nc_list *to, const nc_list *card) {
    static const char *const FROM[] = {"Saves/Flycast", "BIOS/dc"};
    for (int i = 0; i < 8; i++) {
        char name[32], path[PATH_MAX];
        const nc_item *best = NULL;
        bool best_has = false;
        snprintf(name, sizeof name, "vmu_save_%c%d.bin", 'A' + i / 2, 1 + i % 2);
        for (size_t k = 0; k < sizeof FROM / sizeof *FROM; k++) {
            const nc_item *it = there(card, nc_path(path, sizeof path, "%s/%s", FROM[k], name));
            bool has = it && vmu_has_saves(it->src);
            if (it && (!best || has > best_has || (has == best_has && it->mtime > best->mtime))) best = it, best_has = has;
        }
        if (best) also(to, card, best, "BIOS/dc/flycastrophe", name);
    }
}

/* ── All of it ────────────────────────────────────────────────────────── */

/* On the card with the games. card: what nc_list_folders found there.
 * file: where the Saturn's gets made, or NULL to only count */
void nc_list_moved(nc_list *to, nc_list *card, const char *file) {
    const char *name;
    loose(to, card, "Saves", save_of);
    loose(to, card, "States", state_of);
    for (size_t i = 0, first = to->n; i < card->n + first; i++) {
        const nc_item it = i < card->n ? card->v[i] : to->v[i - card->n];
        if ((name = in(it.dst, "Saves/Mupen64Plus-Next")) && ends(name, ".srm")) also(to, card, &it, "Saves/arqN64", name);
    }
    vmus(to, card);
    saturn(to, card, file);
}

/* DraStic's. DSperate finds them by itself on a card that stays in use */
void nc_list_drastic(nc_list *to, const nc_list *card, const char *root) {
    nc_list found = {0};
    nc_list_tree(&found, root, ".umrk/mlp1/drastic/backup");
    for (size_t i = 0; i < found.n; i++) {
        const char *name = in(found.v[i].dst, ".umrk/mlp1/drastic/backup");
        if (name && ends(name, ".dsv")) also(to, card, &found.v[i], "Saves/NDS", name);
    }
}

/* What Leaf 1.0 looks for on the card it starts from, wherever the games are.
 * With Copy, PICO-8's program is among the folders already */
void nc_list_own(nc_list *to, const char *root, bool keep) {
    nc_list_tree(to, root, ".userdata/mlp1/ppsspp/config/ppsspp/PSP/SAVEDATA");
    nc_list_tree(to, root, ".userdata/mlp1/ppsspp/config/ppsspp/PSP/PPSSPP_STATE");
    nc_list_tree(to, root, ".userdata/mlp1/pico8"); /* less config.txt: copy.c */
    if (keep) nc_list_tree(to, root, "BIOS/PICO8");
}

void nc_list_join(nc_list *to, const nc_list *more) {
    for (size_t i = 0; i < more->n; i++) {
        const nc_item *it = &more->v[i];
        nc_item *was = it->over ? there(to, it->dst) : NULL;
        if (!was) nc_list_add(to, it->src, it->dst, it->size, it->mtime);
        else {
            was->src = strdup(it->src);
            was->mtime = it->mtime;
            if (!was->src) nc_fail("internal", "out of memory");
        }
    }
    to->dirs += more->dirs;
    to->room += more->dirs * NC_CLUSTER;
}

/* Save states that Leaf 1.0 can't load. 1: DS, 2: Dreamcast, 4: Saturn */
int nc_lost_states(const nc_list *card, const char *root) {
    nc_list ds = {0};
    nc_list_tree(&ds, root, ".umrk/mlp1/drastic/savestates");
    int lost = ds.n > 0;
    for (size_t i = 0; i < card->n; i++) {
        const char *dst = card->v[i].dst, *name;
        if (in(dst, "Saves/NDS/states")) lost |= 1; /* Fun DraStic's */
        if (((name = in(dst, "States/Flycast")) || (name = in(dst, "States/FlyCast Fast UMRK")) || (name = in(dst, "States/Flycast Xtreme"))) &&
            state_of(name)) lost |= 2;
        if ((name = in(dst, "States/YabaSanshiro")) && (state_of(name) || ends(name, ".yss"))) lost |= 4;
    }
    return lost;
}

/* ── Keep: onto the old card, which goes on as the second one ─────────── */

static bool put(const char *src, const char *to, long long mtime) {
    static unsigned char buf[1 << 16];
    char tmp[PATH_MAX];
    nc_path(tmp, sizeof tmp, "%s.newcard", to);
    for (char *s = tmp + 1; (s = strchr(s, '/')); *s++ = '/') {
        *s = '\0';
        if (mkdir(tmp, 0755) && errno != EEXIST) return false; /* the path is no use now, and nor is the loop */
    }
    int from = open(src, O_RDONLY | O_CLOEXEC), fd = from < 0 ? -1 : open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    ssize_t n = -1;
    bool fine = fd >= 0;
    while (fine && (n = read(from, buf, sizeof buf)) > 0)
        for (ssize_t done = 0, m; fine && done < n; done += m) fine = (m = write(fd, buf + done, (size_t)(n - done))) > 0;
    struct timespec when[2] = {{.tv_sec = mtime}, {.tv_sec = mtime}};
    fine = fine && n == 0 && futimens(fd, when) == 0 && fsync(fd) == 0;
    int e = errno;
    if (from >= 0) close(from);
    if (fd >= 0 && close(fd) && fine) fine = false, e = errno;
    if (fine && rename(tmp, to)) fine = false, e = errno;
    if (!fine && fd >= 0) unlink(tmp);
    errno = e;
    return fine;
}

/* Returns how many didn't get there. Nothing on the card is lost: the one file
 * that changes, the Saturn's, stays beside it as it was */
size_t nc_add_to_old(const nc_list *moved, const char *root) {
    char to[PATH_MAX], before[PATH_MAX];
    size_t missed = 0;
    for (size_t i = 0; i < moved->n; i++) {
        const nc_item *it = &moved->v[i];
        struct stat st;
        nc_check_stop();
        nc_path(to, sizeof to, "%s/%s", root, it->dst);
        bool is_there = lstat(to, &st) == 0;
        if (is_there && !it->over) continue;
        nc_path(before, sizeof before, "%.*s-0.14.bin", (int)strlen(to) - 4, to);
        if ((is_there && access(before, F_OK) && !put(to, before, st.st_mtime)) || !put(it->src, to, it->mtime)) {
            nc_say("skip\t%s\t%s", it->dst, strerror(errno));
            missed++;
        } else nc_log("added to the old card: %s", it->dst);
    }
    if (moved->n) sync();
    return missed;
}
