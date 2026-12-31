/* New Card: the screens. newcard-engine does the work and says how far it is,
 * one line at a time; this shows it. Closing the app stops the engine, but for
 * a finished card, which it keeps to itself until the card comes out. */
#define _GNU_SOURCE
#define CAT_IMPLEMENTATION
#include "catastrophe.h"
#define CAT_WIDGETS_IMPLEMENTATION
#include "catastrophe_widgets.h"

#include "nc.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define GB 1000000000.0
#define HOLD_MS 3000u

static char engine[PATH_MAX], tools[PATH_MAX], pair[PATH_MAX], state[PATH_MAX], leaf_root[PATH_MAX];
static cat_status_bar_opts status_bar;
static bool have_status_bar;
static volatile sig_atomic_t stop_requested;
static struct sigaction sdl_term, sdl_hup;

/* A widget sleeps until a button, or this */
static int wake[2] = {-1, -1};
static void wake_up(void) {
    if (write(wake[1], "", 1)) {}
}

/* Leaf ends an app with SIGTERM; SDL's own handler makes a quit of it */
static void on_stop(int sig) {
    const struct sigaction *sdl = sig == SIGTERM ? &sdl_term : &sdl_hup;
    stop_requested = 1;
    wake_up();
    if (sdl->sa_flags & SA_SIGINFO) {
        if (sdl->sa_sigaction) sdl->sa_sigaction(sig, NULL, NULL);
    } else if (sdl->sa_handler != SIG_DFL && sdl->sa_handler != SIG_IGN) sdl->sa_handler(sig);
}

static bool stopping(void) { return stop_requested; }

/* ── The engine ───────────────────────────────────────────────────────── */

typedef struct {
    pid_t pid;
    int from;
    char text[8192];
    size_t len;
} run;

static bool start(run *r, const char *const argv[]) {
    int out[2];
    *r = (run){.pid = -1, .from = -1};
    if (pipe2(out, O_CLOEXEC)) return false;
    r->pid = fork();
    if (r->pid == 0) {
        setsid(); /* Leaf ends an app's process group; a finished card is held on */
        dup2(out[1], 1);
        if (chdir("/")) {}
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(out[1]);
    if (r->pid < 0) return close(out[0]), false;
    r->from = out[0];
    fcntl(r->from, F_SETFL, O_NONBLOCK);
    return true;
}

/* The next whole line, cut into fields at its tabs. 0: nothing yet, -1: the end */
static int next_line(run *r, char *line, size_t size, char *field[], int max) {
    for (;;) {
        char *end = memchr(r->text, '\n', r->len);
        if (end) {
            size_t n = (size_t)(end - r->text);
            snprintf(line, size, "%.*s", (int)n, r->text);
            r->len -= n + 1;
            memmove(r->text, end + 1, r->len);
            int count = 0;
            for (char *at = line; at && count < max;) {
                field[count++] = at;
                at = strchr(at, '\t');
                if (at) *at++ = '\0';
            }
            for (int i = count; i < max; i++) field[i] = "";
            return count;
        }
        if (r->len == sizeof r->text) r->len = 0;
        ssize_t n = read(r->from, r->text + r->len, sizeof r->text - r->len);
        if (n > 0) r->len += (size_t)n;
        else return n == 0 ? -1 : errno == EINTR ? 0 : errno == EAGAIN ? 0 : -1;
    }
}

static void finish(run *r) {
    if (r->from >= 0) close(r->from);
    if (r->pid > 0) waitpid(r->pid, NULL, 0);
    *r = (run){.pid = -1, .from = -1};
}

/* A command that answers with one line of the kind asked for */
static bool ask(const char *const argv[], const char *kind, const char *other, char *line, size_t size, char *field[], int max) {
    run r;
    bool got = false;
    if (!start(&r, argv)) return false;
    fcntl(r.from, F_SETFL, 0);
    for (int n; (n = next_line(&r, line, size, field, max)) >= 0;)
        if (n > 0 && (strcmp(field[0], kind) == 0 || (other && strcmp(field[0], other) == 0))) {
            got = true;
            break;
        }
    finish(&r);
    return got;
}

typedef struct {
    bool there;
    char why[32], id[192], name[16], holds[32];
    unsigned long long bytes, used;
    int slow; /* everything takes this many times longer */
    bool kept; /* unfinished, and the games were to stay on the old card */
} card;

static card read_card(void) {
    card c = {0};
    char line[512], *f[8];
    const char *argv[] = {engine, "card", "--leaf", leaf_root, "--state", state, NULL};
    if (!ask(argv, "card", "none", line, sizeof line, f, 8)) snprintf(c.why, sizeof c.why, "engine");
    else if (strcmp(f[0], "none") == 0) snprintf(c.why, sizeof c.why, "%s", f[1]);
    else {
        c.there = true;
        snprintf(c.id, sizeof c.id, "%s", f[1]);
        c.bytes = strtoull(f[2], NULL, 10);
        snprintf(c.name, sizeof c.name, "%s", f[3]);
        snprintf(c.holds, sizeof c.holds, "%s", f[4]);
        c.used = strtoull(f[5], NULL, 10);
        c.slow = atoi(f[6]) > 1 ? atoi(f[6]) : 1;
        c.kept = atoi(f[7]);
    }
    return c;
}

typedef struct {
    bool ok, have_image, have_leaf;
    unsigned long long files, bytes, need_copy, need_keep;
    int base_seconds, copy_seconds, to_old, lost_states;
    unsigned long long get, got; /* bytes of the files that aren't there, and how many of those are. get 0: no address */
} plan;

static int read_plan(void *into) {
    plan *p = into;
    char line[512], *f[13];
    const char *argv[] = {engine, "size", "--leaf", leaf_root, "--pair", pair, "--state", state, NULL};
    if (!ask(argv, "size", NULL, line, sizeof line, f, 13)) return 1;
    *p = (plan){.ok = true, .files = strtoull(f[1], NULL, 10), .bytes = strtoull(f[2], NULL, 10),
                .need_copy = strtoull(f[3], NULL, 10), .need_keep = strtoull(f[4], NULL, 10), .base_seconds = atoi(f[5]),
                .copy_seconds = atoi(f[6]), .have_image = atoi(f[7]), .have_leaf = atoi(f[8]),
                .to_old = atoi(f[9]), .lost_states = atoi(f[10]), .get = strtoull(f[11], NULL, 10), .got = strtoull(f[12], NULL, 10)};
    return 0;
}

/* ── Words ────────────────────────────────────────────────────────────── */

static const char *size_text(unsigned long long bytes, char *out, size_t size) {
    if (bytes >= 10 * GB) snprintf(out, size, "%.0f GB", (double)bytes / GB);
    else if (bytes >= GB) snprintf(out, size, "%.1f GB", (double)bytes / GB);
    else snprintf(out, size, "%.0f MB", (double)bytes / 1e6 + 0.5);
    return out;
}

static const char *time_text(int seconds, char *out, size_t size) {
    int minutes = (seconds + 59) / 60;
    if (minutes <= 1) snprintf(out, size, "1 minute");
    else if (minutes < 60) snprintf(out, size, "%d minutes", minutes);
    else if (minutes % 60 / 5 == 0) snprintf(out, size, minutes < 120 ? "%d hour" : "%d hours", minutes / 60);
    else snprintf(out, size, "%d h %d min", minutes / 60, minutes % 60 / 5 * 5);
    return out;
}

static const char *holds_text(const card *c, char *out, size_t size) {
    char used[40] = "", n[32];
    if (c->used) snprintf(used, sizeof used, ", %s", size_text(c->used, n, sizeof n)); /* 0: not all of it can be read */
    if (strcmp(c->holds, "blank") == 0 || strcmp(c->holds, "empty") == 0) snprintf(out, size, "Nothing");
    else if (strcmp(c->holds, "unfinished") == 0) snprintf(out, size, "An unfinished new card");
    else if (strcmp(c->holds, "leaf") == 0) snprintf(out, size, "Leaf%s", used);
    else if (strcmp(c->holds, "games") == 0) snprintf(out, size, "Games%s", used);
    else if (strcmp(c->holds, "files") == 0) snprintf(out, size, "Files%s", used);
    else if (strcmp(c->holds, "xylem") == 0) snprintf(out, size, "Leaf 1.0%s", used);
    else if (strcmp(c->holds, "finished") == 0) snprintf(out, size, "A finished new card");
    else snprintf(out, size, "Something Leaf can't read");
    return out;
}

/* ── Screens ──────────────────────────────────────────────────────────── */

static cat_status_bar_opts *bar(void) { return have_status_bar ? &status_bar : NULL; }

static bool message(const char *text, const char *no, const char *yes) {
    if (stop_requested) return false;
    cat_footer_item footer[2];
    int n = 0;
    if (no) footer[n++] = (cat_footer_item){.button = CAT_BTN_B, .label = no};
    if (yes) footer[n++] = (cat_footer_item){.button = CAT_BTN_A, .label = yes, .is_confirm = true};
    cat_message_opts opts = {.message = text, .footer = footer, .footer_count = n, .cancel_requested = stopping};
    cat_confirm_result result = {0};
    return cat_confirmation(&opts, &result) == CAT_OK && result.confirmed && !stop_requested;
}

/* The two screens the widgets don't have, laid out as they are: a message as
 * in cat_confirmation, a bar as in cat_process_message. bar < 0: none */
static void draw(const char *text, const char *detail, float done, bool percent, cat_footer_item *footer, int count) {
    cat_theme *theme = cat_get_theme();
    TTF_Font *font = cat_get_font(CAT_FONT_MEDIUM), *small = cat_get_font(CAT_FONT_SMALL);
    int w = cat_get_screen_width(), h = cat_get_screen_height(), text_w = w - CAT_S(80);
    int line = TTF_FontHeight(small), bar_w = CAT_S(400), bar_h = CAT_S(16);
    int text_h = cat_measure_wrapped_text_height(font, text, text_w);
    int detail_h = detail ? 2 * line + CAT_S(14) : 0;
    int y = (h - cat_get_footer_height() - text_h - detail_h - CAT_S(28) - bar_h - CAT_S(8) - line) / 2;

    cat_draw_background();
    cat_draw_text_wrapped(font, text, CAT_S(40), y, text_w, theme->text, CAT_ALIGN_CENTER);
    y += text_h;
    if (detail) {
        /* one line each: a long file name is cut, never wrapped */
        char first[600];
        y += CAT_S(14);
        const char *next = strchr(detail, '\n');
        snprintf(first, sizeof first, "%.*s", next ? (int)(next - detail) : (int)strlen(detail), detail);
        const char *lines[] = {first, next ? next + 1 : ""};
        for (int i = 0; i < 2; i++, y += line)
            if (lines[i][0])
                cat_draw_text_ellipsized(small, lines[i], (w - cat_measure_text_ellipsized(small, lines[i], text_w)) / 2, y,
                                         theme->hint, text_w);
    }
    if (done >= 0) {
        y += CAT_S(28);
        cat_draw_progress_bar((w - bar_w) / 2, y, bar_w, bar_h, done, theme->highlight, theme->accent); /* as Leaf's sliders */
        if (percent) {
            char number[16];
            snprintf(number, sizeof number, "%.0f%%", (double)done * 100);
            cat_draw_text(small, number, (w - cat_measure_text(small, number)) / 2, y + bar_h + CAT_S(8), theme->hint);
        }
    }
    if (footer && cat_hints_enabled_from_env()) cat_draw_footer(footer, count);
}

/* Wait for a card to go in, or for the one there to come out. False: the user leaves */
static bool wait_for_card(card *c) {
    cat_footer_item footer[] = {{.button = CAT_BTN_B, .label = "Exit"}};
    uint32_t next = 0;
    while (!stop_requested) {
        cat_input_event ev;
        while (cat_poll_input(&ev))
            if (ev.pressed && !ev.repeated && ev.button == CAT_BTN_B) return false;
        if (SDL_GetTicks() >= next) {
            *c = read_card();
            if (c->there) return true;
            next = SDL_GetTicks() + 1000;
        }
        const char *text = "Put the new card in the second slot.\n\nIt needs to hold 16 GB or more. Everything on it gets erased.";
        if (strcmp(c->why, "small") == 0) text = "The card in the second slot is too small.\n\nPut in one that holds 16 GB or more.";
        else if (strcmp(c->why, "read-only") == 0) text = "The card in the second slot is locked.\n\nIf it's in an adapter, slide the adapter's switch.";
        else if (strcmp(c->why, "several") == 0) text = "There's more than one card to choose from.\n\nTake out every card but your Leaf card and the new one.";
        else if (strcmp(c->why, "no-card") != 0) text = "New Card can't tell your cards apart, so it won't write to either.\n\nRestart your device and try again.";
        draw(text, NULL, -1, false, footer, 1);
        cat_request_frame_in(250);
        cat_present();
    }
    return false;
}

/* The list's own refresh is lost at the first button: it asks for its frame
 * once, and any wake-up uses that. So wake it when the refresh is due. */
static Uint32 refresh_due(Uint32 interval, void *arg) {
    (void)interval;
    (void)arg;
    wake_up();
    SDL_Event ev = {.type = SDL_USEREVENT}; /* what wakes a desktop build */
    SDL_PushEvent(&ev);
    return 0;
}

static int options_list(cat_options_list_opts *opts, cat_options_list_result *result) {
    char used[64];
    SDL_TimerID timer = SDL_AddTimer(opts->refresh_interval_ms + 20, refresh_due, NULL);
    int rc = cat_options_list(opts, result);
    SDL_RemoveTimer(timer);
    while (!stop_requested && read(wake[0], used, sizeof used) > 0) {}
    return rc;
}

/* What is going to happen. The card may change under it */
typedef enum { LEAVE, AGAIN, NEXT } answer;

static answer choose(card *c, const plan *p, bool *copy, bool *chosen) {
    enum { CARD, HOLDS, GAMES, SPACE, TIME, ROWS };
    static int focused = GAMES;
    char name[64], size[32], holds[64], space[64], needs[32], takes[32], about[48];
    snprintf(name, sizeof name, "%s, %s", c->name, size_text(c->bytes, size, sizeof size));
    holds_text(c, holds, sizeof holds);
    bool copy_fits = p->need_copy <= c->bytes, keep_fits = p->need_keep <= c->bytes;
    if (!*chosen) *copy = copy_fits && !c->kept;
    cat_option card_row[] = {{.label = name, .value = ""}}, holds_row[] = {{.label = holds, .value = ""}};
    cat_option games_row[] = {{.label = "Copy to New Card", .value = "copy"}, {.label = "Keep on Old Card", .value = "keep"}};
    cat_option space_row[] = {{.label = space, .value = ""}}, time_row[] = {{.label = about, .value = ""}};
    cat_options_item items[ROWS] = {
        [CARD] = {.label = "Card", .options = card_row, .option_count = 1},
        [HOLDS] = {.label = "On It Now", .options = holds_row, .option_count = 1},
        [GAMES] = {.label = "Games and Saves", .options = games_row, .option_count = 2, .selected_option = !*copy},
        [SPACE] = {.label = "Space Needed", .options = space_row, .option_count = 1},
        [TIME] = {.label = "Time Needed", .options = time_row, .option_count = 1},
    };
    cat_footer_item footer[] = {
        {.button = CAT_BTN_B, .label = "Exit"},
        {.button = CAT_BTN_A, .label = "Next", .is_confirm = true},
    };
    while (!stop_requested) {
        bool fits = *copy ? copy_fits : keep_fits;
        snprintf(space, sizeof space, "%s%s", size_text(*copy ? p->need_copy : p->need_keep, needs, sizeof needs), fits ? "" : ", too much");
        snprintf(about, sizeof about, "About %s", time_text(c->slow * (p->base_seconds + (*copy ? p->copy_seconds : 0)), takes, sizeof takes));
        cat_options_list_opts opts = {
            .title = "New Card",
            .items = items,
            .item_count = ROWS,
            .footer = footer,
            .footer_count = 2,
            .status_bar = bar(),
            .initial_selected_index = focused,
            .confirm_button = CAT_BTN_A,
            .return_on_option_change = true,
            .refresh_interval_ms = 1500,
        };
        cat_options_list_result result = {0};
        int rc = options_list(&opts, &result);
        focused = result.focused_index;
        if (result.action == CAT_ACTION_REFRESH || result.action == CAT_ACTION_CONFIRMED) {
            card now = read_card();
            if (!now.there || strcmp(now.id, c->id) != 0) return *c = now, AGAIN;
        }
        if (result.action == CAT_ACTION_REFRESH) continue;
        if (result.action == CAT_ACTION_OPTION_CHANGED) {
            *copy = items[GAMES].selected_option == 0;
            *chosen = true;
            continue;
        }
        if (rc != CAT_OK || result.action != CAT_ACTION_CONFIRMED) return LEAVE;
        if (!fits) {
            char text[400];
            snprintf(text, sizeof text, "Your %s saves need a card of %s, and this one holds %s.\n\n%s", *copy ? "games and" : "PSP and PICO-8",
                     needs, size, *copy && keep_fits ? "Keep them on your old card, or put in a bigger one." : "Put in a bigger one.");
            message(text, NULL, "OK");
            continue;
        }
        return NEXT;
    }
    return LEAVE;
}

/* Hold A for three seconds. An unfinished card goes on with one press */
static bool confirm_erase(const card *c, const plan *p, bool copy) {
    char text[600], size[32], used[32];
    size_text(c->bytes, size, sizeof size);
    size_text(c->used, used, sizeof used);
    const char *stay = p->to_old ? "Your games and saves stay on your old card. Some saves get a copy there, where Leaf 1.0 looks for them."
                                 : "Your games and saves stay on your old card.";
    if (strcmp(c->holds, "unfinished") == 0) {
        snprintf(text, sizeof text, "This card isn't finished yet. Go on with it?\n\n%s\n\nKeep the charger connected and both cards in.",
                 copy ? "Your games and saves get copied to it." : stay);
        return message(text, "Back", "Go On");
    }
    int n = snprintf(text, sizeof text, "Erase the card in the second slot?\n\n%s, %s.", c->name, size);
    if (c->used) n += snprintf(text + n, sizeof text - (size_t)n, " All %s on it will be gone.", used);
    else if (strcmp(c->holds, "blank") != 0 && strcmp(c->holds, "empty") != 0)
        n += snprintf(text + n, sizeof text - (size_t)n, " Everything on it will be gone.");
    snprintf(text + n, sizeof text - (size_t)n, "\n\n%s",
             copy ? "Your old card stays as it is." : stay);
    cat_footer_item footer[] = {
        {.button = CAT_BTN_B, .label = "Back"},
        {.button = CAT_BTN_A, .label = "Hold to Erase", .is_confirm = true},
    };
    bool down = false;
    uint32_t since = 0;
    while (!stop_requested) {
        cat_input_event ev;
        while (cat_poll_input(&ev)) {
            if (ev.button == CAT_BTN_B && ev.pressed) return false;
            if (ev.button == CAT_BTN_A && !ev.repeated) {
                down = ev.pressed;
                since = SDL_GetTicks();
            }
        }
        uint32_t held = down ? SDL_GetTicks() - since : 0; /* since is never ahead of the clock */
        if (held >= HOLD_MS) return true;
        draw(text, NULL, (float)held / HOLD_MS, false, footer, 2);
        if (down) cat_request_frame();
        cat_present();
    }
    return false;
}

static const char *step_text(const char *step, bool copy) {
    if (strcmp(step, "prepare") == 0) return "Checking your files";
    if (strcmp(step, "continue") == 0) return "Checking what's already there";
    if (strcmp(step, "image") == 0) return "Writing the new system";
    if (strcmp(step, "check-image") == 0) return "Checking the new system";
    if (strcmp(step, "format") == 0) return "Formatting the new card";
    if (strcmp(step, "copy") == 0) return copy ? "Copying your games and saves" : "Copying Leaf";
    if (strcmp(step, "check") == 0) return "Checking every file on the new card";
    return "Finishing your new card";
}

typedef struct {
    bool done;
    char code[32];
    int skipped;
} outcome;

static outcome make(const card *c, bool copy) {
    const char *argv[] = {engine, "make", "--leaf", leaf_root, "--id", c->id, "--pair", pair, "--state", state,
                          "--tools", tools, copy ? "--copy" : NULL, NULL};
    outcome o = {.code = "internal"};
    char line[2048], *f[4], step[32] = "prepare", file[512] = "", detail[600], left[48];
    int permille = 0, seconds = -1;
    bool paused = false, asked = false;
    run r;
    if (!start(&r, argv)) return o;
    cat_footer_item footer[] = {{.button = CAT_BTN_B, .label = "Stop"}};
    for (;;) {
        cat_input_event ev;
        bool want_stop = stop_requested && !asked;
        while (cat_poll_input(&ev))
            if (ev.pressed && !ev.repeated && ev.button == CAT_BTN_B && !asked && strcmp(step, "finish") != 0)
                want_stop = message("Stop making the new card?\n\nIt won't start until it's finished. You can go on with it later.",
                                    "Keep Going", "Stop");
        if (want_stop) {
            kill(r.pid, SIGTERM);
            asked = true;
        }
        int n;
        while ((n = next_line(&r, line, sizeof line, f, 4)) > 0) {
            if (strcmp(f[0], "step") == 0) {
                snprintf(step, sizeof step, "%s", f[1]);
                file[0] = '\0';
            } else if (strcmp(f[0], "file") == 0) snprintf(file, sizeof file, "%s", strrchr(f[3], '/') ? strrchr(f[3], '/') + 1 : f[3]);
            else if (strcmp(f[0], "progress") == 0) permille = atoi(f[1]), seconds = atoi(f[2]);
            else if (strcmp(f[0], "pause") == 0) paused = true;
            else if (strcmp(f[0], "resume") == 0) paused = false;
            else if (strcmp(f[0], "error") == 0) {
                snprintf(o.code, sizeof o.code, "%s", f[1]);
                cat_log("newcard: %s: %s", f[1], f[2]);
            } else if (strcmp(f[0], "done") == 0) {
                /* The engine lives on and keeps stock away from the card */
                close(r.from);
                return (outcome){.done = true, .skipped = atoi(f[2])};
            }
        }
        if (n < 0) break;
        if (asked) snprintf(detail, sizeof detail, "Stopping");
        else if (paused) snprintf(detail, sizeof detail, "Waiting for the battery to charge. Connect the charger.");
        else if (seconds < 0) snprintf(detail, sizeof detail, "Keep both cards in.");
        else snprintf(detail, sizeof detail, "About %s left. Keep both cards in.\n%s", time_text(seconds, left, sizeof left), file);
        draw(step_text(step, copy), detail, (float)permille / 1000, true, strcmp(step, "finish") != 0 && !asked ? footer : NULL, 1);
        cat_request_frame_in(200);
        cat_present();
    }
    finish(&r);
    return o;
}

/* The files that are missing, from the internet. Nothing is lost by a stop, so it doesn't ask */
static outcome fetch(plan *p) {
    const char *argv[] = {engine, "fetch", "--leaf", leaf_root, "--pair", pair, "--state", state, "--tools", tools, NULL};
    outcome o = {.code = "internal"};
    char line[2048], *f[4], detail[200], left[48], got[32], all[32];
    int seconds = -1;
    bool paused = false, checking = false, asked = false;
    run r;
    if (!start(&r, argv)) return o;
    cat_footer_item footer[] = {{.button = CAT_BTN_B, .label = "Stop"}};
    for (;;) {
        cat_input_event ev;
        bool want_stop = stop_requested;
        while (cat_poll_input(&ev)) want_stop |= ev.pressed && !ev.repeated && ev.button == CAT_BTN_B;
        if (want_stop && !asked) {
            kill(r.pid, SIGTERM);
            asked = true;
        }
        int n;
        while ((n = next_line(&r, line, sizeof line, f, 4)) > 0) {
            if (strcmp(f[0], "got") == 0) p->got = strtoull(f[1], NULL, 10), p->get = strtoull(f[2], NULL, 10), seconds = atoi(f[3]);
            else if (strcmp(f[0], "step") == 0) checking = strcmp(f[1], "check-files") == 0;
            else if (strcmp(f[0], "pause") == 0) paused = true;
            else if (strcmp(f[0], "resume") == 0) paused = false;
            else if (strcmp(f[0], "done") == 0) o.done = true;
            else if (strcmp(f[0], "error") == 0) {
                snprintf(o.code, sizeof o.code, "%s", f[1]);
                cat_log("newcard: %s: %s", f[1], f[2]);
            }
        }
        if (n < 0) break;
        n = snprintf(detail, sizeof detail, "%s of %s", size_text(p->got, got, sizeof got), size_text(p->get, all, sizeof all));
        if (asked) snprintf(detail, sizeof detail, "Stopping");
        else if (paused) snprintf(detail + n, sizeof detail - (size_t)n, "\nWaiting for Wi-Fi");
        else if (seconds >= 0 && !checking) snprintf(detail + n, sizeof detail - (size_t)n, "\nAbout %s left", time_text(seconds, left, sizeof left));
        draw(checking ? "Checking the download" : "Downloading Leaf 1.0", detail, p->get ? (float)((double)p->got / (double)p->get) : 0, true,
             asked ? NULL : footer, 1);
        cat_request_frame_in(200);
        cat_present();
    }
    finish(&r);
    return o;
}

static const char *problem(const char *code) {
    static const struct { const char *code, *text; } list[] = {
        {"stopped", "Stopped.\n\nThe new card won't start until it's finished. You can go on with it later."},
        {"charger", "Connect your charger first.\n\nThe new card can take a while, and the battery shouldn't run out halfway."},
        {"files", "A file for the new card is damaged.\n\nCopy the xylem and Leaf files to your old card again."},
        {"small", "Your games and saves don't fit on the new card.\n\nKeep them on your old card, or put in a bigger one."},
        {"full", "The new card ran full.\n\nKeep your games on your old card, or put in a bigger one."},
        {"leaf", "Leaf didn't answer.\n\nRestart your device and try again."},
        {"card", "The new card isn't in the second slot anymore.\n\nPut it back and try again."},
        {"changed", "The card in the second slot isn't the one you chose.\n\nNothing was written to it."},
        {"busy", "Something still uses the card in the second slot.\n\nStop your services or restart your device, and try again."},
        {"newcard", "The new card doesn't give back what was written to it.\n\nTry another card. This one may be worn out."},
        {"network", "New Card can't reach GitHub.\n\nCheck your Wi-Fi and try again. What's downloaded already stays."},
        {"unsafe", "New Card can't make a safe connection to GitHub.\n\nCheck the date and time of your device, and whether your Wi-Fi asks you to sign in."},
        {"gone", "The files for the new card aren't on GitHub anymore.\n\nUpdate New Card in Pak Rat, then try again."},
        {"room", "Your old card is too full for the download.\n\nDelete something you don't need, and try again."},
        {"download", "The download is damaged.\n\nNew Card has to get it again."},
        {"oldcard", "Your old card can't be read or written right now.\n\nCheck that it isn't full, and try again."},
    };
    for (size_t i = 0; i < sizeof list / sizeof *list; i++)
        if (strcmp(code, list[i].code) == 0) return list[i].text;
    return "Something went wrong.\n\nTry again. If it keeps happening, share newcard.log and engine.log.";
}

/* Stock 1.3's kernel has no exFAT, 1.4's has */
static bool older_stock(void) {
    char text[2048] = "";
    int fd = open("/proc/filesystems", O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, text, sizeof text - 1) : 0;
    if (fd >= 0) close(fd);
    return n > 0 && !strstr(text, "\texfat\n");
}

/* The end: the cards change places. True: the unit is turning off */
typedef enum { KEPT, COPIED, MADE_EARLIER } made;

static bool swap_cards(made how, int skipped) {
    char text[800], reply[1024];
    int n = snprintf(text, sizeof text, "Your new card is ready.\n\nTurn off and take both cards out. Put the new card in the main slot%s.",
                     how == COPIED ? " and keep your old card as a backup" : how == KEPT ? " and your old card in the second" : "");
    if (skipped)
        n += snprintf(text + n, sizeof text - (size_t)n, "\n\n%d %s couldn't be copied and %s only on your old card.", skipped,
                      skipped == 1 ? "file" : "files", skipped == 1 ? "is" : "are");
    if (older_stock())
        snprintf(text + n, sizeof text - (size_t)n, "\n\nUpdate your device's own system first. Without that, it may not start from the new card.");
    while (message(text, how == MADE_EARLIER ? "Not Now" : "Exit", "Turn Off")) {
        if (nc_ask_leaf("{\"type\":\"platform-action\",\"action\":\"poweroff\",\"value\":0}", reply, sizeof reply)) return true;
        cat_log("newcard: turning off: %s", reply);
        message("Leaf couldn't turn off your device.\n\nHold the power button instead.", NULL, "OK");
    }
    return false;
}

/* ── Start ────────────────────────────────────────────────────────────── */

/* Pak Rat can't hold a first release back from an older Leaf, so ask here */
static bool leaf_is_too_old(void) {
    char path[PATH_MAX + 64], text[1024] = "";
    int major, minor;
    snprintf(path, sizeof path, "%s/.umrk/mlp1/release.json", leaf_root);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = '\0';
    char *v = strstr(text, "\"version\"");
    if (v) v = strchr(v + 9, '"');
    if (v && (v[1] == 'v' || v[1] == 'V')) v++;
    return v && sscanf(v + 1, "%d.%d", &major, &minor) == 2 && major == 0 && minor < 14;
}

static bool look_again(plan *p) {
    cat_process_opts reading = {.message = "Reading your card"};
    p->ok = false;
    (void)cat_process_message(&reading, read_plan, p);
    if (!p->ok) message(problem("internal"), "Exit", NULL);
    return p->ok && !stop_requested;
}

/* The files the card is made from: downloaded, or copied by the user, who gets their names. False: the user leaves */
static bool get_files(plan *p) {
    while (!p->have_image || !p->have_leaf) {
        bool one = p->have_image || p->have_leaf;
        char line[1024], names[600] = "", text[1200], size[32];
        FILE *f = fopen(pair, "r");
        while (f && fgets(line, sizeof line, f)) {
            char kind[16], name[256];
            if (sscanf(line, "%15[^\t]\t%255[^\t]", kind, name) != 2) continue;
            if ((strcmp(kind, "image") == 0 && !p->have_image) || (strcmp(kind, "leaf") == 0 && !p->have_leaf))
                snprintf(names + strlen(names), sizeof names - strlen(names), "\n%s", name);
        }
        if (f) fclose(f);
        if (!p->get) {
            snprintf(text, sizeof text, "New Card needs %s on the card you started from:\n%s\n\nCopy %s to the top of that card, beside your Roms folder.",
                     one ? "one more file" : "two files", names, one ? "it" : "them");
            message(text, "Exit", NULL);
            return false;
        }
        snprintf(text, sizeof text,
                 "%s Leaf 1.0 from the internet?\n\nThat's %s%s. Connect to Wi-Fi first.\n\n"
                 "No Wi-Fi? Copy %s to the top of your card, beside your Roms folder:\n%s",
                 p->got ? "Go on downloading" : "Download", size_text(p->get - p->got, size, sizeof size), p->got ? " more" : "",
                 one ? "this file" : "these files", names);
        if (!message(text, "Exit", p->got ? "Go On" : "Download")) return false;
        outcome o = fetch(p);
        if (o.done) p->have_image = p->have_leaf = true;
        else if (stop_requested) return false;
        else {
            if (strcmp(o.code, "stopped") != 0) message(problem(o.code), NULL, "OK");
            if (!look_again(p)) return false;
        }
    }
    return true;
}

/* Leaf 1.0 has other emulators for these. False: the user leaves, to save first */
static bool saved_in_games(int lost) {
    static const char *const NAMES[] = {"", "DS", "Dreamcast", "DS and Dreamcast", "Saturn", "DS and Saturn", "Dreamcast and Saturn",
                                        "DS, Dreamcast and Saturn"};
    char text[400];
    if (!(lost &= 7)) return true;
    snprintf(text, sizeof text,
             "Your save states of %s games don't work in Leaf 1.0.\n\nSaves you make inside a game do. If you haven't saved that way yet, do it before you go on.",
             NAMES[lost]);
    return message(text, "Exit", "Next");
}

static void app(void) {
    if (access("/etc/xylem", F_OK) == 0) {
        message("Your device already runs xylem.\n\nNew Card is for devices that still run their own system.", "Exit", NULL);
        return;
    }
    if (leaf_is_too_old()) {
        message("New Card needs Leaf 0.14 or newer.\n\nUpdate Leaf, then open New Card again.", "Exit", NULL);
        return;
    }
    card c = read_card();
    if (c.there && strcmp(c.holds, "finished") == 0 && (swap_cards(MADE_EARLIER, 0) || stop_requested)) return;
    plan p = {0};
    if (!look_again(&p)) return;
    if (!message("Make a card with Leaf 1.0 in the second slot, with your games and saves on it.\n\n"
                 "Ports don't move, and neither do their saves. Install PortMaster and your ports again on the new card.\n\n"
                 "Settings, accounts and Wi-Fi don't move either. Set those up again too.", "Exit", "Next") ||
        !saved_in_games(p.lost_states))
        return;
    bool copy = true, chosen = false;
    while (!stop_requested) {
        if (!get_files(&p) || (!c.there && !wait_for_card(&c))) return;
        answer a = choose(&c, &p, &copy, &chosen);
        if (a == LEAVE) return;
        if (a == AGAIN || !confirm_erase(&c, &p, copy)) continue;
        outcome o = make(&c, copy);
        if (o.done) {
            swap_cards(copy ? COPIED : KEPT, o.skipped);
            return;
        }
        message(problem(o.code), NULL, "OK");
        if (strcmp(o.code, "download") == 0 && !look_again(&p)) return;
        c = read_card();
    }
}

static const char *env(const char *name, const char *other) {
    const char *v = getenv(name);
    return v && v[0] ? v : other;
}

int main(void) {
    const char *pak = env("NEWCARD_PAK_DIR", ".");
    snprintf(leaf_root, sizeof leaf_root, "%s", env("SDCARD_PATH", "/mnt/sdcard"));
    snprintf(engine, sizeof engine, "%s/bin/newcard-engine", pak);
    snprintf(tools, sizeof tools, "%s/bin", pak);
    snprintf(pair, sizeof pair, "%s/res/pair", pak);
    snprintf(state, sizeof state, "%s", env("NEWCARD_STATE", "/tmp"));

    if (pipe2(wake, O_CLOEXEC | O_NONBLOCK)) return 1;
    cat_config cfg = {.window_title = "New Card", .log_path = cat_resolve_log_path("newcard")};
    if (cat_init(&cfg) != CAT_OK) {
        fprintf(stderr, "newcard: %s\n", cat_get_error());
        return 1;
    }
    struct sigaction stop = {.sa_handler = on_stop};
    sigaction(SIGTERM, &stop, &sdl_term);
    sigaction(SIGHUP, &stop, &sdl_hup);
    signal(SIGPIPE, SIG_IGN);
    cat_set_idle_wake_fd(wake[0]);
    cat_activate_window();
    have_status_bar = cat_status_bar_from_env(&status_bar);
    app();
    cat_quit();
    return 0;
}
