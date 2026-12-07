/**
 * @file    slides.c
 *
 * Lectures: the .slides file format.
 *
 * A lecture is a plain text file, readable and diff-able, that refers to art and
 * audio files next to it:
 *
 * @verbatim
 *     % title: Recursion                 header lines before the first slide
 *     --- Base case                      each slide starts with ---
 *     @art tower.txt                     directives start with @
 *     Markdown-lite body with $math$
 * @endverbatim
 *
 * Narration audio lives in a sibling folder named after the lecture
 * (recursion.slides -> recursion.audio/001.mp3, 002.mp3 ...), so slides need not
 * name their audio and `build` knows where to write.  What a slide says is
 * chosen in this order:
 *
 * @verbatim
 *     1. @say text in the slide (or a @begin say ... @end block)
 *     2. recursion.audio/NNN.txt  - a script written by `narrate` (LLM) or by hand
 *     3. the slide's title and text, with math converted to words
 * @endverbatim
 *
 * Backward compatibility: the original cursespp read a "metafile" listing one
 * ASCII-art file per line.  If a file is not named .slides and every non-empty
 * line names an existing file, it is loaded as one full-screen art slide per line.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "slides.h"
#include "config.h"
#include "doc.h"
#include "grid.h"
#include "mathtext.h"
#include "tts.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/**
 * Name:        deck_is_deck
 *
 * @brief       Whether a file name is a lecture.
 *
 * Inputs:
 * @param[in]     p          path.
 *
 * Outputs:
 * @return       1 for .slides .lecture .lec, else 0.
 */
int deck_is_deck(const char *p)
{
    return ends_with_ci(p, ".slides") || ends_with_ci(p, ".lecture") || ends_with_ci(p, ".lec");
}

/**
 * Name:        resolve
 *
 * @brief       Resolve a file name from a lecture relative to the lecture's folder.
 *
 * Inputs:
 * @param[in]     d          lecture.
 * @param[in]     f          file name as written (may use ~).
 *
 * Outputs:
 * @return       New heap path.
 */
static char *resolve(Deck *d, const char *f)
{
    char *e = expand_home(f);
    if (e[0] == '/')
        return e;
    char *r = path_join(d->dir, e);
    free(e);
    return r;
}

/**
 * Name:        new_slide
 *
 * @brief       Append a new empty slide to a lecture.
 *
 * Inputs:
 * @param[in,out] d          lecture.
 * @param[in]     title      slide title (copied).
 * @param[in]     line       source line number, for messages.
 *
 * Outputs:
 *                d          (updated in place, see Inputs)
 * @return       Pointer to the new slide (valid until the next new_slide).
 */
static Slide *new_slide(Deck *d, const char *title, int line)
{
    d->s = xrealloc(d->s, sizeof(Slide) * (size_t)(d->n + 1));
    Slide *s = &d->s[d->n++];
    memset(s, 0, sizeof *s);
    s->title = xstrdup(title);
    s->layout = xstrdup("auto");
    s->line = line;
    return s;
}

/**
 * Name:        set_str
 *
 * @brief       Replace a heap string field.
 *
 * Inputs:
 * @param[in,out] dst        field to replace (old value freed).
 * @param[in]     v          new value (copied).
 *
 * Outputs:
 *                dst        (updated in place, see Inputs)
 * @return       Nothing.
 */
static void set_str(char **dst, const char *v)
{
    free(*dst);
    *dst = xstrdup(v);
}

/**
 * Name:        try_legacy
 *
 * @brief       Load the text as an old cursespp metafile if it is one.
 *
 * Inputs:
 * @param[in,out] d          lecture to fill.
 * @param[in]     text       file contents.
 *
 * Outputs:
 *                d          (updated in place, see Inputs)
 * @return       1 if it was a metafile and slides were created, else 0.
 */
static int try_legacy(Deck *d, const char *text)
{
    StrList files = {0};
    char *copy = xstrdup(text), *save = NULL;
    int ok = 1;
    for (char *l = strtok_r(copy, "\n", &save); l; l = strtok_r(NULL, "\n", &save))
    {
        char *t = trim(l);
        if (strlen(t) <= 2)
            continue;
        char *p = resolve(d, t);
        if (!file_exists(p) || is_dir(p) || deck_is_deck(p))
        {
            free(p);
            ok = 0;
            break;
        }
        sl_push(&files, p);
    }
    free(copy);
    if (!ok || files.n == 0)
    {
        sl_free(&files);
        return 0;
    }
    for (int i = 0; i < files.n; i++)
    {
        Slide *s = new_slide(d, "", i + 1);
        if (grid_is_image(files.v[i]))
            s->image_path = xstrdup(files.v[i]);
        else
            s->art_path = xstrdup(files.v[i]);
        set_str(&s->layout, "full");
        s->styled = xstrdup("");
    }
    sl_free(&files);
    d->legacy = 1;
    return 1;
}

/**
 * Name:        deck_load
 *
 * @brief       Parse a lecture file.
 *
 * Description: Header lines (%) set title, author, audio folder and per-lecture settings.
 *              Slides start with --- (or ===).  Directives configure art, image, layout, audio,
 *              narration and timing; everything else is the Markdown body.  Text before the
 *              first --- forms an implicit first slide.  Lines can start with \@ \--- or \% to
 *              escape the markers.
 *
 * Inputs:
 * @param[in]     path       lecture file.
 * @param[in]     errlen     size of err.
 *
 * Outputs:
 * @param[out]    err        receives an error message.
 * @return       New Deck (free with deck_free), or NULL.
 */
Deck *deck_load(const char *path, char *err, size_t errlen)
{
    size_t len;
    char *raw = read_file(path, &len);
    if (!raw)
    {
        snprintf(err, errlen, "cannot read %s", path);
        return NULL;
    }
    char *text = utf8_valid(raw, len) ? xstrdup(raw) : latin1_to_utf8(raw, len);
    free(raw);

    Deck *d = xcalloc(1, sizeof *d);
    d->path = xstrdup(path);
    d->dir = path_dirname(path);
    char *base = path_strip_ext(path);
    d->audio_dir = xasprintf("%s.audio", base);
    free(base);

    if (!deck_is_deck(path) && try_legacy(d, text))
    {
        d->title = xstrdup(path_basename(path));
        d->author = xstrdup("");
        free(text);
        return d;
    }

    Slide *cur = NULL;
    Str body, say;
    str_init(&body);
    str_init(&say);
    int in_block = 0; /* 1 art, 2 say */
    Str block;
    str_init(&block);
    int lineno = 0;

#define FINISH()                                                                                   \
    do                                                                                             \
    {                                                                                              \
        if (cur)                                                                                   \
        {                                                                                          \
            cur->styled = markdown_to_styled(body.s ? body.s : "");                                \
            if (say.len)                                                                           \
                cur->say = xstrdup(trim(say.s));                                                   \
        }                                                                                          \
        str_free(&body);                                                                           \
        str_free(&say);                                                                            \
    } while (0)

    const char *p = text;
    while (*p)
    {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char *line = xstrndup(p, n);
        p = e ? e + 1 : p + n;
        lineno++;
        size_t ll = strlen(line);
        if (ll && line[ll - 1] == '\r')
            line[--ll] = 0;

        if (in_block)
        {
            char *chk = xstrdup(line);
            int end = !strcmp(trim(chk), "@end");
            free(chk);
            if (end)
            {
                if (cur)
                {
                    if (in_block == 1)
                        set_str(&cur->art_inline, block.s ? block.s : "");
                    else
                    {
                        if (say.len)
                            str_addc(&say, ' ');
                        str_add(&say, block.s ? block.s : "");
                    }
                }
                str_free(&block);
                in_block = 0;
            }
            else
            {
                str_add(&block, line);
                str_addc(&block, '\n');
            }
            free(line);
            continue;
        }
        if (starts_with(line, "%%"))
        {
            free(line);
            continue;
        }
        if (!cur && line[0] == '%')
        {
            char *t = trim(line + 1);
            if (starts_with_ci(t, "set "))
            {
                char *kv = t + 4, *eq = strchr(kv, '=');
                if (eq)
                {
                    *eq = 0;
                    cfg_set(trim(kv), trim(eq + 1));
                }
            }
            else
            {
                char *colon = strchr(t, ':');
                if (colon)
                {
                    *colon = 0;
                    char *k = trim(t), *v = trim(colon + 1);
                    if (!strcasecmp(k, "title"))
                        set_str(&d->title, v);
                    else if (!strcasecmp(k, "author"))
                        set_str(&d->author, v);
                    else if (!strcasecmp(k, "audio") || !strcasecmp(k, "audio_dir"))
                    {
                        free(d->audio_dir);
                        d->audio_dir = resolve(d, v);
                    }
                    else
                        cfg_set(k, v);
                }
            }
            free(line);
            continue;
        }
        if (starts_with(line, "---") || starts_with(line, "==="))
        {
            FINISH();
            char *t = line;
            while (*t == '-' || *t == '=')
                t++;
            cur = new_slide(d, trim(t), lineno);
            free(line);
            continue;
        }
        if (!cur)
        {
            /* body text before the first --- : implicit first slide */
            char *chk = xstrdup(line);
            int blank = !*trim(chk);
            free(chk);
            if (blank)
            {
                free(line);
                continue;
            }
            cur = new_slide(d, d->title ? d->title : "", lineno);
        }
        if (line[0] == '@')
        {
            char *cmd = line + 1, *arg = cmd;
            while (*arg && !isspace((unsigned char)*arg))
                arg++;
            if (*arg)
                *arg++ = 0;
            arg = trim(arg);
            if (!strcmp(cmd, "art") || !strcmp(cmd, "ansi"))
            {
                free(cur->art_path);
                cur->art_path = resolve(d, arg);
            }
            else if (!strcmp(cmd, "image") || !strcmp(cmd, "img"))
            {
                free(cur->image_path);
                cur->image_path = resolve(d, arg);
            }
            else if (!strcmp(cmd, "audio"))
            {
                free(cur->audio_path);
                cur->audio_path = resolve(d, arg);
            }
            else if (!strcmp(cmd, "say"))
            {
                if (say.len)
                    str_addc(&say, ' ');
                str_add(&say, arg);
            }
            else if (!strcmp(cmd, "wait"))
                cur->wait = atof(arg);
            else if (!strcmp(cmd, "layout"))
                set_str(&cur->layout, arg);
            else if (!strcmp(cmd, "split"))
                cur->split = atoi(arg);
            else if (!strcmp(cmd, "mode"))
                set_str(&cur->image_mode, arg);
            else if (!strcmp(cmd, "title"))
                set_str(&cur->title, arg);
            else if (!strcmp(cmd, "begin"))
            {
                in_block = !strcmp(arg, "say") ? 2 : 1;
                str_init(&block);
            }
            else
            {
                /* unknown directive: keep as text so typos are visible */
                str_add(&body, "@");
                str_add(&body, cmd);
                str_add(&body, " ");
                str_add(&body, arg);
                str_addc(&body, '\n');
            }
            free(line);
            continue;
        }
        const char *lt = line;
        if (lt[0] == '\\' && (lt[1] == '@' || lt[1] == '-' || lt[1] == '%'))
            lt++;
        str_add(&body, lt);
        str_addc(&body, '\n');
        free(line);
    }
    if (in_block && cur && in_block == 1)
        set_str(&cur->art_inline, block.s ? block.s : "");
    str_free(&block);
    FINISH();
#undef FINISH
    if (!d->title)
        d->title = path_strip_ext(path_basename(path));
    if (!d->author)
        d->author = xstrdup("");
    free(text);
    if (d->n == 0)
    {
        snprintf(err, errlen, "no slides found (start each slide with a line '--- Title')");
        deck_free(d);
        return NULL;
    }
    return d;
}

/**
 * Name:        deck_free
 *
 * @brief       Free a lecture.
 *
 * Inputs:
 * @param[in]     d          lecture (may be NULL).
 *
 * Outputs:
 * @return       Nothing.
 */
void deck_free(Deck *d)
{
    if (!d)
        return;
    for (int i = 0; i < d->n; i++)
    {
        Slide *s = &d->s[i];
        free(s->title);
        free(s->styled);
        free(s->art_path);
        free(s->art_inline);
        free(s->image_path);
        free(s->image_mode);
        free(s->audio_path);
        free(s->say);
        free(s->layout);
    }
    free(d->s);
    free(d->path);
    free(d->dir);
    free(d->title);
    free(d->author);
    free(d->audio_dir);
    free(d);
}

/**
 * Name:        deck_audio_file
 *
 * @brief       Existing narration audio for a slide.
 *
 * Description: Checks \@audio first, then NNN.mp3/.opus/.ogg/.wav/.m4a/.flac in the audio
 *              folder.
 *
 * Inputs:
 * @param[in]     d          lecture.
 * @param[in]     i          slide index (0-based).
 *
 * Outputs:
 * @return       New heap path, or NULL if there is none.
 */
char *deck_audio_file(Deck *d, int i)
{
    if (i < 0 || i >= d->n)
        return NULL;
    if (d->s[i].audio_path && file_exists(d->s[i].audio_path))
        return xstrdup(d->s[i].audio_path);
    static const char *ext[] = {"mp3", "opus", "ogg", "wav", "m4a", "flac", NULL};
    for (int k = 0; ext[k]; k++)
    {
        char *p = xasprintf("%s/%03d.%s", d->audio_dir, i + 1, ext[k]);
        if (file_exists(p))
            return p;
        free(p);
    }
    return NULL;
}

/**
 * Name:        deck_audio_target
 *
 * @brief       Where `build` writes a slide's narration.
 *
 * Inputs:
 * @param[in]     d          lecture.
 * @param[in]     i          slide index.
 *
 * Outputs:
 * @return       New heap path using the configured audio format.
 */
char *deck_audio_target(Deck *d, int i)
{
    return xasprintf("%s/%03d.%s", d->audio_dir, i + 1, audio_ext());
}

/**
 * Name:        deck_narration_file
 *
 * @brief       Path of a slide's narration script (NNN.txt).
 *
 * Inputs:
 * @param[in]     d          lecture.
 * @param[in]     i          slide index.
 *
 * Outputs:
 * @return       New heap path.
 */
char *deck_narration_file(Deck *d, int i)
{
    return xasprintf("%s/%03d.txt", d->audio_dir, i + 1);
}

/**
 * Name:        deck_auto_text
 *
 * @brief       Spoken version of a slide's own title and text.
 *
 * Inputs:
 * @param[in]     d          lecture.
 * @param[in]     i          slide index.
 *
 * Outputs:
 * @return       New heap string (may be empty).
 */
char *deck_auto_text(Deck *d, int i)
{
    Slide *s = &d->s[i];
    Str o;
    str_init(&o);
    if (s->title && *s->title)
    {
        char *t = math_speak_text(s->title);
        str_add(&o, t);
        size_t L = strlen(t);
        if (L && !strchr(".!?:", t[L - 1]))
            str_addc(&o, '.');
        str_addc(&o, ' ');
        free(t);
    }
    if (s->styled && *s->styled)
    {
        char *b = styled_to_speech(s->styled);
        str_add(&o, b);
        free(b);
    }
    char *r = str_take(&o);
    char *t = xstrdup(trim(r));
    free(r);
    return t;
}

/**
 * Name:        deck_narration
 *
 * @brief       What should be spoken for a slide.
 *
 * Description: Applies the priority order described in the file overview.
 *
 * Inputs:
 * @param[in]     d          lecture.
 * @param[in]     i          slide index.
 *
 * Outputs:
 * @return       New heap string.
 */
char *deck_narration(Deck *d, int i)
{
    Slide *s = &d->s[i];
    if (s->say && *s->say)
        return math_speak_text(s->say);
    char *nf = deck_narration_file(d, i);
    char *txt = read_file(nf, NULL);
    free(nf);
    if (txt)
    {
        char *t = xstrdup(trim(txt));
        free(txt);
        if (*t)
            return t;
        free(t);
    }
    return deck_auto_text(d, i);
}
