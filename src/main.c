/**
 * @file    main.c
 *
 * Entry point and command-line interface.
 *
 * Interactive use is a single argument (a directory, book, lecture, art file or
 * legacy metafile) or none at all for the browser.  The sub-commands cover the
 * batch side of the lecture workflow, which is designed to be scriptable:
 *
 * @verbatim
 *     write   lecture.slides            (any editor)
 *     narrate cursespp narrate x.slides  LLM writes x.audio/NNN.txt  (optional)
 *     voice   cursespp build x.slides    TTS writes x.audio/NNN.mp3  (cached)
 *     check   cursespp script x.slides   print what will be said
 *     present cursespp present x.slides -a
 *     share   cursespp pack x.slides     x.tar.gz with text, art and audio
 * @endverbatim
 *
 * Locale: UTF-8 is required for correct output, so if the environment's locale
 * is not UTF-8 we try C.UTF-8 and en_US.UTF-8 before giving up.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "book.h"
#include "config.h"
#include "doc.h"
#include "grid.h"
#include "mathtext.h"
#include "slides.h"
#include "tts.h"
#include "ui.h"

#include <locale.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

/**
 * Name:        usage
 *
 * @brief       Print command-line help.
 *
 * Inputs:
 * @param[in]     fp         output stream.
 *
 * Outputs:
 * @return       Nothing.
 */
static void usage(FILE *fp)
{
    fprintf(fp,
            "cursespp %s - books, ASCII-art lectures and narration in the terminal\n\n"
            "usage:\n"
            "  cursespp [DIR]                    Norton Commander style library browser\n"
            "  cursespp BOOK.txt|.epub|.html     read a book (Gutenberg text cleaned up)\n"
            "  cursespp LECTURE.slides           present a lecture\n"
            "  cursespp ART.ans|.asc|IMAGE.png   view art / picture\n"
            "  cursespp METAFILE                 old cursespp list of art files\n\n"
            "  cursespp present FILE [-a] [-s N] present; -a autoplay, -s start slide\n"
            "  cursespp read FILE                read a book\n"
            "  cursespp build FILE.slides [-f] [--llm]\n"
            "                                    make narration audio for every slide (TTS);\n"
            "                                    -f rebuild all, --llm write scripts first\n"
            "  cursespp narrate FILE.slides [-f] write narration scripts with an LLM\n"
            "  cursespp say \"text\" [-o out.mp3] speak (or save) text with the TTS engine\n"
            "  cursespp math 'TeX' [-s]          render math as text (-s: also spoken form)\n"
            "  cursespp ansi FILE [-w COLS]      print ANSI art / image to the terminal\n"
            "  cursespp script FILE.slides       print what will be spoken for each slide\n"
            "  cursespp pack FILE.slides         bundle lecture + art + audio into .tar.gz\n"
            "  cursespp info FILE                book / lecture summary\n"
            "  cursespp config [--write]         show settings (write ~/.config/cursespp/config)\n",
            CPP_VERSION);
}

/* ------------------------------------------------------------------ build */

/**
 * Name:        human
 *
 * @brief       Human-readable size such as "12.3 KB".
 *
 * Inputs:
 * @param[in]     s          size in bytes.
 * @param[in]     n          size of buf.
 *
 * Outputs:
 * @param[out]    buf        receives the text.
 * @return       Nothing.
 */
static void human(long long s, char *buf, size_t n)
{
    if (s < 1024)
        snprintf(buf, n, "%lld B", s);
    else if (s < 1024 * 1024)
        snprintf(buf, n, "%.1f KB", s / 1024.0);
    else
        snprintf(buf, n, "%.2f MB", s / (1024.0 * 1024.0));
}

/**
 * Name:        cmd_narrate
 *
 * @brief       Write narration scripts for a lecture with the LLM.
 *
 * Description: For each slide without \@say and without an existing script (unless forced), the
 *              model gets the lecture title, slide position, previous slide title, slide text
 *              with math in words and in TeX, and a note about any picture.  Replies are saved
 *              as NNN.txt for editing.  Three failures in a row with no success stop the run
 *              (usually a missing key or wrong URL).
 *
 * Inputs:
 * @param[in]     path       lecture file.
 * @param[in]     force      non-zero to rewrite existing scripts.
 *
 * Outputs:
 * @return       0 on success, 1 if any slide failed.
 */
int cmd_narrate(const char *path, int force)
{
    char err[512];
    Deck *d = deck_load(path, err, sizeof err);
    if (!d)
    {
        fprintf(stderr, "cursespp: %s\n", err);
        return 1;
    }
    mkdir_p(d->audio_dir);
    printf("Narrating %s with %s via %s\n\n", d->title, cfg("llm_model"), cfg("llm_base"));
    int made = 0, failed = 0;
    for (int i = 0; i < d->n; i++)
    {
        Slide *s = &d->s[i];
        char *nf = deck_narration_file(d, i);
        printf("[%d/%d] %s ... ", i + 1, d->n, *s->title ? s->title : "(untitled)");
        fflush(stdout);
        if (s->say)
        {
            printf("has @say, skipped\n");
            free(nf);
            continue;
        }
        if (file_exists(nf) && !force)
        {
            printf("script exists, skipped (-f to redo)\n");
            free(nf);
            continue;
        }
        char *body = deck_auto_text(d, i);
        Str u;
        str_init(&u);
        str_addf(&u, "Lecture: %s\n", d->title);
        str_addf(&u, "This is slide %d of %d.%s\n", i + 1, d->n,
                 i == 0 ? " It is the opening slide." : "");
        if (i > 0)
            str_addf(&u, "Previous slide: %s\n", d->s[i - 1].title);
        str_addf(&u, "\nSlide title: %s\n\nSlide text (math already in words):\n%s\n", s->title,
                 body);
        if (s->styled && strchr(s->styled, '$'))
            str_addf(&u, "\nOriginal slide source with TeX math:\n%s\n", s->styled);
        if (s->art_path || s->image_path || s->art_inline)
            str_addf(&u, "\nThe slide also shows a picture (%s).\n",
                     s->art_path     ? path_basename(s->art_path)
                     : s->image_path ? path_basename(s->image_path)
                                     : "ASCII art");
        str_addf(&u, "\nWrite about %d words of narration for this slide.", cfg_int("llm_words"));
        char *reply = llm_chat(cfg("llm_system"), u.s, err, sizeof err);
        str_free(&u);
        free(body);
        if (!reply)
        {
            printf("FAILED\n  %s\n", err);
            failed++;
            free(nf);
            if (failed >= 3 && made == 0)
            {
                printf("Stopping after repeated failures.\n");
                break;
            }
            continue;
        }
        write_file(nf, reply, strlen(reply));
        printf("ok\n  %s\n\n", reply);
        free(reply);
        free(nf);
        made++;
    }
    printf("\n%d script(s) written to %s/  (edit them freely; `cursespp build` speaks them)\n",
           made, d->audio_dir);
    deck_free(d);
    return failed ? 1 : 0;
}

/**
 * Name:        cmd_build
 *
 * @brief       Synthesise narration audio for every slide of a lecture.
 *
 * Description: Each slide's text is hashed together with the voice settings and the hash stored
 *              in NNN.key; unchanged slides are skipped, so editing one slide and rebuilding
 *              costs one TTS call.  Older audio of the same slide in another format is removed
 *              so the presenter plays the new file.
 *
 * Inputs:
 * @param[in]     path       lecture file.
 * @param[in]     force      non-zero to rebuild every slide.
 * @param[in]     llm        non-zero to run cmd_narrate first.
 *
 * Outputs:
 * @return       0 on success, 1 if any slide failed.
 */
int cmd_build(const char *path, int force, int llm)
{
    if (llm)
        cmd_narrate(path, 0);
    char err[512];
    Deck *d = deck_load(path, err, sizeof err);
    if (!d)
    {
        fprintf(stderr, "cursespp: %s\n", err);
        return 1;
    }
    char *eng = tts_describe();
    printf("Building narration for \"%s\" (%d slides)\nvoice: %s\nformat: %s -> %s/\n\n", d->title,
           d->n, eng, audio_ext(), d->audio_dir);
    free(eng);
    if (!strcmp(tts_engine(), "none"))
    {
        printf("No TTS engine available. Install espeak-ng or piper, or set tts_engine = api.\n");
        deck_free(d);
        return 1;
    }
    mkdir_p(d->audio_dir);
    long long total = 0;
    int ok = 0, cached = 0, failed = 0, skipped = 0;
    for (int i = 0; i < d->n; i++)
    {
        Slide *s = &d->s[i];
        printf("[%d/%d] %-40.40s ", i + 1, d->n, *s->title ? s->title : "(untitled)");
        fflush(stdout);
        if (s->audio_path)
        {
            printf("uses @audio %s\n", path_basename(s->audio_path));
            total += file_size(s->audio_path) > 0 ? file_size(s->audio_path) : 0;
            skipped++;
            continue;
        }
        char *text = deck_narration(d, i);
        if (!text || !*text)
        {
            printf("nothing to say\n");
            free(text);
            skipped++;
            continue;
        }
        char *target = deck_audio_target(d, i);
        char *keyfile = xasprintf("%s/%03d.key", d->audio_dir, i + 1);
        /*
         * Cache key = hash(narration text, voice settings).  Stored next to the
         * audio as NNN.key; when it matches and the audio exists, the slide is
         * already up to date and costs nothing to "rebuild".
         */
        uint64_t h = fnv1a(text, strlen(text), tts_settings_hash());
        char key[32];
        snprintf(key, sizeof key, "%016llx", (unsigned long long)h);
        char *old = read_file(keyfile, NULL);
        if (!force && old && !strncmp(old, key, 16) && file_exists(target))
        {
            long long sz = file_size(target);
            total += sz;
            char hs[32];
            human(sz, hs, sizeof hs);
            printf("unchanged (%s)\n", hs);
            cached++;
        }
        else if (tts_synth(text, target, err, sizeof err) == 0)
        {
            write_file(keyfile, key, strlen(key));
            /* remove the same slide in other formats so the new file is used */
            static const char *ext[] = {"mp3", "opus", "ogg", "wav", NULL};
            for (int k = 0; ext[k]; k++)
            {
                if (!strcmp(ext[k], audio_ext()))
                    continue;
                char *o = xasprintf("%s/%03d.%s", d->audio_dir, i + 1, ext[k]);
                unlink(o);
                free(o);
            }
            long long sz = file_size(target);
            total += sz;
            char hs[32];
            human(sz, hs, sizeof hs);
            printf("ok (%s, %zu chars)\n", hs, strlen(text));
            ok++;
        }
        else
        {
            printf("FAILED\n  %s\n", err);
            failed++;
            if (failed >= 3 && ok == 0 && cached == 0)
            {
                printf("Stopping after repeated failures; see %s\n", log_path());
                free(old);
                free(keyfile);
                free(target);
                free(text);
                break;
            }
        }
        free(old);
        free(keyfile);
        free(target);
        free(text);
    }
    char hs[32];
    human(total, hs, sizeof hs);
    printf("\n%d made, %d unchanged, %d skipped, %d failed.  Audio total: %s\n", ok, cached,
           skipped, failed, hs);
    printf("Present with:  cursespp present %s -a\n", path);
    deck_free(d);
    return failed ? 1 : 0;
}

/* ------------------------------------------------------------------ pack */

/**
 * Name:        cmd_pack
 *
 * @brief       Bundle a lecture with its art and audio into lecture.tar.gz.
 *
 * Description: Only files inside the lecture's folder are packed (paths stay relative so the
 *              bundle unpacks anywhere); files outside are reported.
 *
 * Inputs:
 * @param[in]     path       lecture file.
 *
 * Outputs:
 * @return       0 on success, 1 on failure.
 */
static int cmd_pack(const char *path)
{
    char err[256];
    Deck *d = deck_load(path, err, sizeof err);
    if (!d)
    {
        fprintf(stderr, "cursespp: %s\n", err);
        return 1;
    }
    char *dirreal = realpath(d->dir, NULL);
    if (!dirreal)
        dirreal = xstrdup(d->dir);
    size_t dl = strlen(dirreal);
    StrList files = {0};
#define ADD(p)                                                                                     \
    do                                                                                             \
    {                                                                                              \
        char *r_ = realpath((p), NULL);                                                            \
        if (r_ && !strncmp(r_, dirreal, dl) && r_[dl] == '/')                                      \
        {                                                                                          \
            int dup_ = 0;                                                                          \
            for (int k_ = 0; k_ < files.n; k_++)                                                   \
                if (!strcmp(files.v[k_], r_ + dl + 1))                                             \
                    dup_ = 1;                                                                      \
            if (!dup_)                                                                             \
                sl_push(&files, xstrdup(r_ + dl + 1));                                             \
        }                                                                                          \
        else if (r_)                                                                               \
            fprintf(stderr, "note: %s is outside the lecture folder, not packed\n", (p));          \
        free(r_);                                                                                  \
    } while (0)
    ADD(path);
    for (int i = 0; i < d->n; i++)
    {
        if (d->s[i].art_path)
            ADD(d->s[i].art_path);
        if (d->s[i].image_path)
            ADD(d->s[i].image_path);
        if (d->s[i].audio_path)
            ADD(d->s[i].audio_path);
    }
    if (is_dir(d->audio_dir))
        ADD(d->audio_dir);
#undef ADD
    char *base = path_strip_ext(path);
    char *out = xasprintf("%s.tar.gz", base);
    char *cwd = getcwd(NULL, 0);
    char *outabs = out[0] == '/' ? xstrdup(out) : xasprintf("%s/%s", cwd ? cwd : ".", out);
    free(cwd);
    char **argv = xcalloc((size_t)files.n + 6, sizeof(char *));
    int a = 0;
    argv[a++] = "tar";
    argv[a++] = "-czf";
    argv[a++] = outabs;
    argv[a++] = "-C";
    argv[a++] = dirreal;
    for (int i = 0; i < files.n; i++)
        argv[a++] = files.v[i];
    argv[a] = NULL;
    int r = run_argv(argv, NULL, NULL);
    if (r == 0)
    {
        char hs[32];
        human(file_size(outabs), hs, sizeof hs);
        printf("Packed %d item(s) into %s (%s)\n", files.n, out, hs);
    }
    else
        fprintf(stderr, "tar failed (see %s)\n", log_path());
    free(argv);
    free(out);
    free(outabs);
    free(base);
    free(dirreal);
    sl_free(&files);
    deck_free(d);
    return r ? 1 : 0;
}

/* ------------------------------------------------------------------ main */

/**
 * Name:        on_signal
 *
 * @brief       Restore the terminal when killed (SIGTERM, SIGHUP).
 *
 * Inputs:
 * @param[in]     sig        signal number.
 *
 * Outputs:
 * @return       Does not return.
 */
static void on_signal(int sig)
{
    (void)sig;
    endwin();
    _exit(1);
}

/**
 * Name:        with_ui
 *
 * @brief       Run a function inside curses mode.
 *
 * Inputs:
 * @param[in]     fn         function to run.
 * @param[in]     arg        its argument.
 *
 * Outputs:
 * @return       The function's result.
 */
static int with_ui(int (*fn)(void *), void *arg)
{
    ui_init();
    int r = fn(arg);
    ui_end();
    return r;
}

typedef struct
{
    const char *path;
    int autoplay, start;
} OpenArgs;

/**
 * Name:        open_any
 *
 * @brief       Open a path with the right screen for its type.
 *
 * Inputs:
 * @param[in]     v          OpenArgs.
 *
 * Outputs:
 * @return       The screen's result.
 */
static int open_any(void *v)
{
    OpenArgs *a = v;
    const char *p = a->path;
    if (!p || is_dir(p))
        return browser_run(p ? p : ".");
    if (deck_is_deck(p))
        return present_run(p, a->autoplay, a->start);
    if (grid_is_image(p) || grid_is_art(p))
        return viewer_run(p);
    if (ends_with_ci(p, ".epub") || ends_with_ci(p, ".html") || ends_with_ci(p, ".htm") ||
        ends_with_ci(p, ".md"))
        return reader_run(p);
    /* plain file: old cursespp metafile (list of art files)? */
    char err[64];
    Deck *d = deck_load(p, err, sizeof err);
    int legacy = d && d->legacy;
    deck_free(d);
    if (legacy)
        return present_run(p, a->autoplay, a->start);
    return reader_run(p);
}

/**
 * Name:        open_reader
 *
 * @brief       Open a path in the book reader.
 *
 * Inputs:
 * @param[in]     v          OpenArgs.
 *
 * Outputs:
 * @return       reader_run's result.
 */
static int open_reader(void *v)
{
    return reader_run(((OpenArgs *)v)->path);
}

/**
 * Name:        open_present
 *
 * @brief       Open a path in the presenter.
 *
 * Inputs:
 * @param[in]     v          OpenArgs.
 *
 * Outputs:
 * @return       present_run's result.
 */
static int open_present(void *v)
{
    OpenArgs *a = v;
    return present_run(a->path, a->autoplay, a->start);
}

/**
 * Name:        main
 *
 * @brief       Program entry point: parse the command line and dispatch.
 *
 * Inputs:
 * @param[in]     argc       argument count.
 * @param[in]     argv       arguments.
 *
 * Outputs:
 * @return       Process exit status.
 */
int main(int argc, char *argv[])
{
    setlocale(LC_ALL, "");
    if (!strstr(setlocale(LC_CTYPE, NULL), "UTF-8") && !strstr(setlocale(LC_CTYPE, NULL), "utf8"))
        if (!setlocale(LC_CTYPE, "C.UTF-8"))
            setlocale(LC_CTYPE, "en_US.UTF-8");
    cfg_load();
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);

    if (argc < 2)
    {
        OpenArgs a = {".", 0, 0};
        return with_ui(open_any, &a);
    }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "-h") || !strcmp(cmd, "--help") || !strcmp(cmd, "help"))
    {
        usage(stdout);
        return 0;
    }
    if (!strcmp(cmd, "-v") || !strcmp(cmd, "--version"))
    {
        printf("cursespp %s\n", CPP_VERSION);
        return 0;
    }

    /* flags shared by several commands */
    int force = 0, llm = 0, autoplay = 0, start = 0, speakf = 0, width = 0;
    const char *out = NULL;
    StrList pos = {0};
    for (int i = 2; i < argc; i++)
    {
        if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--force"))
            force = 1;
        else if (!strcmp(argv[i], "--llm"))
            llm = 1;
        else if (!strcmp(argv[i], "-a") || !strcmp(argv[i], "--auto"))
            autoplay = 1;
        else if (!strcmp(argv[i], "-s") && i + 1 < argc && !strcmp(cmd, "present"))
            start = atoi(argv[++i]) - 1;
        else if (!strcmp(argv[i], "-s") || !strcmp(argv[i], "--speak"))
            speakf = 1;
        else if (!strcmp(argv[i], "-o") && i + 1 < argc)
            out = argv[++i];
        else if (!strcmp(argv[i], "-w") && i + 1 < argc)
            width = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--write"))
            force = 2;
        else
            sl_push(&pos, xstrdup(argv[i]));
    }
    const char *arg = pos.n ? pos.v[0] : NULL;
    int r = 0;

    if (!strcmp(cmd, "present") || !strcmp(cmd, "read"))
    {
        if (!arg)
        {
            usage(stderr);
            return 2;
        }
        OpenArgs a = {arg, autoplay, start < 0 ? 0 : start};
        r = with_ui(!strcmp(cmd, "read") ? open_reader : open_present, &a);
    }
    else if (!strcmp(cmd, "build"))
    {
        if (!arg)
        {
            usage(stderr);
            return 2;
        }
        r = cmd_build(arg, force, llm);
    }
    else if (!strcmp(cmd, "narrate"))
    {
        if (!arg)
        {
            usage(stderr);
            return 2;
        }
        r = cmd_narrate(arg, force);
    }
    else if (!strcmp(cmd, "say"))
    {
        Str t;
        str_init(&t);
        for (int i = 0; i < pos.n; i++)
        {
            if (i)
                str_addc(&t, ' ');
            str_add(&t, pos.v[i]);
        }
        if (!t.len)
        { /* read stdin */
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, stdin)) > 0)
                str_addn(&t, buf, n);
        }
        char *spoken = math_speak_text(t.s ? t.s : "");
        char err[512];
        char *eng = tts_describe();
        fprintf(stderr, "voice: %s\n", eng);
        free(eng);
        if (out)
        {
            r = tts_synth(spoken, out, err, sizeof err);
            if (r)
                fprintf(stderr, "cursespp: %s\n", err);
            else
                printf("wrote %s (%lld bytes)\n", out, file_size(out));
        }
        else
        {
            pid_t p = speak_async(spoken);
            if (p <= 0)
            {
                fprintf(stderr, "cursespp: no TTS engine available\n");
                r = 1;
            }
            else
                while (proc_alive(p))
                    usleep(100000);
        }
        free(spoken);
        str_free(&t);
    }
    else if (!strcmp(cmd, "math"))
    {
        for (int i = 0; i < pos.n; i++)
        {
            StrList l = {0};
            math_render(pos.v[i], &l);
            for (int k = 0; k < l.n; k++)
                printf("%s\n", l.v[k]);
            sl_free(&l);
            if (speakf)
            {
                char *s = math_speak(pos.v[i]);
                printf("\n» %s\n", s);
                free(s);
            }
            if (i + 1 < pos.n)
                printf("\n");
        }
    }
    else if (!strcmp(cmd, "ansi"))
    {
        if (!arg)
        {
            usage(stderr);
            return 2;
        }
        Grid *g;
        char err[256] = "";
        if (grid_is_image(arg))
            g = grid_load_image(arg, width > 0 ? width : 80, 1000, cfg("image_mode"), err,
                                sizeof err);
        else
            g = grid_load_art(arg);
        if (!g)
        {
            fprintf(stderr, "cursespp: %s\n", *err ? err : "cannot read file");
            return 1;
        }
        grid_print(g, stdout);
        grid_free(g);
    }
    else if (!strcmp(cmd, "script"))
    {
        if (!arg)
        {
            usage(stderr);
            return 2;
        }
        char err[256];
        Deck *d = deck_load(arg, err, sizeof err);
        if (!d)
        {
            fprintf(stderr, "cursespp: %s\n", err);
            return 1;
        }
        for (int i = 0; i < d->n; i++)
        {
            char *t = deck_narration(d, i);
            printf("[%d] %s\n%s\n\n", i + 1, d->s[i].title, t && *t ? t : "(silent)");
            free(t);
        }
        deck_free(d);
    }
    else if (!strcmp(cmd, "pack"))
    {
        if (!arg)
        {
            usage(stderr);
            return 2;
        }
        r = cmd_pack(arg);
    }
    else if (!strcmp(cmd, "info"))
    {
        if (!arg)
        {
            usage(stderr);
            return 2;
        }
        if (deck_is_deck(arg))
        {
            char err[256];
            Deck *d = deck_load(arg, err, sizeof err);
            if (!d)
            {
                fprintf(stderr, "cursespp: %s\n", err);
                return 1;
            }
            printf("Lecture: %s\nAuthor:  %s\nSlides:  %d\nAudio:   %s/\n\n", d->title, d->author,
                   d->n, d->audio_dir);
            for (int i = 0; i < d->n; i++)
            {
                char *a = deck_audio_file(d, i);
                char *t = math_inline_text(d->s[i].title);
                printf("%3d %s %s\n", i + 1, a ? "♪" : " ", t);
                free(t);
                free(a);
            }
            deck_free(d);
        }
        else
        {
            char *s = book_summary(arg);
            printf("%s", s);
            free(s);
        }
    }
    else if (!strcmp(cmd, "config"))
    {
        if (force == 2)
        {
            if (file_exists(cfg_user_path()))
            {
                fprintf(stderr, "%s already exists; edit it, or delete it first\n",
                        cfg_user_path());
                return 1;
            }
            FILE *fp = fopen(cfg_user_path(), "w");
            if (!fp)
            {
                perror(cfg_user_path());
                return 1;
            }
            cfg_write_default(fp);
            fclose(fp);
            printf("wrote %s\n", cfg_user_path());
        }
        else
        {
            cfg_write_default(stdout);
            char *e = tts_describe(), *p = player_describe();
            printf("# resolved: tts = %s\n# players found: %s\n", e, p);
            free(e);
            free(p);
        }
    }
    else
    {
        /* a file or directory */
        if (!file_exists(cmd))
        {
            fprintf(stderr, "cursespp: no such file or command: %s\n\n", cmd);
            usage(stderr);
            return 2;
        }
        OpenArgs a = {cmd, autoplay, start};
        r = with_ui(open_any, &a);
    }
    sl_free(&pos);
    return r;
}
