/**
 * @file    util.c
 *
 * Utility layer: the handful of services every other module leans on.
 *
 * C gives us very little for text processing, so this file supplies four small
 * toolkits, each deliberately minimal:
 *
 *  1. Memory and strings - x* allocators that never return NULL (a terminal
 *     reader has nothing sensible to do when malloc fails, so we print and exit),
 *     and @ref Str, a growable byte buffer used everywhere instead of fixed
 *     char arrays.  Ownership rule used across the project: a function that
 *     returns `char *` returns a fresh heap string the caller must free().
 *  2. UTF-8 - books, ANSI art and math are all Unicode, but the terminal works in
 *     columns.  utf8_decode / utf8_width / utf8_fit translate between bytes,
 *     code points and screen columns (via wcwidth, so CJK counts as 2).
 *  3. Files and paths - read whole files, XDG config/cache directories, temp names.
 *  4. Processes - every external tool (espeak, piper, ffmpeg, curl, players) is
 *     started with fork/execvp and an argv array, never through a shell, so text
 *     containing quotes or `$( )` can never be interpreted as a command.  Child
 *     output goes to the log file so it cannot scribble over the curses screen.
 *
 * A tiny JSON writer/reader closes the file: enough to build API requests and to
 * pull one string field out of a response, which is all the speech and chat
 * endpoints need.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>

int g_quiet_children = 0;
int g_keep_group = 0;

/* ------------------------------------------------------------------ memory */

/**
 * Name:        oom
 *
 * @brief       Abort the program after a failed allocation.
 *
 * Description: Called by the x* allocators.  Recovery from out-of-memory is not meaningful for
 *              an interactive reader, so we report and exit with failure status.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Does not return.
 */
static void oom(void)
{
    fputs("cursespp: out of memory\n", stderr);
    exit(EXIT_FAILURE);
}

/**
 * Name:        xmalloc
 *
 * @brief       malloc() that never returns NULL.
 *
 * Description: A zero-byte request is rounded up to one byte so the result is always a valid,
 *              freeable pointer.
 *
 * Inputs:
 * @param[in]     n          number of bytes to allocate.
 *
 * Outputs:
 * @return       Pointer to uninitialised memory; never NULL.
 */
void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p)
        oom();
    return p;
}

/**
 * Name:        xcalloc
 *
 * @brief       calloc() that never returns NULL.
 *
 * Inputs:
 * @param[in]     n          number of elements.
 * @param[in]     m          size of each element in bytes.
 *
 * Outputs:
 * @return       Pointer to zero-filled memory; never NULL.
 */
void *xcalloc(size_t n, size_t m)
{
    void *p = calloc(n ? n : 1, m ? m : 1);
    if (!p)
        oom();
    return p;
}

/**
 * Name:        xrealloc
 *
 * @brief       realloc() that never returns NULL.
 *
 * Inputs:
 * @param[in]     p          block to resize (may be NULL).
 * @param[in]     n          new size in bytes.
 *
 * Outputs:
 * @return       Pointer to the resized block; never NULL.
 */
void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p)
        oom();
    return p;
}

/**
 * Name:        xstrdup
 *
 * @brief       Duplicate a NUL-terminated string.
 *
 * Inputs:
 * @param[in]     s          string to copy.
 *
 * Outputs:
 * @return       New heap copy of s.
 */
char *xstrdup(const char *s)
{
    return xstrndup(s, strlen(s));
}

/**
 * Name:        xstrndup
 *
 * @brief       Duplicate the first n bytes of a string.
 *
 * Description: Always NUL-terminates the copy, even if s is longer than n.
 *
 * Inputs:
 * @param[in]     s          source bytes.
 * @param[in]     n          number of bytes to copy.
 *
 * Outputs:
 * @return       New heap string of length n.
 */
char *xstrndup(const char *s, size_t n)
{
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/**
 * Name:        xasprintf
 *
 * @brief       printf into a freshly allocated string.
 *
 * Description: Formats once to measure, allocates exactly, then formats again.
 *
 * Inputs:
 * @param[in]     fmt        printf-style format.
 * @param[in]     ...        format arguments.
 *
 * Outputs:
 * @return       New heap string with the formatted text.
 */
char *xasprintf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *p = xmalloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(p, (size_t)n + 1, fmt, ap);
    va_end(ap);
    return p;
}

/* ------------------------------------------------------------------ Str */

/**
 * Name:        str_init
 *
 * @brief       Initialise an empty Str buffer.
 *
 * Inputs:      none
 *
 * Outputs:
 * @param[out]    b          buffer to reset (no memory is freed).
 * @return       Nothing.
 */
void str_init(Str *b)
{
    b->s = NULL;
    b->len = b->cap = 0;
}

/**
 * Name:        str_grow
 *
 * @brief       Ensure a Str can hold extra more bytes plus a terminator.
 *
 * Description: Capacity doubles each time, giving amortised O(1) appends.
 *
 * Inputs:
 * @param[in,out] b          buffer to grow.
 * @param[in]     extra      bytes about to be appended.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void str_grow(Str *b, size_t extra)
{
    if (b->len + extra + 1 > b->cap)
    {
        size_t nc = b->cap ? b->cap * 2 : 64;
        while (nc < b->len + extra + 1)
            nc *= 2;
        b->s = xrealloc(b->s, nc);
        b->cap = nc;
    }
}

/**
 * Name:        str_addn
 *
 * @brief       Append n bytes to a Str.
 *
 * Description: The buffer is always kept NUL-terminated so b->s can be used as a C string at
 *              any time.
 *
 * Inputs:
 * @param[in,out] b          destination buffer.
 * @param[in]     s          bytes to append (need not be terminated).
 * @param[in]     n          number of bytes.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
void str_addn(Str *b, const char *s, size_t n)
{
    str_grow(b, n);
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = 0;
}

/**
 * Name:        str_add
 *
 * @brief       Append a C string to a Str.
 *
 * Inputs:
 * @param[in,out] b          destination buffer.
 * @param[in]     s          NUL-terminated string.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
void str_add(Str *b, const char *s)
{
    str_addn(b, s, strlen(s));
}

/**
 * Name:        str_addc
 *
 * @brief       Append a single byte to a Str.
 *
 * Inputs:
 * @param[in,out] b          destination buffer.
 * @param[in]     c          byte to append.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
void str_addc(Str *b, char c)
{
    str_addn(b, &c, 1);
}

/**
 * Name:        str_addf
 *
 * @brief       Append printf-formatted text to a Str.
 *
 * Inputs:
 * @param[in,out] b          destination buffer.
 * @param[in]     fmt        printf-style format.
 * @param[in]     ...        format arguments.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
void str_addf(Str *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    str_grow(b, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(b->s + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

/**
 * Name:        str_add_cp
 *
 * @brief       Append one Unicode code point, encoded as UTF-8.
 *
 * Inputs:
 * @param[in,out] b          destination buffer.
 * @param[in]     cp         code point to encode.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
void str_add_cp(Str *b, uint32_t cp)
{
    char tmp[4];
    int n = utf8_encode(cp, tmp);
    str_addn(b, tmp, (size_t)n);
}

/**
 * Name:        str_take
 *
 * @brief       Hand the buffer's memory to the caller and reset the Str.
 *
 * Description: Lets builder code end with `return str_take(&b);` without an extra copy.  An
 *              empty buffer yields an empty heap string, never NULL.
 *
 * Inputs:
 * @param[in,out] b          buffer to empty.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Heap string owned by the caller.
 */
char *str_take(Str *b)
{
    char *s = b->s ? b->s : xstrdup("");
    str_init(b);
    return s;
}

/**
 * Name:        str_free
 *
 * @brief       Release a Str's memory and reset it.
 *
 * Inputs:
 * @param[in,out] b          buffer to free.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
void str_free(Str *b)
{
    free(b->s);
    str_init(b);
}

/* ------------------------------------------------------------------ StrList */

/**
 * Name:        sl_push
 *
 * @brief       Append a string to a StrList, taking ownership.
 *
 * Inputs:
 * @param[in,out] l          list to extend.
 * @param[in]     owned      heap string; the list frees it in sl_free().
 *
 * Outputs:
 *                l          (updated in place, see Inputs)
 * @return       Nothing.
 */
void sl_push(StrList *l, char *owned)
{
    if (l->n == l->cap)
    {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->v = xrealloc(l->v, sizeof(char *) * (size_t)l->cap);
    }
    l->v[l->n++] = owned;
}

/**
 * Name:        sl_free
 *
 * @brief       Free every string in a StrList and the list storage.
 *
 * Inputs:
 * @param[in,out] l          list to clear; usable again afterwards.
 *
 * Outputs:
 *                l          (updated in place, see Inputs)
 * @return       Nothing.
 */
void sl_free(StrList *l)
{
    for (int i = 0; i < l->n; i++)
        free(l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

/* ------------------------------------------------------------------ strings */

/**
 * Name:        trim
 *
 * @brief       Strip leading and trailing whitespace in place.
 *
 * Description: Writes a terminator over trailing space and returns a pointer past leading
 *              space.  The result points inside str, so never pass it to free(); use the
 *              original pointer.
 *
 * Inputs:
 * @param[in,out] str        string to trim (modified).
 *
 * Outputs:
 *                str        (updated in place, see Inputs)
 * @return       Pointer to the first non-space character of str.
 */
char *trim(char *str)
{
    while (isspace((unsigned char)*str))
        str++;
    if (!*str)
        return str;
    char *end = str + strlen(str) - 1;
    while (end > str && isspace((unsigned char)*end))
        end--;
    end[1] = 0;
    return str;
}

/**
 * Name:        starts_with
 *
 * @brief       Test whether a string begins with a prefix (case-sensitive).
 *
 * Inputs:
 * @param[in]     s          string to test.
 * @param[in]     p          prefix.
 *
 * Outputs:
 * @return       1 if s starts with p, else 0.
 */
int starts_with(const char *s, const char *p)
{
    return strncmp(s, p, strlen(p)) == 0;
}

/**
 * Name:        starts_with_ci
 *
 * @brief       Test whether a string begins with a prefix, ignoring ASCII case.
 *
 * Inputs:
 * @param[in]     s          string to test.
 * @param[in]     p          prefix.
 *
 * Outputs:
 * @return       1 if s starts with p, else 0.
 */
int starts_with_ci(const char *s, const char *p)
{
    for (; *p; s++, p++)
        if (tolower((unsigned char)*s) != tolower((unsigned char)*p))
            return 0;
    return 1;
}

/**
 * Name:        ends_with_ci
 *
 * @brief       Test whether a string ends with a suffix, ignoring ASCII case.
 *
 * Description: Used for file-extension checks such as ".EPUB" vs ".epub".
 *
 * Inputs:
 * @param[in]     s          string to test.
 * @param[in]     suf        suffix.
 *
 * Outputs:
 * @return       1 if s ends with suf, else 0.
 */
int ends_with_ci(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && starts_with_ci(s + a - b, suf);
}

/**
 * Name:        strcasestr_ascii
 *
 * @brief       Case-insensitive substring search (ASCII folding only).
 *
 * Description: Portable replacement for the GNU strcasestr extension.  Non-ASCII bytes are
 *              compared exactly, which is adequate for searching books.
 *
 * Inputs:
 * @param[in]     hay        text to search.
 * @param[in]     needle     text to find.
 *
 * Outputs:
 * @return       Pointer to the first match in hay, or NULL.
 */
const char *strcasestr_ascii(const char *hay, const char *needle)
{
    if (!*needle)
        return hay;
    for (; *hay; hay++)
        if (starts_with_ci(hay, needle))
            return hay;
    return NULL;
}

/* ------------------------------------------------------------------ UTF-8 */

/**
 * Name:        utf8_decode
 *
 * @brief       Decode one UTF-8 sequence.
 *
 * Description: Invalid or truncated sequences decode to U+FFFD and consume a single byte, so
 *              callers always make progress through broken input.
 *
 * Inputs:
 * @param[in]     str        bytes to decode.
 *
 * Outputs:
 * @param[out]    cp         receives the code point.
 * @return       Number of bytes consumed (1-4), or 0 at the terminating NUL.
 */
int utf8_decode(const char *str, uint32_t *cp)
{
    const unsigned char *s = (const unsigned char *)str;
    if (s[0] < 0x80)
    {
        *cp = s[0];
        return s[0] ? 1 : 0;
    }
    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80)
    {
        *cp = ((uint32_t)(s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        return 2;
    }
    if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80)
    {
        *cp = ((uint32_t)(s[0] & 0x0F) << 12) | ((uint32_t)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        return 3;
    }
    if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
        (s[3] & 0xC0) == 0x80)
    {
        *cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3F) << 12) |
              ((uint32_t)(s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD; /* invalid byte */
    return 1;
}

/**
 * Name:        utf8_encode
 *
 * @brief       Encode a code point as UTF-8.
 *
 * Description: Values beyond U+10FFFF are replaced by U+FFFD.
 *
 * Inputs:
 * @param[in]     cp         code point.
 *
 * Outputs:
 * @param[out]    o          buffer of at least 4 bytes (not terminated).
 * @return       Number of bytes written.
 */
int utf8_encode(uint32_t cp, char *o)
{
    if (cp < 0x80)
    {
        o[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800)
    {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000)
    {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    if (cp > 0x10FFFF)
        cp = 0xFFFD;
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/**
 * Name:        utf8_valid
 *
 * @brief       Check whether a byte range is well-formed UTF-8.
 *
 * Description: Used to decide between UTF-8 and legacy encodings (Latin-1 texts, CP437 ANSI
 *              art).
 *
 * Inputs:
 * @param[in]     s          bytes to check.
 * @param[in]     n          number of bytes.
 *
 * Outputs:
 * @return       1 if valid, 0 otherwise.
 */
int utf8_valid(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n)
    {
        uint32_t cp;
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80)
        {
            i++;
            continue;
        }
        int k = utf8_decode(s + i, &cp);
        if (cp == 0xFFFD && k == 1)
            return 0;
        i += (size_t)k;
    }
    return 1;
}

/**
 * Name:        cp_width
 *
 * @brief       Number of terminal columns a code point occupies.
 *
 * Description: Wraps wcwidth(): control characters are 0, combining marks 0, wide East Asian
 *              characters 2.  Unknown printable characters count as 1 so layout never stalls.
 *
 * Inputs:
 * @param[in]     cp         code point.
 *
 * Outputs:
 * @return       Column width 0, 1 or 2.
 */
int cp_width(uint32_t cp)
{
    if (cp == 0)
        return 0;
    if (cp < 0x20 || cp == 0x7F)
        return 0;
    int w = wcwidth((wchar_t)cp);
    if (w < 0)
        return 1;
    return w;
}

/**
 * Name:        utf8_width
 *
 * @brief       Display width of a UTF-8 string in terminal columns.
 *
 * Inputs:
 * @param[in]     s          UTF-8 string.
 *
 * Outputs:
 * @return       Total column width.
 */
int utf8_width(const char *s)
{
    int w = 0;
    while (*s)
    {
        uint32_t cp;
        s += utf8_decode(s, &cp);
        w += cp_width(cp);
    }
    return w;
}

/**
 * Name:        utf8_fit
 *
 * @brief       How many bytes of a string fit in a given number of columns.
 *
 * Description: Never splits a multi-byte character, so the result can be passed to addnstr()
 *              safely.
 *
 * Inputs:
 * @param[in]     s          UTF-8 string.
 * @param[in]     maxw       available columns.
 *
 * Outputs:
 * @param[out]    outw       if not NULL, receives the columns actually used.
 * @return       Byte count of the longest prefix that fits.
 */
size_t utf8_fit(const char *s, int maxw, int *outw)
{
    const char *p = s;
    int w = 0;
    while (*p)
    {
        uint32_t cp;
        int n = utf8_decode(p, &cp);
        int cw = cp_width(cp);
        if (w + cw > maxw)
            break;
        w += cw;
        p += n;
    }
    if (outw)
        *outw = w;
    return (size_t)(p - s);
}

/**
 * Name:        latin1_to_utf8
 *
 * @brief       Convert Latin-1 / Windows-1252 text to UTF-8.
 *
 * Description: Old Project Gutenberg files are often in ISO-8859-1 with Windows smart quotes in
 *              0x80-0x9F; those are mapped to their proper Unicode punctuation.
 *
 * Inputs:
 * @param[in]     s          input bytes.
 * @param[in]     n          number of bytes.
 *
 * Outputs:
 * @return       New UTF-8 heap string.
 */
char *latin1_to_utf8(const char *s, size_t n)
{
    Str b;
    str_init(&b);
    for (size_t i = 0; i < n; i++)
    {
        unsigned char c = (unsigned char)s[i];
        /* Windows-1252 punctuation is common in old e-texts */
        static const uint16_t cp1252[32] = {
            0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
            0x2039, 0x0152, 0,      0x017D, 0,      0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
            0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178};
        if (c >= 0x80 && c < 0xA0 && cp1252[c - 0x80])
            str_add_cp(&b, cp1252[c - 0x80]);
        else
            str_add_cp(&b, c);
    }
    return str_take(&b);
}

/* ------------------------------------------------------------------ files */

/**
 * Name:        read_file
 *
 * @brief       Read a whole file into memory.
 *
 * Description: The buffer is NUL-terminated so text files can be used as C strings; binary
 *              files are fine too because the length is returned separately.
 *
 * Inputs:
 * @param[in]     path       file to read.
 *
 * Outputs:
 * @param[out]    len        if not NULL, receives the size in bytes.
 * @return       Heap buffer, or NULL if the file cannot be opened.
 */
char *read_file(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    Str b;
    str_init(&b);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0)
        str_addn(&b, buf, n);
    fclose(fp);
    if (len)
        *len = b.len;
    return str_take(&b);
}

/**
 * Name:        write_file
 *
 * @brief       Write a buffer to a file, replacing it.
 *
 * Inputs:
 * @param[in]     path       destination file.
 * @param[in]     data       bytes to write.
 * @param[in]     n          number of bytes.
 *
 * Outputs:
 * @return       0 on success, -1 on any error.
 */
int write_file(const char *path, const void *data, size_t n)
{
    FILE *fp = fopen(path, "wb");
    if (!fp)
        return -1;
    size_t w = fwrite(data, 1, n, fp);
    if (fclose(fp) != 0 || w != n)
        return -1;
    return 0;
}

/**
 * Name:        file_exists
 *
 * @brief       Test whether a path exists.
 *
 * Inputs:
 * @param[in]     path       path to test.
 *
 * Outputs:
 * @return       1 if stat() succeeds, else 0.
 */
int file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/**
 * Name:        is_dir
 *
 * @brief       Test whether a path is a directory.
 *
 * Inputs:
 * @param[in]     path       path to test.
 *
 * Outputs:
 * @return       1 for a directory, else 0.
 */
int is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/**
 * Name:        file_size
 *
 * @brief       Size of a file in bytes.
 *
 * Inputs:
 * @param[in]     path       file to inspect.
 *
 * Outputs:
 * @return       Size, or -1 if it cannot be stat'ed.
 */
long long file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long long)st.st_size : -1;
}

/**
 * Name:        mkdir_p
 *
 * @brief       Create a directory and any missing parents (like `mkdir -p`).
 *
 * Inputs:
 * @param[in]     path       directory to create.
 *
 * Outputs:
 * @return       0 if the directory exists afterwards, -1 on failure.
 */
int mkdir_p(const char *path)
{
    char *p = xstrdup(path);
    for (char *q = p + 1; *q; q++)
    {
        if (*q == '/')
        {
            *q = 0;
            mkdir(p, 0755);
            *q = '/';
        }
    }
    int r = mkdir(p, 0755);
    free(p);
    return (r == 0 || errno == EEXIST) ? 0 : -1;
}

/**
 * Name:        path_join
 *
 * @brief       Join a directory and a relative path.
 *
 * Description: Absolute b is returned unchanged; a missing slash is inserted.
 *
 * Inputs:
 * @param[in]     a          directory (may be NULL or empty).
 * @param[in]     b          path to append.
 *
 * Outputs:
 * @return       New heap path.
 */
char *path_join(const char *a, const char *b)
{
    if (!a || !*a || b[0] == '/')
        return xstrdup(b);
    size_t la = strlen(a);
    return xasprintf("%s%s%s", a, a[la - 1] == '/' ? "" : "/", b);
}

/**
 * Name:        path_dirname
 *
 * @brief       Directory part of a path.
 *
 * Inputs:
 * @param[in]     p          path.
 *
 * Outputs:
 * @return       New heap string; "." when there is no slash.
 */
char *path_dirname(const char *p)
{
    const char *s = strrchr(p, '/');
    if (!s)
        return xstrdup(".");
    if (s == p)
        return xstrdup("/");
    return xstrndup(p, (size_t)(s - p));
}

/**
 * Name:        path_basename
 *
 * @brief       File name part of a path.
 *
 * Inputs:
 * @param[in]     p          path.
 *
 * Outputs:
 * @return       Pointer into p after the last slash.
 */
const char *path_basename(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

/**
 * Name:        path_ext
 *
 * @brief       Extension of a path, including the dot.
 *
 * Description: A leading dot (hidden files like ".bashrc") is not an extension.  The result
 *              always points inside p, at its end when there is no extension, so `ext - p` is a
 *              valid length.
 *
 * Inputs:
 * @param[in]     p          path.
 *
 * Outputs:
 * @return       Pointer to ".ext" inside p, or to the terminating NUL.
 */
const char *path_ext(const char *p)
{
    const char *b = path_basename(p);
    const char *d = strrchr(b, '.');
    return (d && d != b) ? d : b + strlen(b); /* always points inside p */
}

/**
 * Name:        path_strip_ext
 *
 * @brief       Path without its extension.
 *
 * Inputs:
 * @param[in]     p          path.
 *
 * Outputs:
 * @return       New heap string.
 */
char *path_strip_ext(const char *p)
{
    const char *e = path_ext(p);
    return xstrndup(p, (size_t)(e - p));
}

/**
 * Name:        expand_home
 *
 * @brief       Expand a leading "~/" to $HOME.
 *
 * Inputs:
 * @param[in]     p          path, possibly starting with ~.
 *
 * Outputs:
 * @return       New heap path.
 */
char *expand_home(const char *p)
{
    if (p[0] == '~' && (p[1] == '/' || p[1] == 0))
    {
        const char *h = getenv("HOME");
        return xasprintf("%s%s", h ? h : "", p + 1);
    }
    return xstrdup(p);
}

/**
 * Name:        dir_under
 *
 * @brief       Build (and create) the cursespp directory under an XDG base directory.
 *
 * Inputs:
 * @param[in]     xdg_env    environment variable to consult, e.g. "XDG_CACHE_HOME".
 * @param[in]     fallback   directory under $HOME used when the variable is unset, e.g.
 *                           ".cache".
 *
 * Outputs:
 * @return       New heap path to ".../cursespp".
 */
static char *dir_under(const char *xdg_env, const char *fallback)
{
    const char *x = getenv(xdg_env);
    char *d;
    if (x && *x)
        d = xasprintf("%s/cursespp", x);
    else
    {
        const char *h = getenv("HOME");
        d = xasprintf("%s/%s/cursespp", h ? h : "/tmp", fallback);
    }
    mkdir_p(d);
    return d;
}

/**
 * Name:        cache_dir
 *
 * @brief       Cache directory (~/.cache/cursespp), created on first use.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Static string valid for the program's lifetime.
 */
const char *cache_dir(void)
{
    static char *d;
    if (!d)
        d = dir_under("XDG_CACHE_HOME", ".cache");
    return d;
}

/**
 * Name:        config_dir
 *
 * @brief       Config directory (~/.config/cursespp), created on first use.
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Static string valid for the program's lifetime.
 */
const char *config_dir(void)
{
    static char *d;
    if (!d)
        d = dir_under("XDG_CONFIG_HOME", ".config");
    return d;
}

/**
 * Name:        make_temp
 *
 * @brief       Generate a unique temporary file name in the cache directory.
 *
 * Description: Names combine the process id and a counter, so concurrent cursespp processes
 *              (and the forked speaker child) never collide.  The file itself is not created.
 *
 * Inputs:
 * @param[in]     suffix     extension to append, e.g. ".wav" (may be NULL).
 *
 * Outputs:
 * @return       New heap path.
 */
char *make_temp(const char *suffix)
{
    static unsigned counter;
    return xasprintf("%s/tmp-%ld-%u%s", cache_dir(), (long)getpid(), ++counter,
                     suffix ? suffix : "");
}

/**
 * Name:        fnv1a
 *
 * @brief       64-bit FNV-1a hash, chainable.
 *
 * Description: Used to detect when narration text or voice settings changed, so `build` only
 *              re-synthesises slides that need it.  Pass FNV_INIT to start, or a previous
 *              result to continue hashing more data.
 *
 * Inputs:
 * @param[in]     data       bytes to hash.
 * @param[in]     n          number of bytes.
 * @param[in]     h          running hash value.
 *
 * Outputs:
 * @return       Updated hash.
 */
uint64_t fnv1a(const void *data, size_t n, uint64_t h)
{
    const unsigned char *p = data;
    for (size_t i = 0; i < n; i++)
    {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* ------------------------------------------------------------------ logging */

/**
 * Name:        log_path
 *
 * @brief       Path of the diagnostic log (~/.cache/cursespp/cursespp.log).
 *
 * Inputs:      none
 *
 * Outputs:
 * @return       Static string.
 */
const char *log_path(void)
{
    static char *p;
    if (!p)
        p = xasprintf("%s/cursespp.log", cache_dir());
    return p;
}

/**
 * Name:        log_msg
 *
 * @brief       Append a time-stamped line to the log file.
 *
 * Description: While curses owns the screen we cannot print errors, so diagnostics and the
 *              stderr of every child process go here instead.
 *
 * Inputs:
 * @param[in]     fmt        printf-style format.
 * @param[in]     ...        format arguments.
 *
 * Outputs:
 * @return       Nothing.
 */
void log_msg(const char *fmt, ...)
{
    FILE *fp = fopen(log_path(), "a");
    if (!fp)
        return;
    time_t t = time(NULL);
    char ts[32];
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t));
    fprintf(fp, "[%s] ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fputc('\n', fp);
    fclose(fp);
}

/* ------------------------------------------------------------------ processes */

/**
 * Name:        have_prog
 *
 * @brief       Check whether an executable is available.
 *
 * Description: Names containing a slash are checked directly; otherwise every directory in
 *              $PATH is searched.  This drives all the "auto" choices (player, TTS engine,
 *              image decoder).
 *
 * Inputs:
 * @param[in]     name       program name or path.
 *
 * Outputs:
 * @return       1 if found and executable, else 0.
 */
int have_prog(const char *name)
{
    if (!name || !*name)
        return 0;
    if (strchr(name, '/'))
        return access(name, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path)
        path = "/usr/local/bin:/usr/bin:/bin";
    char *copy = xstrdup(path);
    int found = 0;
    for (char *save = NULL, *d = strtok_r(copy, ":", &save); d; d = strtok_r(NULL, ":", &save))
    {
        char *full = path_join(d, name);
        if (access(full, X_OK) == 0)
            found = 1;
        free(full);
        if (found)
            break;
    }
    free(copy);
    return found;
}

/**
 * Name:        shell_quote
 *
 * @brief       Quote a string for safe use in /bin/sh.
 *
 * Description: Wraps in single quotes and escapes embedded quotes as '\''.  Only needed for
 *              user-supplied command templates; everything else uses execvp.
 *
 * Inputs:
 * @param[in]     s          string to quote.
 *
 * Outputs:
 * @return       New heap string.
 */
char *shell_quote(const char *s)
{
    Str b;
    str_init(&b);
    str_addc(&b, '\'');
    for (; *s; s++)
    {
        if (*s == '\'')
            str_add(&b, "'\\''");
        else
            str_addc(&b, *s);
    }
    str_addc(&b, '\'');
    return str_take(&b);
}

/**
 * Name:        child_redirect
 *
 * @brief       Set up stdin/stdout/stderr in a freshly forked child.
 *
 * Inputs:
 * @param[in]     in         file for stdin, or NULL for /dev/null.
 * @param[in]     out        file for stdout, or NULL.
 * @param[in]     quiet_out  when out is NULL, send stdout to the log instead of the terminal.
 *
 * Outputs:
 * @return       Nothing.
 */
static void child_redirect(const char *in, const char *out, int quiet_out)
{
    int fd = open(in ? in : "/dev/null", O_RDONLY);
    if (fd >= 0)
    {
        dup2(fd, 0);
        close(fd);
    }
    int lf = open(log_path(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (out)
    {
        fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0)
        {
            dup2(fd, 1);
            close(fd);
        }
    }
    else if (quiet_out && lf >= 0)
    {
        dup2(lf, 1);
    }
    if (lf >= 0)
    {
        dup2(lf, 2);
        close(lf);
    }
}

/**
 * Name:        wait_status
 *
 * @brief       Wait for a child and decode its exit status.
 *
 * Inputs:
 * @param[in]     pid        child process id.
 *
 * Outputs:
 * @return       Exit code, or -1 if it was killed by a signal or waitpid failed.
 */
static int wait_status(pid_t pid)
{
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/**
 * Name:        run_argv
 *
 * @brief       Run a program synchronously without a shell.
 *
 * Inputs:
 * @param[in]     argv       NULL-terminated argument vector; argv[0] is looked up in $PATH.
 * @param[in]     stdin_path file to feed on stdin, or NULL.
 * @param[in]     stdout_path file to receive stdout, or NULL.
 *
 * Outputs:
 * @return       The program's exit status (127 if it could not be executed), or -1.
 */
int run_argv(char *const argv[], const char *stdin_path, const char *stdout_path)
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0)
    {
        child_redirect(stdin_path, stdout_path, 1);
        execvp(argv[0], argv);
        _exit(127);
    }
    return wait_status(pid);
}

/**
 * Name:        run_sh
 *
 * @brief       Run a shell command synchronously.
 *
 * Description: Only used for user-written templates (tts_cmd, custom player).  The command is
 *              logged.
 *
 * Inputs:
 * @param[in]     cmd        command line for /bin/sh -c.
 *
 * Outputs:
 * @return       Exit status.
 */
int run_sh(const char *cmd)
{
    char *argv[] = {"/bin/sh", "-c", (char *)cmd, NULL};
    log_msg("sh: %s", cmd);
    return run_argv(argv, NULL, NULL);
}

/**
 * Name:        spawn_bg
 *
 * @brief       Start a program in the background.
 *
 * Description: Normally the child gets its own session (setsid) so that it, and anything it
 *              spawns, can be paused or killed as a group.  When g_keep_group is set (inside
 *              the speaker child) it stays in the caller's group instead.
 *
 * Inputs:
 * @param[in]     argv       NULL-terminated argument vector.
 *
 * Outputs:
 * @return       Child pid, or -1 if fork failed.
 */
pid_t spawn_bg(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0)
    {
        if (!g_keep_group)
            setsid();
        child_redirect(NULL, NULL, 1);
        int fd = open("/dev/null", O_WRONLY);
        if (fd >= 0)
        {
            dup2(fd, 1);
            close(fd);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    return pid;
}

/**
 * Name:        proc_alive
 *
 * @brief       Poll whether a background child is still running.
 *
 * Description: Reaps the child once it has exited, so no zombies accumulate.
 *
 * Inputs:
 * @param[in]     pid        child pid (<= 0 means "no process").
 *
 * Outputs:
 * @return       1 while running, 0 once it has exited.
 */
int proc_alive(pid_t pid)
{
    if (pid <= 0)
        return 0;
    int st;
    pid_t r = waitpid(pid, &st, WNOHANG);
    if (r == 0)
        return 1;
    return 0;
}

/**
 * Name:        proc_kill
 *
 * @brief       Stop a background child and its whole process group.
 *
 * Description: Sends SIGTERM (plus SIGCONT in case it was paused), waits up to half a second,
 *              then uses SIGKILL.
 *
 * Inputs:
 * @param[in]     pid        child pid.
 *
 * Outputs:
 * @return       Nothing.
 */
void proc_kill(pid_t pid)
{
    if (pid <= 0)
        return;
    kill(-pid, SIGTERM);
    kill(pid, SIGTERM);
    kill(-pid, SIGCONT);
    for (int i = 0; i < 50; i++)
    {
        if (waitpid(pid, NULL, WNOHANG) != 0)
            return;
        usleep(10000);
    }
    kill(-pid, SIGKILL);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}

/**
 * Name:        proc_pause
 *
 * @brief       Pause or resume a background process group.
 *
 * Description: Used for the presenter's space bar: SIGSTOP freezes the audio player mid-
 *              sentence and SIGCONT resumes it, without any player-specific protocol.
 *
 * Inputs:
 * @param[in]     pid        child pid (process-group leader).
 * @param[in]     pause      non-zero to pause, zero to resume.
 *
 * Outputs:
 * @return       Nothing.
 */
void proc_pause(pid_t pid, int pause)
{
    if (pid <= 0)
        return;
    kill(-pid, pause ? SIGSTOP : SIGCONT);
}

/* ------------------------------------------------------------------ JSON */

/**
 * Name:        json_str
 *
 * @brief       Append a string as a quoted, escaped JSON literal.
 *
 * Inputs:
 * @param[in,out] b          destination buffer.
 * @param[in]     s          UTF-8 text.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
void json_str(Str *b, const char *s)
{
    str_addc(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++)
    {
        switch (*p)
        {
        case '"':
            str_add(b, "\\\"");
            break;
        case '\\':
            str_add(b, "\\\\");
            break;
        case '\n':
            str_add(b, "\\n");
            break;
        case '\r':
            str_add(b, "\\r");
            break;
        case '\t':
            str_add(b, "\\t");
            break;
        default:
            if (*p < 0x20)
                str_addf(b, "\\u%04x", *p);
            else
                str_addc(b, (char)*p);
        }
    }
    str_addc(b, '"');
}

/**
 * Name:        hexval
 *
 * @brief       Value of one hexadecimal digit.
 *
 * Inputs:
 * @param[in]     c          character.
 *
 * Outputs:
 * @return       0-15, or -1 if c is not a hex digit.
 */
static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/**
 * Name:        read_u4
 *
 * @brief       Parse four hex digits (the XXXX of a JSON `\\`uXXXX escape).
 *
 * Inputs:
 * @param[in]     p          pointer to the digits.
 *
 * Outputs:
 * @return       Code unit value, or U+FFFD on malformed input.
 */
static uint32_t read_u4(const char *p)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
    {
        int h = hexval((unsigned char)p[i]);
        if (h < 0)
            return 0xFFFD;
        v = v * 16 + (uint32_t)h;
    }
    return v;
}

/**
 * Name:        json_get_string
 *
 * @brief       Extract the first string value stored under a key from JSON text.
 *
 * Description: A deliberately small scanner rather than a full parser: the chat and speech APIs
 *              we call return a single interesting string ("content", "message", "detail").
 *              Escapes, including UTF-16 surrogate pairs, are decoded.
 *
 * Inputs:
 * @param[in]     json       JSON document.
 * @param[in]     key        object key to look for.
 *
 * Outputs:
 * @return       New heap string with the decoded value, or NULL if not found.
 */
char *json_get_string(const char *json, const char *key)
{
    char *pat = xasprintf("\"%s\"", key);
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL)
    {
        p += strlen(pat);
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')
            p++;
        if (*p != ':')
            continue;
        p++;
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')
            p++;
        if (*p != '"')
            continue;
        p++;
        Str b;
        str_init(&b);
        while (*p && *p != '"')
        {
            if (*p == '\\' && p[1])
            {
                p++;
                switch (*p)
                {
                case 'n':
                    str_addc(&b, '\n');
                    break;
                case 't':
                    str_addc(&b, '\t');
                    break;
                case 'r':
                    break;
                case 'b':
                case 'f':
                    break;
                case 'u':
                {
                    uint32_t cp = read_u4(p + 1);
                    p += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && p[1] == '\\' && p[2] == 'u')
                    {
                        uint32_t lo = read_u4(p + 3);
                        if (lo >= 0xDC00 && lo < 0xE000)
                        {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    str_add_cp(&b, cp);
                    break;
                }
                default:
                    str_addc(&b, *p);
                }
                p++;
            }
            else
            {
                str_addc(&b, *p++);
            }
        }
        free(pat);
        return str_take(&b);
    }
    free(pat);
    return NULL;
}
