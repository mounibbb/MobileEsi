#include <stdlib.h>
#include "index4_num.h"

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

static int FreeBlock(IdxFile *f, uint32_t n)
{
    uint8_t b[BLOCK_SIZE] = {0};
    put32(b, f->h[H_FREE]);
    int rc = WriteBlock(f, n, b);
    if (!rc) f->h[H_FREE] = n;
    return rc;
}


#define ROOT(t)   ((t)->f)->h[H_SPEC0]
#define HEIGHT(t) ((t)->f)->h[H_SPEC1]
#define KEYS_AT   (8 + 4 * BP_ORDER)

static int rd(BPTree *t, uint32_t no, BPNode *x)
{
    uint8_t b[BLOCK_SIZE];
    int rc = ReadBlock(t->f, no, b);
    if (rc) return rc;
    x->leaf = b[0];
    x->n = get16(b + 2);
    if (x->n > (x->leaf ? BP_LEAF_CAP : BP_ORDER - 1)) return MS_CORRUPT;
    x->next = x->leaf ? get32(b + 4) : 0;
    if (!x->leaf)
        for (int i = 0; i <= x->n; i++) x->child[i] = get32(b + 8 + 4 * i);
    memcpy(x->k, b + (x->leaf ? 12 : KEYS_AT), (size_t)x->n * KEY_LEN);
    return MS_OK;
}

static int wr(BPTree *t, uint32_t no, const BPNode *x)
{
    uint8_t b[BLOCK_SIZE] = {0};
    b[0] = (uint8_t)x->leaf;
    put16(b + 2, (uint16_t)x->n);
    if (x->leaf) put32(b + 4, x->next);
    else
        for (int i = 0; i <= x->n; i++) put32(b + 8 + 4 * i, x->child[i]);
    memcpy(b + (x->leaf ? 12 : KEYS_AT), x->k, (size_t)x->n * KEY_LEN);
    return WriteBlock(t->f, no, b);
}

int bp_open(BPTree *t, const char *path, AMMode mode)
{
    int rc = OpenFile(&t->f, path, FT_IDXCON, mode);
    if (rc) return rc;
    uint32_t sig = BP_ORDER * 1000u + BP_LEAF_CAP;
    if (mode == AM_CREATE) {
        (t->f)->h[H_SPEC3] = sig;
    } else if ((t->f)->h[H_SPEC3] != sig) {
        t->f->damaged = 1;
        CloseFile(t->f);
        t->f = NULL;
        return MS_FORMAT;
    }
    return MS_OK;
}

int bp_close(BPTree *t)
{
    int rc = t->f ? CloseFile(t->f) : MS_OK;
    t->f = NULL;
    return rc;
}

static int lower(const BPNode *x, const Key *k)      /* first key >= k */
{
    int lo = 0, hi = x->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (key_cmp(&x->k[mid], k) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static int route(const BPNode *x, const Key *k)      /* keys >= separator go right */
{
    int i = lower(x, k);
    return i < x->n && !key_cmp(&x->k[i], k) ? i + 1 : i;
}

static void key_in(BPNode *x, int i, const Key *k)
{
    memmove(&x->k[i + 1], &x->k[i], (size_t)(x->n - i) * KEY_LEN);
    x->k[i] = *k;
    x->n++;
}

static void key_out(BPNode *x, int i)
{
    memmove(&x->k[i], &x->k[i + 1], (size_t)(x->n - i - 1) * KEY_LEN);
    x->n--;
}

/* Returns 1 on split: *up is the separator, *upc the new right node */
static int ins(BPTree *t, uint32_t no, const Key *k, Key *up, uint32_t *upc)
{
    BPNode x = {0}, r = {0};
    int rc = rd(t, no, &x);
    if (rc) return rc;
    if (x.leaf) {
        int i = lower(&x, k);
        if (i < x.n && !key_cmp(&x.k[i], k)) return MS_DUP;
        key_in(&x, i, k);
        if (x.n <= BP_LEAF_CAP) return wr(t, no, &x);
        int m = (x.n + 1) / 2;                       /* copy up */
        r.leaf = 1;
        r.n = x.n - m;
        memcpy(r.k, &x.k[m], (size_t)r.n * KEY_LEN);
        r.next = x.next;
        x.n = m;
        *up = r.k[0];
    } else {
        int i = route(&x, k);
        Key ck;
        uint32_t cc;
        rc = ins(t, x.child[i], k, &ck, &cc);
        if (rc <= 0) return rc;
        memmove(&x.child[i + 2], &x.child[i + 1], (size_t)(x.n - i) * sizeof x.child[0]);
        x.child[i + 1] = cc;
        key_in(&x, i, &ck);
        if (x.n < BP_ORDER) return wr(t, no, &x);
        int m = x.n / 2;                             /* move up */
        r.n = x.n - m - 1;
        memcpy(r.k, &x.k[m + 1], (size_t)r.n * KEY_LEN);
        memcpy(r.child, &x.child[m + 1], (size_t)(r.n + 1) * sizeof r.child[0]);
        *up = x.k[m];
        x.n = m;
    }
    if ((rc = AllocBlock(t->f, upc))) return rc;
    if (x.leaf) x.next = *upc;
    if ((rc = wr(t, *upc, &r)) || (rc = wr(t, no, &x))) return rc;
    return 1;
}

int bp_insert(BPTree *t, const char *phone, RID rid)
{
    Key k = key_make(phone, rid), up;
    uint32_t upc, no;
    int rc;
    if (!ROOT(t)) {
        BPNode x = {0};
        x.leaf = 1;
        x.n = 1;
        x.k[0] = k;
        if ((rc = AllocBlock(t->f, &no)) || (rc = wr(t, no, &x))) return rc;
        (t->f)->h[H_SPEC0] = no;
        (t->f)->h[H_SPEC1] = 1;
        (t->f)->h[H_SPEC2] = no;
    } else {
        rc = ins(t, ROOT(t), &k, &up, &upc);
        if (rc < 0) return rc;
        if (rc == 1) {
            BPNode x = {0};
            x.n = 1;
            x.k[0] = up;
            x.child[0] = ROOT(t);
            x.child[1] = upc;
            if ((rc = AllocBlock(t->f, &no)) || (rc = wr(t, no, &x))) return rc;
            (t->f)->h[H_SPEC0] = no;
            (t->f)->h[H_SPEC1] = HEIGHT(t) + 1;
        }
    }
    (t->f)->h[H_NRECORDS] = (t->f)->h[H_NRECORDS] + 1;
    return MS_OK;
}

/* Child c at position i of x underflowed: borrow from a sibling or merge */
static int fix(BPTree *t, BPNode *x, int i, BPNode *c)
{
    BPNode l = {0}, r = {0};
    int rc, min = c->leaf ? BP_LEAF_MIN : BP_MINK;
    if (i > 0) {
        if ((rc = rd(t, x->child[i - 1], &l))) return rc;
        if (l.n > min) {
            if (c->leaf) {
                key_in(c, 0, &l.k[--l.n]);
                x->k[i - 1] = c->k[0];
            } else {
                memmove(&c->child[1], &c->child[0], (size_t)(c->n + 1) * sizeof c->child[0]);
                c->child[0] = l.child[l.n];
                key_in(c, 0, &x->k[i - 1]);
                x->k[i - 1] = l.k[--l.n];
            }
            if ((rc = wr(t, x->child[i - 1], &l))) return rc;
            return wr(t, x->child[i], c);
        }
    }
    if (i < x->n) {
        if ((rc = rd(t, x->child[i + 1], &r))) return rc;
        if (r.n > min) {
            if (c->leaf) {
                c->k[c->n++] = r.k[0];
                key_out(&r, 0);
                x->k[i] = r.k[0];
            } else {
                c->k[c->n] = x->k[i];
                c->child[++c->n] = r.child[0];
                x->k[i] = r.k[0];
                memmove(&r.child[0], &r.child[1], (size_t)r.n * sizeof r.child[0]);
                key_out(&r, 0);
            }
            if ((rc = wr(t, x->child[i + 1], &r))) return rc;
            return wr(t, x->child[i], c);
        }
    }
    int s = i > 0 ? i - 1 : i;
    BPNode *a = i > 0 ? &l : c, *b = i > 0 ? c : &r;
    uint32_t ano = x->child[s], bno = x->child[s + 1];
    if (a->leaf) {
        a->next = b->next;
    } else {
        a->k[a->n] = x->k[s];
        memcpy(&a->child[a->n + 1], b->child, (size_t)(b->n + 1) * sizeof a->child[0]);
        a->n++;
    }
    memcpy(&a->k[a->n], b->k, (size_t)b->n * KEY_LEN);
    a->n += b->n;
    memmove(&x->child[s + 1], &x->child[s + 2], (size_t)(x->n - s - 1) * sizeof x->child[0]);
    key_out(x, s);
    if ((rc = wr(t, ano, a))) return rc;
    return FreeBlock(t->f, bno);
}

static int del(BPTree *t, BPNode *x, const Key *k, int *changed)
{
    if (x->leaf) {
        int i = lower(x, k);
        if (i == x->n || key_cmp(&x->k[i], k)) return MS_NOTFOUND;
        key_out(x, i);
        *changed = 1;
        return MS_OK;
    }
    BPNode c = {0};
    int i = route(x, k), cchg = 0, rc;
    if ((rc = rd(t, x->child[i], &c)) || (rc = del(t, &c, k, &cchg))) return rc;
    if (c.n < (c.leaf ? BP_LEAF_MIN : BP_MINK)) {
        *changed = 1;
        return fix(t, x, i, &c);
    }
    return cchg ? wr(t, x->child[i], &c) : MS_OK;
}

int bp_delete(BPTree *t, const char *phone, RID rid)
{
    Key k = key_make(phone, rid);
    BPNode x = {0};
    uint32_t root = ROOT(t);
    int changed = 0, rc;
    if (!root) return MS_NOTFOUND;
    if ((rc = rd(t, root, &x)) || (rc = del(t, &x, &k, &changed))) return rc;
    if (x.n == 0) {
        (t->f)->h[H_SPEC0] = x.leaf ? 0 : x.child[0];
        (t->f)->h[H_SPEC1] = HEIGHT(t) - 1;
        if (x.leaf) (t->f)->h[H_SPEC2] = 0;
        rc = FreeBlock(t->f, root);
    } else if (changed) {
        rc = wr(t, root, &x);
    }
    if (!rc) (t->f)->h[H_NRECORDS] = (t->f)->h[H_NRECORDS] - 1;
    return rc;
}

static int descend(BPTree *t, const Key *k, BPNode *x)
{
    int rc = rd(t, ROOT(t), x);
    while (!rc && !x->leaf) rc = rd(t, x->child[route(x, k)], x);
    return rc;
}

int bp_contains(BPTree *t, const char *phone, RID rid)
{
    Key k = key_make(phone, rid);
    BPNode x = {0};
    if (!ROOT(t)) return MS_NOTFOUND;
    int rc = descend(t, &k, &x);
    if (rc) return rc;
    int i = lower(&x, &k);
    return i < x.n && !key_cmp(&x.k[i], &k) ? MS_OK : MS_NOTFOUND;
}

int bp_search(BPTree *t, const char *phone, RidVisit cb, void *ctx)
{
    RID min = { 0, 0 };
    Key lo = key_make(phone, min);
    BPNode x = {0};
    if (!ROOT(t)) return 0;
    int rc = descend(t, &lo, &x), count = 0;
    if (rc) return rc;
    for (int i = lower(&x, &lo);; i++) {
        if (i == x.n) {                              /* follow the leaf chain */
            if (!x.next) break;
            if ((rc = rd(t, x.next, &x))) return rc;
            i = 0;
        }
        if (memcmp(x.k[i].b, phone, PHONE_LEN)) break;
        if (cb) cb(key_rid(&x.k[i]), ctx);
        count++;
    }
    return count;
}

/* expect: the leaf that the chain says comes next */
static int check(BPTree *t, uint32_t no, uint32_t depth, const Key *lo, const Key *hi,
                 uint32_t *count, uint32_t *expect)
{
    BPNode x = {0};
    int rc = rd(t, no, &x);
    if (rc) return rc;
    int min = depth == 1 ? 1 : x.leaf ? BP_LEAF_MIN : BP_MINK;
    if (x.n < min || x.leaf != (depth == HEIGHT(t))) return MS_CORRUPT;
    for (int i = 0; i < x.n; i++)
        if ((i && key_cmp(&x.k[i - 1], &x.k[i]) >= 0) || (lo && key_cmp(&x.k[i], lo) < 0) ||
            (hi && key_cmp(&x.k[i], hi) >= 0))
            return MS_CORRUPT;
    if (x.leaf) {
        if (no != *expect) return MS_CORRUPT;
        *expect = x.next;
        *count += (uint32_t)x.n;
        return MS_OK;
    }
    for (int i = 0; i <= x.n; i++)
        if ((rc = check(t, x.child[i], depth + 1, i ? &x.k[i - 1] : lo, i < x.n ? &x.k[i] : hi,
                        count, expect)))
            return rc;
    return MS_OK;
}

int bp_check(BPTree *t)
{
    uint32_t count = 0, expect = (t->f)->h[H_SPEC2];
    int rc = ROOT(t) ? check(t, ROOT(t), 1, NULL, NULL, &count, &expect) : MS_OK;
    if (rc) return rc;
    return count == (t->f)->h[H_NRECORDS] && !expect ? MS_OK : MS_CORRUPT;
}
