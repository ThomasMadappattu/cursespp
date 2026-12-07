/**
 * @file    reader.c
 *
 * The book reader.
 *
 * Model: the open Book, the current chapter laid out into display lines for the
 * current text width, and `top`, the first visible display line.  Re-layout
 * happens lazily whenever the width changes (resize, +/-); because display lines
 * know their source paragraph, the reading position is kept across re-layout.
 *
 * Bookmarks are one line per book in ~/.config/cursespp/bookmarks
 * ("chapter TAB paragraph TAB path"), most recent first, capped at 500.
 *
 * Read-aloud is continuous: F5 speaks the visible page in a background speaker
 * process; the main loop polls every 250 ms and, when the speaker finishes,
 * turns the page (crossing chapters) and speaks the next one - an audiobook
 * built on the fly from any Gutenberg text, with the text in view.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "book.h"
#include "config.h"
#include "doc.h"
#include "tts.h"
#include "ui.h"

#include <stdlib.h>
#include <string.h>

typedef struct
{
    Book *b;
    int ch; /* chapter */
    DLines dl;
    int laid_w; /* width used for dl */
    int top;
    int width; /* configured text width, 0 = full */
    int hl;    /* highlighted line (search hit) */
    char find[256];
    pid_t speaker;
    int reading;
    char status[320];
} Reader;

/* ------------------------------------------------------------------ bookmarks */

/**
 * Name:        bm_path
 *
 * @brief       Path of the bookmarks file.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       New heap path.
 */
static char *bm_path(void)
{
    return xasprintf("%s/bookmarks", config_dir());
}

/**
 * Name:        bm_load
 *
 * @brief       Restore the saved position of the current book.
 *
 * Description: The paragraph index is stored as a negative `top` until the first layout
 *              resolves it to a display line.
 *
 * Inputs:
 * @param[in,out] r          reader state.
 *
 * Outputs:
 *                r          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void bm_load(Reader *r)
{
    char *p = bm_path();
    char *data = read_file(p, NULL);
    free(p);
    if (!data)
        return;
    char *save = NULL;
    for (char *l = strtok_r(data, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
    {
        int ch, src;
        char path[4096];
        if (sscanf(l, "%d\t%d\t%4095[^\n]", &ch, &src, path) == 3 && !strcmp(path, r->b->path))
        {
            if (ch >= 0 && ch < r->b->n)
                r->ch = ch;
            r->top = -src - 1; /* resolved after layout */
        }
    }
    free(data);
}

/**
 * Name:        bm_save
 *
 * @brief       Save the current position, keeping other books' bookmarks.
 *
 * Inputs:
 * @param[in]     r          reader state.
 *
 * Outputs:
 * @return       Nothing.
 */
static void bm_save(Reader *r)
{
    char *p = bm_path();
    char *data = read_file(p, NULL);
    Str out;
    str_init(&out);
    int src = (r->top < r->dl.n && r->dl.n) ? r->dl.v[r->top].src : 0;
    str_addf(&out, "%d\t%d\t%s\n", r->ch, src, r->b->path);
    if (data)
    {
        char *save = NULL;
        int kept = 0;
        for (char *l = strtok_r(data, "\n", &save); l && kept < 500;
             l = strtok_r(NULL, "\n", &save))
        {
            char *tab = strchr(l, '\t');
            tab = tab ? strchr(tab + 1, '\t') : NULL;
            if (tab && !strcmp(tab + 1, r->b->path))
                continue;
            str_add(&out, l);
            str_addc(&out, '\n');
            kept++;
        }
        free(data);
    }
    write_file(p, out.s, out.len);
    str_free(&out);
    free(p);
}

/* ------------------------------------------------------------------ layout */

/**
 * Name:        text_width
 *
 * @brief       Width of the text column.
 *
 * Description: The configured reader_width (comfortable line length is 60-80 characters),
 *              limited to the screen.
 *
 * Inputs:
 * @param[in]     r          reader state.
 *
 * Outputs:
 * @return       Columns.
 */
static int text_width(Reader *r)
{
    int w = r->width > 0 ? r->width : COLS - 4;
    if (w > COLS - 4)
        w = COLS - 4;
    if (w < 20)
        w = COLS - 2 > 10 ? COLS - 2 : 10;
    return w;
}

/**
 * Name:        relayout
 *
 * @brief       Lay out the current chapter if needed, keeping the reading position.
 *
 * Inputs:
 * @param[in,out] r          reader state.
 *
 * Outputs:
 *                r          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void relayout(Reader *r)
{
    int w = text_width(r);
    int src = (r->dl.n && r->top >= 0 && r->top < r->dl.n) ? r->dl.v[r->top].src : 0;
    if (r->top < -1)
        src = -r->top - 1; /* pending bookmark */
    if (r->laid_w == w && r->dl.n && r->top >= 0)
        return;
    dl_free(&r->dl);
    doc_layout(r->b->ch[r->ch].text, w, 0, &r->dl);
    r->laid_w = w;
    r->top = 0;
    for (int i = 0; i < r->dl.n; i++)
        if (r->dl.v[i].src >= src)
        {
            r->top = i;
            break;
        }
}

/**
 * Name:        go_chapter
 *
 * @brief       Jump to a chapter.
 *
 * Inputs:
 * @param[in,out] r          reader state.
 * @param[in]     ch         chapter index (out of range is ignored).
 * @param[in]     at_end     non-zero to show the end of the chapter (paging backwards).
 *
 * Outputs:
 *                r          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void go_chapter(Reader *r, int ch, int at_end)
{
    if (ch < 0 || ch >= r->b->n)
        return;
    r->ch = ch;
    dl_free(&r->dl);
    r->laid_w = 0;
    r->top = 0;
    r->hl = -1;
    relayout(r);
    if (at_end)
    {
        int rows = LINES - 2;
        r->top = r->dl.n - rows;
        if (r->top < 0)
            r->top = 0;
    }
}

/* ------------------------------------------------------------------ drawing */

/**
 * Name:        role_for
 *
 * @brief       Colour role for a display-line style.
 *
 * Inputs:
 * @param[in]     st         style letter.
 *
 * Outputs:
 * @return       TH_* role.
 */
static int role_for(char st)
{
    switch (st)
    {
    case 'H':
        return TH_HEAD;
    case 'Q':
        return TH_QUOTE;
    case 'R':
        return TH_CODE;
    case 'M':
        return TH_MATH;
    case 'C':
        return TH_TEXT;
    }
    return TH_TEXT;
}

/**
 * Name:        draw
 *
 * @brief       Draw the reader screen.
 *
 * Description: Title bar (book, author, chapter, position, ♪ while reading aloud), the centred
 *              text column, an error line if any, and the function-key bar.
 *
 * Inputs:
 * @param[in]     r          reader state.
 *
 * Outputs:
 * @return       Nothing.
 */
static void draw(Reader *r)
{
    int rows = LINES - 2;
    int w = text_width(r);
    int left = (COLS - w) / 2;
    ui_attr(TH_TEXT);
    ui_fill(1, 0, rows, COLS);
    for (int i = 0; i < rows && r->top + i < r->dl.n; i++)
    {
        DLine *l = &r->dl.v[r->top + i];
        if (l->style == 'B')
            continue;
        int role = (r->top + i == r->hl) ? TH_FIND : role_for(l->style);
        ui_attr(role);
        int maxw = l->style == 'R' ? COLS - left - l->indent : w - l->indent;
        ui_put(1 + i, left + l->indent, l->text, maxw);
    }
    /* title bar */
    ui_attr(TH_BAR);
    ui_fill(0, 0, 1, COLS);
    char right[160];
    int pct = r->dl.n
                  ? (int)((long)(r->top + rows < r->dl.n ? r->top + rows : r->dl.n) * 100 / r->dl.n)
                  : 100;
    snprintf(right, sizeof right, " %s%d/%d %3d%% ", r->reading ? "♪ " : "", r->ch + 1, r->b->n,
             pct);
    int rw = utf8_width(right);
    char *left_s =
        *r->b->author ? xasprintf(" %s — %s : %s", r->b->title, r->b->author, r->b->ch[r->ch].title)
                      : xasprintf(" %s : %s", r->b->title, r->b->ch[r->ch].title);
    ui_put(0, 0, left_s, COLS - rw - 1);
    free(left_s);
    ui_put(0, COLS - rw, right, rw);
    if (r->status[0])
    {
        ui_attr(TH_ERROR);
        int sw = utf8_width(r->status) + 2;
        ui_fill(LINES - 2, 0, 1, sw);
        ui_put(LINES - 2, 1, r->status, COLS - 2);
    }
    static const char *const keys[10] = {"Help",  "Theme",  "Width", "Info", "Speak",
                                         "Voice", "Search", "Next",  "TOC",  "Quit"};
    ui_fkeys(keys);
    refresh();
}

/* ------------------------------------------------------------------ search */

/**
 * Name:        search
 *
 * @brief       Find text from the current position, continuing through later chapters.
 *
 * Description: Each chapter's raw text is checked before laying it out, so searching a long
 *              book is fast.  The hit is highlighted and scrolled to a third of the way down
 *              the screen.
 *
 * Inputs:
 * @param[in,out] r          reader state.
 * @param[in]     from_next  non-zero to start after the previous hit.
 *
 * Outputs:
 *                r          (updated in place, see Inputs)
 * @return       1 if found, else 0 (with a status message).
 */
static int search(Reader *r, int from_next)
{
    if (!r->find[0])
        return 0;
    int start_ch = r->ch, start = r->top + (from_next ? 1 : 0);
    if (r->hl >= 0 && from_next)
        start = r->hl + 1;
    for (int pass = 0; pass <= r->b->n; pass++)
    {
        int ch = (start_ch + pass) % r->b->n;
        if (pass > 0 && !strcasestr_ascii(r->b->ch[ch].text, r->find))
            continue;
        if (ch != r->ch)
            go_chapter(r, ch, 0);
        for (int i = pass ? 0 : start; i < r->dl.n; i++)
            if (strcasestr_ascii(r->dl.v[i].text, r->find))
            {
                r->hl = i;
                int rows = LINES - 2;
                if (i < r->top || i >= r->top + rows)
                    r->top = i - rows / 3 < 0 ? 0 : i - rows / 3;
                return 1;
            }
    }
    snprintf(r->status, sizeof r->status, "Not found: %s", r->find);
    return 0;
}

/* ------------------------------------------------------------------ speech */

/**
 * Name:        speak_page
 *
 * @brief       Start speaking the visible page.
 *
 * Inputs:
 * @param[in,out] r          reader state.
 *
 * Outputs:
 *                r          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void speak_page(Reader *r)
{
    int rows = LINES - 2;
    char *t = dl_text(&r->dl, r->top, r->top + rows);
    if (r->speaker > 0)
        proc_kill(r->speaker);
    r->speaker = -1;
    char *tr = trim(t);
    if (*tr)
        r->speaker = speak_async(tr);
    else
        r->speaker = 0; /* empty page: advance immediately */
    if (r->speaker < 0)
    {
        snprintf(r->status, sizeof r->status, "No TTS engine. F6 shows voice settings.");
        r->reading = 0;
    }
    free(t);
}

/**
 * Name:        stop_speaking
 *
 * @brief       Stop reading aloud.
 *
 * Inputs:
 * @param[in,out] r          reader state.
 *
 * Outputs:
 *                r          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void stop_speaking(Reader *r)
{
    if (r->speaker > 0)
        proc_kill(r->speaker);
    r->speaker = -1;
    r->reading = 0;
}

/**
 * Name:        page_down
 *
 * @brief       Advance one page, moving to the next chapter at a chapter's end.
 *
 * Inputs:
 * @param[in,out] r          reader state.
 *
 * Outputs:
 *                r          (updated in place, see Inputs)
 * @return       1 if moved, 0 at the end of the book.
 */
static int page_down(Reader *r)
{
    int rows = LINES - 2;
    if (r->top + rows < r->dl.n)
    {
        r->top += rows - 1;
        return 1;
    }
    if (r->ch + 1 < r->b->n)
    {
        go_chapter(r, r->ch + 1, 0);
        return 1;
    }
    return 0;
}

static const char *help_text =
    "BOOK READER\n\n"
    "  Up/Down j/k        scroll a line\n"
    "  PgDn Space / PgUp b  next / previous page (crosses chapters)\n"
    "  Home / End         start / end of chapter\n"
    "  ] or .   [ or ,    next / previous chapter\n"
    "  F9  t              table of contents (type to filter)\n"
    "  F7  /              search;  F8  n  find next\n"
    "  F5  s              read aloud from this page (continuous); again = stop\n"
    "  p                  pause / resume speech\n"
    "  F6                 voice settings\n"
    "  F2                 theme (nc / dark / paper)\n"
    "  F3  + -            text width\n"
    "  F4                 book information\n"
    "  F10 q Esc          back (your place is remembered)\n";

/**
 * Name:        reader_run
 *
 * @brief       Run the reader on a book until the user leaves.
 *
 * Inputs:
 * @param[in]     path       book file.
 *
 * Outputs:
 * @return       0 normally, -1 if the book could not be opened.
 */
int reader_run(const char *path)
{
    char err[256];
    ui_popup("Opening", path_basename(path));
    Book *b = book_load(path, err, sizeof err);
    if (!b)
    {
        char *m = xasprintf("%s\n%s", path_basename(path), err);
        ui_message("Cannot open book", m);
        free(m);
        return -1;
    }
    Reader r;
    memset(&r, 0, sizeof r);
    r.b = b;
    r.width = cfg_int("reader_width");
    r.hl = -1;
    r.speaker = -1;
    bm_load(&r);
    relayout(&r);
    int paused = 0;

    for (;;)
    {
        relayout(&r);
        if (r.top > r.dl.n - 1)
            r.top = r.dl.n > 0 ? r.dl.n - 1 : 0;
        if (r.top < 0)
            r.top = 0;
        draw(&r);
        r.status[0] = 0;
        timeout(r.reading ? 250 : -1);
        /*
         * Wait for a key.  While reading aloud getch times out every 250 ms
         * (ERR), giving us a chance to notice that the speaker process has
         * finished the page.
         */
        int c = getch();
        if (c == ERR)
        {
            if (r.reading && !paused && !proc_alive(r.speaker))
            {
                if (page_down(&r))
                    speak_page(&r);
                else
                    stop_speaking(&r);
            }
            continue;
        }
        int rows = LINES - 2;
        if (c != KEY_F(8) && c != 'n')
            r.hl = -1;
        switch (c)
        {
        case KEY_RESIZE:
            r.laid_w = 0;
            break;
        case KEY_DOWN:
        case 'j':
            if (r.top + 1 < r.dl.n)
                r.top++;
            break;
        case KEY_UP:
        case 'k':
            if (r.top > 0)
                r.top--;
            else if (r.ch > 0)
                go_chapter(&r, r.ch - 1, 1);
            break;
        case KEY_NPAGE:
        case ' ':
        case 'f' - 'a' + 1:
            page_down(&r);
            if (r.reading)
                speak_page(&r);
            break;
        case KEY_PPAGE:
        case 'b':
            if (r.top > 0)
            {
                r.top -= rows - 1;
                if (r.top < 0)
                    r.top = 0;
            }
            else if (r.ch > 0)
                go_chapter(&r, r.ch - 1, 1);
            if (r.reading)
                speak_page(&r);
            break;
        case KEY_HOME:
        case 'g':
            r.top = 0;
            break;
        case KEY_END:
        case 'G':
            r.top = r.dl.n - rows;
            if (r.top < 0)
                r.top = 0;
            break;
        case ']':
        case '.':
        case '>':
            go_chapter(&r, r.ch + 1, 0);
            if (r.reading)
                speak_page(&r);
            break;
        case '[':
        case ',':
        case '<':
            go_chapter(&r, r.ch - 1, 0);
            if (r.reading)
                speak_page(&r);
            break;
        case KEY_F(9):
        case 't':
        {
            char **items = xmalloc(sizeof(char *) * (size_t)b->n);
            for (int i = 0; i < b->n; i++)
                items[i] = xasprintf("%3d  %s", i + 1, b->ch[i].title);
            int s = ui_choose("Contents", items, b->n, r.ch);
            for (int i = 0; i < b->n; i++)
                free(items[i]);
            free(items);
            if (s >= 0)
            {
                go_chapter(&r, s, 0);
                if (r.reading)
                    speak_page(&r);
            }
            break;
        }
        case KEY_F(7):
        case '/':
            if (ui_input("Search", "Find text (case-insensitive):", r.find, sizeof r.find))
                search(&r, 0);
            break;
        case KEY_F(8):
        case 'n':
            search(&r, 1);
            break;
        case KEY_F(5):
        case 's':
            if (r.reading)
                stop_speaking(&r);
            else
            {
                r.reading = 1;
                paused = 0;
                speak_page(&r);
            }
            break;
        case 'p':
            if (r.reading && r.speaker > 0)
            {
                paused = !paused;
                proc_pause(r.speaker, paused);
            }
            break;
        case KEY_F(6):
        {
            char *eng = tts_describe(), *pl = player_describe();
            char *m = xasprintf(
                "Engine : %s\nPlayer : %s\n\nChange with tts_engine, espeak_voice, piper_model,\n"
                "api_base, api_voice ... in\n%s\n(run `cursespp config` for all keys)",
                eng, pl, cfg_user_path());
            ui_message("Voice", m);
            free(m);
            free(eng);
            free(pl);
            break;
        }
        case KEY_F(2):
        {
            const char *t = ui_theme();
            ui_set_theme(!strcmp(t, "nc") ? "dark" : !strcmp(t, "dark") ? "paper" : "nc");
            clear();
            break;
        }
        case KEY_F(3):
        case '+':
        case '=':
        case '-':
        {
            int w = text_width(&r);
            if (c == '-')
                w -= 8;
            else if (c == '+' || c == '=')
                w += 8;
            else
                w = (w >= COLS - 4) ? 66 : (w < 70 ? w + 10 : COLS - 4);
            if (w < 30)
                w = 30;
            r.width = w;
            r.laid_w = 0;
            break;
        }
        case KEY_F(4):
        {
            Str s;
            str_init(&s);
            str_addf(&s, "Title:   %s\n", b->title);
            if (*b->author)
                str_addf(&s, "Author:  %s\n", b->author);
            str_addf(&s, "Format:  %s\nFile:    %s\nSize:    %lld bytes\nChapters: %d\n", b->format,
                     b->path, file_size(b->path), b->n);
            ui_message("Book", s.s);
            str_free(&s);
            break;
        }
        case KEY_F(1):
        case '?':
        case 'h':
            ui_text_viewer("Help", help_text);
            break;
        case KEY_F(10):
        case 'q':
        case 27:
        case KEY_LEFT:
            stop_speaking(&r);
            bm_save(&r);
            dl_free(&r.dl);
            book_free(b);
            return 0;
        }
    }
}
