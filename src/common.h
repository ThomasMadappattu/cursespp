/**
 * @file    common.h
 *
 * cursespp - terminal book reader, ASCII/ANSI-art lecture presenter
 * Written by : Sandeep Mathew
 * License    : All rights waived, Public Domain
 *
 * common.h : shared helpers (strings, UTF-8, files, processes, JSON)
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_COMMON_H
#define CPP_COMMON_H

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#define CPP_VERSION "2.0"

/* ---------- growable string ---------- */
/** @brief Growable, always NUL-terminated byte buffer used to build strings. */
typedef struct
{
    char *s;    /**< bytes, NUL-terminated (NULL while empty) */
    size_t len; /**< bytes in use, excluding the terminator */
    size_t cap; /**< bytes allocated */
} Str;
void str_init(Str *b);
void str_addn(Str *b, const char *s, size_t n);
void str_add(Str *b, const char *s);
void str_addc(Str *b, char c);
void str_addf(Str *b, const char *fmt, ...);
void str_add_cp(Str *b, uint32_t cp);
char *str_take(Str *b); /**< owned, NUL-terminated; resets b */
void str_free(Str *b);

void *xmalloc(size_t n);
void *xcalloc(size_t n, size_t m);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...);

/* ---------- string list ---------- */
/** @brief Growable array of heap strings owned by the list. */
typedef struct
{
    char **v; /**< the strings */
    int n;    /**< number of strings */
    int cap;  /**< slots allocated */
} StrList;
void sl_push(StrList *l, char *owned);
void sl_free(StrList *l);

char *trim(char *s);
int starts_with(const char *s, const char *p);
int starts_with_ci(const char *s, const char *p);
int ends_with_ci(const char *s, const char *suffix);
const char *strcasestr_ascii(const char *hay, const char *needle);

/* ---------- UTF-8 ---------- */
int utf8_decode(const char *s, uint32_t *cp); /**< bytes consumed, >=1 unless *s==0 */
int utf8_encode(uint32_t cp, char *out);      /**< writes up to 4 bytes */
int utf8_valid(const char *s, size_t n);
int cp_width(uint32_t cp);
int utf8_width(const char *s);
size_t utf8_fit(const char *s, int maxw, int *outw); /**< bytes of s that fit in maxw cols */
char *latin1_to_utf8(const char *s, size_t n);

/* ---------- files & paths ---------- */
char *read_file(const char *path, size_t *len);
int write_file(const char *path, const void *data, size_t n);
int file_exists(const char *path);
int is_dir(const char *path);
long long file_size(const char *path);
int mkdir_p(const char *path);
char *path_join(const char *a, const char *b);
char *path_dirname(const char *p);
const char *path_basename(const char *p);
const char *path_ext(const char *p); /**< ".ext" or "" */
char *path_strip_ext(const char *p);
char *expand_home(const char *p);
const char *cache_dir(void);
const char *config_dir(void);
char *make_temp(const char *suffix); /**< unique temp path (file not created) */
uint64_t fnv1a(const void *data, size_t n, uint64_t h);
#define FNV_INIT 1469598103934665603ULL

/* ---------- processes ---------- */
void log_msg(const char *fmt, ...);
const char *log_path(void);
int have_prog(const char *name);
char *shell_quote(const char *s);
int run_argv(char *const argv[], const char *stdin_path, const char *stdout_path);
int run_sh(const char *cmd);
pid_t spawn_bg(char *const argv[]);
int proc_alive(pid_t pid); /**< reaps; 0 once exited */
void proc_kill(pid_t pid);
void proc_pause(pid_t pid, int pause);
extern int g_quiet_children;
extern int g_keep_group;
/* spawn_bg stays in the caller's process group */ /* when set, child stdout goes to log (curses active) */

/* ---------- JSON ---------- */
void json_str(Str *b, const char *s); /**< appends "escaped" */
char *json_get_string(const char *json, const char *key);

#endif
