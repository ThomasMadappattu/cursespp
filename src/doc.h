/**
 * @file    doc.h
 *
 * "styled text" and its layout into screen lines
 *
 * @verbatim
 * Styled text is a list of '\n'-separated logical lines, each starting with a
 * style letter.  Upper case starts a new block (blank line before it), lower
 * case continues the previous block.
 *
 *     P p  paragraph (wrapped)          H h  heading (bold)
 *     Q q  block quote (indented)       L l  list item ("• text", hanging indent)
 *     R r  raw / preformatted (no wrap) C c  centred
 *     M m  display math (TeX source, rendered in 2-D)
 * @endverbatim
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_DOC_H
#define CPP_DOC_H
#include "common.h"

/** @brief One display line produced by doc_layout(). */
typedef struct
{
    char style; /**< upper-case style letter, or 'B' for a blank line */
    int src;    /**< index of the logical line it came from */
    int indent; /**< columns of left padding */
    char *text;
} DLine;

/** @brief Growable array of display lines. */
typedef struct
{
    DLine *v; /**< the lines */
    int n;    /**< number of lines */
    int cap;  /**< slots allocated */
} DLines;

/* math != 0: render $..$ inline and M lines as 2-D math */
void doc_layout(const char *styled, int width, int math, DLines *out);
void dl_free(DLines *d);

/* plain text of a range of display lines (for read-aloud) */
char *dl_text(const DLines *d, int from, int to);

/* markdown-lite (used in lecture slides) -> styled text
   '# heading', '- item', '1. item', '> quote', ``` code ```, $$ math $$ */
char *markdown_to_styled(const char *md);

/* styled text -> plain text suitable for speech (math spoken, markers removed) */
char *styled_to_speech(const char *styled);

#endif
