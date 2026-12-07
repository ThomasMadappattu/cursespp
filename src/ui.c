/**
 * @file    ui.c
 *
 * Curses toolkit shared by all screens.
 *
 * Built on ncursesw (the wide-character curses) because books, math and art are
 * Unicode.  Everything a screen needs lives here so that the screens themselves
 * read as plain descriptions of their layout:
 *
 *  - Themes: colours are requested by *role* (TH_PANEL, TH_HEAD, ...), never by
 *    colour number.  Three themes map roles to colours: "nc" (the blue Norton
 *    Commander look), "dark" (terminal default background) and "paper" (black
 *    on white).  The presenter roles always use the terminal's own colours
 *    because lectures are often shown on a projector or recorded.
 *  - Dynamic colour pairs for art: a Grid can use any of 256x256 fg/bg
 *    combinations but curses has a fixed number of pairs.  Pairs are allocated
 *    on demand through a hash table and recycled when they run out.  On 8/16
 *    colour terminals (Linux console, old hardware) 256-colour indices are
 *    mapped to the nearest basic colour, bright ones via A_BOLD.
 *  - Drawing helpers that measure in columns, not bytes (ui_put never splits a
 *    UTF-8 character and never overflows its width).
 *  - NC-style widgets: double-line boxes, the 1..10 function-key bar, centred
 *    dialogs, a filterable list chooser, a text input line and a pager.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "ui.h"
#include "config.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static const char *theme = "nc";
static int has_256 = 0;

typedef struct
{
    short fg, bg;
    attr_t a;
} Role;

/* palette slots */
#define D (-1)
static Role roles_nc[TH_N], roles_dark[TH_N], roles_paper[TH_N];

/**
 * Name:        define_roles
 *
 * @brief       Fill the colour tables of all three themes.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Nothing.
 */
static void define_roles(void)
{
    Role *r = roles_nc;
    r[TH_PANEL] = (Role){COLOR_CYAN, COLOR_BLUE, 0};
    r[TH_DIR] = (Role){COLOR_WHITE, COLOR_BLUE, A_BOLD};
    r[TH_SEL] = (Role){COLOR_BLACK, COLOR_CYAN, 0};
    r[TH_FKNUM] = (Role){COLOR_WHITE, COLOR_BLACK, 0};
    r[TH_FKEY] = (Role){COLOR_BLACK, COLOR_CYAN, 0};
    r[TH_BAR] = (Role){COLOR_BLACK, COLOR_CYAN, 0};
    r[TH_BOOK] = (Role){COLOR_YELLOW, COLOR_BLUE, A_BOLD};
    r[TH_DECK] = (Role){COLOR_GREEN, COLOR_BLUE, A_BOLD};
    r[TH_ART] = (Role){COLOR_MAGENTA, COLOR_BLUE, A_BOLD};
    r[TH_AUDIO] = (Role){COLOR_CYAN, COLOR_BLUE, A_BOLD};
    r[TH_TEXT] = (Role){COLOR_WHITE, COLOR_BLUE, 0};
    r[TH_HEAD] = (Role){COLOR_YELLOW, COLOR_BLUE, A_BOLD};
    r[TH_QUOTE] = (Role){COLOR_CYAN, COLOR_BLUE, 0};
    r[TH_CODE] = (Role){COLOR_GREEN, COLOR_BLUE, 0};
    r[TH_MATH] = (Role){COLOR_YELLOW, COLOR_BLUE, 0};
    r[TH_DIALOG] = (Role){COLOR_BLACK, COLOR_WHITE, 0};
    r[TH_DLGSEL] = (Role){COLOR_WHITE, COLOR_BLACK, A_BOLD};
    r[TH_ERROR] = (Role){COLOR_WHITE, COLOR_RED, A_BOLD};
    r[TH_DIM] = (Role){COLOR_CYAN, COLOR_BLUE, 0};
    r[TH_FIND] = (Role){COLOR_BLACK, COLOR_YELLOW, 0};

    r = roles_dark;
    r[TH_PANEL] = (Role){D, D, 0};
    r[TH_DIR] = (Role){COLOR_BLUE, D, A_BOLD};
    r[TH_SEL] = (Role){COLOR_BLACK, COLOR_CYAN, 0};
    r[TH_FKNUM] = (Role){D, D, 0};
    r[TH_FKEY] = (Role){COLOR_BLACK, COLOR_CYAN, 0};
    r[TH_BAR] = (Role){COLOR_BLACK, COLOR_WHITE, 0};
    r[TH_BOOK] = (Role){COLOR_YELLOW, D, 0};
    r[TH_DECK] = (Role){COLOR_GREEN, D, A_BOLD};
    r[TH_ART] = (Role){COLOR_MAGENTA, D, 0};
    r[TH_AUDIO] = (Role){COLOR_CYAN, D, 0};
    r[TH_TEXT] = (Role){D, D, 0};
    r[TH_HEAD] = (Role){COLOR_CYAN, D, A_BOLD};
    r[TH_QUOTE] = (Role){COLOR_GREEN, D, 0};
    r[TH_CODE] = (Role){COLOR_GREEN, D, 0};
    r[TH_MATH] = (Role){COLOR_YELLOW, D, 0};
    r[TH_DIALOG] = (Role){COLOR_BLACK, COLOR_WHITE, 0};
    r[TH_DLGSEL] = (Role){COLOR_WHITE, COLOR_BLUE, A_BOLD};
    r[TH_ERROR] = (Role){COLOR_WHITE, COLOR_RED, A_BOLD};
    r[TH_DIM] = (Role){D, D, A_DIM};
    r[TH_FIND] = (Role){COLOR_BLACK, COLOR_YELLOW, 0};

    memcpy(roles_paper, roles_dark, sizeof roles_paper);
    r = roles_paper;
    r[TH_PANEL] = (Role){COLOR_BLACK, COLOR_WHITE, 0};
    r[TH_DIR] = (Role){COLOR_BLUE, COLOR_WHITE, A_BOLD};
    r[TH_BOOK] = (Role){COLOR_RED, COLOR_WHITE, 0};
    r[TH_DECK] = (Role){COLOR_GREEN, COLOR_WHITE, 0};
    r[TH_ART] = (Role){COLOR_MAGENTA, COLOR_WHITE, 0};
    r[TH_AUDIO] = (Role){COLOR_CYAN, COLOR_WHITE, 0};
    r[TH_TEXT] = (Role){COLOR_BLACK, COLOR_WHITE, 0};
    r[TH_HEAD] = (Role){COLOR_BLUE, COLOR_WHITE, A_BOLD};
    r[TH_QUOTE] = (Role){COLOR_MAGENTA, COLOR_WHITE, 0};
    r[TH_CODE] = (Role){COLOR_GREEN, COLOR_WHITE, 0};
    r[TH_MATH] = (Role){COLOR_RED, COLOR_WHITE, 0};
    r[TH_DIM] = (Role){COLOR_BLUE, COLOR_WHITE, 0};

    /* presenter roles are theme independent: terminal colours look best for lectures */
    Role *all[] = {roles_nc, roles_dark, roles_paper};
    for (int i = 0; i < 3; i++)
    {
        all[i][TH_PTEXT] = (Role){D, D, 0};
        all[i][TH_PHEAD] = (Role){COLOR_CYAN, D, A_BOLD};
        all[i][TH_PMATH] = (Role){COLOR_YELLOW, D, A_BOLD};
        all[i][TH_PBAR] = (Role){COLOR_BLACK, COLOR_CYAN, 0};
        all[i][TH_PDIM] = (Role){D, D, A_DIM};
    }
}
#undef D

/**
 * Name:        cur_roles
 *
 * @brief       Colour table of the active theme.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Pointer to a table indexed by TH_* role.
 */
static Role *cur_roles(void)
{
    if (!strcmp(theme, "dark"))
        return roles_dark;
    if (!strcmp(theme, "paper"))
        return roles_paper;
    return roles_nc;
}

/**
 * Name:        ui_theme
 *
 * @brief       Name of the active theme.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       "nc", "dark" or "paper".
 */
const char *ui_theme(void)
{
    return theme;
}

/* ---------------------------------------------------------------- colour pairs */

#define PCACHE 8192
static struct
{
    int key;
    short pair;
} pcache[PCACHE];
static int next_pair = TH_N;
static int max_pairs = 0;

/**
 * Name:        apply_roles
 *
 * @brief       Initialise the curses colour pairs of the role table.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Nothing.
 */
static void apply_roles(void)
{
    if (!has_colors())
        return;
    Role *r = cur_roles();
    for (int i = 1; i < TH_N; i++)
        init_pair((short)i, r[i].fg, r[i].bg);
}

/**
 * Name:        ui_set_theme
 *
 * @brief       Switch theme.
 *
 * Inputs:
 * @param[in]     name       "nc", "dark" or "paper"; anything else selects "nc".
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_set_theme(const char *name)
{
    if (!strcmp(name, "dark") || !strcmp(name, "paper") || !strcmp(name, "nc"))
        theme = name;
    else
        theme = "nc";
    apply_roles();
}

/**
 * Name:        ui_role
 *
 * @brief       Curses attributes for a role in the active theme.
 *
 * Description: Without colour support, highlighted roles fall back to reverse video so the
 *              selection stays visible on monochrome terminals.
 *
 * Inputs:
 * @param[in]     role       TH_* role.
 *
 * Outputs:
 * @return       Attribute value for attrset().
 */
attr_t ui_role(int role)
{
    Role *r = cur_roles();
    if (!has_colors())
    {
        if (role == TH_SEL || role == TH_FKEY || role == TH_BAR || role == TH_PBAR ||
            role == TH_DLGSEL || role == TH_FIND)
            return A_REVERSE;
        return r[role].a;
    }
    return COLOR_PAIR(role) | r[role].a;
}

/**
 * Name:        ui_attr
 *
 * @brief       Make a role the current drawing attribute.
 *
 * Inputs:
 * @param[in]     role       TH_* role.
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_attr(int role)
{
    attrset(ui_role(role));
}

/**
 * Name:        map_color
 *
 * @brief       Reduce a 256-colour index to what the terminal supports.
 *
 * Inputs:
 * @param[in]     c          palette index or -1 for default.
 * @param[in,out] extra      if not NULL, receives A_BOLD when a bright colour must be emulated.
 *
 * Outputs:
 *                extra      (updated in place, see Inputs)
 * @return       Colour number for init_pair.
 */
static short map_color(int c, attr_t *extra)
{
    if (c < 0)
        return -1;
    if (COLORS >= 256)
        return (short)c;
    /* reduce 256 -> 16 -> 8 */
    static const unsigned char base[16][3] = {
        {0, 0, 0},     {205, 0, 0},     {0, 205, 0},     {205, 205, 0},  {0, 0, 238}, {205, 0, 205},
        {0, 205, 205}, {229, 229, 229}, {127, 127, 127}, {255, 0, 0},    {0, 255, 0}, {255, 255, 0},
        {92, 92, 255}, {255, 0, 255},   {0, 255, 255},   {255, 255, 255}};
    int idx = c;
    if (c >= 16)
    {
        int r, g, b;
        if (c >= 232)
            r = g = b = 8 + (c - 232) * 10;
        else
        {
            static const int lv[6] = {0, 95, 135, 175, 215, 255};
            int k = c - 16;
            r = lv[k / 36];
            g = lv[(k / 6) % 6];
            b = lv[k % 6];
        }
        long best = -1;
        for (int i = 0; i < 16; i++)
        {
            long d = (long)(r - base[i][0]) * (r - base[i][0]) +
                     (long)(g - base[i][1]) * (g - base[i][1]) +
                     (long)(b - base[i][2]) * (b - base[i][2]);
            if (best < 0 || d < best)
            {
                best = d;
                idx = i;
            }
        }
    }
    if (COLORS >= 16)
        return (short)idx;
    if (idx >= 8)
    {
        if (extra)
            *extra |= A_BOLD;
        idx -= 8;
    }
    return (short)idx;
}

/**
 * Name:        dyn_pair
 *
 * @brief       Colour pair for an arbitrary fg/bg combination.
 *
 * Description: Open-addressing hash cache from (fg, bg) to pair number; pairs above the theme
 *              roles are handed out on first use.  When curses runs out of pairs the cache is
 *              reset, which is safe because every frame is redrawn completely.
 *
 * Inputs:
 * @param[in]     fg         foreground index or -1.
 * @param[in]     bg         background index or -1.
 * @param[in,out] extra      receives extra attributes from map_color.
 *
 * Outputs:
 *                extra      (updated in place, see Inputs)
 * @return       Pair number.
 */
static short dyn_pair(int fg, int bg, attr_t *extra)
{
    short f = map_color(fg, extra), b = map_color(bg, NULL);
    int key = (f + 1) * 300 + (b + 1) + 1;
    /*
     * Knuth multiplicative hash, then linear probing.
     */
    unsigned h = (unsigned)key * 2654435761u % PCACHE;
    for (int i = 0; i < PCACHE; i++)
    {
        unsigned k = (h + (unsigned)i) % PCACHE;
        if (pcache[k].key == key)
            return pcache[k].pair;
        if (pcache[k].key == 0)
        {
            if (next_pair >= max_pairs)
            { /* out of pairs: start over */
                memset(pcache, 0, sizeof pcache);
                next_pair = TH_N;
                return dyn_pair(fg, bg, extra);
            }
            short p = (short)next_pair++;
            init_pair(p, f, b);
            pcache[k].key = key;
            pcache[k].pair = p;
            return p;
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- init */

/**
 * Name:        ui_init
 *
 * @brief       Enter curses mode.
 *
 * Description: raw() so that Ctrl-Q/Ctrl-S reach us, keypad for function keys, a short ESCDELAY
 *              so Esc reacts immediately, default colours so the terminal background shows
 *              through.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_init(void)
{
    if (!getenv("ESCDELAY"))
        setenv("ESCDELAY", "25", 1);
    initscr();
    raw();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    if (has_colors())
    {
        start_color();
        use_default_colors();
        has_256 = COLORS >= 256;
        max_pairs = COLOR_PAIRS > 32767 ? 32767 : COLOR_PAIRS;
    }
    define_roles();
    ui_set_theme(cfg("theme"));
    g_quiet_children = 1;
    (void)has_256;
}

/**
 * Name:        ui_end
 *
 * @brief       Leave curses mode.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_end(void)
{
    endwin();
    g_quiet_children = 0;
}

/**
 * Name:        ui_suspend
 *
 * @brief       Temporarily leave curses to run a command on the plain terminal.
 *
 * Description: Used by the browser for `build` and `narrate`, whose progress output is easiest
 *              to follow as ordinary scrolling text.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_suspend(void)
{
    def_prog_mode();
    endwin();
    g_quiet_children = 0;
}

/**
 * Name:        ui_resume
 *
 * @brief       Return to curses after ui_suspend.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_resume(void)
{
    reset_prog_mode();
    g_quiet_children = 1;
    clear();
    refresh();
}

/* ---------------------------------------------------------------- drawing */

/**
 * Name:        ui_put
 *
 * @brief       Draw text clipped to a number of columns.
 *
 * Description: Control characters (tabs in old texts) are drawn as spaces so they cannot move
 *              the cursor.
 *
 * Inputs:
 * @param[in]     y          row.
 * @param[in]     x          column.
 * @param[in]     s          UTF-8 text.
 * @param[in]     maxw       maximum columns to use.
 *
 * Outputs:
 * @return       Columns actually drawn.
 */
int ui_put(int y, int x, const char *s, int maxw)
{
    if (maxw <= 0 || y < 0 || y >= LINES || x >= COLS)
        return 0;
    if (x + maxw > COLS)
        maxw = COLS - x;
    /* replace control characters (tabs from texts) */
    char *clean = NULL;
    for (const char *p = s; *p; p++)
        if ((unsigned char)*p < 0x20)
        {
            clean = xstrdup(s);
            break;
        }
    if (clean)
    {
        for (char *p = clean; *p; p++)
            if ((unsigned char)*p < 0x20)
                *p = ' ';
        s = clean;
    }
    int w;
    size_t n = utf8_fit(s, maxw, &w);
    mvaddnstr(y, x, s, (int)n);
    free(clean);
    return w;
}

/**
 * Name:        ui_fill
 *
 * @brief       Fill a rectangle with spaces in the current attribute.
 *
 * Inputs:
 * @param[in]     y          top row.
 * @param[in]     x          left column.
 * @param[in]     h          height.
 * @param[in]     w          width.
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_fill(int y, int x, int h, int w)
{
    if (w <= 0)
        return;
    char *sp = xmalloc((size_t)w + 1);
    memset(sp, ' ', (size_t)w);
    sp[w] = 0;
    for (int i = 0; i < h; i++)
        if (y + i >= 0 && y + i < LINES)
            mvaddnstr(y + i, x, sp, w);
    free(sp);
}

/**
 * Name:        ui_box
 *
 * @brief       Draw a single- or double-line box.
 *
 * Description: Uses the wide-character WACS_ glyphs so it works on UTF-8 terminals and the
 *              Linux console alike.
 *
 * Inputs:
 * @param[in]     y          top row.
 * @param[in]     x          left column.
 * @param[in]     h          height.
 * @param[in]     w          width.
 * @param[in]     dbl        non-zero for double lines (the Norton Commander look).
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_box(int y, int x, int h, int w, int dbl)
{
    if (h < 2 || w < 2)
        return;
    const cchar_t *hz = dbl ? WACS_D_HLINE : WACS_HLINE, *vt = dbl ? WACS_D_VLINE : WACS_VLINE;
    mvadd_wch(y, x, dbl ? WACS_D_ULCORNER : WACS_ULCORNER);
    mvadd_wch(y, x + w - 1, dbl ? WACS_D_URCORNER : WACS_URCORNER);
    mvadd_wch(y + h - 1, x, dbl ? WACS_D_LLCORNER : WACS_LLCORNER);
    mvadd_wch(y + h - 1, x + w - 1, dbl ? WACS_D_LRCORNER : WACS_LRCORNER);
    for (int i = 1; i < w - 1; i++)
    {
        mvadd_wch(y, x + i, hz);
        mvadd_wch(y + h - 1, x + i, hz);
    }
    for (int i = 1; i < h - 1; i++)
    {
        mvadd_wch(y + i, x, vt);
        mvadd_wch(y + i, x + w - 1, vt);
    }
}

/**
 * Name:        ui_hsep
 *
 * @brief       Draw a horizontal separator across a box, with T-junctions.
 *
 * Inputs:
 * @param[in]     y          row.
 * @param[in]     x          left column of the box.
 * @param[in]     w          width of the box.
 * @param[in]     dbl        non-zero if the box has double lines.
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_hsep(int y, int x, int w, int dbl)
{
    /* ╟──╢ when inside a double-line box */
    cchar_t l, r;
    wchar_t wl[2] = {dbl ? 0x255F : 0x251C, 0}, wr[2] = {dbl ? 0x2562 : 0x2524, 0};
    attr_t a;
    short p;
    attr_get(&a, &p, NULL);
    setcchar(&l, wl, a, p, NULL);
    setcchar(&r, wr, a, p, NULL);
    mvadd_wch(y, x, &l);
    for (int i = 1; i < w - 1; i++)
        mvadd_wch(y, x + i, WACS_HLINE);
    mvadd_wch(y, x + w - 1, &r);
}

/**
 * Name:        ui_fkeys
 *
 * @brief       Draw the Norton Commander function-key bar on the last row.
 *
 * Inputs:
 * @param[in]     labels     ten labels for F1..F10 (NULL entries are blank).
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_fkeys(const char *const labels[10])
{
    int y = LINES - 1;
    int slot = COLS / 10;
    if (slot < 4)
        slot = 4;
    move(y, 0);
    ui_attr(TH_FKEY);
    ui_fill(y, 0, 1, COLS);
    for (int i = 0; i < 10; i++)
    {
        int x = i * slot;
        if (x >= COLS)
            break;
        char num[4];
        snprintf(num, sizeof num, "%d", i + 1);
        ui_attr(TH_FKNUM);
        ui_put(y, x, num, 2);
        ui_attr(TH_FKEY);
        int nw = i == 9 ? 2 : 1;
        int lw = (i == 9 ? COLS - x : slot) - nw;
        ui_put(y, x + nw, labels[i] ? labels[i] : "", lw);
    }
}

/**
 * Name:        ui_grid
 *
 * @brief       Draw a region of a Grid.
 *
 * Inputs:
 * @param[in]     g          grid (NULL draws nothing).
 * @param[in]     y          screen row of the region.
 * @param[in]     x          screen column of the region.
 * @param[in]     h          rows to draw.
 * @param[in]     w          columns to draw.
 * @param[in]     offy       first grid row (scroll offset).
 * @param[in]     offx       first grid column.
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_grid(const Grid *g, int y, int x, int h, int w, int offy, int offx)
{
    if (!g)
        return;
    for (int r = 0; r < h; r++)
    {
        int gy = r + offy;
        if (gy < 0 || gy >= g->h || y + r >= LINES)
            continue;
        for (int c = 0; c < w; c++)
        {
            int gx = c + offx;
            if (gx < 0 || gx >= g->w || x + c >= COLS)
                continue;
            const GCell *cell = &g->c[gy * g->w + gx];
            attr_t a = 0;
            short pair = 0;
            if (has_colors())
                pair = dyn_pair(cell->fg, cell->bg, &a);
            if (cell->attr & GA_UNDER)
                a |= A_UNDERLINE;
            wchar_t wc[2] = {(wchar_t)(cell->ch ? cell->ch : ' '), 0};
            int cw = wcwidth(wc[0]);
            if (cw < 1)
            {
                wc[0] = ' ';
                cw = 1;
            }
            if (x + c + cw > COLS)
                continue;
            cchar_t cc;
            setcchar(&cc, wc, a, pair, NULL);
            mvadd_wch(y + r, x + c, &cc);
            if (cw == 2)
                c++;
        }
    }
}

/* ---------------------------------------------------------------- dialogs */

/**
 * Name:        dialog_frame
 *
 * @brief       Draw an empty dialog box with a centred title.
 *
 * Inputs:
 * @param[in]     y          top row.
 * @param[in]     x          left column.
 * @param[in]     h          height.
 * @param[in]     w          width.
 * @param[in]     title      title text (may be empty).
 * @param[in]     role       colour role for the dialog.
 *
 * Outputs:
 * @return       Nothing.
 */
static void dialog_frame(int y, int x, int h, int w, const char *title, int role)
{
    ui_attr(role);
    ui_fill(y, x, h, w);
    ui_box(y, x, h, w, 1);
    if (title && *title)
    {
        int tw = utf8_width(title);
        if (tw > w - 6)
            tw = w - 6;
        int tx = x + (w - tw - 2) / 2;
        mvaddch(y, tx, ' ');
        ui_put(y, tx + 1, title, w - 6);
        mvaddch(y, tx + 1 + tw, ' ');
    }
}

/**
 * Name:        ui_popup
 *
 * @brief       Show a message box without waiting (e.g. "Opening...").
 *
 * Inputs:
 * @param[in]     title      dialog title.
 * @param[in]     msg        message; newlines separate lines.
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_popup(const char *title, const char *msg)
{
    StrList lines = {0};
    int mw = utf8_width(title) + 6;
    char *copy = xstrdup(msg), *save = NULL;
    for (char *l = strtok_r(copy, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
    {
        sl_push(&lines, xstrdup(l));
        int w = utf8_width(l) + 6;
        if (w > mw)
            mw = w;
    }
    free(copy);
    if (mw > COLS - 4)
        mw = COLS - 4;
    int h = lines.n + 4;
    if (h > LINES - 2)
        h = LINES - 2;
    int y = (LINES - h) / 2, x = (COLS - mw) / 2;
    dialog_frame(y, x, h, mw, title, TH_DIALOG);
    for (int i = 0; i < lines.n && i < h - 4; i++)
        ui_put(y + 2 + i, x + 3, lines.v[i], mw - 6);
    sl_free(&lines);
    refresh();
}

/**
 * Name:        ui_message
 *
 * @brief       Show a message box and wait for a key.
 *
 * Inputs:
 * @param[in]     title      dialog title.
 * @param[in]     msg        message.
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_message(const char *title, const char *msg)
{
    ui_popup(title, msg);
    timeout(-1);
    getch();
}

/**
 * Name:        ui_confirm
 *
 * @brief       Ask a yes/no question.
 *
 * Inputs:
 * @param[in]     title      dialog title.
 * @param[in]     msg        question.
 *
 * Outputs:
 * @return       1 for yes (y or Enter), 0 for no (n, q or Esc).
 */
int ui_confirm(const char *title, const char *msg)
{
    char *m = xasprintf("%s\n\n[Y]es   [N]o", msg);
    ui_popup(title, m);
    free(m);
    timeout(-1);
    for (;;)
    {
        int c = getch();
        if (c == 'y' || c == 'Y' || c == '\n' || c == KEY_ENTER)
            return 1;
        if (c == 'n' || c == 'N' || c == 27 || c == 'q')
            return 0;
    }
}

/**
 * Name:        ui_input
 *
 * @brief       Single-line text input dialog.
 *
 * Description: Works on wide characters so non-ASCII search terms can be typed.  Backspace
 *              deletes, Ctrl-U clears, Enter accepts, Esc cancels.
 *
 * Inputs:
 * @param[in]     title      dialog title.
 * @param[in]     prompt     text above the input line.
 * @param[in,out] buf        initial value; receives the result when accepted.
 * @param[in]     len        size of buf.
 *
 * Outputs:
 *                buf        (updated in place, see Inputs)
 * @return       1 if accepted, 0 if cancelled.
 */
int ui_input(const char *title, const char *prompt, char *buf, size_t len)
{
    int w = COLS - 10;
    if (w > 70)
        w = 70;
    int h = 6, y = (LINES - h) / 2, x = (COLS - w) / 2;
    wchar_t wb[512];
    size_t n = mbstowcs(wb, buf, 511);
    if (n == (size_t)-1)
        n = 0;
    wb[n] = 0;
    curs_set(1);
    timeout(-1);
    int result = 0;
    for (;;)
    {
        dialog_frame(y, x, h, w, title, TH_DIALOG);
        ui_put(y + 2, x + 3, prompt, w - 6);
        ui_attr(TH_DLGSEL);
        ui_fill(y + 3, x + 3, 1, w - 6);
        char mb[2048];
        wcstombs(mb, wb, sizeof mb);
        int tw = utf8_width(mb);
        const char *show = mb;
        while (tw > w - 7 && *show)
        {
            uint32_t cp;
            show += utf8_decode(show, &cp);
            tw = utf8_width(show);
        }
        ui_put(y + 3, x + 3, show, w - 6);
        move(y + 3, x + 3 + tw);
        refresh();
        wint_t ch;
        int r = get_wch(&ch);
        if (r == ERR)
            continue;
        if (r == KEY_CODE_YES)
        {
            if (ch == KEY_BACKSPACE && n)
                wb[--n] = 0;
            else if (ch == KEY_ENTER)
            {
                result = 1;
                break;
            }
            continue;
        }
        if (ch == 27)
            break;
        if (ch == '\n' || ch == '\r')
        {
            result = 1;
            break;
        }
        if (ch == 127 || ch == 8)
        {
            if (n)
                wb[--n] = 0;
            continue;
        }
        if (ch == 21)
        {
            n = 0;
            wb[0] = 0;
            continue;
        } /* ^U */
        if (ch >= 32 && n < 510)
        {
            wb[n++] = (wchar_t)ch;
            wb[n] = 0;
        }
    }
    curs_set(0);
    if (result)
    {
        size_t k = wcstombs(buf, wb, len - 1);
        if (k == (size_t)-1)
            buf[0] = 0;
        else
            buf[k] = 0;
    }
    return result;
}

/**
 * Name:        ui_choose
 *
 * @brief       Choose an item from a list.
 *
 * Description: Arrow keys, PgUp/PgDn and Home/End move; typing filters the list to items
 *              containing the typed text (a quick way to find a chapter in a long table of
 *              contents).
 *
 * Inputs:
 * @param[in]     title      dialog title.
 * @param[in]     items      item strings.
 * @param[in]     n          number of items.
 * @param[in]     sel        initially selected index.
 *
 * Outputs:
 * @return       Index of the chosen item, or -1 if cancelled.
 */
int ui_choose(const char *title, char **items, int n, int sel)
{
    if (n <= 0)
        return -1;
    char filter[64] = "";
    int *map = xmalloc(sizeof(int) * (size_t)n);
    int top = 0;
    timeout(-1);
    for (;;)
    {
        int m = 0, msel = 0;
        for (int i = 0; i < n; i++)
            if (!*filter || strcasestr_ascii(items[i], filter))
            {
                if (i == sel)
                    msel = m;
                map[m++] = i;
            }
        int w = 20;
        for (int i = 0; i < n; i++)
        {
            int iw = utf8_width(items[i]) + 6;
            if (iw > w)
                w = iw;
        }
        if (w > COLS - 4)
            w = COLS - 4;
        int h = (m < 3 ? 3 : m) + 4;
        if (h > LINES - 2)
            h = LINES - 2;
        int vis = h - 4, y = (LINES - h) / 2, x = (COLS - w) / 2;
        if (msel < top)
            top = msel;
        if (msel >= top + vis)
            top = msel - vis + 1;
        if (top < 0)
            top = 0;
        dialog_frame(y, x, h, w, title, TH_DIALOG);
        if (*filter)
        {
            char f[80];
            snprintf(f, sizeof f, " filter: %s ", filter);
            ui_put(y + h - 1, x + 2, f, w - 4);
        }
        else if (m > vis)
        {
            char f[40];
            snprintf(f, sizeof f, " %d/%d ", msel + 1, m);
            ui_put(y + h - 1, x + w - 12, f, 10);
        }
        for (int i = 0; i < vis && top + i < m; i++)
        {
            int idx = map[top + i];
            ui_attr(top + i == msel ? TH_DLGSEL : TH_DIALOG);
            ui_fill(y + 2 + i, x + 2, 1, w - 4);
            ui_put(y + 2 + i, x + 3, items[idx], w - 6);
        }
        ui_attr(TH_DIALOG);
        refresh();
        int c = getch();
        if (m == 0 && c != 27 && c != KEY_BACKSPACE && c != 127 && c != 8)
        {
            if (c >= 32 && c < 127)
                continue;
        }
        switch (c)
        {
        case KEY_UP:
            if (msel > 0)
                sel = map[msel - 1];
            break;
        case KEY_DOWN:
            if (msel < m - 1)
                sel = map[msel + 1];
            break;
        case KEY_PPAGE:
            sel = map[msel - vis > 0 ? msel - vis : 0];
            break;
        case KEY_NPAGE:
            sel = map[msel + vis < m - 1 ? msel + vis : m - 1];
            break;
        case KEY_HOME:
            sel = map[0];
            break;
        case KEY_END:
            sel = map[m - 1];
            break;
        case '\n':
        case '\r':
        case KEY_ENTER:
            free(map);
            return m ? sel : -1;
        case 27:
        case KEY_F(10):
            free(map);
            return -1;
        case KEY_BACKSPACE:
        case 127:
        case 8:
            if (*filter)
                filter[strlen(filter) - 1] = 0;
            break;
        default:
            if (c >= 32 && c < 127 && strlen(filter) < sizeof filter - 1)
            {
                size_t L = strlen(filter);
                filter[L] = (char)c;
                filter[L + 1] = 0;
                /* keep selection on first match */
                for (int i = 0; i < n; i++)
                    if (strcasestr_ascii(items[i], filter))
                    {
                        sel = i;
                        break;
                    }
            }
        }
    }
}

/**
 * Name:        ui_text_viewer
 *
 * @brief       Scrollable pager for longer texts (help, summaries, narration scripts).
 *
 * Inputs:
 * @param[in]     title      dialog title.
 * @param[in]     text       text; newlines separate lines.
 *
 * Outputs:
 * @return       Nothing.
 */
void ui_text_viewer(const char *title, const char *text)
{
    StrList lines = {0};
    const char *p = text;
    while (*p)
    {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        sl_push(&lines, xstrndup(p, n));
        p = e ? e + 1 : p + n;
    }
    int top = 0;
    timeout(-1);
    for (;;)
    {
        int w = COLS - 4, h = LINES - 2, y = 1, x = 2;
        if (w > 100)
        {
            x = (COLS - 100) / 2;
            w = 100;
        }
        dialog_frame(y, x, h, w, title, TH_DIALOG);
        int vis = h - 4;
        if (top > lines.n - vis)
            top = lines.n - vis;
        if (top < 0)
            top = 0;
        for (int i = 0; i < vis && top + i < lines.n; i++)
            ui_put(y + 2 + i, x + 3, lines.v[top + i], w - 6);
        if (lines.n > vis)
        {
            char f[40];
            snprintf(f, sizeof f, " %d%% ", (top + vis) * 100 / lines.n);
            ui_put(y + h - 1, x + w - 9, f, 7);
        }
        ui_put(y + h - 1, x + 2, " Esc/q close ", 13);
        refresh();
        int c = getch();
        if (c == 27 || c == 'q' || c == KEY_F(10) || c == '\n' || c == KEY_ENTER)
            break;
        if (c == KEY_UP || c == 'k')
            top--;
        else if (c == KEY_DOWN || c == 'j')
            top++;
        else if (c == KEY_NPAGE || c == ' ')
            top += vis - 1;
        else if (c == KEY_PPAGE || c == 'b')
            top -= vis - 1;
        else if (c == KEY_HOME || c == 'g')
            top = 0;
        else if (c == KEY_END || c == 'G')
            top = lines.n;
    }
    sl_free(&lines);
}
