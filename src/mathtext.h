/**
 * @file    mathtext.h
 *
 * render a TeX subset as plain-text (Unicode) math, and as speech
 *
 * @verbatim
 * Supported: \frac \dfrac \binom \sqrt[n]{} ^ _ ' \sum \prod \int \oint \lim \max ...
 *            \left( \right) and auto-growing ( ), matrices (pmatrix bmatrix vmatrix
 *            Bmatrix cases aligned array), \\ and & at top level, Greek, relations,
 *            arrows, set theory, \mathbb, \mathcal, \hat \bar \vec \dot \overline ...
 * @endverbatim
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_MATHTEXT_H
#define CPP_MATHTEXT_H
#include "common.h"

int math_render(const char *tex, StrList *lines); /**< 2-D display form; returns line count */
char *math_inline(const char *tex);               /**< single-line form */
char *math_speak(const char *tex);                /**< words, for text-to-speech */

/* replace $...$ with inline math and $$...$$ (on one line) with inline too;
   used for titles and short text */
char *math_inline_text(const char *s);
/* replace all math in a text by its spoken form (for narration) */
char *math_speak_text(const char *s);

#endif
