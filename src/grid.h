/**
 * @file    grid.h
 *
 * coloured character grids for ASCII art, ANSI art (.ans, CP437) and images
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_GRID_H
#define CPP_GRID_H
#include "common.h"

/* cell attribute bits (GCell.attr) */
#define GA_BOLD  1 /**< bold / bright */
#define GA_BLINK 2 /**< blink (shown as bright background) */
#define GA_REV   4 /**< reverse video */
#define GA_UNDER 8 /**< underline */

/** @brief One character cell of a Grid: glyph, xterm-256 colours and attributes. */
typedef struct
{
    uint32_t ch;  /**< 0 = empty (space) */
    short fg, bg; /**< -1 default, 0..255 xterm palette */
    unsigned char attr;
} GCell;

/** @brief Growable 2-D array of coloured cells holding ASCII/ANSI art or a converted picture. */
typedef struct
{
    int w;     /**< width in cells */
    int h;     /**< rows in use */
    int cap_h; /**< rows allocated (grows by doubling) */
    GCell *c;  /**< w * cap_h cells, row-major */
} Grid;

Grid *grid_new(int w, int h);
void grid_free(Grid *g);
GCell *grid_at(Grid *g, int x, int y); /**< grows the grid as needed */

/* art: plain text, ANSI escape art (UTF-8 or CP437 .ans with SAUCE) */
Grid *grid_load_art(const char *path);
Grid *grid_from_text(const char *data, size_t len, int force_cp437);

/* images (png/jpg/gif/bmp/webp via ffmpeg or ImageMagick; ppm/pgm natively).
   mode: "blocks" | "ascii" | "mono".  Fits inside maxw x maxh cells. */
Grid *grid_load_image(const char *path, int maxw, int maxh, const char *mode, char *err,
                      size_t errlen);

int grid_is_image(const char *path);
int grid_is_art(const char *path);

/* print to a terminal using 256-colour escapes (for `cursespp ansi FILE`) */
void grid_print(const Grid *g, FILE *fp);

int rgb_to_256(int r, int g, int b);

#endif
