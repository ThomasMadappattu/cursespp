/**
 * @file    zip.c
 *
 * Minimal ZIP reader: just enough to open EPUB files.
 *
 * An EPUB is a ZIP archive of XHTML files.  Rather than depend on libzip or shell
 * out to `unzip` (whose -p option differs between implementations, e.g.
 * BusyBox on Tiny Core), we read the archive ourselves.  The ZIP format is
 * simple when read from the end:
 *
 * @verbatim
 *     [local header + data] ... [central directory] [end of central directory]
 * @endverbatim
 *
 * 1. Find the End Of Central Directory record (signature 0x06054b50) by
 *    scanning backwards - it may be followed by a comment of up to 64 KB.
 * 2. Walk the central directory: one entry per file with its name, compression
 *    method, sizes and the offset of its local header.
 * 3. To extract, skip the local header (its name/extra lengths can differ from
 *    the central copy) and either copy (method 0) or raw-inflate (method 8)
 *    with zlib.
 *
 * Limitations accepted on purpose: no ZIP64 (EPUBs are small), no encryption.
 * The whole archive is loaded into memory, which keeps the code trivial.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "common.h"
#include "zip.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <zlib.h>

/**
 * Name:        rd16
 *
 * @brief       Read a little-endian 16-bit integer.
 *
 * Description: ZIP stores integers little-endian on every platform; assembling bytes by hand is
 *              portable and avoids unaligned reads.
 *
 * Inputs:
 * @param[in]     p          pointer to two bytes.
 *
 * Outputs:
 * @return       The decoded value.
 */
static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

/**
 * Name:        rd32
 *
 * @brief       Read a little-endian 32-bit integer.
 *
 * Inputs:
 * @param[in]     p          pointer to four bytes.
 *
 * Outputs:
 * @return       The decoded value.
 */
static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/**
 * Name:        zip_open
 *
 * @brief       Open a ZIP archive and index its central directory.
 *
 * Inputs:
 * @param[in]     path       archive file.
 *
 * Outputs:
 * @return       New Zip handle (free with zip_close), or NULL if the file is unreadable or not a
 *              ZIP.
 */
Zip *zip_open(const char *path)
{
    size_t len;
    char *data = read_file(path, &len);
    if (!data)
        return NULL;
    unsigned char *d = (unsigned char *)data;
    if (len < 22)
    {
        free(data);
        return NULL;
    }

    /* end of central directory: scan backwards (comment may follow) */
    size_t eocd = 0;
    int found = 0;
    size_t lim = len > 65557 ? len - 65557 : 0;
    for (size_t i = len - 22;; i--)
    {
        if (rd32(d + i) == 0x06054b50)
        {
            eocd = i;
            found = 1;
            break;
        }
        if (i == lim)
            break;
    }
    if (!found)
    {
        free(data);
        return NULL;
    }

    uint16_t count = rd16(d + eocd + 10);
    uint32_t cdofs = rd32(d + eocd + 16);
    Zip *z = xcalloc(1, sizeof *z);
    z->data = d;
    z->len = len;
    z->e = xcalloc(count ? count : 1, sizeof(ZipEntry));

    size_t p = cdofs;
    for (int i = 0; i < count; i++)
    {
        if (p + 46 > len || rd32(d + p) != 0x02014b50)
            break;
        uint16_t nlen = rd16(d + p + 28), xlen = rd16(d + p + 30), clen = rd16(d + p + 32);
        if (p + 46 + nlen > len)
            break;
        ZipEntry *e = &z->e[z->n++];
        e->method = rd16(d + p + 10);
        e->csize = rd32(d + p + 20);
        e->usize = rd32(d + p + 24);
        e->lofs = rd32(d + p + 42);
        e->name = xstrndup((const char *)d + p + 46, nlen);
        p += 46 + (size_t)nlen + xlen + clen;
    }
    return z;
}

/**
 * Name:        zip_find
 *
 * @brief       Find an archive member by name.
 *
 * Description: Tries an exact match first, then a case-insensitive one, because some EPUB
 *              generators disagree with their own manifest about letter case.
 *
 * Inputs:
 * @param[in]     z          open archive.
 * @param[in]     name       member path; a leading "/" is ignored.
 *
 * Outputs:
 * @return       Matching entry, or NULL.
 */
static ZipEntry *zip_find(Zip *z, const char *name)
{
    while (name[0] == '/')
        name++;
    for (int i = 0; i < z->n; i++)
        if (strcmp(z->e[i].name, name) == 0)
            return &z->e[i];
    for (int i = 0; i < z->n; i++)
        if (strcasecmp(z->e[i].name, name) == 0)
            return &z->e[i];
    return NULL;
}

/**
 * Name:        zip_read
 *
 * @brief       Extract one member into memory.
 *
 * Inputs:
 * @param[in]     z          open archive.
 * @param[in]     name       member path.
 *
 * Outputs:
 * @param[out]    outlen     if not NULL, receives the uncompressed size.
 * @return       New NUL-terminated buffer, or NULL if missing, corrupt or using an unsupported
 *              compression method.
 */
char *zip_read(Zip *z, const char *name, size_t *outlen)
{
    ZipEntry *e = zip_find(z, name);
    if (!e)
        return NULL;
    size_t p = e->lofs;
    if (p + 30 > z->len || rd32(z->data + p) != 0x04034b50)
        return NULL;
    size_t start = p + 30 + rd16(z->data + p + 26) + rd16(z->data + p + 28);
    if (start + e->csize > z->len)
        return NULL;

    char *out = xmalloc((size_t)e->usize + 1);
    if (e->method == 0)
    {
        memcpy(out, z->data + start, e->usize);
    }
    else if (e->method == 8)
    {
        z_stream s;
        memset(&s, 0, sizeof s);
        if (inflateInit2(&s, -MAX_WBITS) != Z_OK)
        {
            free(out);
            return NULL;
        }
        s.next_in = z->data + start;
        s.avail_in = e->csize;
        s.next_out = (unsigned char *)out;
        s.avail_out = e->usize;
        int r = inflate(&s, Z_FINISH);
        inflateEnd(&s);
        if (r != Z_STREAM_END && s.avail_out != 0)
        {
            free(out);
            return NULL;
        }
    }
    else
    {
        free(out);
        return NULL;
    }
    out[e->usize] = 0;
    if (outlen)
        *outlen = e->usize;
    return out;
}

/**
 * Name:        zip_close
 *
 * @brief       Free an archive handle and its data.
 *
 * Inputs:
 * @param[in]     z          archive (may be NULL).
 *
 * Outputs:
 * @return       Nothing.
 */
void zip_close(Zip *z)
{
    if (!z)
        return;
    for (int i = 0; i < z->n; i++)
        free(z->e[i].name);
    free(z->e);
    free(z->data);
    free(z);
}
