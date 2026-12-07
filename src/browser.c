/**
 * @file    browser.c
 *
 * Norton Commander style library browser.
 *
 * Two directory panels side by side, the active one marked by its highlighted
 * path; Tab switches.  Files are coloured and marked by kind (≡ book, ▶ lecture,
 * ▒ art/picture, ♪ audio, / directory), so a folder of downloaded Gutenberg
 * texts, lectures and art reads at a glance.
 *
 * F9 turns the inactive panel into a *quick view* of the selection: book title,
 * author and chapter list; a lecture's slides with ♪ on narrated ones and the
 * total audio size; art and pictures drawn in place; the start of any other
 * text.  Quick-view results are cached per path, so moving up and down is
 * instant once seen.
 *
 * Long jobs (F5 build audio, F6 LLM narration) leave curses and run on the plain
 * terminal, where progress output scrolls naturally, then return.
 *
 * Enter dispatches on the kind: books open in the reader, lectures in the
 * presenter, art/pictures in the viewer, audio plays (Enter again stops it).  A
 * .txt file that turns out to be an old cursespp metafile is presented.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "book.h"
#include "config.h"
#include "grid.h"
#include "slides.h"
#include "tts.h"
#include "ui.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum
{
    K_OTHER,
    K_DIR,
    K_BOOK,
    K_DECK,
    K_ART,
    K_IMAGE,
    K_AUDIO
};

typedef struct
{
    char *name;
    int kind;
    long long size;
    time_t mtime;
} Ent;

typedef struct
{
    char *cwd;
    Ent *e;
    int n, sel, top;
    char filter[64];
} Panel;

static Panel P[2];
static int active = 0, quick = 0, show_hidden = 0;
static pid_t music = -1;
static char *qv_path = NULL, *qv_text = NULL; /* quick-view cache */
static Grid *qv_grid = NULL;
static int qv_w, qv_h;

/**
 * Name:        is_audio
 *
 * @brief       Whether a file name is an audio file.
 *
 * Inputs:
 * @param[in]     n          file name.
 *
 * Outputs:
 * @return       1 or 0.
 */
static int is_audio(const char *n)
{
    return ends_with_ci(n, ".mp3") || ends_with_ci(n, ".ogg") || ends_with_ci(n, ".opus") ||
           ends_with_ci(n, ".wav") || ends_with_ci(n, ".flac") || ends_with_ci(n, ".m4a");
}

/**
 * Name:        kind_of
 *
 * @brief       Classify a directory entry.
 *
 * Inputs:
 * @param[in]     path       full path (unused, reserved for content sniffing).
 * @param[in]     name       file name.
 * @param[in]     dir        non-zero for directories.
 *
 * Outputs:
 * @return       K_* kind.
 */
static int kind_of(const char *path, const char *name, int dir)
{
    if (dir)
        return K_DIR;
    if (deck_is_deck(name))
        return K_DECK;
    if (grid_is_image(name))
        return K_IMAGE;
    if (grid_is_art(name))
        return K_ART;
    if (is_audio(name))
        return K_AUDIO;
    if (book_is_book(name))
        return K_BOOK;
    (void)path;
    return K_OTHER;
}

/**
 * Name:        ent_cmp
 *
 * @brief       Sort order of entries: "..", then directories, then files, case-insensitively.
 *
 * Inputs:
 * @param[in]     a          first entry.
 * @param[in]     b          second entry.
 *
 * Outputs:
 * @return       Negative, zero or positive, as for qsort.
 */
static int ent_cmp(const void *a, const void *b)
{
    const Ent *x = a, *y = b;
    if (!strcmp(x->name, ".."))
        return -1;
    if (!strcmp(y->name, ".."))
        return 1;
    if ((x->kind == K_DIR) != (y->kind == K_DIR))
        return x->kind == K_DIR ? -1 : 1;
    return strcasecmp(x->name, y->name);
}

/**
 * Name:        panel_free
 *
 * @brief       Free a panel's entry list.
 *
 * Inputs:
 * @param[in,out] p          panel.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void panel_free(Panel *p)
{
    for (int i = 0; i < p->n; i++)
        free(p->e[i].name);
    free(p->e);
    p->e = NULL;
    p->n = 0;
}

/**
 * Name:        panel_load
 *
 * @brief       Read a panel's directory, applying the hidden-file setting and filter.
 *
 * Description: The selection is kept on the same name if it still exists, or moved to `select`
 *              (used to land on the directory just left when going up).
 *
 * Inputs:
 * @param[in,out] p          panel.
 * @param[in]     select     name to select, or NULL to keep the current one.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void panel_load(Panel *p, const char *select)
{
    char *keep =
        select ? xstrdup(select) : (p->n && p->sel < p->n ? xstrdup(p->e[p->sel].name) : NULL);
    panel_free(p);
    DIR *d = opendir(p->cwd);
    int cap = 64;
    p->e = xmalloc(sizeof(Ent) * (size_t)cap);
    if (strcmp(p->cwd, "/") != 0)
    {
        p->e[p->n++] = (Ent){xstrdup(".."), K_DIR, 0, 0};
    }
    if (d)
    {
        struct dirent *de;
        while ((de = readdir(d)) != NULL)
        {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            if (de->d_name[0] == '.' && !show_hidden)
                continue;
            if (p->filter[0] && !strcasestr_ascii(de->d_name, p->filter))
            {
                /* keep directories visible while filtering */
                char *full = path_join(p->cwd, de->d_name);
                int dir = is_dir(full);
                free(full);
                if (!dir)
                    continue;
            }
            char *full = path_join(p->cwd, de->d_name);
            struct stat st;
            int ok = stat(full, &st) == 0;
            if (p->n == cap)
            {
                cap *= 2;
                p->e = xrealloc(p->e, sizeof(Ent) * (size_t)cap);
            }
            int dir = ok && S_ISDIR(st.st_mode);
            p->e[p->n++] = (Ent){xstrdup(de->d_name), kind_of(full, de->d_name, dir),
                                 ok ? (long long)st.st_size : 0, ok ? st.st_mtime : 0};
            free(full);
        }
        closedir(d);
    }
    qsort(p->e, (size_t)p->n, sizeof(Ent), ent_cmp);
    p->sel = 0;
    if (keep)
        for (int i = 0; i < p->n; i++)
            if (!strcmp(p->e[i].name, keep))
            {
                p->sel = i;
                break;
            }
    free(keep);
}

/**
 * Name:        sel_path
 *
 * @brief       Full path of a panel's selected entry.
 *
 * Inputs:
 * @param[in]     p          panel.
 *
 * Outputs:
 * @return       New heap path, or NULL for an empty panel.
 */
static char *sel_path(Panel *p)
{
    if (!p->n)
        return NULL;
    return path_join(p->cwd, p->e[p->sel].name);
}

/**
 * Name:        fmt_size
 *
 * @brief       Compact file size for the panel column (1234, 56K, 7M).
 *
 * Inputs:
 * @param[in]     s          size in bytes.
 * @param[in]     n          size of buf.
 *
 * Outputs:
 * @param[out]    buf        receives the text.
 * @return       Nothing.
 */
static void fmt_size(long long s, char *buf, size_t n)
{
    if (s < 10000)
        snprintf(buf, n, "%lld", s);
    else if (s < 10000LL * 1024)
        snprintf(buf, n, "%lldK", s / 1024);
    else if (s < 10000LL * 1024 * 1024)
        snprintf(buf, n, "%lldM", s / (1024 * 1024));
    else
        snprintf(buf, n, "%lldG", s / (1024LL * 1024 * 1024));
}

/**
 * Name:        kind_role
 *
 * @brief       Colour role for an entry kind.
 *
 * Inputs:
 * @param[in]     k          K_* kind.
 *
 * Outputs:
 * @return       TH_* role.
 */
static int kind_role(int k)
{
    switch (k)
    {
    case K_DIR:
        return TH_DIR;
    case K_BOOK:
        return TH_BOOK;
    case K_DECK:
        return TH_DECK;
    case K_ART:
    case K_IMAGE:
        return TH_ART;
    case K_AUDIO:
        return TH_AUDIO;
    }
    return TH_PANEL;
}

/**
 * Name:        draw_panel
 *
 * @brief       Draw one directory panel.
 *
 * Inputs:
 * @param[in,out] p          panel (its scroll offset is adjusted to keep the selection
 *                           visible).
 * @param[in]     x          left column.
 * @param[in]     w          width.
 * @param[in]     is_active  non-zero for the panel with the cursor.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void draw_panel(Panel *p, int x, int w, int is_active)
{
    int y = 1, h = LINES - 3;
    ui_attr(TH_PANEL);
    ui_fill(y, x, h, w);
    ui_box(y, x, h, w, 1);
    /* path in the top border */
    char *title = xasprintf(" %s ", p->cwd);
    int tw = utf8_width(title);
    const char *t = title;
    while (tw > w - 4 && *t)
    {
        uint32_t cp;
        t += utf8_decode(t, &cp);
        tw = utf8_width(t);
    }
    ui_attr(is_active ? TH_SEL : TH_PANEL);
    ui_put(y, x + (w - tw) / 2, t, w - 4);
    free(title);
    ui_attr(TH_PANEL);
    if (p->filter[0])
    {
        char *f = xasprintf(" filter: %s ", p->filter);
        ui_put(y + h - 1, x + 2, f, w - 4);
        free(f);
    }

    int list_h = h - 4; /* rows for entries; then separator + info line */
    if (p->sel < p->top)
        p->top = p->sel;
    if (p->sel >= p->top + list_h)
        p->top = p->sel - list_h + 1;
    if (p->top < 0)
        p->top = 0;
    int namew = w - 2 - 8;
    for (int i = 0; i < list_h && p->top + i < p->n; i++)
    {
        Ent *e = &p->e[p->top + i];
        int row = y + 1 + i;
        int selected = (p->top + i == p->sel) && is_active;
        ui_attr(selected ? TH_SEL : kind_role(e->kind));
        ui_fill(row, x + 1, 1, w - 2);
        const char *mark = e->kind == K_DIR                           ? "/"
                           : e->kind == K_DECK                        ? "▶"
                           : e->kind == K_BOOK                        ? "≡"
                           : e->kind == K_AUDIO                       ? "♪"
                           : (e->kind == K_ART || e->kind == K_IMAGE) ? "▒"
                                                                      : " ";
        ui_put(row, x + 1, mark, 1);
        ui_put(row, x + 2, e->name, namew - 1);
        char sz[32];
        if (e->kind == K_DIR)
            snprintf(sz, sizeof sz, !strcmp(e->name, "..") ? "UP--DIR" : "SUB-DIR");
        else
            fmt_size(e->size, sz, sizeof sz);
        ui_attr(selected ? TH_SEL : TH_PANEL);
        ui_put(row, x + w - 1 - (int)strlen(sz) - 1, sz, 8);
    }
    /* separator + mini status */
    ui_attr(TH_PANEL);
    ui_hsep(y + h - 3, x, w, 1);
    if (p->n)
    {
        Ent *e = &p->e[p->sel];
        char info[64] = "";
        if (e->mtime)
        {
            struct tm *tm = localtime(&e->mtime);
            strftime(info, sizeof info, "%Y-%m-%d %H:%M", tm);
        }
        ui_put(y + h - 2, x + 1, e->name, w - 2 - (int)strlen(info) - 1);
        ui_put(y + h - 2, x + w - 1 - (int)strlen(info), info, (int)strlen(info));
    }
}

/**
 * Name:        quick_view
 *
 * @brief       Draw the quick-view panel for the other panel's selection.
 *
 * Inputs:
 * @param[in]     src        panel whose selection is shown.
 * @param[in]     x          left column.
 * @param[in]     w          width.
 *
 * Outputs:
 * @return       Nothing.
 */
static void quick_view(Panel *src, int x, int w)
{
    int y = 1, h = LINES - 3;
    ui_attr(TH_PANEL);
    ui_fill(y, x, h, w);
    ui_box(y, x, h, w, 1);
    ui_attr(TH_SEL);
    ui_put(y, x + (w - 12) / 2, " Quick view ", 12);
    char *path = sel_path(src);
    if (!path)
        return;
    Ent *e = &src->e[src->sel];
    int iw = w - 4, ih = h - 2;
    int changed = !qv_path || strcmp(qv_path, path) != 0;
    if (changed || ((e->kind == K_IMAGE) && (qv_w != iw || qv_h != ih)))
    {
        free(qv_path);
        free(qv_text);
        grid_free(qv_grid);
        qv_text = NULL;
        qv_grid = NULL;
        qv_path = xstrdup(path);
        qv_w = iw;
        qv_h = ih;
        char err[200] = "";
        switch (e->kind)
        {
        case K_BOOK:
            qv_text = book_summary(path);
            break;
        case K_DECK:
        {
            Deck *d = deck_load(path, err, sizeof err);
            if (!d)
            {
                qv_text = xasprintf("Cannot open: %s", err);
                break;
            }
            Str s;
            str_init(&s);
            str_addf(&s, "Lecture: %s\n", d->title);
            if (*d->author)
                str_addf(&s, "Author:  %s\n", d->author);
            long long audio = 0;
            int have = 0;
            for (int i = 0; i < d->n; i++)
            {
                char *a = deck_audio_file(d, i);
                if (a)
                {
                    have++;
                    audio += file_size(a);
                    free(a);
                }
            }
            char sz[32];
            fmt_size(audio, sz, sizeof sz);
            str_addf(&s, "Slides:  %d   narrated: %d (%s audio)\n\n", d->n, have, sz);
            for (int i = 0; i < d->n; i++)
            {
                char *a = deck_audio_file(d, i);
                str_addf(&s, "%3d %s %s\n", i + 1, a ? "♪" : " ",
                         *d->s[i].title
                             ? d->s[i].title
                             : (d->s[i].art_path ? path_basename(d->s[i].art_path) : ""));
                free(a);
            }
            deck_free(d);
            qv_text = str_take(&s);
            break;
        }
        case K_ART:
            qv_grid = grid_load_art(path);
            break;
        case K_IMAGE:
            qv_grid = grid_load_image(path, iw, ih, cfg("image_mode"), err, sizeof err);
            if (!qv_grid)
                qv_text = xstrdup(err);
            break;
        case K_DIR:
        {
            DIR *d = opendir(path);
            int files = 0, books = 0, decks = 0;
            if (d)
            {
                struct dirent *de;
                while ((de = readdir(d)) != NULL)
                {
                    if (de->d_name[0] == '.')
                        continue;
                    files++;
                    if (deck_is_deck(de->d_name))
                        decks++;
                    else if (book_is_book(de->d_name))
                        books++;
                }
                closedir(d);
            }
            qv_text = xasprintf("Directory: %s\n\n%d entries\n%d books\n%d lectures", e->name,
                                files, books, decks);
            break;
        }
        case K_AUDIO:
        {
            char sz[32];
            fmt_size(e->size, sz, sizeof sz);
            qv_text = xasprintf("Audio: %s\nSize:  %s\n\nEnter plays / stops it.", e->name, sz);
            break;
        }
        default:
        {
            /* text preview of the first few KB */
            FILE *fp = fopen(path, "rb");
            char buf[4096];
            size_t n = fp ? fread(buf, 1, sizeof buf - 1, fp) : 0;
            if (fp)
                fclose(fp);
            buf[n] = 0;
            int bin = memchr(buf, 0, n) != NULL;
            qv_text = bin ? xstrdup("(binary file)")
                          : (utf8_valid(buf, n) ? xstrdup(buf) : latin1_to_utf8(buf, n));
        }
        }
    }
    free(path);
    if (qv_grid)
    {
        int gw = qv_grid->w < iw ? qv_grid->w : iw, gh = qv_grid->h < ih ? qv_grid->h : ih;
        ui_grid(qv_grid, y + 1 + (ih - gh) / 2, x + 2 + (iw - gw) / 2, gh, gw, 0, 0);
    }
    else if (qv_text)
    {
        ui_attr(TH_PANEL);
        const char *p = qv_text;
        for (int r = 0; r < ih && *p; r++)
        {
            const char *nl = strchr(p, '\n');
            size_t n = nl ? (size_t)(nl - p) : strlen(p);
            char *line = xstrndup(p, n);
            ui_put(y + 1 + r, x + 2, line, iw);
            free(line);
            p = nl ? nl + 1 : p + n;
        }
    }
}

/**
 * Name:        draw_all
 *
 * @brief       Draw the whole browser screen.
 *
 * Inputs:
 * @param[in]     status     message for the status line, or NULL/"" for the default line.
 *
 * Outputs:
 * @return       Nothing.
 */
static void draw_all(const char *status)
{
    erase();
    ui_attr(TH_BAR);
    ui_fill(0, 0, 1, COLS);
    ui_put(0, 1, "cursespp  ·  Books  ·  Lectures  ·  ASCII/ANSI art", COLS - 20);
    time_t t = time(NULL);
    char clock[16];
    strftime(clock, sizeof clock, "%H:%M", localtime(&t));
    ui_put(0, COLS - 6, clock, 5);
    int w0 = COLS / 2, w1 = COLS - w0;
    for (int i = 0; i < 2; i++)
    {
        int x = i ? w0 : 0, w = i ? w1 : w0;
        if (quick && i != active)
            quick_view(&P[active], x, w);
        else
            draw_panel(&P[i], x, w, i == active);
    }
    /* command / status line */
    ui_attr(TH_PANEL);
    if (!strcmp(ui_theme(), "nc"))
        attrset(A_NORMAL);
    move(LINES - 2, 0);
    clrtoeol();
    if (status && *status)
    {
        ui_attr(TH_ERROR);
        ui_put(LINES - 2, 0, status, COLS);
    }
    else
    {
        char *eng = tts_describe();
        char *s = xasprintf("%s>  voice: %s%s", P[active].cwd, eng,
                            music > 0 ? "   ♪ playing (Enter on it to stop)" : "");
        ui_put(LINES - 2, 0, s, COLS);
        free(s);
        free(eng);
    }
    static const char *const keys[10] = {"Help",    "Setup",  "Open",   "Info",  "Build",
                                         "Narrate", "Filter", "Hidden", "QView", "Quit"};
    ui_fkeys(keys);
    refresh();
}

static const char *help_text =
    "CURSESPP LIBRARY  (Norton Commander style)\n\n"
    "  Tab              switch panel\n"
    "  Enter / F3       open: book → reader, .slides → presenter,\n"
    "                   .ans/.asc/images → viewer, audio → play/stop\n"
    "  Backspace        parent directory\n"
    "  F4               information about the file\n"
    "  F5               build narration audio for a .slides lecture (TTS)\n"
    "  F6               write narration scripts with your LLM\n"
    "  F7               filter names;  F8 show hidden files\n"
    "  F9  Ctrl-Q       quick view in the other panel\n"
    "  F2               setup: voice, player, config file\n"
    "  a                present a lecture in autoplay mode\n"
    "  r                read a book aloud starting where you left off\n"
    "  Home/End PgUp/PgDn, letters jump to names\n"
    "  F10 q            quit\n\n"
    "Colours: yellow = books (.txt .epub .html .md), green = lectures (.slides),\n"
    "magenta = art and images, cyan = audio.";

/**
 * Name:        run_job
 *
 * @brief       Run a command-line job outside curses and wait for Enter.
 *
 * Inputs:
 * @param[in]     fn         job function taking a lecture path and a force flag.
 * @param[in]     path       lecture file.
 *
 * Outputs:
 * @return       Nothing.
 */
static void run_job(int (*fn)(const char *, int), const char *path)
{
    ui_suspend();
    printf("\033[2J\033[H");
    fflush(stdout);
    fn(path, 0);
    printf("\nPress Enter to return to cursespp...");
    fflush(stdout);
    int ch;
    while ((ch = getchar()) != '\n' && ch != EOF)
    {
    }
    ui_resume();
}

/**
 * Name:        build_job
 *
 * @brief       Adapter so cmd_build can be used with run_job.
 *
 * Inputs:
 * @param[in]     p          lecture file.
 * @param[in]     force      rebuild everything when non-zero.
 *
 * Outputs:
 * @return       cmd_build's result.
 */
static int build_job(const char *p, int force)
{
    return cmd_build(p, force, 0);
}

/**
 * Name:        open_entry
 *
 * @brief       Open the selected entry according to its kind.
 *
 * Inputs:
 * @param[in,out] p          panel.
 * @param[in]     alt        non-zero for the alternative action (present in autoplay mode).
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void open_entry(Panel *p, int alt)
{
    if (!p->n)
        return;
    Ent *e = &p->e[p->sel];
    char *path = sel_path(p);
    if (e->kind == K_DIR)
    {
        char *real = realpath(path, NULL);
        char *prev = xstrdup(path_basename(p->cwd));
        int up = !strcmp(e->name, "..");
        free(p->cwd);
        p->cwd = real ? real : xstrdup(path);
        p->filter[0] = 0;
        panel_load(p, up ? prev : NULL);
        free(prev);
    }
    else if (e->kind == K_DECK)
    {
        present_run(path, alt, 0);
    }
    else if (e->kind == K_ART || e->kind == K_IMAGE)
    {
        viewer_run(path);
    }
    else if (e->kind == K_AUDIO)
    {
        if (music > 0 && proc_alive(music))
        {
            proc_kill(music);
            music = -1;
        }
        else
            music = audio_play(path);
    }
    else
    {
        /* books and any other text: try to detect a legacy art metafile first */
        char err[64];
        Deck *d = (e->kind == K_OTHER || ends_with_ci(e->name, ".txt"))
                      ? deck_load(path, err, sizeof err)
                      : NULL;
        if (d && d->legacy)
        {
            deck_free(d);
            present_run(path, 0, 0);
        }
        else
        {
            if (d)
                deck_free(d);
            reader_run(path);
        }
    }
    free(path);
    clear();
}

/**
 * Name:        browser_run
 *
 * @brief       Run the browser until the user quits.
 *
 * Inputs:
 * @param[in]     dir        starting directory for both panels.
 *
 * Outputs:
 * @return       0.
 */
int browser_run(const char *dir)
{
    show_hidden = cfg_bool("show_hidden");
    char *real = realpath(dir, NULL);
    P[0].cwd = real ? real : xstrdup(dir);
    P[1].cwd = xstrdup(P[0].cwd);
    panel_load(&P[0], NULL);
    panel_load(&P[1], NULL);
    char status[256] = "";
    for (;;)
    {
        if (music > 0 && !proc_alive(music))
            music = -1;
        draw_all(status);
        status[0] = 0;
        timeout(music > 0 ? 1000 : 30000);
        /*
         * The browser is idle most of the time: wake every 30 s for the clock,
         * or every second while music plays to notice when it ends.
         */
        int c = getch();
        if (c == ERR)
            continue;
        Panel *p = &P[active];
        int list_h = LINES - 3 - 4;
        switch (c)
        {
        case '\t':
            active = !active;
            break;
        case KEY_UP:
            if (p->sel > 0)
                p->sel--;
            break;
        case KEY_DOWN:
            if (p->sel < p->n - 1)
                p->sel++;
            break;
        case KEY_PPAGE:
            p->sel -= list_h;
            if (p->sel < 0)
                p->sel = 0;
            break;
        case KEY_NPAGE:
            p->sel += list_h;
            if (p->sel >= p->n)
                p->sel = p->n - 1;
            break;
        case KEY_HOME:
            p->sel = 0;
            break;
        case KEY_END:
            p->sel = p->n - 1;
            break;
        case KEY_LEFT:
            if (quick)
                break; /* fallthrough */
        case KEY_BACKSPACE:
        case 127:
        case 8:
            if (p->n && !strcmp(p->e[0].name, ".."))
            {
                p->sel = 0;
                open_entry(p, 0);
            }
            break;
        case '\n':
        case '\r':
        case KEY_ENTER:
        case KEY_F(3):
        case KEY_RIGHT:
            if (c == KEY_RIGHT && p->n && p->e[p->sel].kind != K_DIR)
                break;
            open_entry(p, 0);
            panel_load(&P[!active], NULL);
            break;
        case 'a':
            if (p->n && p->e[p->sel].kind == K_DECK)
            {
                open_entry(p, 1);
            }
            break;
        case 'r':
            if (p->n && p->e[p->sel].kind == K_BOOK)
            {
                ungetch(KEY_F(5)); /* reader starts speaking right away */
                char *path = sel_path(p);
                reader_run(path);
                free(path);
                clear();
            }
            break;
        case KEY_F(4):
        {
            char *path = sel_path(p);
            if (!path)
                break;
            int k = p->e[p->sel].kind;
            if (k == K_BOOK)
            {
                ui_popup("Reading", p->e[p->sel].name);
                char *s = book_summary(path);
                ui_text_viewer(p->e[p->sel].name, s);
                free(s);
            }
            else
            {
                char sz[32];
                fmt_size(p->e[p->sel].size, sz, sizeof sz);
                char *m = xasprintf("%s\n%s bytes", path, sz);
                ui_message("Info", m);
                free(m);
            }
            free(path);
            break;
        }
        case KEY_F(5):
        case KEY_F(6):
        {
            if (!p->n || p->e[p->sel].kind != K_DECK)
            {
                snprintf(status, sizeof status, "Select a .slides lecture first.");
                break;
            }
            char *path = sel_path(p);
            run_job(c == KEY_F(5) ? build_job : cmd_narrate, path);
            free(path);
            panel_load(&P[0], NULL);
            panel_load(&P[1], NULL);
            free(qv_path);
            qv_path = NULL;
            break;
        }
        case KEY_F(7):
        {
            if (ui_input("Filter", "Show names containing (empty = all):", p->filter,
                         sizeof p->filter))
                panel_load(p, NULL);
            break;
        }
        case KEY_F(8):
            show_hidden = !show_hidden;
            panel_load(&P[0], NULL);
            panel_load(&P[1], NULL);
            break;
        case KEY_F(9):
        case 17:
            quick = !quick;
            break;
        case KEY_F(2):
        {
            char *eng = tts_describe(), *pl = player_describe();
            int exists = file_exists(cfg_user_path());
            char *m = xasprintf(
                "Voice engine : %s\nAudio player : %s\nAudio format : %s\nLLM          : %s  (%s)\n"
                "Theme        : %s\n\nConfig file  : %s%s\n\n%s",
                eng, pl, audio_ext(), cfg("llm_model"), cfg("llm_base"), ui_theme(),
                cfg_user_path(), exists ? "" : " (not created yet)",
                exists ? "Edit it with any text editor; T cycles theme."
                       : "Press W to write a documented default config, T to cycle theme.");
            ui_popup("Setup", m);
            timeout(-1);
            int k = getch();
            if ((k == 'w' || k == 'W') && !exists)
            {
                FILE *fp = fopen(cfg_user_path(), "w");
                if (fp)
                {
                    cfg_write_default(fp);
                    fclose(fp);
                    snprintf(status, sizeof status, "Wrote %s", cfg_user_path());
                }
            }
            else if (k == 't' || k == 'T')
            {
                const char *t = ui_theme();
                ui_set_theme(!strcmp(t, "nc") ? "dark" : !strcmp(t, "dark") ? "paper" : "nc");
            }
            free(m);
            free(eng);
            free(pl);
            break;
        }
        case KEY_F(1):
        case '?':
            ui_text_viewer("Help", help_text);
            break;
        case KEY_RESIZE:
            break;
        case KEY_F(10):
        case 'q':
        case 27:
            if (music > 0)
                proc_kill(music);
            panel_free(&P[0]);
            panel_free(&P[1]);
            free(P[0].cwd);
            free(P[1].cwd);
            return 0;
        default:
            /* type-ahead: jump to the next name starting with this letter */
            if (c > 32 && c < 127)
            {
                for (int k = 1; k <= p->n; k++)
                {
                    int i = (p->sel + k) % p->n;
                    if (starts_with_ci(p->e[i].name, (char[]){(char)c, 0}))
                    {
                        p->sel = i;
                        break;
                    }
                }
            }
        }
    }
}
