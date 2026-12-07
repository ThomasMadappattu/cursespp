/**
 * @file    doc.c
 *
 * Text layout: from "styled text" to the lines that are drawn on screen.
 *
 * Every content source - Gutenberg text, EPUB XHTML, Markdown, lecture slides -
 * is first converted to one tiny intermediate format, *styled text*: one logical
 * line per paragraph, prefixed with a style letter (see doc.h).  This file is
 * the only place that knows how to turn that into screen lines, so the reader
 * and the presenter share one word-wrapper, one list formatter and one math
 * renderer.
 *
 * Why an intermediate format instead of a DOM?  It is trivially serialisable
 * (a book chapter is just a string), it survives re-layout on terminal resize
 * (we keep the styled text and wrap again), and each display line remembers
 * the logical line it came from (`src`), which is what bookmarks store - so
 * your place survives a change of window width.
 *
 * The second half implements "markdown-lite" for slides and the conversion of
 * styled text into a speakable script (math read out, list numbers dropped,
 * code skipped).
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "doc.h"
#include "mathtext.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/**
 * Name:        dl_push
 *
 * @brief       Append one display line.
 *
 * Inputs:
 * @param[in,out] d          line list.
 * @param[in]     style      style letter ('B' for blank).
 * @param[in]     src        index of the logical source line.
 * @param[in]     indent     left padding in columns.
 * @param[in]     text       heap string, ownership passes to d.
 *
 * Outputs:
 *                d          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void dl_push(DLines *d, char style, int src, int indent, char *text)
{
    if (d->n == d->cap)
    {
        d->cap = d->cap ? d->cap * 2 : 256;
        d->v = xrealloc(d->v, sizeof(DLine) * (size_t)d->cap);
    }
    d->v[d->n].style = style;
    d->v[d->n].src = src;
    d->v[d->n].indent = indent;
    d->v[d->n].text = text;
    d->n++;
}

/**
 * Name:        dl_free
 *
 * @brief       Free all display lines.
 *
 * Inputs:
 * @param[in,out] d          line list; empty and reusable afterwards.
 *
 * Outputs:
 *                d          (updated in place, see Inputs)
 * @return       Nothing.
 */
void dl_free(DLines *d)
{
    for (int i = 0; i < d->n; i++)
        free(d->v[i].text);
    free(d->v);
    d->v = NULL;
    d->n = d->cap = 0;
}

/**
 * Name:        wrap
 *
 * @brief       Greedy word wrap of one paragraph.
 *
 * Description: Words are separated by spaces; width is measured in terminal columns so accented
 *              and wide characters wrap correctly.  A word longer than a whole line is split
 *              hard rather than overflowing.  The first line may have a different width from
 *              the rest, which is how list items get a hanging indent.
 *
 * Inputs:
 * @param[in]     text       paragraph text.
 * @param[in]     first      columns available on the first line.
 * @param[in]     rest       columns available on following lines.
 * @param[in,out] out        receives one heap string per line.
 *
 * Outputs:
 *                out        (updated in place, see Inputs)
 * @return       Nothing.
 */
static void wrap(const char *text, int first, int rest, StrList *out)
{
    if (first < 4)
        first = 4;
    if (rest < 4)
        rest = 4;
    Str line;
    str_init(&line);
    int lw = 0, limit = first;
    const char *p = text;
    while (*p)
    {
        while (*p == ' ')
            p++;
        if (!*p)
            break;
        const char *w = p;
        while (*p && *p != ' ')
            p++;
        char *word = xstrndup(w, (size_t)(p - w));
        int ww = utf8_width(word);
        if (lw > 0 && lw + 1 + ww > limit)
        {
            sl_push(out, str_take(&line));
            lw = 0;
            limit = rest;
        }
        char *wp = word;
        while (ww > limit)
        { /* hard split of very long words */
            if (lw > 0)
            {
                sl_push(out, str_take(&line));
                lw = 0;
                limit = rest;
            }
            int fw;
            size_t nb = utf8_fit(wp, limit, &fw);
            if (!nb)
                nb = 1;
            sl_push(out, xstrndup(wp, nb));
            wp += nb;
            ww = utf8_width(wp);
            limit = rest;
        }
        if (*wp)
        {
            if (lw > 0)
            {
                str_addc(&line, ' ');
                lw++;
            }
            str_add(&line, wp);
            lw += ww;
        }
        free(word);
    }
    if (lw > 0 || out->n == 0)
        sl_push(out, str_take(&line));
    str_free(&line);
}

/**
 * Name:        doc_layout
 *
 * @brief       Lay out styled text for a given width.
 *
 * Description: Upper-case style letters start a new block and get a blank line before them
 *              (consecutive list items excepted).  Per style: P wraps, H wraps as heading, Q
 *              indents 4, L hangs after its marker, C centres, R is kept verbatim (clipped when
 *              drawn), and M is rendered as 2-D math and centred.  With math enabled, $inline$
 *              math in other lines is converted to its one-line form first.
 *
 * Inputs:
 * @param[in]     styled     styled text.
 * @param[in]     width      available columns.
 * @param[in]     math       non-zero to interpret $...$ and M lines as TeX.
 * @param[in,out] out        receives display lines.
 *
 * Outputs:
 *                out        (updated in place, see Inputs)
 * @return       Nothing.
 */
void doc_layout(const char *styled, int width, int math, DLines *out)
{
    if (width < 8)
        width = 8;
    int src = 0;
    char prev = 0;
    const char *p = styled;
    while (*p)
    {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char *line = xstrndup(p, len);
        p = e ? e + 1 : p + len;
        char sc = line[0];
        if (!sc)
        {
            free(line);
            src++;
            continue;
        }
        char st = (char)toupper((unsigned char)sc);
        const char *text = line + 1;
        int newblock = isupper((unsigned char)sc);
        if (newblock && out->n > 0 && !(st == 'L' && prev == 'L'))
            dl_push(out, 'B', src, 0, xstrdup(""));

        char *conv = NULL;
        if (math && st != 'R' && st != 'M' && strchr(text, '$'))
        {
            conv = math_inline_text(text);
            text = conv;
        }
        StrList wl = {0};
        switch (st)
        {
        case 'R':
            dl_push(out, 'R', src, 0, xstrdup(text));
            break;
        case 'M':
            if (math)
            {
                math_render(text, &wl);
                int mw = 0;
                for (int i = 0; i < wl.n; i++)
                {
                    int w = utf8_width(wl.v[i]);
                    if (w > mw)
                        mw = w;
                }
                int ind = mw < width ? (width - mw) / 2 : 0;
                for (int i = 0; i < wl.n; i++)
                {
                    dl_push(out, 'M', src, ind, wl.v[i]);
                    wl.v[i] = NULL;
                }
            }
            else
            {
                dl_push(out, 'R', src, 0, xstrdup(text));
            }
            break;
        case 'Q':
            wrap(text, width - 4, width - 4, &wl);
            for (int i = 0; i < wl.n; i++)
            {
                dl_push(out, 'Q', src, 4, wl.v[i]);
                wl.v[i] = NULL;
            }
            break;
        case 'L':
        {
            /* hanging indent after the marker ("• ", "1. ", "a) ") */
            int hang = 0;
            const char *sp = strchr(text, ' ');
            if (sp && sp - text <= 5)
            {
                char *marker = xstrndup(text, (size_t)(sp - text + 1));
                hang = utf8_width(marker);
                free(marker);
            }
            wrap(text, width - 2, width - 2 - hang, &wl);
            for (int i = 0; i < wl.n; i++)
            {
                dl_push(out, 'L', src, 2 + (i ? hang : 0), wl.v[i]);
                wl.v[i] = NULL;
            }
            break;
        }
        case 'C':
        case 'H':
            wrap(text, width, width, &wl);
            for (int i = 0; i < wl.n; i++)
            {
                int w = utf8_width(wl.v[i]);
                int ind = (st == 'C' && w < width) ? (width - w) / 2 : 0;
                dl_push(out, st, src, ind, wl.v[i]);
                wl.v[i] = NULL;
            }
            break;
        default:
            wrap(text, width, width, &wl);
            for (int i = 0; i < wl.n; i++)
            {
                dl_push(out, 'P', src, 0, wl.v[i]);
                wl.v[i] = NULL;
            }
        }
        sl_free(&wl);
        free(conv);
        free(line);
        prev = st;
        src++;
    }
}

/**
 * Name:        dl_text
 *
 * @brief       Plain text of a range of display lines, for reading aloud.
 *
 * Description: Math drawings are skipped (a 2-D picture cannot be spoken line by line) and list
 *              bullets removed.
 *
 * Inputs:
 * @param[in]     d          display lines.
 * @param[in]     from       first line index.
 * @param[in]     to         one past the last line index.
 *
 * Outputs:
 * @return       New heap string.
 */
char *dl_text(const DLines *d, int from, int to)
{
    Str s;
    str_init(&s);
    if (from < 0)
        from = 0;
    if (to > d->n)
        to = d->n;
    for (int i = from; i < to; i++)
    {
        const DLine *l = &d->v[i];
        if (l->style == 'B')
        {
            str_add(&s, "\n");
            continue;
        }
        if (l->style == 'M')
            continue; /* 2-D drawing makes no sense spoken */
        const char *t = l->text;
        if (l->style == 'L' && starts_with(t, "• "))
            t += strlen("• ");
        str_add(&s, t);
        /* a hyphen at line end usually joins a word broken by the source text */
        str_addc(&s, l->style == 'R' ? '\n' : ' ');
    }
    return str_take(&s);
}

/* ------------------------------------------------------------------ markdown-lite */

/**
 * Name:        md_inline
 *
 * @brief       Remove inline Markdown emphasis markers.
 *
 * Description: **bold**, *italic*, __bold__ and `code` markers are stripped (a single attribute
 *              per line is all the layout supports) - but never inside $math$, where * and _
 *              mean something.
 *
 * Inputs:
 * @param[in]     t          line of Markdown.
 *
 * Outputs:
 * @return       New heap string.
 */
static char *md_inline(const char *t)
{
    Str o;
    str_init(&o);
    int math = 0;
    for (const char *p = t; *p; p++)
    {
        if (*p == '\\' && p[1])
        {
            str_addc(&o, *p);
            str_addc(&o, *++p);
            continue;
        }
        if (*p == '$')
        {
            math = !math;
            str_addc(&o, *p);
            continue;
        }
        if (!math)
        {
            if ((p[0] == '*' && p[1] == '*') || (p[0] == '_' && p[1] == '_'))
            {
                p++;
                continue;
            }
            if (*p == '`')
                continue;
            if (*p == '*' && p[1] && p[1] != ' ' && (p == t || p[-1] == ' ' || p[-1] == '('))
                continue;
            if (*p == '*' && p > t && p[-1] != ' ' &&
                (p[1] == 0 || p[1] == ' ' || strchr(".,;:!?)", p[1])))
                continue;
        }
        str_addc(&o, *p);
    }
    return str_take(&o);
}

/**
 * Name:        markdown_to_styled
 *
 * @brief       Convert markdown-lite (slide bodies, .md books) to styled text.
 *
 * Description: Supports # headings, - * + bullets, numbered lists, > quotes, fenced ``` code,
 *              4-space indented code, $$ display math $$ (single or multi-line) and paragraphs
 *              joined across line breaks.  Two trailing spaces force a line break, as in
 *              Markdown.
 *
 * Inputs:
 * @param[in]     md         Markdown text.
 *
 * Outputs:
 * @return       New heap string of styled text.
 */
char *markdown_to_styled(const char *md)
{
    Str out, para;
    str_init(&out);
    str_init(&para);
    int in_code = 0, in_math = 0, code_first = 1, math_first = 1;
    char para_style = 0;
    Str mathbuf;
    str_init(&mathbuf);

#define FLUSH()                                                                                    \
    do                                                                                             \
    {                                                                                              \
        if (para.len)                                                                              \
        {                                                                                          \
            char *clean_ = md_inline(para.s);                                                      \
            str_addc(&out, para_style ? para_style : 'P');                                         \
            str_add(&out, clean_);                                                                 \
            free(clean_);                                                                          \
            str_addc(&out, '\n');                                                                  \
            para.len = 0;                                                                          \
            para.s[0] = 0;                                                                         \
        }                                                                                          \
        para_style = 0;                                                                            \
    } while (0)

    const char *p = md;
    while (*p)
    {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char *raw = xstrndup(p, len);
        p = e ? e + 1 : p + len;
        size_t rl = strlen(raw);
        if (rl && raw[rl - 1] == '\r')
            raw[--rl] = 0;
        char *t = trim(raw);

        if (in_code)
        {
            if (starts_with(t, "```"))
                in_code = 0;
            else
            {
                str_addc(&out, code_first ? 'R' : 'r');
                str_add(&out, raw);
                str_addc(&out, '\n');
                code_first = 0;
            }
            free(raw);
            continue;
        }
        if (in_math)
        {
            char *end = strstr(t, "$$");
            if (end)
            {
                *end = 0;
                str_add(&mathbuf, t);
                str_addc(&out, math_first ? 'M' : 'm');
                str_add(&out, mathbuf.s ? mathbuf.s : "");
                str_addc(&out, '\n');
                in_math = 0;
            }
            else
            {
                str_add(&mathbuf, t);
                str_addc(&mathbuf, ' ');
            }
            free(raw);
            continue;
        }
        if (starts_with(t, "```"))
        {
            FLUSH();
            in_code = 1;
            code_first = 1;
            free(raw);
            continue;
        }
        if (starts_with(t, "$$"))
        {
            FLUSH();
            char *body = t + 2;
            char *end = strstr(body, "$$");
            if (end)
            {
                *end = 0;
                str_addc(&out, 'M');
                str_add(&out, body);
                str_addc(&out, '\n');
            }
            else
            {
                in_math = 1;
                math_first = 1;
                mathbuf.len = 0;
                if (mathbuf.s)
                    mathbuf.s[0] = 0;
                str_add(&mathbuf, body);
                str_addc(&mathbuf, ' ');
            }
            free(raw);
            continue;
        }
        if (!*t)
        {
            FLUSH();
            free(raw);
            continue;
        }
        if (t[0] == '#')
        {
            FLUSH();
            while (*t == '#')
                t++;
            str_addc(&out, 'H');
            char *clean = md_inline(trim(t));
            str_add(&out, clean);
            free(clean);
            str_addc(&out, '\n');
            free(raw);
            continue;
        }
        int bullet = (t[0] == '-' || t[0] == '*' || t[0] == '+') && t[1] == ' ';
        int number = 0;
        if (isdigit((unsigned char)t[0]))
        {
            char *q = t;
            while (isdigit((unsigned char)*q))
                q++;
            number = (*q == '.' || *q == ')') && q[1] == ' ';
        }
        if (bullet || number)
        {
            FLUSH();
            para_style = 'L';
            if (bullet)
            {
                str_add(&para, "• ");
                str_add(&para, trim(t + 2));
            }
            else
                str_add(&para, t);
            free(raw);
            continue;
        }
        if (t[0] == '>')
        {
            if (para_style != 'Q')
                FLUSH();
            para_style = 'Q';
            if (para.len)
                str_addc(&para, ' ');
            str_add(&para, trim(t + 1));
            free(raw);
            continue;
        }
        /* indented by 4+ spaces: preformatted line */
        if (starts_with(raw, "    ") || raw[0] == '\t')
        {
            FLUSH();
            str_addc(&out, 'R');
            str_add(&out, raw);
            str_addc(&out, '\n');
            free(raw);
            continue;
        }
        /* a line ending in two spaces or backslash forces a break */
        if (para.len)
            str_addc(&para, ' ');
        str_add(&para, t);
        if (rl >= 2 && raw[rl - 1] == ' ' && raw[rl - 2] == ' ')
        {
            char st = para_style ? para_style : 'P';
            FLUSH();
            para_style = (char)tolower((unsigned char)st);
        }
        free(raw);
    }
    FLUSH();
    str_free(&para);
    str_free(&mathbuf);
#undef FLUSH
    return str_take(&out);
}

/**
 * Name:        styled_to_speech
 *
 * @brief       Turn styled text into a narration script.
 *
 * Description: Math is converted to words with math_speak, list markers are dropped, emphasis
 *              characters removed, code blocks skipped and every line ends with punctuation so
 *              the TTS engine pauses between bullet points.
 *
 * Inputs:
 * @param[in]     styled     styled text.
 *
 * Outputs:
 * @return       New heap string.
 */
char *styled_to_speech(const char *styled)
{
    Str s;
    str_init(&s);
    const char *p = styled;
    while (*p)
    {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char *line = xstrndup(p, len);
        p = e ? e + 1 : p + len;
        char st = (char)toupper((unsigned char)line[0]);
        const char *t = line[0] ? line + 1 : line;
        if (st == 'L' && starts_with(t, "• "))
            t += strlen("• ");
        else if (st == 'L')
        { /* "1. item" -> "item" */
            const char *q = t;
            while (*q >= '0' && *q <= '9')
                q++;
            if (q > t && (*q == '.' || *q == ')') && q[1] == ' ')
                t = q + 2;
        }
        char *spoken;
        if (st == 'M')
            spoken = math_speak(t);
        else if (st == 'R')
        {
            free(line);
            continue;
        } /* code is not read aloud */
        else
            spoken = math_speak_text(t);
        /* drop markdown emphasis markers */
        for (char *c = spoken; *c; c++)
            if (*c == '*' || *c == '`' || *c == '_')
                *c = ' ';
        str_add(&s, spoken);
        size_t L = strlen(spoken);
        if (L && !strchr(".!?:;", spoken[L - 1]))
            str_addc(&s, '.');
        str_addc(&s, ' ');
        free(spoken);
        free(line);
    }
    return str_take(&s);
}
