/**
 * @file    presenter.c
 *
 * The lecture presenter.
 *
 * Each slide is composed from up to three parts - a title, a piece of art (ASCII
 * /ANSI art or a picture) and Markdown text with math - arranged by a layout:
 *
 * @verbatim
 *     left / right   art beside text (art width = its natural width or split%)
 *     top / bottom   art above or below text
 *     full           art only;  text  text only
 *     auto           chooses: no art -> text, no text -> full, narrow art or a
 *                    picture -> left, wide art -> top
 * @endverbatim
 *
 * Text art cannot be scaled, so it is centred and cropped if the terminal is
 * small; pictures are converted to exactly the space available, and re-converted
 * on resize.
 *
 * Narration: entering a slide starts its audio file (or live TTS when enabled).
 * Autoplay advances when the audio ends; slides without audio advance after
 * \@wait seconds, or after an estimate of reading time (2.5 words per second,
 * minimum 4 s).  Space pauses both the audio (SIGSTOP to the player) and the
 * clock, so a lecture can be paused mid-sentence and resumed exactly.
 *
 * The screen is fully redrawn every 200 ms tick; it is cheap and keeps the
 * clock and the ♪ indicator live without any partial-update bookkeeping.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "config.h"
#include "doc.h"
#include "grid.h"
#include "mathtext.h"
#include "slides.h"
#include "tts.h"
#include "ui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

typedef struct
{
    Deck *d;
    int idx;
    Grid *art; /* cached art for idx */
    int art_idx, art_w, art_h;
    char *art_mode;
    char art_err[200];
    DLines text;
    int text_idx, text_w, scroll;
    pid_t audio;
    int has_audio; /* current slide has audio playing/played */
    int audio_on, autoplay, paused, live;
    double t0, paused_at, paused_total;
    double advance_at; /* autoplay: time to go to next slide, 0 = none */
    char status[200];
    const char *image_mode;
} Pres;

/**
 * Name:        now
 *
 * @brief       Wall-clock time in seconds.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Seconds since the epoch, with microsecond resolution.
 */
static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

/**
 * Name:        elapsed
 *
 * @brief       Time spent on the current slide, excluding pauses.
 *
 * Inputs:
 * @param[in]     p          presenter state.
 *
 * Outputs:
 * @return       Seconds.
 */
static double elapsed(Pres *p)
{
    double t = (p->paused ? p->paused_at : now()) - p->t0 - p->paused_total;
    return t < 0 ? 0 : t;
}

/**
 * Name:        stop_audio
 *
 * @brief       Stop the current slide's narration.
 *
 * Inputs:
 * @param[in,out] p          presenter state.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void stop_audio(Pres *p)
{
    if (p->audio > 0)
        proc_kill(p->audio);
    p->audio = -1;
}

/**
 * Name:        start_audio
 *
 * @brief       Start the current slide's narration.
 *
 * Description: Uses the slide's audio file; without one, live TTS speaks the narration text if
 *              enabled.
 *
 * Inputs:
 * @param[in,out] p          presenter state.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void start_audio(Pres *p)
{
    stop_audio(p);
    p->has_audio = 0;
    if (!p->audio_on)
        return;
    char *f = deck_audio_file(p->d, p->idx);
    if (f)
    {
        p->audio = audio_play(f);
        if (p->audio <= 0)
            snprintf(p->status, sizeof p->status,
                     "No audio player found (install mpg123/ffmpeg/mpv)");
        free(f);
    }
    else if (p->live)
    {
        char *t = deck_narration(p->d, p->idx);
        if (t && *t)
            p->audio = speak_async(t);
        free(t);
    }
    p->has_audio = p->audio > 0;
}

/**
 * Name:        word_count
 *
 * @brief       Count words in a string.
 *
 * Inputs:
 * @param[in]     s          text.
 *
 * Outputs:
 * @return       Number of words.
 */
static int word_count(const char *s)
{
    int n = 0, in = 0;
    for (; *s; s++)
    {
        int w = (*s != ' ' && *s != '\n' && *s != '\t');
        if (w && !in)
            n++;
        in = w;
    }
    return n;
}

/**
 * Name:        enter_slide
 *
 * @brief       Show a slide: reset scroll and clock, start its narration.
 *
 * Inputs:
 * @param[in,out] p          presenter state.
 * @param[in]     i          slide index (clamped to the valid range).
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void enter_slide(Pres *p, int i)
{
    if (i < 0)
        i = 0;
    if (i >= p->d->n)
        i = p->d->n - 1;
    p->idx = i;
    p->scroll = 0;
    p->paused = 0;
    p->paused_total = 0;
    p->t0 = now();
    p->advance_at = 0;
    start_audio(p);
}

/* ------------------------------------------------------------------ content */

/**
 * Name:        cur
 *
 * @brief       The current slide.
 *
 * Inputs:
 * @param[in]     p          presenter state.
 *
 * Outputs:
 * @return       Pointer to the slide.
 */
static Slide *cur(Pres *p)
{
    return &p->d->s[p->idx];
}

/**
 * Name:        load_art
 *
 * @brief       Load or re-convert the current slide's art for a given space.
 *
 * Description: Text art is loaded once per slide; pictures again whenever the available size or
 *              the image style changes.
 *
 * Inputs:
 * @param[in,out] p          presenter state.
 * @param[in]     maxw       available columns.
 * @param[in]     maxh       available rows.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void load_art(Pres *p, int maxw, int maxh)
{
    Slide *s = cur(p);
    const char *mode = s->image_mode ? s->image_mode : p->image_mode;
    int need = p->art_idx != p->idx || !p->art_mode || strcmp(p->art_mode, mode) != 0;
    if (s->image_path && (p->art_w != maxw || p->art_h != maxh))
        need = 1;
    if (!need)
        return;
    grid_free(p->art);
    p->art = NULL;
    p->art_err[0] = 0;
    p->art_idx = p->idx;
    p->art_w = maxw;
    p->art_h = maxh;
    free(p->art_mode);
    p->art_mode = xstrdup(mode);
    if (s->image_path)
    {
        p->art = grid_load_image(s->image_path, maxw, maxh, mode, p->art_err, sizeof p->art_err);
    }
    else if (s->art_path)
    {
        p->art = grid_load_art(s->art_path);
        if (!p->art)
            snprintf(p->art_err, sizeof p->art_err, "cannot read %s", path_basename(s->art_path));
    }
    else if (s->art_inline)
    {
        p->art = grid_from_text(s->art_inline, strlen(s->art_inline), 0);
    }
}

/**
 * Name:        has_art
 *
 * @brief       Whether a slide has art or a picture.
 *
 * Inputs:
 * @param[in]     s          slide.
 *
 * Outputs:
 * @return       1 or 0.
 */
static int has_art(Slide *s)
{
    return s->image_path || s->art_path || s->art_inline;
}

/**
 * Name:        has_text
 *
 * @brief       Whether a slide has any body text.
 *
 * Inputs:
 * @param[in]     s          slide.
 *
 * Outputs:
 * @return       1 or 0.
 */
static int has_text(Slide *s)
{
    for (const char *c = s->styled; c && *c; c++)
        if (*c != '\n' && *c != ' ')
            return 1;
    return 0;
}

/**
 * Name:        layout_text
 *
 * @brief       Lay out the current slide's text for a width (cached).
 *
 * Inputs:
 * @param[in,out] p          presenter state.
 * @param[in]     w          columns.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void layout_text(Pres *p, int w)
{
    if (p->text_idx == p->idx && p->text_w == w && p->text.n)
        return;
    dl_free(&p->text);
    doc_layout(cur(p)->styled, w, 1, &p->text);
    p->text_idx = p->idx;
    p->text_w = w;
}

/**
 * Name:        draw_text
 *
 * @brief       Draw slide text in a region, vertically centred or scrollable.
 *
 * Description: When the text is longer than the region, ↑/↓ scroll it and arrows in the margin
 *              show that more exists.
 *
 * Inputs:
 * @param[in,out] p          presenter state.
 * @param[in]     y          top row.
 * @param[in]     x          left column.
 * @param[in]     h          rows available.
 * @param[in]     w          columns available.
 * @param[in]     center_v   non-zero to centre short text vertically.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void draw_text(Pres *p, int y, int x, int h, int w, int center_v)
{
    layout_text(p, w);
    int n = p->text.n;
    int off = 0;
    if (n <= h)
    {
        if (center_v)
            off = (h - n) / 2;
        p->scroll = 0;
    }
    else
    {
        if (p->scroll > n - h)
            p->scroll = n - h;
        if (p->scroll < 0)
            p->scroll = 0;
    }
    for (int i = 0; i < h && p->scroll + i < n; i++)
    {
        DLine *l = &p->text.v[p->scroll + i];
        if (l->style == 'B')
            continue;
        int role = TH_PTEXT;
        if (l->style == 'H')
            role = TH_PHEAD;
        else if (l->style == 'M')
            role = TH_PMATH;
        else if (l->style == 'R')
            role = TH_PMATH;
        else if (l->style == 'Q')
            role = TH_PDIM;
        ui_attr(role);
        ui_put(y + off + i, x + l->indent, l->text, w - l->indent);
    }
    if (n > h)
    {
        ui_attr(TH_PDIM);
        if (p->scroll > 0)
            ui_put(y, x + w - 1, "▲", 1);
        if (p->scroll + h < n)
            ui_put(y + h - 1, x + w - 1, "▼", 1);
    }
}

/**
 * Name:        draw_art
 *
 * @brief       Draw the current art centred in a region, cropping if it is larger.
 *
 * Inputs:
 * @param[in]     p          presenter state.
 * @param[in]     y          top row.
 * @param[in]     x          left column.
 * @param[in]     h          rows available.
 * @param[in]     w          columns available.
 *
 * Outputs:
 * @return       Nothing.
 */
static void draw_art(Pres *p, int y, int x, int h, int w)
{
    if (!p->art)
    {
        if (p->art_err[0])
        {
            ui_attr(TH_PDIM);
            ui_put(y + h / 2, x + 1, p->art_err, w - 2);
        }
        return;
    }
    int gw = p->art->w, gh = p->art->h;
    int ox = gw < w ? (w - gw) / 2 : 0, oy = gh < h ? (h - gh) / 2 : 0;
    int cx = gw > w ? (gw - w) / 2 : 0, cy = 0; /* crop: keep the top, centre horizontally */
    ui_grid(p->art, y + oy, x + ox, gh < h ? gh : h, gw < w ? gw : w, cy, cx);
}

/**
 * Name:        draw
 *
 * @brief       Draw the whole presenter screen.
 *
 * Description: Top bar (lecture, autoplay/audio state, slide clock, slide number), slide title
 *              with underline, the content arranged by the layout rules in the file overview, a
 *              progress line and a key hint or status line.
 *
 * Inputs:
 * @param[in,out] p          presenter state.
 *
 * Outputs:
 *                p          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void draw(Pres *p)
{
    Slide *s = cur(p);
    ui_attr(TH_PTEXT);
    erase();

    /* top bar */
    ui_attr(TH_PBAR);
    ui_fill(0, 0, 1, COLS);
    char right[96];
    double el = elapsed(p);
    snprintf(right, sizeof right, " %s%s%d:%02d  %d/%d ", p->autoplay ? "AUTO " : "",
             p->has_audio ? (p->paused ? "‖ " : (proc_alive(p->audio) ? "♪ " : "  "))
                          : (p->audio_on ? "" : "mute "),
             (int)el / 60, (int)el % 60, p->idx + 1, p->d->n);
    int rw = utf8_width(right);
    char *left = xasprintf(" %s%s%s", p->d->title, *p->d->author ? " — " : "", p->d->author);
    ui_put(0, 0, left, COLS - rw - 1);
    free(left);
    ui_put(0, COLS - rw, right, rw);

    int top = 2;
    if (s->title && *s->title)
    {
        char *t = math_inline_text(s->title);
        int tw = utf8_width(t);
        ui_attr(TH_PHEAD);
        ui_put(1 + 1, tw < COLS ? (COLS - tw) / 2 : 0, t, COLS);
        ui_attr(TH_PDIM);
        int uw = tw + 4 < COLS - 4 ? tw + 4 : COLS - 4;
        for (int i = 0; i < uw; i++)
            mvaddstr(3, (COLS - uw) / 2 + i, "─");
        free(t);
        top = 5;
    }
    int bottom = LINES - 2; /* last content row */
    int H = bottom - top + 1, W = COLS - 4, X = 2;
    if (H < 3)
        H = 3;

    const char *lay = s->layout ? s->layout : "auto";
    int art = has_art(s), txt = has_text(s);
    int split = s->split > 0 ? s->split : cfg_int("present_split");
    if (split < 10 || split > 90)
        split = 50;
    char chosen[16];
    snprintf(chosen, sizeof chosen, "%s", lay);
    if (!strcmp(lay, "auto"))
    {
        if (!art)
            snprintf(chosen, sizeof chosen, "text");
        else if (!txt)
            snprintf(chosen, sizeof chosen, "full");
        else if (s->image_path)
            snprintf(chosen, sizeof chosen, "left");
        else
        {
            load_art(p, W, H);
            int aw = p->art ? p->art->w : 0, ah = p->art ? p->art->h : 0;
            if (aw <= W * 55 / 100)
                snprintf(chosen, sizeof chosen, "left");
            else if (ah <= H * 60 / 100)
                snprintf(chosen, sizeof chosen, "top");
            else
                snprintf(chosen, sizeof chosen, "left");
        }
    }
    if (!art && strcmp(chosen, "text") != 0)
        snprintf(chosen, sizeof chosen, "text");

    if (!strcmp(chosen, "text") || !art)
    {
        int w = W > 90 ? 90 : W;
        draw_text(p, top, (COLS - w) / 2, H, w, 1);
    }
    else if (!strcmp(chosen, "full") || !txt)
    {
        load_art(p, W, H);
        draw_art(p, top, X, H, W);
    }
    else if (!strcmp(chosen, "left") || !strcmp(chosen, "right"))
    {
        int aw = W * split / 100;
        if (!s->image_path)
        {
            load_art(p, W, H);
            if (p->art && p->art->w + 2 < aw)
                aw = p->art->w + 2;
        }
        load_art(p, aw, H);
        int tw = W - aw - 3;
        if (!strcmp(chosen, "left"))
        {
            draw_art(p, top, X, H, aw);
            draw_text(p, top, X + aw + 3, H, tw, 1);
        }
        else
        {
            draw_text(p, top, X, H, tw, 1);
            draw_art(p, top, X + tw + 3, H, aw);
        }
    }
    else
    { /* top / bottom */
        int ah = H * split / 100;
        if (!s->image_path)
        {
            load_art(p, W, H);
            if (p->art && p->art->h < ah)
                ah = p->art->h;
        }
        load_art(p, W, ah);
        if (p->art && p->art->h < ah)
            ah = p->art->h;
        int th = H - ah - 1;
        if (!strcmp(chosen, "top"))
        {
            draw_art(p, top, X, ah, W);
            int w = W > 90 ? 90 : W;
            draw_text(p, top + ah + 1, (COLS - w) / 2, th, w, 0);
        }
        else
        {
            int w = W > 90 ? 90 : W;
            draw_text(p, top, (COLS - w) / 2, th, w, 0);
            draw_art(p, top + th + 1, X, ah, W);
        }
    }

    /* bottom hints / status */
    ui_attr(p->status[0] ? TH_ERROR : TH_PDIM);
    move(LINES - 1, 0);
    clrtoeol();
    if (p->status[0])
        ui_put(LINES - 1, 1, p->status, COLS - 2);
    else
        ui_put(LINES - 1, 1,
               "←/→ slide  space pause  a auto  r replay  m mute  v voice  o overview  t script  ? "
               "help  q quit",
               COLS - 2);
    /* slide progress */
    ui_attr(TH_PHEAD);
    int pw = COLS * (p->idx + 1) / p->d->n;
    for (int i = 0; i < pw && i < COLS; i++)
        mvaddstr(LINES - 2, i, "▁");
    refresh();
}

static const char *help_text =
    "LECTURE PRESENTER\n\n"
    "  → PgDn Enter n l F12    next slide\n"
    "  ← PgUp Backspace p h    previous slide\n"
    "  Home / End              first / last slide\n"
    "  ↑ ↓                     scroll long slide text\n"
    "  Space                   pause / resume narration (and the auto timer)\n"
    "  a                       autoplay: advance when the narration ends\n"
    "  r                       replay narration\n"
    "  m                       mute / unmute\n"
    "  v                       live voice: speak slides that have no audio file\n"
    "  i                       image style: blocks / ascii / mono\n"
    "  o Tab                   slide overview (type to filter)\n"
    "  g                       go to slide number\n"
    "  t                       show the narration script for this slide\n"
    "  q Esc F10               quit\n\n"
    "Audio comes from lecture.audio/NNN.mp3 (made by `cursespp build`) or @audio.";

/**
 * Name:        present_run
 *
 * @brief       Run the presenter until the user quits.
 *
 * Inputs:
 * @param[in]     path       lecture file.
 * @param[in]     autoplay   non-zero to start in autoplay mode.
 * @param[in]     start      first slide index.
 *
 * Outputs:
 * @return       0 normally, -1 if the lecture could not be opened.
 */
int present_run(const char *path, int autoplay, int start)
{
    char err[256];
    Deck *d = deck_load(path, err, sizeof err);
    if (!d)
    {
        ui_message("Cannot open lecture", err);
        return -1;
    }
    Pres p;
    memset(&p, 0, sizeof p);
    p.d = d;
    p.art_idx = -1;
    p.text_idx = -1;
    p.audio = -1;
    p.audio_on = 1;
    p.autoplay = autoplay;
    p.live = cfg_bool("live_tts");
    p.image_mode = cfg("image_mode");
    if (COLORS < 8 || !has_colors())
        p.image_mode = "mono";
    enter_slide(&p, start);

    for (;;)
    {
        draw(&p);
        p.status[0] = 0;
        timeout(200);
        int c = getch();
        if (c == ERR)
        {
            /*
             * No key within 200 ms: a clock tick.  This is where autoplay lives.
             * When the narration has finished (or there is none) we schedule the
             * move to the next slide once - after a short breath for narrated slides,
             * after @wait or an estimated reading time for silent ones - and take it
             * when the time comes.  Pausing pushes the deadline back.
             */
            if (p.autoplay && !p.paused)
            {
                int playing = p.audio > 0 && proc_alive(p.audio);
                if (!playing && p.advance_at == 0)
                {
                    double wait;
                    if (p.has_audio)
                        wait = 0.8;
                    else if (cur(&p)->wait > 0)
                        wait = cur(&p)->wait - elapsed(&p);
                    else
                    {
                        int words = word_count(cur(&p)->styled) + word_count(cur(&p)->title);
                        wait = (words / 2.5 > 4 ? words / 2.5 : 4) - elapsed(&p);
                    }
                    p.advance_at = now() + (wait > 0 ? wait : 0);
                }
                if (p.advance_at > 0 && now() >= p.advance_at)
                {
                    if (p.idx + 1 < d->n)
                        enter_slide(&p, p.idx + 1);
                    else
                    {
                        p.autoplay = 0;
                        snprintf(p.status, sizeof p.status, "End of lecture.");
                    }
                }
            }
            else if (!p.autoplay && !p.paused && cur(&p)->wait > 0 && !p.has_audio &&
                     elapsed(&p) >= cur(&p)->wait && p.idx + 1 < d->n)
            {
                enter_slide(&p, p.idx + 1);
            }
            continue;
        }
        switch (c)
        {
        case KEY_RIGHT:
        case KEY_NPAGE:
        case '\n':
        case KEY_ENTER:
        case 'n':
        case 'l':
        case KEY_F(12):
            if (p.idx + 1 < d->n)
                enter_slide(&p, p.idx + 1);
            else
                snprintf(p.status, sizeof p.status, "Last slide. q to quit.");
            break;
        case KEY_LEFT:
        case KEY_PPAGE:
        case KEY_BACKSPACE:
        case 127:
        case 'p':
        case 'h':
            if (p.idx > 0)
                enter_slide(&p, p.idx - 1);
            break;
        case KEY_HOME:
            enter_slide(&p, 0);
            break;
        case KEY_END:
            enter_slide(&p, d->n - 1);
            break;
        case KEY_DOWN:
        case 'j':
            p.scroll++;
            break;
        case KEY_UP:
        case 'k':
            p.scroll--;
            break;
        case ' ':
            p.paused = !p.paused;
            if (p.paused)
                p.paused_at = now();
            else
            {
                p.paused_total += now() - p.paused_at;
                if (p.advance_at)
                    p.advance_at += now() - p.paused_at;
            }
            if (p.audio > 0)
                proc_pause(p.audio, p.paused);
            break;
        case 'a':
            p.autoplay = !p.autoplay;
            p.advance_at = 0;
            snprintf(p.status, sizeof p.status, "Autoplay %s", p.autoplay ? "on" : "off");
            break;
        case 'r':
            enter_slide(&p, p.idx);
            break;
        case 'm':
            p.audio_on = !p.audio_on;
            if (!p.audio_on)
                stop_audio(&p);
            else
                start_audio(&p);
            break;
        case 'v':
            p.live = !p.live;
            snprintf(p.status, sizeof p.status, "Live voice %s (%s)", p.live ? "on" : "off",
                     tts_engine());
            if (p.live && p.audio <= 0)
                start_audio(&p);
            break;
        case 'i':
            p.image_mode = !strcmp(p.image_mode, "blocks")  ? "ascii"
                           : !strcmp(p.image_mode, "ascii") ? "mono"
                                                            : "blocks";
            snprintf(p.status, sizeof p.status, "Image style: %s", p.image_mode);
            break;
        case 'o':
        case '\t':
        {
            char **items = xmalloc(sizeof(char *) * (size_t)d->n);
            for (int i = 0; i < d->n; i++)
            {
                char *a = deck_audio_file(d, i);
                char *t = math_inline_text(
                    d->s[i].title && *d->s[i].title
                        ? d->s[i].title
                        : (d->s[i].art_path ? path_basename(d->s[i].art_path) : "(untitled)"));
                items[i] = xasprintf("%3d %s %s", i + 1, a ? "♪" : " ", t);
                free(t);
                free(a);
            }
            int s = ui_choose("Slides", items, d->n, p.idx);
            for (int i = 0; i < d->n; i++)
                free(items[i]);
            free(items);
            if (s >= 0)
                enter_slide(&p, s);
            break;
        }
        case 'g':
        {
            char buf[16] = "";
            if (ui_input("Go to", "Slide number:", buf, sizeof buf) && atoi(buf) > 0)
                enter_slide(&p, atoi(buf) - 1);
            break;
        }
        case 't':
        {
            char *t = deck_narration(d, p.idx);
            char *nf = deck_narration_file(d, p.idx);
            char *a = deck_audio_file(d, p.idx);
            char *m =
                xasprintf("%s\n\n— audio: %s\n— script file: %s", t && *t ? t : "(no narration)",
                          a ? a : "none (run: cursespp build)", nf);
            ui_text_viewer("Narration", m);
            free(m);
            free(t);
            free(nf);
            free(a);
            break;
        }
        case KEY_RESIZE:
            p.art_w = -1;
            p.text_w = -1;
            break;
        case KEY_F(1):
        case '?':
            ui_text_viewer("Help", help_text);
            break;
        case 'q':
        case 27:
        case KEY_F(10):
            stop_audio(&p);
            grid_free(p.art);
            free(p.art_mode);
            dl_free(&p.text);
            deck_free(d);
            return 0;
        }
    }
}
