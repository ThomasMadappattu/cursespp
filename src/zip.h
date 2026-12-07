/**
 * @file    zip.h
 *
 * minimal read-only ZIP archive reader (stored + deflate), enough for EPUB
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#ifndef CPP_ZIP_H
#define CPP_ZIP_H
#include <stddef.h>
#include <stdint.h>

/** @brief Central-directory record of one archive member. */
typedef struct
{
    char *name;
    uint32_t csize, usize, lofs;
    uint16_t method;
} ZipEntry;

/** @brief An open ZIP archive held entirely in memory. */
typedef struct
{
    unsigned char *data;
    size_t len;
    ZipEntry *e;
    int n;
} Zip;

Zip *zip_open(const char *path);
char *zip_read(Zip *z, const char *name, size_t *len); /**< NUL-terminated, caller frees */
void zip_close(Zip *z);

#endif
