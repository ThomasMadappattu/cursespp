/**
 * @file    book.h
 *
 * load Project Gutenberg plain text and EPUB books into chapters of styled text
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_BOOK_H
#define CPP_BOOK_H
#include "common.h"

/** @brief One chapter of a book: its title and its body as styled text (see doc.h). */
typedef struct
{
    char *title; /**< chapter title for the table of contents */
    char *text;  /**< styled text, see doc.h */
} Chapter;

/** @brief A loaded book: metadata plus chapters, independent of the original file format. */
typedef struct
{
    char *path;   /**< file it was loaded from */
    char *title;  /**< from metadata, or the file name */
    char *author; /**< "" when unknown */
    char *format; /**< "EPUB", "Gutenberg text", "HTML" ... */
    Chapter *ch;  /**< chapters in reading order */
    int n;        /**< number of chapters */
} Book;

int book_is_book(const char *path); /**< .txt .epub .htm(l) .md */
Book *book_load(const char *path, char *err, size_t errlen);
void book_free(Book *b);

/* quick metadata for the browser's info panel (title, author, chapter count) */
char *book_summary(const char *path);

/* HTML/XHTML -> styled text (exposed for reuse) */
char *html_to_styled(const char *html);

#endif
