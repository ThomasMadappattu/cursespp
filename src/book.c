/**
 * @file    book.c
 *
 * Books: Project Gutenberg plain text, EPUB, HTML and Markdown.
 *
 * Every format is reduced to a Book = title, author and a list of Chapters, each
 * chapter holding styled text (doc.h).  The reader never sees the original format.
 *
 * Plain text (the Gutenberg path) needs the most care:
 *
 *  - Encoding: valid UTF-8 is used as is; anything else is treated as Latin-1 /
 *    Windows-1252, which covers older Gutenberg files.
 *  - Boiler-plate: the licence header and footer are cut at the
 *    "*** START OF ..." / "*** END OF ..." markers; "Title:" and "Author:" are
 *    read from the header.
 *  - Reflow: Gutenberg hard-wraps prose at ~70 columns.  Paragraphs are
 *    separated by blank lines, so lines inside a paragraph are joined and then
 *    re-wrapped to the screen.  Poetry, tables and contents lists must NOT be
 *    joined; a paragraph is kept verbatim when a non-final line is short (< 45
 *    columns) or lines are indented, which is how such passages look in the files.
 *  - Chapters: a short paragraph starting with CHAPTER, BOOK, PART, ACT,
 *    STAVE, LETTER... or a lone Roman numeral begins a new chapter.  The table of
 *    contents near the start produces a burst of headings with no text between
 *    them; such "tiny chapters" (< 250 bytes) are merged backwards so the TOC
 *    stays clean.
 *
 * EPUB follows the standard path: META-INF/container.xml names the OPF package;
 * the OPF gives title/author (dc:title, dc:creator), the manifest (id -> file)
 * and the spine (reading order).  Chapter names come from the EPUB 3 nav document
 * or the EPUB 2 NCX, falling back to the first heading in the chapter.  Pages
 * without words (cover images) are skipped.
 *
 * HTML is converted by a small streaming tag scanner (html_to_styled), not a full
 * parser: it only needs block structure (p, h1-h6, li, pre, blockquote, br, hr)
 * and entity decoding, and it tolerates the sloppy markup found in the wild.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "book.h"
#include "doc.h"
#include "zip.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/**
 * Name:        book_is_book
 *
 * @brief       Test whether a file name looks like a readable book.
 *
 * Inputs:
 * @param[in]     p          path or file name.
 *
 * Outputs:
 * @return       1 for .txt .epub .html .htm .xhtml .md, else 0.
 */
int book_is_book(const char *p)
{
    return ends_with_ci(p, ".txt") || ends_with_ci(p, ".epub") || ends_with_ci(p, ".html") ||
           ends_with_ci(p, ".htm") || ends_with_ci(p, ".xhtml") || ends_with_ci(p, ".md");
}

/**
 * Name:        add_chapter
 *
 * @brief       Append a chapter to a book.
 *
 * Inputs:
 * @param[in,out] b          book.
 * @param[in]     title      heap string, ownership passes to the book.
 * @param[in]     text       heap styled text, ownership passes to the book.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void add_chapter(Book *b, char *title, char *text)
{
    b->ch = xrealloc(b->ch, sizeof(Chapter) * (size_t)(b->n + 1));
    b->ch[b->n].title = title;
    b->ch[b->n].text = text;
    b->n++;
}

/**
 * Name:        book_free
 *
 * @brief       Free a book and all of its chapters.
 *
 * Inputs:
 * @param[in]     b          book (may be NULL).
 *
 * Outputs:
 * @return       Nothing.
 */
void book_free(Book *b)
{
    if (!b)
        return;
    for (int i = 0; i < b->n; i++)
    {
        free(b->ch[i].title);
        free(b->ch[i].text);
    }
    free(b->ch);
    free(b->path);
    free(b->title);
    free(b->author);
    free(b->format);
    free(b);
}

/* ===================================================================== entities */

typedef struct
{
    const char *n;
    uint32_t cp;
} Ent;
static const Ent ents[] = {
    {"amp", '&'},       {"lt", '<'},        {"gt", '>'},       {"quot", '"'},
    {"apos", '\''},     {"nbsp", ' '},      {"mdash", 0x2014}, {"ndash", 0x2013},
    {"hellip", 0x2026}, {"lsquo", 0x2018},  {"rsquo", 0x2019}, {"ldquo", 0x201C},
    {"rdquo", 0x201D},  {"sbquo", 0x201A},  {"bdquo", 0x201E}, {"copy", 0xA9},
    {"reg", 0xAE},      {"trade", 0x2122},  {"deg", 0xB0},     {"middot", 0xB7},
    {"bull", 0x2022},   {"laquo", 0xAB},    {"raquo", 0xBB},   {"times", 0xD7},
    {"divide", 0xF7},   {"frac12", 0xBD},   {"frac14", 0xBC},  {"frac34", 0xBE},
    {"sect", 0xA7},     {"para", 0xB6},     {"pound", 0xA3},   {"cent", 0xA2},
    {"yen", 0xA5},      {"euro", 0x20AC},   {"shy", 0},        {"zwnj", 0},
    {"zwj", 0},         {"thinsp", ' '},    {"ensp", ' '},     {"emsp", ' '},
    {"dagger", 0x2020}, {"Dagger", 0x2021}, {"prime", 0x2032}, {"Prime", 0x2033},
    {"larr", 0x2190},   {"rarr", 0x2192},   {"iexcl", 0xA1},   {"iquest", 0xBF},
    {"szlig", 0xDF},    {"aelig", 0xE6},    {"AElig", 0xC6},   {"oelig", 0x153},
    {"OElig", 0x152},   {"ordf", 0xAA},     {"ordm", 0xBA},    {"plusmn", 0xB1},
    {"sup2", 0xB2},     {"sup3", 0xB3},     {"micro", 0xB5},   {"oslash", 0xF8},
    {"Oslash", 0xD8},   {"eth", 0xF0},      {"thorn", 0xFE},   {"alpha", 0x3B1},
    {"beta", 0x3B2},    {"pi", 0x3C0},      {NULL, 0}};

/**
 * Name:        accented
 *
 * @brief       Decode accented-letter entity names such as eacute or Ouml.
 *
 * Description: Rather than list every Latin-1 entity, the name is split into a letter and an
 *              accent suffix (acute, grave, circ, uml, tilde, cedil, ring) and looked up in a
 *              small table.  Upper case is derived by subtracting 0x20, which holds across the
 *              Latin-1 letter block.
 *
 * Inputs:
 * @param[in]     name       entity name without & and ;.
 *
 * Outputs:
 * @return       Code point, or 0 if not recognised.
 */
static uint32_t accented(const char *name)
{
    /* e.g. eacute, Agrave, ouml, ccedil, ntilde, aring */
    static const struct
    {
        const char *suffix;
        const char *letters;
        uint16_t cps[6];
    } acc[] = {
        {"acute", "aeiouy", {0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xFD}},
        {"grave", "aeiou", {0xE0, 0xE8, 0xEC, 0xF2, 0xF9, 0}},
        {"circ", "aeiou", {0xE2, 0xEA, 0xEE, 0xF4, 0xFB, 0}},
        {"uml", "aeiouy", {0xE4, 0xEB, 0xEF, 0xF6, 0xFC, 0xFF}},
        {"tilde", "ano", {0xE3, 0xF1, 0xF5, 0, 0, 0}},
        {"cedil", "c", {0xE7, 0, 0, 0, 0, 0}},
        {"ring", "a", {0xE5, 0, 0, 0, 0, 0}},
    };
    char l = name[0];
    int upper = isupper((unsigned char)l);
    for (size_t i = 0; i < sizeof acc / sizeof acc[0]; i++)
    {
        if (strcmp(name + 1, acc[i].suffix) != 0)
            continue;
        const char *pos = strchr(acc[i].letters, tolower((unsigned char)l));
        if (!pos || !l)
            return 0;
        uint32_t cp = acc[i].cps[pos - acc[i].letters];
        if (upper && cp != 0xFF)
            cp -= 0x20;
        return cp;
    }
    return 0;
}

/**
 * Name:        add_decoded
 *
 * @brief       Append text to a buffer, decoding HTML entities.
 *
 * Description: Handles named entities from the table, accented letters and numeric &#N; / &#xH;
 *              forms.  Unknown entities are copied literally so nothing is lost.  Soft hyphens
 *              and zero-width joiners are dropped.
 *
 * Inputs:
 * @param[in,out] b          destination buffer.
 * @param[in]     s          start of the text.
 * @param[in]     n          length in bytes.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void add_decoded(Str *b, const char *s, size_t n)
{
    const char *end = s + n;
    while (s < end)
    {
        if (*s == '&')
        {
            const char *semi = memchr(s, ';', (size_t)(end - s) < 12 ? (size_t)(end - s) : 12);
            if (semi)
            {
                char name[16];
                size_t nl = (size_t)(semi - s - 1);
                if (nl < sizeof name)
                {
                    memcpy(name, s + 1, nl);
                    name[nl] = 0;
                    uint32_t cp = 0xFFFFFFFF;
                    if (name[0] == '#')
                    {
                        cp = (name[1] == 'x' || name[1] == 'X')
                                 ? (uint32_t)strtoul(name + 2, NULL, 16)
                                 : (uint32_t)strtoul(name + 1, NULL, 10);
                        if (cp == 0xA0)
                            cp = ' ';
                        if (cp == 0xAD)
                            cp = 0;
                    }
                    else
                    {
                        for (const Ent *e = ents; e->n; e++)
                            if (!strcmp(e->n, name))
                            {
                                cp = e->cp;
                                break;
                            }
                        if (cp == 0xFFFFFFFF)
                        {
                            uint32_t a = accented(name);
                            if (a)
                                cp = a;
                        }
                    }
                    if (cp != 0xFFFFFFFF)
                    {
                        if (cp)
                            str_add_cp(b, cp);
                        s = semi + 1;
                        continue;
                    }
                }
            }
        }
        str_addc(b, *s++);
    }
}

/* ===================================================================== HTML */

typedef struct
{
    Str out, cur;
    char style;   /* current block style */
    int newblock; /* next emitted line starts a block (upper case) */
    int pre, skip, quote, listdepth;
} H2T;

/**
 * Name:        h_flush
 *
 * @brief       Emit the pending line of the HTML converter as one styled line.
 *
 * Description: The first line of a block gets the upper-case style letter, continuation lines
 *              (after <br>) the lower-case one.  Inside <pre> leading spaces are significant
 *              and kept.
 *
 * Inputs:
 * @param[in,out] h          converter state.
 *
 * Outputs:
 *                h          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void h_flush(H2T *h)
{
    /* trim */
    char *t = h->cur.s ? h->cur.s : (char *)"";
    if (!h->pre)
        while (*t == ' ')
            t++;
    size_t n = strlen(t);
    while (n && t[n - 1] == ' ')
        n--;
    if (n)
    {
        char st = h->style;
        str_addc(&h->out, h->newblock ? st : (char)tolower((unsigned char)st));
        str_addn(&h->out, t, n);
        str_addc(&h->out, '\n');
        h->newblock = 0;
    }
    h->cur.len = 0;
    if (h->cur.s)
        h->cur.s[0] = 0;
}

/**
 * Name:        h_text
 *
 * @brief       Feed character data to the HTML converter.
 *
 * Description: Outside <pre>, runs of whitespace collapse to one space as a browser would;
 *              inside <pre> newlines end lines.
 *
 * Inputs:
 * @param[in,out] h          converter state.
 * @param[in]     s          text start.
 * @param[in]     n          text length.
 *
 * Outputs:
 *                h          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void h_text(H2T *h, const char *s, size_t n)
{
    if (h->skip)
        return;
    Str d;
    str_init(&d);
    add_decoded(&d, s, n);
    if (!d.s)
        return;
    if (h->pre)
    {
        for (char *p = d.s; *p; p++)
        {
            if (*p == '\n')
            {
                h_flush(h);
                continue;
            }
            if (*p == '\r')
                continue;
            str_addc(&h->cur, *p);
        }
    }
    else
    {
        for (char *p = d.s; *p; p++)
        {
            char c = *p;
            if (c == '\n' || c == '\r' || c == '\t')
                c = ' ';
            if (c == ' ' && (h->cur.len == 0 || h->cur.s[h->cur.len - 1] == ' '))
                continue;
            str_addc(&h->cur, c);
        }
    }
    str_free(&d);
}

/**
 * Name:        tag_attr
 *
 * @brief       Read an attribute value from a tag.
 *
 * Description: The attribute name must be preceded by whitespace (or a namespace colon), so
 *              asking for "id" never matches "idref".
 *
 * Inputs:
 * @param[in]     tag        start of the tag text ("<item ...>").
 * @param[in]     n          length of the tag text.
 * @param[in]     name       attribute name, case-insensitive.
 *
 * Outputs:
 * @return       New heap string with entities decoded, or NULL if absent.
 */
static char *tag_attr(const char *tag, size_t n, const char *name)
{
    size_t nl = strlen(name);
    for (size_t i = 1; i + nl + 1 < n; i++)
    {
        if ((tag[i - 1] == ' ' || tag[i - 1] == '\t' || tag[i - 1] == '\n' || tag[i - 1] == ':') &&
            strncasecmp(tag + i, name, nl) == 0)
        {
            size_t j = i + nl;
            while (j < n && tag[j] == ' ')
                j++;
            if (j >= n || tag[j] != '=')
                continue;
            j++;
            while (j < n && tag[j] == ' ')
                j++;
            char q = tag[j];
            if (q != '"' && q != '\'')
                continue;
            size_t k = j + 1;
            while (k < n && tag[k] != q)
                k++;
            Str b;
            str_init(&b);
            add_decoded(&b, tag + j + 1, k - j - 1);
            return str_take(&b);
        }
    }
    return NULL;
}

/**
 * Name:        in_list
 *
 * @brief       Test whether a string is in a NULL-terminated list.
 *
 * Inputs:
 * @param[in]     name       string to look for.
 * @param[in]     list       NULL-terminated array of strings.
 *
 * Outputs:
 * @return       1 if present, else 0.
 */
static int in_list(const char *name, const char *const *list)
{
    for (; *list; list++)
        if (!strcmp(name, *list))
            return 1;
    return 0;
}

/**
 * Name:        h_block
 *
 * @brief       Start a new block with the given style.
 *
 * Inputs:
 * @param[in,out] h          converter state.
 * @param[in]     style      style letter for the block.
 *
 * Outputs:
 *                h          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void h_block(H2T *h, char style)
{
    h_flush(h);
    h->style = style;
    h->newblock = 1;
}

/**
 * Name:        base_style
 *
 * @brief       Style of ordinary paragraphs at the current nesting.
 *
 * Inputs:
 * @param[in]     h          converter state.
 *
 * Outputs:
 * @return       'Q' inside a blockquote, else 'P'.
 */
static char base_style(H2T *h)
{
    return h->quote ? 'Q' : 'P';
}

/**
 * Name:        html_to_styled
 *
 * @brief       Convert HTML or XHTML to styled text.
 *
 * Description: A single pass over the input: text is accumulated, tags switch the current block
 *              style.  Contents of head, script, style and svg are skipped.  Table cells are
 *              joined with " | ", images contribute their alt text and <hr> becomes a centred
 *              "* * *".
 *
 * Inputs:
 * @param[in]     html       document text.
 *
 * Outputs:
 * @return       New heap string of styled text.
 */
char *html_to_styled(const char *html)
{
    static const char *const skiptags[] = {"head", "script", "style", "title", "svg", NULL};
    static const char *const blocks[] = {"p",      "div",   "section", "article",    "header",
                                         "footer", "aside", "figure",  "figcaption", "table",
                                         "tr",     "dl",    "dt",      "dd",         "ul",
                                         "ol",     "body",  "main",    "address",    NULL};
    /*
     * State machine: `cur` collects the text of the current line, `style` is
     * the style of the current block, `newblock` says whether the next emitted
     * line opens a block (upper-case letter) or continues one after <br>.
     */
    H2T h;
    memset(&h, 0, sizeof h);
    h.style = 'P';
    h.newblock = 1;
    const char *p = html;
    while (*p)
    {
        if (*p != '<')
        {
            const char *e = strchr(p, '<');
            size_t n = e ? (size_t)(e - p) : strlen(p);
            h_text(&h, p, n);
            p += n;
            continue;
        }
        if (starts_with(p, "<!--"))
        {
            const char *e = strstr(p, "-->");
            p = e ? e + 3 : p + strlen(p);
            continue;
        }
        if (starts_with(p, "<![CDATA["))
        {
            const char *e = strstr(p, "]]>");
            size_t n = e ? (size_t)(e - p - 9) : strlen(p + 9);
            h_text(&h, p + 9, n);
            p = e ? e + 3 : p + strlen(p);
            continue;
        }
        const char *e = strchr(p, '>');
        if (!e)
            break;
        size_t tl = (size_t)(e - p + 1);
        const char *t = p + 1;
        int closing = (*t == '/');
        if (closing)
            t++;
        char name[16];
        int ni = 0;
        while (ni < 15 && (isalnum((unsigned char)t[ni]) || t[ni] == ':'))
        {
            name[ni] = (char)tolower((unsigned char)t[ni]);
            ni++;
        }
        name[ni] = 0;
        char *colon = strchr(name, ':'); /* xhtml:p, epub:... */
        const char *nm = colon ? colon + 1 : name;
        int selfclose = (tl >= 2 && p[tl - 2] == '/');

        if (in_list(nm, skiptags))
        {
            if (!selfclose)
                h.skip += closing ? -1 : 1;
            if (h.skip < 0)
                h.skip = 0;
        }
        else if (h.skip)
        {
            /* inside <head> etc. */
        }
        else if (!strcmp(nm, "br"))
        {
            h_flush(&h);
        }
        else if (!strcmp(nm, "hr"))
        {
            h_flush(&h);
            str_add(&h.out, "C* * *\n");
            h.newblock = 1;
        }
        else if (!strcmp(nm, "img") || !strcmp(nm, "image"))
        {
            char *alt = tag_attr(p, tl, "alt");
            if (alt && *alt)
            {
                str_add(&h.cur, "[");
                str_add(&h.cur, alt);
                str_add(&h.cur, "]");
            }
            free(alt);
        }
        else if (nm[0] == 'h' && nm[1] >= '1' && nm[1] <= '6' && !nm[2])
        {
            h_block(&h, closing ? base_style(&h) : 'H');
        }
        else if (!strcmp(nm, "blockquote"))
        {
            h.quote += closing ? -1 : 1;
            if (h.quote < 0)
                h.quote = 0;
            h_block(&h, base_style(&h));
        }
        else if (!strcmp(nm, "pre"))
        {
            h_block(&h, closing ? base_style(&h) : 'R');
            h.pre = !closing;
        }
        else if (!strcmp(nm, "center"))
        {
            h_block(&h, closing ? base_style(&h) : 'C');
        }
        else if (!strcmp(nm, "li"))
        {
            if (closing)
                h_block(&h, base_style(&h));
            else
            {
                h_block(&h, 'L');
                str_add(&h.cur, "• ");
            }
        }
        else if (!strcmp(nm, "td") || !strcmp(nm, "th"))
        {
            if (!closing && h.cur.len)
                str_add(&h.cur, " | ");
        }
        else if (in_list(nm, blocks))
        {
            if (h.style == 'L' && !closing && strcmp(nm, "p") == 0 && h.cur.len <= strlen("• "))
            {
                /* <li><p>text</p></li> : keep the bullet */
            }
            else
            {
                char cur = h.style;
                h_block(&h, (cur == 'H' || cur == 'C' || cur == 'R') && !closing ? cur
                                                                                 : base_style(&h));
                if (!closing)
                {
                    char *cls = tag_attr(p, tl, "class");
                    if (cls && (strstr(cls, "center") || strstr(cls, "poem") == cls))
                        h.style = 'C';
                    free(cls);
                }
            }
        }
        p = e + 1;
    }
    h_flush(&h);
    str_free(&h.cur);
    return str_take(&h.out);
}

/**
 * Name:        first_heading
 *
 * @brief       First heading line of a chapter, used as its title.
 *
 * Description: Only the first dozen lines are examined; a heading further down is not a chapter
 *              title.
 *
 * Inputs:
 * @param[in]     styled     styled text.
 *
 * Outputs:
 * @return       New heap string (at most 70 bytes), or NULL.
 */
static char *first_heading(const char *styled)
{
    const char *p = styled;
    int lines = 0;
    while (*p && lines < 12)
    {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if ((p[0] == 'H' || p[0] == 'h') && n > 1)
            return xstrndup(p + 1, n - 1 > 70 ? 70 : n - 1);
        p = e ? e + 1 : p + n;
        lines++;
    }
    return NULL;
}

/* ===================================================================== plain text */

/**
 * Name:        norm_text
 *
 * @brief       Normalise raw text: encoding, BOM and line endings.
 *
 * Inputs:
 * @param[in]     data       raw file bytes.
 * @param[in]     len        number of bytes.
 *
 * Outputs:
 * @return       New UTF-8 heap string with LF line endings.
 */
static char *norm_text(char *data, size_t len)
{
    char *u = utf8_valid(data, len) ? xstrdup(data) : latin1_to_utf8(data, len);
    /* strip BOM, CRLF -> LF */
    char *s = u;
    if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF)
        s += 3;
    char *w = u;
    for (char *r = s; *r; r++)
    {
        if (*r == '\r')
        {
            if (r[1] != '\n')
                *w++ = '\n';
            continue;
        }
        if (*r == '\f')
            continue;
        *w++ = *r;
    }
    *w = 0;
    return u;
}

/**
 * Name:        trimdup
 *
 * @brief       Trimmed copy of a string that is safe to free().
 *
 * Description: trim() returns a pointer into its argument, which must not be freed; this helper
 *              returns an independent allocation instead.
 *
 * Inputs:
 * @param[in]     s          string.
 *
 * Outputs:
 * @return       New heap string.
 */
static char *trimdup(const char *s)
{
    char *t = xstrdup(s);
    char *r = xstrdup(trim(t));
    free(t);
    return r;
}

/**
 * Name:        is_roman
 *
 * @brief       Test whether a line is just a Roman numeral (optionally with a dot).
 *
 * Inputs:
 * @param[in]     s          line text.
 *
 * Outputs:
 * @return       1 if so, else 0.
 */
static int is_roman(const char *s)
{
    int n = 0;
    while (*s && strchr("IVXLCDM", *s))
    {
        s++;
        n++;
    }
    if (*s == '.')
        s++;
    while (*s == ' ')
        s++;
    return n > 0 && *s == 0;
}

/**
 * Name:        chapter_heading
 *
 * @brief       Test whether a line looks like a chapter heading.
 *
 * Inputs:
 * @param[in]     line       first line of a paragraph.
 *
 * Outputs:
 * @return       1 for CHAPTER/BOOK/PART/... headings or a lone Roman numeral, else 0.
 */
static int chapter_heading(const char *line)
{
    static const char *kw[] = {"CHAPTER",  "Chapter",  "BOOK ",      "Book ",        "PART ",
                               "Part ",    "ACT ",     "Act ",       "SCENE",        "STAVE",
                               "Stave",    "LETTER",   "Letter ",    "VOLUME",       "Volume ",
                               "CANTO",    "Canto",    "EPILOGUE",   "Epilogue",     "PROLOGUE",
                               "Prologue", "PREFACE",  "Preface",    "INTRODUCTION", "Introduction",
                               "APPENDIX", "Appendix", "CONCLUSION", "AFTERWORD",    "FOREWORD",
                               NULL};
    while (*line == ' ')
        line++;
    size_t n = strlen(line);
    if (n == 0 || n > 70)
        return 0;
    for (int i = 0; kw[i]; i++)
        if (starts_with(line, kw[i]))
        {
            char c = line[strlen(kw[i])];
            if (c == 0 || c == ' ' || c == '.' || c == ':' || isdigit((unsigned char)c) ||
                kw[i][strlen(kw[i]) - 1] == ' ')
                return 1;
        }
    if (is_roman(line) && n <= 8)
        return 1;
    return 0;
}

/**
 * Name:        all_caps_title
 *
 * @brief       Test whether a line is a short all-capitals title.
 *
 * Description: Such lines ("THE END", "PREFACE") are shown as headings but do not start
 *              chapters.
 *
 * Inputs:
 * @param[in]     line       line text.
 *
 * Outputs:
 * @return       1 if so, else 0.
 */
static int all_caps_title(const char *line)
{
    int letters = 0, lower = 0;
    for (const char *p = line; *p; p++)
    {
        if (isalpha((unsigned char)*p))
            letters++;
        if (islower((unsigned char)*p))
            lower++;
    }
    return letters >= 3 && lower == 0 && strlen(line) < 50;
}

/**
 * Name:        meta_line
 *
 * @brief       Find a "Key: value" line in the first 400 lines of a text.
 *
 * Inputs:
 * @param[in]     text       whole text.
 * @param[in]     key        prefix including the colon, e.g. "Title:".
 *
 * Outputs:
 * @return       New heap string with the trimmed value, or NULL.
 */
static char *meta_line(const char *text, const char *key)
{
    const char *p = text;
    int lines = 0;
    while (*p && lines < 400)
    {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (starts_with(p, key))
        {
            char *v = xstrndup(p + strlen(key), n - strlen(key));
            char *t = xstrdup(trim(v));
            free(v);
            return t;
        }
        p = e ? e + 1 : p + n;
        lines++;
    }
    return NULL;
}

/**
 * Name:        load_txt
 *
 * @brief       Load a plain-text (typically Project Gutenberg) book.
 *
 * Description: Implements the steps described at the top of this file: metadata, boiler-plate
 *              removal, paragraph classification (heading / verse / prose), chapter detection
 *              and merging of tiny chapters.
 *
 * Inputs:
 * @param[in,out] b          book to fill.
 * @param[in]     data       raw file bytes.
 * @param[in]     len        number of bytes.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       0 (plain text cannot fail once read).
 */
static int load_txt(Book *b, char *data, size_t len)
{
    /*
     * Step 1: bring the bytes to UTF-8 with LF line endings, then pick up the
     * "Title:" / "Author:" lines Project Gutenberg puts in its header.
     */
    char *text = norm_text(data, len);
    char *t = meta_line(text, "Title:");
    if (t && *t)
        b->title = t;
    else
        free(t);
    t = meta_line(text, "Author:");
    if (t && *t)
        b->author = t;
    else
        free(t);

    /*
     * Step 2: cut away the licence text.  Everything we want lies between the
     * "*** START OF ..." line and the "*** END OF ..." line; very old files use
     * "*END*THE SMALL PRINT!" instead of the START marker.
     */
    char *body = text;
    char *st = strstr(text, "*** START OF");
    if (!st)
        st = strstr(text, "***START OF");
    if (!st)
        st = strstr(text, "*END*THE SMALL PRINT");
    if (st)
    {
        char *nl = strchr(st, '\n');
        body = nl ? nl + 1 : st;
    }
    char *en = strstr(body, "*** END OF");
    if (!en)
        en = strstr(body, "***END OF");
    if (!en)
        en = strstr(body, "End of the Project Gutenberg");
    if (!en)
        en = strstr(body, "End of Project Gutenberg");
    if (en)
        *en = 0;

    /*
     * Step 3: walk the body line by line, collecting paragraphs (runs of
     * non-blank lines).  Each finished paragraph is classified as a chapter
     * heading, an ordinary heading, verse/preformatted text or prose, and
     * appended to the chapter being built in `chap` as styled text.
     */
    Str cur, chap;
    str_init(&cur);
    str_init(&chap);
    char *chap_title = xstrdup("Beginning");
    StrList para = {0};
    int nchapters_found = 0;

    const char *p = body;
    for (;;)
    {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char *line = xstrndup(p, n);
        int blank = 1;
        for (char *c = line; *c; c++)
            if (!isspace((unsigned char)*c))
            {
                blank = 0;
                break;
            }
        if (!blank)
        {
            /* expand tabs */
            sl_push(&para, line);
        }
        else
        {
            free(line);
        }
        if ((blank || !e) && para.n)
        {
            /* classify the paragraph */
            char *first = trimdup(para.v[0]);
            int heading = 0, chapter = 0;
            if (para.n <= 2 && chapter_heading(para.v[0]))
                heading = chapter = 1;
            else if (para.n == 1 && all_caps_title(first))
                heading = 1;

            /*
             * A chapter heading closes the chapter collected so far.  If that
             * chapter is tiny it was really a contents-list entry, so it is merged
             * into the previous chapter instead of becoming a TOC entry of its own.
             */
            if (chapter)
            {
                /* start a new chapter */
                if (chap.len && (chap.len > 250 || b->n == 0))
                {
                    add_chapter(b, chap_title, str_take(&chap));
                    chap_title = NULL;
                }
                else if (chap.len && b->n > 0)
                {
                    /* tiny "chapter" (e.g. a contents list entry): merge backwards */
                    Chapter *prev = &b->ch[b->n - 1];
                    char *merged = xasprintf("%s%s", prev->text, chap.s);
                    free(prev->text);
                    prev->text = merged;
                    str_free(&chap);
                }
                free(chap_title);
                if (para.n == 2)
                {
                    char *second = trimdup(para.v[1]);
                    chap_title = xasprintf("%s %s", first, second);
                    free(second);
                }
                else
                    chap_title = xstrdup(first);
                nchapters_found++;
            }
            if (heading)
            {
                str_addc(&chap, 'H');
                str_add(&chap, first);
                str_addc(&chap, '\n');
                if (para.n == 2)
                {
                    char *second = trimdup(para.v[1]);
                    str_addc(&chap, 'h');
                    str_add(&chap, second);
                    str_addc(&chap, '\n');
                    free(second);
                }
            }
            else
            {
                /*
                 * Verse, tables and contents lists have short lines or indentation;
                 * joining them like prose would destroy them, so they stay verbatim (R).
                 */
                int raw = 0;
                for (int i = 0; i < para.n; i++)
                {
                    size_t L = strlen(para.v[i]);
                    if (para.n > 1 && i < para.n - 1 && L < 45)
                        raw = 1;
                    if (para.n > 1 && starts_with(para.v[i], "  "))
                        raw = 1;
                }
                if (para.n == 1 && starts_with(para.v[0], "    "))
                {
                    str_addc(&chap, 'C');
                    str_add(&chap, first);
                    str_addc(&chap, '\n');
                }
                else if (raw)
                {
                    for (int i = 0; i < para.n; i++)
                    {
                        str_addc(&chap, i ? 'r' : 'R');
                        str_add(&chap, para.v[i]);
                        str_addc(&chap, '\n');
                    }
                }
                else
                {
                    str_addc(&chap, 'P');
                    for (int i = 0; i < para.n; i++)
                    {
                        char *l = trim(para.v[i]);
                        if (i)
                            str_addc(&chap, ' ');
                        str_add(&chap, l);
                    }
                    str_addc(&chap, '\n');
                }
            }
            free(first);
            sl_free(&para);
        }
        if (!e)
            break;
        p = e + 1;
    }
    if (chap.len || b->n == 0)
        add_chapter(b, chap_title ? chap_title : xstrdup("End"), str_take(&chap));
    else
        free(chap_title);
    str_free(&chap);
    str_free(&cur);
    sl_free(&para);
    free(text);
    if (b->n == 1 && nchapters_found == 0)
    {
        free(b->ch[0].title);
        b->ch[0].title = xstrdup(b->title ? b->title : "Text");
    }
    return 0;
}

/* ===================================================================== EPUB */

/**
 * Name:        url_decode
 *
 * @brief       Decode %XX escapes in an EPUB href.
 *
 * Inputs:
 * @param[in]     s          URL-encoded string.
 *
 * Outputs:
 * @return       New heap string.
 */
static char *url_decode(const char *s)
{
    Str b;
    str_init(&b);
    for (; *s; s++)
    {
        if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2]))
        {
            char hex[3] = {s[1], s[2], 0};
            str_addc(&b, (char)strtol(hex, NULL, 16));
            s += 2;
        }
        else
            str_addc(&b, *s);
    }
    return str_take(&b);
}

/**
 * Name:        resolve
 *
 * @brief       Resolve an href relative to a directory inside the archive.
 *
 * Description: Drops any #fragment, decodes %XX, and normalises "." and ".." segments, giving
 *              the exact member name to look up in the ZIP.
 *
 * Inputs:
 * @param[in]     dir        directory of the referring file ("" for the archive root).
 * @param[in]     href       link target.
 *
 * Outputs:
 * @return       New heap path.
 */
static char *resolve(const char *dir, const char *href)
{
    char *h = url_decode(href);
    char *hash = strchr(h, '#');
    if (hash)
        *hash = 0;
    char *full =
        (*dir && h[0] != '/') ? xasprintf("%s/%s", dir, h) : xstrdup(h[0] == '/' ? h + 1 : h);
    free(h);
    /* normalise */
    StrList parts = {0};
    char *save = NULL;
    for (char *tok = strtok_r(full, "/", &save); tok; tok = strtok_r(NULL, "/", &save))
    {
        if (!strcmp(tok, "."))
            continue;
        if (!strcmp(tok, ".."))
        {
            if (parts.n)
                free(parts.v[--parts.n]);
            continue;
        }
        sl_push(&parts, xstrdup(tok));
    }
    Str b;
    str_init(&b);
    for (int i = 0; i < parts.n; i++)
    {
        if (i)
            str_addc(&b, '/');
        str_add(&b, parts.v[i]);
    }
    sl_free(&parts);
    free(full);
    return str_take(&b);
}

/**
 * Name:        tag_text
 *
 * @brief       Text content of the first element with a given tag name.
 *
 * Inputs:
 * @param[in]     xml        document.
 * @param[in]     tagname    tag name including any prefix, e.g. "dc:title".
 *
 * Outputs:
 * @return       New heap string with entities decoded and whitespace trimmed, or NULL.
 */
static char *tag_text(const char *xml, const char *tagname)
{
    /* finds <tagname ...>text</ ; tagname may have a namespace prefix like dc: */
    const char *p = xml;
    size_t tl = strlen(tagname);
    while ((p = strchr(p, '<')) != NULL)
    {
        p++;
        if (strncasecmp(p, tagname, tl) == 0 && (p[tl] == '>' || p[tl] == ' '))
        {
            const char *s = strchr(p, '>');
            if (!s)
                return NULL;
            s++;
            const char *e = strchr(s, '<');
            if (!e)
                return NULL;
            Str b;
            str_init(&b);
            add_decoded(&b, s, (size_t)(e - s));
            char *r = str_take(&b);
            char *t = xstrdup(trim(r));
            free(r);
            return t;
        }
    }
    return NULL;
}

typedef struct
{
    char *id, *href, *type, *props;
} Item;

/**
 * Name:        map_put
 *
 * @brief       Record a file -> title mapping, keeping the first title seen.
 *
 * Description: A file can be linked from several TOC entries (sections within a chapter); the
 *              first is the chapter's name.
 *
 * Inputs:
 * @param[in,out] keys       file paths.
 * @param[in,out] vals       titles, parallel to keys.
 * @param[in]     k          file path.
 * @param[in]     v          title.
 *
 * Outputs:
 *                keys       (updated in place, see Inputs)
 *                vals       (updated in place, see Inputs)
 * @return       Nothing.
 */
static void map_put(StrList *keys, StrList *vals, const char *k, const char *v)
{
    for (int i = 0; i < keys->n; i++)
        if (!strcmp(keys->v[i], k))
            return; /* keep first title for a file */
    sl_push(keys, xstrdup(k));
    sl_push(vals, xstrdup(v));
}

/**
 * Name:        parse_toc
 *
 * @brief       Read chapter titles from an EPUB navigation document.
 *
 * Inputs:
 * @param[in]     z          open archive.
 * @param[in]     path       member path of the NCX or nav document.
 * @param[in]     ncx        non-zero for an EPUB 2 NCX file, zero for an EPUB 3 nav XHTML.
 * @param[in,out] keys       receives file paths.
 * @param[in,out] vals       receives titles.
 *
 * Outputs:
 *                keys       (updated in place, see Inputs)
 *                vals       (updated in place, see Inputs)
 * @return       Nothing.
 */
static void parse_toc(Zip *z, const char *path, int ncx, StrList *keys, StrList *vals)
{
    char *xml = zip_read(z, path, NULL);
    if (!xml)
        return;
    char *dir = strchr(path, '/') ? path_dirname(path) : xstrdup("");
    const char *p = xml;
    if (ncx)
    {
        while ((p = strstr(p, "<navPoint")) != NULL)
        {
            const char *lab = strstr(p, "<text>");
            const char *con = strstr(p, "<content");
            if (!lab || !con)
                break;
            lab += 6;
            const char *le = strstr(lab, "</text>");
            const char *ce = strchr(con, '>');
            if (!le || !ce)
                break;
            char *src = tag_attr(con, (size_t)(ce - con + 1), "src");
            if (src)
            {
                Str t;
                str_init(&t);
                add_decoded(&t, lab, (size_t)(le - lab));
                char *title = str_take(&t);
                char *file = resolve(dir, src);
                map_put(keys, vals, file, trim(title));
                free(file);
                free(title);
                free(src);
            }
            p = con + 1;
        }
    }
    else
    {
        const char *nav = strstr(xml, "toc"); /* epub:type="toc" nav */
        p = nav ? nav : xml;
        while ((p = strstr(p, "<a ")) != NULL)
        {
            const char *ge = strchr(p, '>');
            if (!ge)
                break;
            char *href = tag_attr(p, (size_t)(ge - p + 1), "href");
            const char *end = strstr(ge, "</a>");
            if (href && end)
            {
                /* strip inner tags from link text */
                char *inner = xstrndup(ge + 1, (size_t)(end - ge - 1));
                char *st = html_to_styled(inner);
                char *title = st[0] ? xstrdup(st + 1) : xstrdup("");
                char *nl = strchr(title, '\n');
                if (nl)
                    *nl = 0;
                char *file = resolve(dir, href);
                if (*title)
                    map_put(keys, vals, file, title);
                free(file);
                free(title);
                free(st);
                free(inner);
            }
            free(href);
            p = ge;
        }
    }
    free(dir);
    free(xml);
}

/**
 * Name:        load_epub
 *
 * @brief       Load an EPUB book.
 *
 * Inputs:
 * @param[in,out] b          book to fill.
 * @param[in]     path       .epub file.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @param[out]    err        receives an error message on failure.
 * @return       0 on success, -1 on failure.
 */
static int load_epub(Book *b, const char *path, char *err, size_t errlen)
{
    Zip *z = zip_open(path);
    if (!z)
    {
        snprintf(err, errlen, "not a valid EPUB/ZIP file");
        return -1;
    }
    char *container = zip_read(z, "META-INF/container.xml", NULL);
    char *opfpath = NULL;
    if (container)
    {
        const char *rf = strstr(container, "<rootfile");
        if (rf)
        {
            const char *e = strchr(rf, '>');
            if (e)
                opfpath = tag_attr(rf, (size_t)(e - rf + 1), "full-path");
        }
        free(container);
    }
    if (!opfpath) /* fall back to the first .opf in the archive */
        for (int i = 0; i < z->n && !opfpath; i++)
            if (ends_with_ci(z->e[i].name, ".opf"))
                opfpath = xstrdup(z->e[i].name);
    char *opf = opfpath ? zip_read(z, opfpath, NULL) : NULL;
    if (!opf)
    {
        snprintf(err, errlen, "EPUB has no package (.opf) file");
        free(opfpath);
        zip_close(z);
        return -1;
    }
    char *opfdir = strchr(opfpath, '/') ? path_dirname(opfpath) : xstrdup("");
    char *t = tag_text(opf, "dc:title");
    if (!t)
        t = tag_text(opf, "title");
    if (t && *t)
        b->title = t;
    else
        free(t);
    t = tag_text(opf, "dc:creator");
    if (!t)
        t = tag_text(opf, "creator");
    if (t && *t)
        b->author = t;
    else
        free(t);

    /*
     * The manifest maps ids to files; we also note the two possible
     * navigation documents (EPUB 2 NCX, EPUB 3 nav) for chapter titles.
     */
    Item *items = NULL;
    int ni = 0;
    char *tocncx = NULL, *navdoc = NULL;
    for (const char *p = opf; (p = strstr(p, "<")) != NULL; p++)
    {
        if (!(starts_with(p, "<item ") || starts_with(p, "<opf:item ") ||
              starts_with(p, "<item\t")))
            continue;
        const char *e = strchr(p, '>');
        if (!e)
            break;
        size_t tl = (size_t)(e - p + 1);
        items = xrealloc(items, sizeof(Item) * (size_t)(ni + 1));
        Item *it = &items[ni++];
        it->id = tag_attr(p, tl, "id");
        it->href = tag_attr(p, tl, "href");
        it->type = tag_attr(p, tl, "media-type");
        it->props = tag_attr(p, tl, "properties");
        if (!it->id)
            it->id = xstrdup("");
        if (!it->href)
            it->href = xstrdup("");
        if (!it->type)
            it->type = xstrdup("");
        if (strstr(it->type, "dtbncx"))
        {
            free(tocncx);
            tocncx = resolve(opfdir, it->href);
        }
        if (it->props && strstr(it->props, "nav"))
        {
            free(navdoc);
            navdoc = resolve(opfdir, it->href);
        }
    }

    StrList keys = {0}, vals = {0};
    if (navdoc)
        parse_toc(z, navdoc, 0, &keys, &vals);
    if (tocncx && keys.n == 0)
        parse_toc(z, tocncx, 1, &keys, &vals);

    /*
     * The spine lists the manifest ids in reading order: each becomes a
     * chapter, titled from the TOC map, its first heading, or "Section N".
     */
    int section = 0;
    for (const char *p = opf; (p = strstr(p, "<itemref")) != NULL; p++)
    {
        const char *e = strchr(p, '>');
        if (!e)
            break;
        char *idref = tag_attr(p, (size_t)(e - p + 1), "idref");
        if (!idref)
            continue;
        for (int i = 0; i < ni; i++)
        {
            if (strcmp(items[i].id, idref) != 0)
                continue;
            char *file = resolve(opfdir, items[i].href);
            if (navdoc && !strcmp(file, navdoc))
            {
                free(file);
                break;
            }
            char *html = zip_read(z, file, NULL);
            if (html)
            {
                char *styled = html_to_styled(html);
                /* skip sections without words (cover image pages etc.) */
                int words = 0;
                for (char *c = styled; *c; c++)
                    if (isalnum((unsigned char)*c))
                    {
                        words = 1;
                        break;
                    }
                if (words)
                {
                    char *title = NULL;
                    for (int k = 0; k < keys.n; k++)
                        if (!strcmp(keys.v[k], file))
                        {
                            title = xstrdup(vals.v[k]);
                            break;
                        }
                    if (!title)
                        title = first_heading(styled);
                    if (!title)
                        title = xasprintf("Section %d", section + 1);
                    add_chapter(b, title, styled);
                    section++;
                }
                else
                    free(styled);
                free(html);
            }
            free(file);
            break;
        }
        free(idref);
    }
    for (int i = 0; i < ni; i++)
    {
        free(items[i].id);
        free(items[i].href);
        free(items[i].type);
        free(items[i].props);
    }
    free(items);
    sl_free(&keys);
    sl_free(&vals);
    free(tocncx);
    free(navdoc);
    free(opfdir);
    free(opf);
    free(opfpath);
    zip_close(z);
    if (b->n == 0)
    {
        snprintf(err, errlen, "EPUB contains no readable text");
        return -1;
    }
    return 0;
}

/* ===================================================================== entry */

/**
 * Name:        book_load
 *
 * @brief       Load any supported book format.
 *
 * Description: Dispatches on the extension; plain text is the fallback, so any text file can be
 *              read.  Missing titles default to the file name.
 *
 * Inputs:
 * @param[in]     path       book file.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message on failure.
 * @return       New Book (free with book_free), or NULL.
 */
Book *book_load(const char *path, char *err, size_t errlen)
{
    Book *b = xcalloc(1, sizeof *b);
    b->path = xstrdup(path);
    int r;
    if (ends_with_ci(path, ".epub"))
    {
        b->format = xstrdup("EPUB");
        r = load_epub(b, path, err, errlen);
    }
    else
    {
        size_t len;
        char *data = read_file(path, &len);
        if (!data)
        {
            snprintf(err, errlen, "cannot read file");
            book_free(b);
            return NULL;
        }
        if (ends_with_ci(path, ".html") || ends_with_ci(path, ".htm") ||
            ends_with_ci(path, ".xhtml"))
        {
            b->format = xstrdup("HTML");
            char *u = norm_text(data, len);
            char *t = tag_text(u, "title");
            if (t && *t)
                b->title = t;
            else
                free(t);
            add_chapter(b, xstrdup(b->title ? b->title : path_basename(path)), html_to_styled(u));
            free(u);
            r = 0;
        }
        else if (ends_with_ci(path, ".md"))
        {
            b->format = xstrdup("Markdown");
            char *u = norm_text(data, len);
            add_chapter(b, xstrdup(path_basename(path)), markdown_to_styled(u));
            free(u);
            r = 0;
        }
        else
        {
            b->format = xstrdup(strstr(data, "Project Gutenberg") ? "Gutenberg text" : "Text");
            r = load_txt(b, data, len);
        }
        free(data);
    }
    if (r != 0)
    {
        book_free(b);
        return NULL;
    }
    if (!b->title)
        b->title = path_strip_ext(path_basename(path));
    if (!b->author)
        b->author = xstrdup("");
    return b;
}

/**
 * Name:        book_summary
 *
 * @brief       One-screen summary of a book: title, author, format and chapter list.
 *
 * Description: Used by the browser's quick view and `cursespp info`.
 *
 * Inputs:
 * @param[in]     path       book file.
 *
 * Outputs:
 * @return       New heap string.
 */
char *book_summary(const char *path)
{
    char err[128];
    Book *b = book_load(path, err, sizeof err);
    if (!b)
        return xasprintf("Cannot open: %s", err);
    Str s;
    str_init(&s);
    str_addf(&s, "Title:  %s\n", b->title);
    if (*b->author)
        str_addf(&s, "Author: %s\n", b->author);
    str_addf(&s, "Format: %s\nChapters: %d\n\n", b->format, b->n);
    for (int i = 0; i < b->n && i < 200; i++)
        str_addf(&s, "%3d  %s\n", i + 1, b->ch[i].title);
    book_free(b);
    return str_take(&s);
}
