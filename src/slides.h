/**
 * @file    slides.h
 *
 * lecture files (.slides)
 *
 * @verbatim
 * % title:  Recursion                    header (before the first slide)
 * % author: Sandeep Mathew
 * % set tts_engine = piper               any config key, for this lecture only
 * %% comment
 *
 * --- Slide title                        starts a slide
 * @art   dragon.txt                      ASCII / ANSI art (.txt .ans .asc ...)
 * @image photo.png                       picture, drawn with colour blocks
 * @mode  ascii                           image style: blocks | ascii | mono
 * @layout left                           auto | left | right | top | bottom | full | text
 * @split 40                              % of the screen for the art
 * @audio intro.mp3                       explicit audio (else lecture.audio/003.mp3)
 * @say   Spoken narration, if it should differ from the slide text.
 * @wait  8                               auto-advance after N s when there is no audio
 * @begin art                             inline art until @end
 * @begin say                             multi-line narration until @end
 * Markdown-lite body: # heading, - bullets, 1. lists, > quotes, ``` code ```,
 * inline $x^2$ and display $$ \frac{a}{b} $$ math.
 *
 * The old cursespp metafile (one art file name per line) still works.
 * @endverbatim
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_SLIDES_H
#define CPP_SLIDES_H
#include "common.h"

/** @brief One slide of a lecture: title, body, art/picture, audio and timing. */
typedef struct
{
    char *title;
    char *styled;   /**< body, styled text */
    char *art_path; /**< resolved */
    char *art_inline;
    char *image_path; /**< resolved */
    char *image_mode;
    char *audio_path; /**< resolved explicit audio */
    char *say;
    char *layout;
    double wait;
    int split;
    int line; /**< line number in the source file */
} Slide;

/** @brief A loaded lecture: metadata, slides and the folder holding its narration audio. */
typedef struct
{
    char *path;      /**< lecture file */
    char *dir;       /**< its folder; relative names resolve here */
    char *title;     /**< "% title:" or the file name */
    char *author;    /**< "% author:" or "" */
    char *audio_dir; /**< narration folder, default <lecture>.audio */
    Slide *s;        /**< slides in order */
    int n;           /**< number of slides */
    int legacy;      /**< loaded from an old cursespp metafile */
} Deck;

int deck_is_deck(const char *path);
Deck *deck_load(const char *path, char *err, size_t errlen);
void deck_free(Deck *d);

char *deck_audio_file(Deck *d, int i);     /**< existing audio for slide i, or NULL */
char *deck_audio_target(Deck *d, int i);   /**< where `build` writes slide i */
char *deck_narration_file(Deck *d, int i); /**< lecture.audio/003.txt */
char *deck_narration(Deck *d, int i);      /**< @say > 003.txt > title + body */
char *deck_auto_text(Deck *d, int i);      /**< title + body as speech (no override) */

#endif
