#include <stdlib.h>
#include <string.h>
#include "index1_num.h"

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get32(const uint8_t *p) { return get16(p) | ((uint32_t)get16(p + 2) << 16); }

/* ---------------- block level (block 0 is the header) ---------------- */

static int FlushHeader(IdxFile *f, uint32_t clean)
{
    if (fseek(f->fp, 0, SEEK_SET) || fwrite(f->h, sizeof f->h, 1, f->fp) != 1 ||
        fwrite(&clean, sizeof clean, 1, f->fp) != 1 || fflush(f->fp)) return MS_IO;
    return MS_OK;
}

static int OpenFile(IdxFile **out, const char *path, int type, AMMode mode)
{
    IdxFile *f = calloc(1, sizeof *f);
    uint32_t clean = 1;
    *out = NULL;
    if (!f) return MS_NOMEM;
    f->fp = fopen(path, mode == AM_CREATE ? "wb+" : "rb+");
    if (!f->fp) { free(f); return MS_IO; }
    if (mode == AM_CREATE) {
        f->h[H_TYPE] = (uint32_t)type;
    } else if (fread(f->h, sizeof f->h, 1, f->fp) != 1 ||
               fread(&clean, sizeof clean, 1, f->fp) != 1 || f->h[H_TYPE] != (uint32_t)type) {
        fclose(f->fp);
        free(f);
        return MS_FORMAT;
    }
    f->wasClean = clean == 1;
    if (FlushHeader(f, 0)) { fclose(f->fp); free(f); return MS_IO; }
    *out = f;
    return MS_OK;
}

static int CloseFile(IdxFile *f)
{
    int rc = FlushHeader(f, f->damaged ? 0 : 1);
    if (fclose(f->fp)) rc = MS_IO;
    free(f);
    return rc;
}

static int ReadBlock(IdxFile *f, uint32_t n, void *buf)
{
    if (n == 0 || n > f->h[H_NBLOCKS] || fseek(f->fp, (long)n * BLOCK_SIZE, SEEK_SET) ||
        fread(buf, BLOCK_SIZE, 1, f->fp) != 1) return MS_IO;
    f->reads++;
    return MS_OK;
}

static int WriteBlock(IdxFile *f, uint32_t n, const void *buf)
{
    if (n == 0 || n > f->h[H_NBLOCKS] || fseek(f->fp, (long)n * BLOCK_SIZE, SEEK_SET) ||
        fwrite(buf, BLOCK_SIZE, 1, f->fp) != 1) return MS_IO;
    f->writes++;
    return MS_OK;
}

static int AllocBlock(IdxFile *f, uint32_t *n)
{
    if (f->h[H_FREE]) {
        uint8_t b[BLOCK_SIZE];
        int rc = ReadBlock(f, f->h[H_FREE], b);
        if (rc) return rc;
        *n = f->h[H_FREE];
        f->h[H_FREE] = get32(b);
    } else {
        *n = ++f->h[H_NBLOCKS];
    }
    return MS_OK;
}


static int reserve(IdxNum *x, int need)
{
    if (need <= x->cap) return MS_OK;
    int cap = x->cap ? x->cap * 2 : 64;
    while (cap < need) cap *= 2;
    IdxEntry *e = realloc(x->e, (size_t)cap * sizeof *e);
    if (!e) return MS_NOMEM;
    x->e = e;
    x->cap = cap;
    return MS_OK;
}

int idxnum_open(IdxNum *x, const char *path, AMMode mode)
{
    memset(x, 0, sizeof *x);
    int rc = OpenFile(&x->f, path, FT_IDXNUM, mode);
    if (rc) return rc;
    uint8_t b[BLOCK_SIZE];
    for (uint32_t i = 1; !rc && i <= (x->f)->h[H_NBLOCKS]; i++) {
        if ((rc = ReadBlock(x->f, i, b))) break;
        int k = get16(b);
        if (k > IDXNUM_PER_BLOCK) { rc = MS_CORRUPT; break; }
        if ((rc = reserve(x, x->n + k))) break;
        for (int j = 0; j < k; j++, x->n++) {
            const uint8_t *p = b + 8 + j * (PHONE_LEN + 4);
            memcpy(x->e[x->n].first, p, PHONE_LEN);
            x->e[x->n].block = get32(p + PHONE_LEN);
        }
    }
    if (rc) {
        x->f->damaged = 1;
        CloseFile(x->f);
        free(x->e);
        memset(x, 0, sizeof *x);
    }
    return rc;
}

int idxnum_save(IdxNum *x)
{
    if (!x->dirty) return MS_OK;
    (x->f)->h[H_NBLOCKS] = 0;        /* rewrite the whole table */
    (x->f)->h[H_FREE] = 0;
    for (int i = 0; i < x->n;) {
        uint8_t b[BLOCK_SIZE] = {0};
        uint32_t no;
        int k = 0, rc = AllocBlock(x->f, &no);
        if (rc) return rc;
        for (; k < IDXNUM_PER_BLOCK && i < x->n; k++, i++) {
            uint8_t *p = b + 8 + k * (PHONE_LEN + 4);
            memcpy(p, x->e[i].first, PHONE_LEN);
            put32(p + PHONE_LEN, x->e[i].block);
        }
        put16(b, (uint16_t)k);
        if ((rc = WriteBlock(x->f, no, b))) return rc;
    }
    (x->f)->h[H_NRECORDS] = (uint32_t)x->n;
    x->dirty = 0;
    return MS_OK;
}

int idxnum_close(IdxNum *x)
{
    if (!x->f) return MS_OK;
    int rc = idxnum_save(x);
    if (rc) x->f->damaged = 1;
    int rc2 = CloseFile(x->f);
    free(x->e);
    memset(x, 0, sizeof *x);
    return rc ? rc : rc2;
}

int idxnum_locate(const IdxNum *x, const char *phone)
{
    if (!x->n) return -1;
    int lo = 0, hi = x->n;                /* first entry with key > phone */
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (memcmp(x->e[mid].first, phone, PHONE_LEN) <= 0) lo = mid + 1;
        else hi = mid;
    }
    return lo ? lo - 1 : 0;
}

int idxnum_position(const IdxNum *x, uint32_t block)
{
    for (int i = 0; i < x->n; i++)
        if (x->e[i].block == block) return i;
    return -1;
}

int idxnum_remove(IdxNum *x, uint32_t block)
{
    int i = idxnum_position(x, block);
    if (i < 0) return MS_NOTFOUND;
    memmove(&x->e[i], &x->e[i + 1], (size_t)(x->n - i - 1) * sizeof x->e[0]);
    x->n--;
    x->dirty = 1;
    return MS_OK;
}

int idxnum_set(IdxNum *x, uint32_t block, const char *first)
{
    IdxEntry e;
    memcpy(e.first, first, PHONE_LEN);
    e.block = block;
    idxnum_remove(x, block);              /* no-op for a new block */
    if (reserve(x, x->n + 1)) return MS_NOMEM;
    int i = 0;
    while (i < x->n && memcmp(x->e[i].first, e.first, PHONE_LEN) < 0) i++;
    memmove(&x->e[i + 1], &x->e[i], (size_t)(x->n - i) * sizeof e);
    x->e[i] = e;
    x->n++;
    x->dirty = 1;
    return MS_OK;
}
