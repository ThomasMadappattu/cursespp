/**
 * @file    viewer.c
 *
 * Full-screen viewer for a single piece of ASCII/ANSI art or a picture.
 *
 * Art is centred when it fits and scrollable when it does not (DOS art is often
 * taller than a screen).  Pictures are re-converted to the window size, and m
 * cycles the rendering style so the same image can be compared as colour
 * blocks, coloured ASCII and plain ASCII.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "config.h"
#include "grid.h"
#include "ui.h"

#include <stdlib.h>
#include <string.h>

/**
 * Name:        viewer_run
 *
 * @brief       View an art or image file until the user presses q.
 *
 * Inputs:
 * @param[in]     path       file to show.
 *
 * Outputs:
 * @return       0.
 */
int viewer_run(const char *path)
{
    const char *mode = cfg("image_mode");
    int img = grid_is_image(path);
    Grid *g = NULL;
    int gw = -1, gh = -1, oy = 0, ox = 0;
    char err[200] = "";
    const char *cur_mode = NULL;
    timeout(-1);
    for (;;)
    {
        int H = LINES - 2, W = COLS;
        if (img && (gw != W || gh != H || cur_mode != mode))
        {
            grid_free(g);
            g = grid_load_image(path, W, H, mode, err, sizeof err);
            gw = W;
            gh = H;
            cur_mode = mode;
        }
        else if (!img && !g)
        {
            g = grid_load_art(path);
            if (!g)
                snprintf(err, sizeof err, "cannot read file");
        }
        erase();
        ui_attr(TH_PBAR);
        ui_fill(0, 0, 1, COLS);
        char *t = g ? xasprintf(" %s  %dx%d%s%s", path_basename(path), g->w, g->h, img ? "  " : "",
                                img ? mode : "")
                    : xasprintf(" %s", path_basename(path));
        ui_put(0, 0, t, COLS);
        free(t);
        if (g)
        {
            if (oy > g->h - H)
                oy = g->h - H;
            if (ox > g->w - W)
                ox = g->w - W;
            if (oy < 0)
                oy = 0;
            if (ox < 0)
                ox = 0;
            int x = g->w < W ? (W - g->w) / 2 : 0, y = g->h < H ? (H - g->h) / 2 : 0;
            ui_grid(g, 1 + y, x, g->h < H ? g->h : H, g->w < W ? g->w : W, oy, ox);
        }
        else
        {
            ui_attr(TH_ERROR);
            ui_put(LINES / 2, 2, err, COLS - 4);
        }
        ui_attr(TH_PDIM);
        ui_put(LINES - 1, 1,
               img ? "m style (blocks/ascii/mono)   arrows scroll   q back"
                   : "arrows / PgUp PgDn scroll   q back",
               COLS - 2);
        refresh();
        int c = getch();
        switch (c)
        {
        case KEY_DOWN:
        case 'j':
            oy++;
            break;
        case KEY_UP:
        case 'k':
            oy--;
            break;
        case KEY_RIGHT:
        case 'l':
            ox += 4;
            break;
        case KEY_LEFT:
        case 'h':
            ox -= 4;
            break;
        case KEY_NPAGE:
        case ' ':
            oy += H - 1;
            break;
        case KEY_PPAGE:
        case 'b':
            oy -= H - 1;
            break;
        case KEY_HOME:
            oy = ox = 0;
            break;
        case 'm':
            mode = !strcmp(mode, "blocks") ? "ascii" : !strcmp(mode, "ascii") ? "mono" : "blocks";
            break;
        case 'q':
        case 27:
        case KEY_F(10):
        case KEY_F(3):
        case '\n':
            grid_free(g);
            return 0;
        }
    }
}
