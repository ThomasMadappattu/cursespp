/**
 * @file    grid.c
 *
 * Coloured character grids: ASCII art, ANSI art and pictures.
 *
 * A Grid is a growable 2-D array of cells (character, foreground,
 * background, attributes) using the xterm 256-colour palette.  All visual
 * material on a slide - plain ASCII art, ANSI art, images - becomes a Grid, and
 * ui_grid() draws any Grid, so the presenter does not care where art came from.
 *
 * ANSI art.  One small state machine handles both worlds:
 *
 *  - Classic DOS .ANS files: bytes are IBM code page 437 (the ░▒▓█ ╔═╗ blocks of
 *    BBS art), lines wrap automatically at 80 columns (or the width given in the
 *    file's SAUCE record), the default colours are light grey on black, bold
 *    means bright foreground and blink means bright background ("iCE colours").
 *  - Modern UTF-8 output (from tools such as chafa, toilet, lolcat): no
 *    wrapping, any width, 256-colour and 24-bit SGR codes.  24-bit colours are
 *    reduced to the nearest of the 256.
 *
 * Plain ASCII art is simply ANSI art without escapes, so it uses the same parser.
 * Cursor movement codes (CUU/CUD/CUF/CUB/CUP, save/restore) are honoured since
 * animated or hand-positioned art relies on them.
 *
 * Images.  Rather than link libpng/libjpeg, images are decoded by ffmpeg (or
 * ImageMagick) into a PPM stream read through a pipe; PPM/PGM files are read
 * directly.  Three renderings are offered:
 *
 * @verbatim
 *     blocks  "▀" with fg = upper pixel and bg = lower pixel: two pixels per cell,
 *             the most detailed colour picture a text terminal can show
 *     ascii   brightness ramp " .:-=+*#%@" coloured by hue
 *     mono    brightness ramp only (Linux console, printing, screen readers)
 * @endverbatim
 *
 * Character cells are about twice as tall as wide, so the ascii modes squash the
 * image vertically by half to keep its aspect ratio.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "grid.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ grid */

/**
 * Name:        grid_new
 *
 * @brief       Allocate a grid with default-coloured empty cells.
 *
 * Inputs:
 * @param[in]     w          initial width.
 * @param[in]     h          initial height.
 *
 * Outputs:
 * @return       New grid.
 */
Grid *grid_new(int w, int h)
{
    Grid *g = xcalloc(1, sizeof *g);
    g->w = w > 0 ? w : 1;
    g->h = h > 0 ? h : 0;
    g->cap_h = h > 16 ? h : 16;
    g->c = xcalloc((size_t)(g->w * g->cap_h), sizeof(GCell));
    for (int i = 0; i < g->w * g->cap_h; i++)
        g->c[i].fg = g->c[i].bg = -1;
    return g;
}

/**
 * Name:        grid_free
 *
 * @brief       Free a grid.
 *
 * Inputs:
 * @param[in]     g          grid (may be NULL).
 *
 * Outputs:
 * @return       Nothing.
 */
void grid_free(Grid *g)
{
    if (!g)
        return;
    free(g->c);
    free(g);
}

/**
 * Name:        grid_resize
 *
 * @brief       Reallocate the cell array, preserving existing content.
 *
 * Inputs:
 * @param[in,out] g          grid.
 * @param[in]     w          new width.
 * @param[in]     caph       new row capacity.
 *
 * Outputs:
 *                g          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void grid_resize(Grid *g, int w, int caph)
{
    GCell *n = xcalloc((size_t)(w * caph), sizeof(GCell));
    for (int i = 0; i < w * caph; i++)
        n[i].fg = n[i].bg = -1;
    for (int y = 0; y < g->h && y < caph; y++)
        for (int x = 0; x < g->w && x < w; x++)
            n[y * w + x] = g->c[y * g->w + x];
    free(g->c);
    g->c = n;
    g->w = w;
    g->cap_h = caph;
}

/**
 * Name:        grid_at
 *
 * @brief       Address of a cell, growing the grid as needed.
 *
 * Description: Lets the ANSI parser write anywhere the cursor goes without knowing the final
 *              size in advance.
 *
 * Inputs:
 * @param[in,out] g          grid.
 * @param[in]     x          column (negative clamps to 0).
 * @param[in]     y          row (negative clamps to 0).
 *
 * Outputs:
 *                g          (updated in place, see Inputs)
 * @return       Pointer to the cell.
 */
GCell *grid_at(Grid *g, int x, int y)
{
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    if (x >= g->w || y >= g->cap_h)
    {
        int nw = x >= g->w ? x + 1 + (x + 1) / 2 : g->w;
        int nh = y >= g->cap_h ? (y + 1) * 2 : g->cap_h;
        if (x < g->w)
            nw = g->w;
        grid_resize(g, nw, nh);
    }
    if (y >= g->h)
        g->h = y + 1;
    return &g->c[y * g->w + x];
}

/**
 * Name:        grid_trim
 *
 * @brief       Shrink a grid to its visible content.
 *
 * Description: Removes trailing empty columns and rows so art can be centred on its real size.
 *
 * Inputs:
 * @param[in,out] g          grid.
 *
 * Outputs:
 *                g          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void grid_trim(Grid *g)
{
    int maxx = 0;
    for (int y = 0; y < g->h; y++)
        for (int x = 0; x < g->w; x++)
        {
            GCell *c = &g->c[y * g->w + x];
            if ((c->ch && c->ch != ' ') || c->bg >= 0)
                if (x + 1 > maxx)
                    maxx = x + 1;
        }
    /* trailing empty rows */
    while (g->h > 0)
    {
        int empty = 1;
        for (int x = 0; x < g->w; x++)
        {
            GCell *c = &g->c[(g->h - 1) * g->w + x];
            if ((c->ch && c->ch != ' ') || (c->bg >= 0 && c->bg != 0))
            {
                empty = 0;
                break;
            }
        }
        if (!empty)
            break;
        g->h--;
    }
    if (maxx > 0 && maxx < g->w)
        grid_resize(g, maxx, g->cap_h);
}

/* ------------------------------------------------------------------ ANSI */

static const uint16_t cp437_hi[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF,
    0x00EE, 0x00EC, 0x00C4, 0x00C5, 0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9,
    0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192, 0x00E1, 0x00ED, 0x00F3, 0x00FA,
    0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557,
    0x255D, 0x255C, 0x255B, 0x2510, 0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F,
    0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559,
    0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4,
    0x221E, 0x03C6, 0x03B5, 0x2229, 0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248,
    0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0};

/**
 * Name:        rgb_to_256
 *
 * @brief       Nearest xterm-256 colour index for an RGB value.
 *
 * Description: Compares the closest entry of the 6x6x6 colour cube with the closest of the 24
 *              grey levels and picks the nearer one.
 *
 * Inputs:
 * @param[in]     r          red 0-255.
 * @param[in]     g          green 0-255.
 * @param[in]     b          blue 0-255.
 *
 * Outputs:
 * @return       Palette index 16-255.
 */
int rgb_to_256(int r, int g, int b)
{
    static const int lv[6] = {0, 95, 135, 175, 215, 255};
#define Q(v) ((v) < 48 ? 0 : (v) < 115 ? 1 : ((v) - 35) / 40)
    int qr = Q(r), qg = Q(g), qb = Q(b);
#undef Q
    int cr = lv[qr], cg = lv[qg], cb = lv[qb];
    int avg = (r + g + b) / 3;
    int gi = avg > 238 ? 23 : (avg < 8 ? 0 : (avg - 8) / 10);
    int gv = 8 + gi * 10;
    long dc = (long)(cr - r) * (cr - r) + (long)(cg - g) * (cg - g) + (long)(cb - b) * (cb - b);
    long dg = (long)(gv - r) * (gv - r) + (long)(gv - g) * (gv - g) + (long)(gv - b) * (gv - b);
    if (dg < dc)
        return 232 + gi;
    return 16 + 36 * qr + 6 * qg + qb;
}

typedef struct
{
    int x, y, sx, sy;
    int fg, bg, bold, blink, rev, under;
    int width; /* auto-wrap column for CP437 art; 0 = none */
    int deffg, defbg;
} AState;

/**
 * Name:        sgr
 *
 * @brief       Apply an SGR (Select Graphic Rendition, "ESC [ ... m") sequence.
 *
 * Inputs:
 * @param[in,out] s          parser state.
 * @param[in]     p          numeric parameters.
 * @param[in]     n          number of parameters (0 means reset).
 *
 * Outputs:
 *                s          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void sgr(AState *s, int *p, int n)
{
    if (n == 0)
    {
        p[0] = 0;
        n = 1;
    }
    for (int i = 0; i < n; i++)
    {
        int v = p[i];
        if (v == 0)
        {
            s->fg = s->deffg;
            s->bg = s->defbg;
            s->bold = s->blink = s->rev = s->under = 0;
        }
        else if (v == 1)
            s->bold = 1;
        else if (v == 4)
            s->under = 1;
        else if (v == 5 || v == 6)
            s->blink = 1;
        else if (v == 7)
            s->rev = 1;
        else if (v == 22)
            s->bold = 0;
        else if (v == 24)
            s->under = 0;
        else if (v == 25)
            s->blink = 0;
        else if (v == 27)
            s->rev = 0;
        else if (v >= 30 && v <= 37)
            s->fg = v - 30;
        else if (v == 39)
            s->fg = s->deffg;
        else if (v >= 40 && v <= 47)
            s->bg = v - 40;
        else if (v == 49)
            s->bg = s->defbg;
        else if (v >= 90 && v <= 97)
            s->fg = v - 90 + 8;
        else if (v >= 100 && v <= 107)
            s->bg = v - 100 + 8;
        else if ((v == 38 || v == 48) && i + 2 < n && p[i + 1] == 5)
        {
            if (v == 38)
                s->fg = p[i + 2];
            else
                s->bg = p[i + 2];
            i += 2;
        }
        else if ((v == 38 || v == 48) && i + 4 < n && p[i + 1] == 2)
        {
            int c = rgb_to_256(p[i + 2], p[i + 3], p[i + 4]);
            if (v == 38)
                s->fg = c;
            else
                s->bg = c;
            i += 4;
        }
    }
}

/**
 * Name:        put
 *
 * @brief       Write one character at the cursor and advance it.
 *
 * Description: Bold and blink are turned into bright colours here, and reverse video swaps
 *              foreground and background.
 *
 * Inputs:
 * @param[in,out] g          grid.
 * @param[in,out] s          parser state.
 * @param[in]     ch         code point.
 *
 * Outputs:
 *                g          (updated in place, see Inputs)
 *                s          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void put(Grid *g, AState *s, uint32_t ch)
{
    if (s->width && s->x >= s->width)
    {
        s->x = 0;
        s->y++;
    }
    GCell *c = grid_at(g, s->x, s->y);
    int fg = s->fg, bg = s->bg;
    if (s->bold && fg >= 0 && fg < 8)
        fg += 8;
    if (s->blink && bg >= 0 && bg < 8)
        bg += 8; /* iCE colours */
    if (s->rev)
    {
        int t = fg;
        fg = bg < 0 ? 0 : bg;
        bg = t < 0 ? 7 : t;
    }
    c->ch = ch;
    c->fg = (short)fg;
    c->bg = (short)bg;
    c->attr = (unsigned char)((s->bold && s->fg >= 8 ? GA_BOLD : 0) | (s->under ? GA_UNDER : 0));
    s->x++;
}

/**
 * Name:        grid_from_text
 *
 * @brief       Parse text or ANSI art into a grid.
 *
 * Description: Detects CP437 (invalid UTF-8) automatically, honours SAUCE width and the DOS
 *              end-of-file character 0x1A.  See the file overview for the two dialects handled.
 *
 * Inputs:
 * @param[in]     data       file contents.
 * @param[in]     len        number of bytes.
 * @param[in]     force_cp437 non-zero to treat bytes as CP437 even if they are valid UTF-8.
 *
 * Outputs:
 * @return       New grid.
 */
Grid *grid_from_text(const char *data, size_t len, int force_cp437)
{
    /* SAUCE record (last 128 bytes) gives the intended width for .ans files */
    int sauce_w = 0;
    if (len >= 128 && memcmp(data + len - 128, "SAUCE00", 7) == 0)
    {
        const unsigned char *sr = (const unsigned char *)data + len - 128;
        if (sr[94] == 1)
            sauce_w = sr[96] | (sr[97] << 8); /* DataType character: TInfo1 */
        len -= 128;
    }
    const char *eof = memchr(data, 0x1A, len);
    if (eof)
        len = (size_t)(eof - data);

    int cp437 = force_cp437 || !utf8_valid(data, len);
    AState s;
    memset(&s, 0, sizeof s);
    s.deffg = cp437 ? 7 : -1;
    s.defbg = cp437 ? 0 : -1;
    s.fg = s.deffg;
    s.bg = s.defbg;
    s.width = cp437 ? (sauce_w > 0 ? sauce_w : 80) : 0;
    Grid *g = grid_new(s.width ? s.width : 80, 25);
    g->h = 0;

    /*
     * Main loop: one byte (CP437) or one UTF-8 sequence at a time.  CSI
     * sequences "ESC [ params cmd" update colours or move the cursor; other
     * characters are written at the cursor, which then advances.
     */
    size_t i = 0;
    while (i < len)
    {
        unsigned char c = (unsigned char)data[i];
        if (c == 0x1B && i + 1 < len && data[i + 1] == '[')
        {
            i += 2;
            int p[16], np = 0, cur = 0, have = 0;
            char priv = 0;
            if (i < len && (data[i] == '?' || data[i] == '='))
                priv = data[i++];
            while (i < len)
            {
                char d = data[i];
                if (isdigit((unsigned char)d))
                {
                    cur = cur * 10 + (d - '0');
                    have = 1;
                    i++;
                }
                else if (d == ';')
                {
                    if (np < 16)
                        p[np++] = cur;
                    cur = 0;
                    have = 0;
                    i++;
                }
                else
                    break;
            }
            if (have || np)
            {
                if (np < 16)
                    p[np++] = cur;
            }
            if (i >= len)
                break;
            char cmd = data[i++];
            int n1 = np ? p[0] : 0, n = n1 ? n1 : 1;
            (void)priv;
            switch (cmd)
            {
            case 'm':
                sgr(&s, p, np);
                break;
            case 'A':
                s.y -= n;
                if (s.y < 0)
                    s.y = 0;
                break;
            case 'B':
                s.y += n;
                break;
            case 'C':
                s.x += n;
                if (s.width && s.x > s.width)
                    s.x = s.width;
                break;
            case 'D':
                s.x -= n;
                if (s.x < 0)
                    s.x = 0;
                break;
            case 'E':
                s.y += n;
                s.x = 0;
                break;
            case 'F':
                s.y -= n;
                if (s.y < 0)
                    s.y = 0;
                s.x = 0;
                break;
            case 'G':
                s.x = n - 1;
                break;
            case 'H':
            case 'f':
                s.y = (np >= 1 && p[0]) ? p[0] - 1 : 0;
                s.x = (np >= 2 && p[1]) ? p[1] - 1 : 0;
                break;
            case 'J':
                if (n1 == 2)
                {
                    g->h = 0;
                    for (int k = 0; k < g->w * g->cap_h; k++)
                    {
                        g->c[k].ch = 0;
                        g->c[k].fg = g->c[k].bg = -1;
                    }
                    s.x = s.y = 0;
                }
                break;
            case 's':
                s.sx = s.x;
                s.sy = s.y;
                break;
            case 'u':
                s.x = s.sx;
                s.y = s.sy;
                break;
            default:
                break; /* K, h, l, t ... ignored */
            }
            continue;
        }
        if (c == 0x1B)
        {
            i++;
            continue;
        }
        if (c == '\r')
        {
            s.x = 0;
            i++;
            continue;
        }
        if (c == '\n')
        {
            s.x = 0;
            s.y++;
            i++;
            continue;
        }
        if (c == '\t')
        {
            int nx = (s.x / 8 + 1) * 8;
            while (s.x < nx)
                put(g, &s, ' ');
            i++;
            continue;
        }
        if (c < 0x20)
        {
            i++;
            continue;
        }
        uint32_t cp;
        if (cp437)
        {
            cp = c < 0x80 ? c : cp437_hi[c - 0x80];
            i++;
        }
        else
        {
            int k = utf8_decode(data + i, &cp);
            i += (size_t)(k ? k : 1);
        }
        put(g, &s, cp);
    }
    grid_trim(g);
    return g;
}

/**
 * Name:        grid_load_art
 *
 * @brief       Load an art file into a grid.
 *
 * Description: A pure-ASCII .ans file is still treated as DOS art (80-column wrap, grey on
 *              black), because that is what its author saw.
 *
 * Inputs:
 * @param[in]     path       art file.
 *
 * Outputs:
 * @return       New grid, or NULL if unreadable.
 */
Grid *grid_load_art(const char *path)
{
    size_t len;
    char *data = read_file(path, &len);
    if (!data)
        return NULL;
    /* invalid UTF-8 is treated as CP437 automatically; a pure-ASCII .ans file is
       still classic DOS art (80 column wrap, light grey on black) */
    int ascii_only = 1;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)data[i] >= 0x80)
        {
            ascii_only = 0;
            break;
        }
    Grid *g = grid_from_text(data, len, ends_with_ci(path, ".ans") && ascii_only);
    free(data);
    return g;
}

/**
 * Name:        grid_is_image
 *
 * @brief       Whether a file name is a picture format.
 *
 * Inputs:
 * @param[in]     p          path.
 *
 * Outputs:
 * @return       1 for png jpg gif bmp webp ppm ..., else 0.
 */
int grid_is_image(const char *p)
{
    static const char *ext[] = {".png", ".jpg", ".jpeg", ".gif",  ".bmp", ".webp", ".ppm",
                                ".pgm", ".pnm", ".tif",  ".tiff", ".ico", ".avif", NULL};
    for (int i = 0; ext[i]; i++)
        if (ends_with_ci(p, ext[i]))
            return 1;
    return 0;
}

/**
 * Name:        grid_is_art
 *
 * @brief       Whether a file name is an ANSI/ASCII art format.
 *
 * Inputs:
 * @param[in]     p          path.
 *
 * Outputs:
 * @return       1 for .ans .ansi .asc .art .nfo .diz .ascii, else 0.
 */
int grid_is_art(const char *p)
{
    static const char *ext[] = {".ans", ".ansi", ".asc", ".art", ".nfo", ".diz", ".ascii", NULL};
    for (int i = 0; ext[i]; i++)
        if (ends_with_ci(p, ext[i]))
            return 1;
    return 0;
}

/* ------------------------------------------------------------------ images */

typedef struct
{
    int w, h;
    unsigned char *rgb;
} Img;

/**
 * Name:        ppm_token
 *
 * @brief       Read one number from a PNM header or ASCII body, skipping comments.
 *
 * Inputs:
 * @param[in]     fp         input stream.
 *
 * Outputs:
 * @return       The number, or -1 at end of file.
 */
static int ppm_token(FILE *fp)
{
    int c, v = 0;
    do
    {
        c = fgetc(fp);
        if (c == '#')
            while (c != '\n' && c != EOF)
                c = fgetc(fp);
    } while (c != EOF && isspace(c));
    if (c == EOF)
        return -1;
    while (c != EOF && isdigit(c))
    {
        v = v * 10 + (c - '0');
        c = fgetc(fp);
    }
    return v;
}

/**
 * Name:        read_pnm
 *
 * @brief       Read a P2/P3/P5/P6 image into RGB.
 *
 * Inputs:
 * @param[in]     fp         input stream.
 *
 * Outputs:
 * @param[out]    im         receives size and pixels.
 * @return       0 on success, -1 for an unsupported or oversized file.
 */
static int read_pnm(FILE *fp, Img *im)
{
    int m1 = fgetc(fp), m2 = fgetc(fp);
    if (m1 != 'P' || (m2 != '6' && m2 != '5' && m2 != '3' && m2 != '2'))
        return -1;
    int w = ppm_token(fp), h = ppm_token(fp), maxv = ppm_token(fp);
    if (w <= 0 || h <= 0 || maxv <= 0 || (long)w * h > 50000000L)
        return -1;
    im->w = w;
    im->h = h;
    im->rgb = xmalloc((size_t)w * (size_t)h * 3);
    for (long i = 0; i < (long)w * h; i++)
    {
        int r, g, b;
        if (m2 == '6')
        {
            r = fgetc(fp);
            g = fgetc(fp);
            b = fgetc(fp);
        }
        else if (m2 == '5')
        {
            r = g = b = fgetc(fp);
        }
        else if (m2 == '3')
        {
            r = ppm_token(fp);
            g = ppm_token(fp);
            b = ppm_token(fp);
        }
        else
        {
            r = g = b = ppm_token(fp);
        }
        if (b < 0 || r < 0)
            break;
        if (maxv != 255)
        {
            r = r * 255 / maxv;
            g = g * 255 / maxv;
            b = b * 255 / maxv;
        }
        im->rgb[i * 3] = (unsigned char)r;
        im->rgb[i * 3 + 1] = (unsigned char)g;
        im->rgb[i * 3 + 2] = (unsigned char)b;
    }
    return 0;
}

/**
 * Name:        scale_fit
 *
 * @brief       Scale an image to fit a box, keeping its aspect ratio.
 *
 * Description: Each output pixel averages the source pixels it covers, which looks much better
 *              than nearest-neighbour when shrinking a photo to 80 columns.
 *
 * Inputs:
 * @param[in]     src        source image.
 * @param[in]     tw         maximum width.
 * @param[in]     th         maximum height.
 * @param[in]     yscale     vertical aspect factor (0.5 for one pixel per character cell).
 *
 * Outputs:
 * @return       New image (caller frees .rgb).
 */
static Img scale_fit(const Img *src, int tw, int th, double yscale)
{
    double sw = src->w, sh = src->h * yscale;
    double k = tw / sw;
    if (sh * k > th)
        k = th / sh;
    Img d;
    d.w = (int)(sw * k);
    d.h = (int)(sh * k);
    if (d.w < 1)
        d.w = 1;
    if (d.h < 1)
        d.h = 1;
    d.rgb = xmalloc((size_t)d.w * (size_t)d.h * 3);
    for (int y = 0; y < d.h; y++)
        for (int x = 0; x < d.w; x++)
        {
            /* box average for nicer down-scaling */
            int x0 = (int)((double)x * src->w / d.w), x1 = (int)((double)(x + 1) * src->w / d.w);
            int y0 = (int)((double)y * src->h / d.h), y1 = (int)((double)(y + 1) * src->h / d.h);
            if (x1 <= x0)
                x1 = x0 + 1;
            if (y1 <= y0)
                y1 = y0 + 1;
            long r = 0, g = 0, b = 0, n = 0;
            for (int yy = y0; yy < y1 && yy < src->h; yy++)
                for (int xx = x0; xx < x1 && xx < src->w; xx++)
                {
                    const unsigned char *p = src->rgb + ((size_t)yy * src->w + xx) * 3;
                    r += p[0];
                    g += p[1];
                    b += p[2];
                    n++;
                }
            if (!n)
                n = 1;
            unsigned char *q = d.rgb + ((size_t)y * d.w + x) * 3;
            q[0] = (unsigned char)(r / n);
            q[1] = (unsigned char)(g / n);
            q[2] = (unsigned char)(b / n);
        }
    return d;
}

/**
 * Name:        load_image_rgb
 *
 * @brief       Decode any image file to RGB.
 *
 * Description: PNM is read natively; other formats are piped through ffmpeg, `magick` or
 *              `convert`, pre-shrunk to at most 800 pixels wide for speed.  Decoder errors go
 *              to the log.
 *
 * Inputs:
 * @param[in]     path       image file.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    im         receives the image.
 * @param[out]    err        receives an error message.
 * @return       0 on success, -1 on failure.
 */
static int load_image_rgb(const char *path, Img *im, char *err, size_t errlen)
{
    FILE *fp = NULL;
    int via_pipe = 0;
    if (ends_with_ci(path, ".ppm") || ends_with_ci(path, ".pgm") || ends_with_ci(path, ".pnm"))
    {
        fp = fopen(path, "rb");
    }
    else
    {
        char *q = shell_quote(path);
        char *cmd = NULL;
        /* decode at most ~800px wide: plenty for a terminal, keeps it fast */
        if (have_prog("ffmpeg"))
            cmd = xasprintf("ffmpeg -v error -i %s -frames:v 1 -vf \"scale='min(800,iw)':-2\" "
                            "-f image2pipe -vcodec ppm - 2>>%s",
                            q, log_path());
        else if (have_prog("magick"))
            cmd = xasprintf("magick %s[0] -resize '800>' ppm:- 2>>%s", q, log_path());
        else if (have_prog("convert"))
            cmd = xasprintf("convert %s[0] -resize '800>' ppm:- 2>>%s", q, log_path());
        free(q);
        if (!cmd)
        {
            snprintf(err, errlen, "install ffmpeg or ImageMagick to show %s", path_ext(path));
            return -1;
        }
        fp = popen(cmd, "r");
        free(cmd);
        via_pipe = 1;
    }
    if (!fp)
    {
        snprintf(err, errlen, "cannot open image");
        return -1;
    }
    int r = read_pnm(fp, im);
    if (via_pipe)
        pclose(fp);
    else
        fclose(fp);
    if (r != 0)
    {
        snprintf(err, errlen, "cannot decode image (see %s)", log_path());
        return -1;
    }
    return 0;
}

/**
 * Name:        grid_load_image
 *
 * @brief       Convert an image into a grid of the requested style and size.
 *
 * Inputs:
 * @param[in]     path       image file.
 * @param[in]     maxw       maximum columns.
 * @param[in]     maxh       maximum rows.
 * @param[in]     mode       "blocks", "ascii" or "mono".
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message.
 * @return       New grid, or NULL on failure.
 */
Grid *grid_load_image(const char *path, int maxw, int maxh, const char *mode, char *err,
                      size_t errlen)
{
    Img src;
    if (load_image_rgb(path, &src, err, errlen) != 0)
        return NULL;
    if (maxw < 2)
        maxw = 2;
    if (maxh < 2)
        maxh = 2;
    Grid *g;
    if (!strcmp(mode, "blocks"))
    {
        /* each cell = 2 vertical pixels: upper half block, fg = top, bg = bottom */
        Img d = scale_fit(&src, maxw, maxh * 2, 1.0);
        int rows = (d.h + 1) / 2;
        g = grid_new(d.w, rows);
        for (int y = 0; y < rows; y++)
            for (int x = 0; x < d.w; x++)
            {
                const unsigned char *t = d.rgb + ((size_t)(2 * y) * d.w + x) * 3;
                const unsigned char *b =
                    (2 * y + 1 < d.h) ? d.rgb + ((size_t)(2 * y + 1) * d.w + x) * 3 : t;
                GCell *c = grid_at(g, x, y);
                c->ch = 0x2580;
                c->fg = (short)rgb_to_256(t[0], t[1], t[2]);
                c->bg = (short)rgb_to_256(b[0], b[1], b[2]);
            }
        free(d.rgb);
    }
    else
    {
        /* character cells are about twice as tall as wide */
        static const char *ramp = " .:-=+*#%@";
        int nr = (int)strlen(ramp);
        Img d = scale_fit(&src, maxw, maxh, 0.5);
        g = grid_new(d.w, d.h);
        int color = strcmp(mode, "mono") != 0;
        for (int y = 0; y < d.h; y++)
            for (int x = 0; x < d.w; x++)
            {
                const unsigned char *p = d.rgb + ((size_t)y * d.w + x) * 3;
                int lum = (p[0] * 299 + p[1] * 587 + p[2] * 114) / 1000;
                GCell *c = grid_at(g, x, y);
                c->ch = (uint32_t)ramp[lum * (nr - 1) / 255];
                if (color)
                {
                    /* brighten so dark pixels still show their hue */
                    int m = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
                    int k = m ? 255 * 100 / m : 100;
                    if (k > 300)
                        k = 300;
                    int r = p[0] * k / 100, gg = p[1] * k / 100, b = p[2] * k / 100;
                    c->fg = (short)rgb_to_256(r > 255 ? 255 : r, gg > 255 ? 255 : gg,
                                              b > 255 ? 255 : b);
                }
            }
        free(d.rgb);
    }
    free(src.rgb);
    return g;
}

/* ------------------------------------------------------------------ dump */

/**
 * Name:        grid_print
 *
 * @brief       Print a grid to a terminal with 256-colour escape codes.
 *
 * Description: Used by `cursespp ansi FILE`, which doubles as a CP437-to-UTF-8 ANSI converter:
 *              redirect the output to a file.
 *
 * Inputs:
 * @param[in]     g          grid.
 * @param[in]     fp         output stream.
 *
 * Outputs:
 * @return       Nothing.
 */
void grid_print(const Grid *g, FILE *fp)
{
    for (int y = 0; y < g->h; y++)
    {
        int lf = -2, lb = -2;
        for (int x = 0; x < g->w; x++)
        {
            const GCell *c = &g->c[y * g->w + x];
            if (c->fg != lf || c->bg != lb)
            {
                fputs("\033[0", fp);
                if (c->fg >= 0)
                    fprintf(fp, ";38;5;%d", c->fg);
                if (c->bg >= 0)
                    fprintf(fp, ";48;5;%d", c->bg);
                fputc('m', fp);
                lf = c->fg;
                lb = c->bg;
            }
            char buf[4];
            int n = utf8_encode(c->ch ? c->ch : ' ', buf);
            fwrite(buf, 1, (size_t)n, fp);
        }
        fputs("\033[0m\n", fp);
    }
}
