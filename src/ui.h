/**
 * @file    ui.h
 *
 * curses helpers - themes, boxes, function-key bar, dialogs, grid drawing
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_UI_H
#define CPP_UI_H

#ifndef NCURSES_WIDECHAR
#define NCURSES_WIDECHAR 1
#endif
#include "common.h"
#include "grid.h"
#include <curses.h>

enum
{
    TH_PANEL = 1,
    TH_DIR,
    TH_SEL,
    TH_FKNUM,
    TH_FKEY,
    TH_BAR,
    TH_BOOK,
    TH_DECK,
    TH_ART,
    TH_AUDIO,
    TH_TEXT,
    TH_HEAD,
    TH_QUOTE,
    TH_CODE,
    TH_MATH,
    TH_DIALOG,
    TH_DLGSEL,
    TH_ERROR,
    TH_DIM,
    TH_PTEXT,
    TH_PHEAD,
    TH_PMATH,
    TH_PBAR,
    TH_PDIM,
    TH_FIND,
    TH_N
};

void ui_init(void);
void ui_end(void);
void ui_suspend(void); /**< leave curses to run a command in the terminal */
void ui_resume(void);
void ui_set_theme(const char *name);
const char *ui_theme(void);
attr_t ui_role(int role);
void ui_attr(int role);
int ui_put(int y, int x, const char *s, int maxw); /**< returns columns drawn */
void ui_fill(int y, int x, int h, int w);
void ui_box(int y, int x, int h, int w, int dbl);
void ui_hsep(int y, int x, int w, int dbl); /**< ├────┤ inside a double box */
void ui_fkeys(const char *const labels[10]);
void ui_grid(const Grid *g, int y, int x, int h, int w, int offy, int offx);

int ui_choose(const char *title, char **items, int n, int sel);
int ui_input(const char *title, const char *prompt, char *buf, size_t len);
void ui_message(const char *title, const char *msg);
void ui_popup(const char *title, const char *msg); /**< no wait */
void ui_text_viewer(const char *title, const char *text);
int ui_confirm(const char *title, const char *msg);

/* screens */
int reader_run(const char *path);
int present_run(const char *path, int autoplay, int start);
int viewer_run(const char *path);
int browser_run(const char *dir);

/* long-running command-line jobs, also used from the browser */
int cmd_build(const char *path, int force, int llm);
int cmd_narrate(const char *path, int force);

#endif
