#include <stdlib.h>
#include "index2_num.h"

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

static int rd(BTree *t, uint32_t no, BTNode *x)
{
    uint8_t b[BLOCK_SIZE];
    int rc = ReadBlock(t->f, no, b);
    if (rc) return rc;
    x->leaf = b[0];
    x->n = get16(b + 2);
    if (x->n > BT_MAXK) return MS_CORRUPT;
    for (int i = 0; i <= x->n; i++) x->child[i] = get32(b + 8 + 4 * i);
    memcpy(x->k, b + 8 + 4 * BT_ORDER, (size_t)x->n * KEY_LEN);
    return MS_OK;
}

static int wr(BTree *t, uint32_t no, const BTNode *x)
{
    uint8_t b[BLOCK_SIZE] = {0};
    b[0] = (uint8_t)x->leaf;
    put16(b + 2, (uint16_t)x->n);
    if (!x->leaf)
        for (int i = 0; i <= x->n; i++) put32(b + 8 + 4 * i, x->child[i]);
    memcpy(b + 8 + 4 * BT_ORDER, x->k, (size_t)x->n * KEY_LEN);
    return WriteBlock(t->f, no, b);
}

int bt_open(BTree *t, const char *path, AMMode mode)
{
    int rc = OpenFile(&t->f, path, FT_IDXCOM, mode);
    if (rc) return rc;
    if (mode == AM_CREATE) {
        (t->f)->h[H_SPEC3] = BT_ORDER;
    } else if ((t->f)->h[H_SPEC3] != BT_ORDER) {
        t->f->damaged = 1;
        CloseFile(t->f);
        t->f = NULL;
        return MS_FORMAT;
    }
    return MS_OK;
}

int bt_close(BTree *t)
{
    int rc = t->f ? CloseFile(t->f) : MS_OK;
    t->f = NULL;
    return rc;
}

/* Index of the first key >= k */
static int find(const BTNode *x, const Key *k, int *found)
{
    int lo = 0, hi = x->n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (key_cmp(&x->k[mid], k) < 0) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < x->n && !key_cmp(&x->k[lo], k);
    return lo;
}

static void put_at(BTNode *x, int i, const Key *k, uint32_t right)
{
    memmove(&x->k[i + 1], &x->k[i], (size_t)(x->n - i) * KEY_LEN);
    memmove(&x->child[i + 2], &x->child[i + 1], (size_t)(x->n - i) * sizeof x->child[0]);
    x->k[i] = *k;
    x->child[i + 1] = right;
    x->n++;
}

/* Removes key i and the child on its right */
static void take_at(BTNode *x, int i)
{
    memmove(&x->k[i], &x->k[i + 1], (size_t)(x->n - i - 1) * KEY_LEN);
    memmove(&x->child[i + 1], &x->child[i + 2], (size_t)(x->n - i - 1) * sizeof x->child[0]);
    x->n--;
}

/* Returns 1 if the node split (median in *up, new right node in *upc) */
static int ins(BTree *t, uint32_t no, const Key *k, Key *up, uint32_t *upc)
{
    BTNode x = {0};
    int rc = rd(t, no, &x), found;
    if (rc) return rc;
    int i = find(&x, k, &found);
    if (found) return MS_DUP;
    if (x.leaf) {
        put_at(&x, i, k, 0);
    } else {
        Key ck;
        uint32_t cc;
        rc = ins(t, x.child[i], k, &ck, &cc);
        if (rc <= 0) return rc;
        put_at(&x, i, &ck, cc);
    }
    if (x.n <= BT_MAXK) return wr(t, no, &x);

    BTNode r = {0};
    int m = x.n / 2;
    r.leaf = x.leaf;
    r.n = x.n - m - 1;
    memcpy(r.k, &x.k[m + 1], (size_t)r.n * KEY_LEN);
    memcpy(r.child, &x.child[m + 1], (size_t)(r.n + 1) * sizeof r.child[0]);
    *up = x.k[m];
    x.n = m;
    if ((rc = AllocBlock(t->f, upc))) return rc;
    if ((rc = wr(t, *upc, &r))) return rc;
    if ((rc = wr(t, no, &x))) return rc;
    return 1;
}

int bt_insert(BTree *t, const char *phone, RID rid)
{
    Key k = key_make(phone, rid), up;
    uint32_t upc, no;
    int rc;
    if (!ROOT(t)) {
        BTNode x = {0};
        x.leaf = 1;
        x.n = 1;
        x.k[0] = k;
        if ((rc = AllocBlock(t->f, &no)) || (rc = wr(t, no, &x))) return rc;
        (t->f)->h[H_SPEC0] = no;
        (t->f)->h[H_SPEC1] = 1;
    } else {
        rc = ins(t, ROOT(t), &k, &up, &upc);
        if (rc < 0) return rc;
        if (rc == 1) {
            BTNode x = {0};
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

/* Child c (at position i of x) has fewer than BT_MINK keys: borrow or merge.
 * Writes the children; x is modified and written by the caller. */
static int fix(BTree *t, BTNode *x, int i, BTNode *c)
{
    BTNode l = {0}, r = {0};
    int rc;
    if (i > 0) {
        if ((rc = rd(t, x->child[i - 1], &l))) return rc;
        if (l.n > BT_MINK) {                         /* rotate right */
            memmove(&c->k[1], &c->k[0], (size_t)c->n * KEY_LEN);
            memmove(&c->child[1], &c->child[0], (size_t)(c->n + 1) * sizeof c->child[0]);
            c->k[0] = x->k[i - 1];
            c->child[0] = l.child[l.n];
            c->n++;
            x->k[i - 1] = l.k[--l.n];
            if ((rc = wr(t, x->child[i - 1], &l))) return rc;
            return wr(t, x->child[i], c);
        }
    }
    if (i < x->n) {
        if ((rc = rd(t, x->child[i + 1], &r))) return rc;
        if (r.n > BT_MINK) {                         /* rotate left */
            c->k[c->n] = x->k[i];
            c->child[++c->n] = r.child[0];
            x->k[i] = r.k[0];
            memmove(&r.k[0], &r.k[1], (size_t)(r.n - 1) * KEY_LEN);
            memmove(&r.child[0], &r.child[1], (size_t)r.n * sizeof r.child[0]);
            r.n--;
            if ((rc = wr(t, x->child[i + 1], &r))) return rc;
            return wr(t, x->child[i], c);
        }
    }
    int s = i > 0 ? i - 1 : i;                       /* separator to pull down */
    BTNode *a = i > 0 ? &l : c, *b = i > 0 ? c : &r;
    uint32_t ano = x->child[s], bno = x->child[s + 1];
    a->k[a->n] = x->k[s];
    memcpy(&a->k[a->n + 1], b->k, (size_t)b->n * KEY_LEN);
    memcpy(&a->child[a->n + 1], b->child, (size_t)(b->n + 1) * sizeof a->child[0]);
    a->n += b->n + 1;
    take_at(x, s);
    if ((rc = wr(t, ano, a))) return rc;
    return FreeBlock(t->f, bno);
}

/* Removes *k (or, if k is NULL, the largest key, returned in *max) from the
 * subtree of x. x is already loaded; *changed tells the caller to write it. */
static int del(BTree *t, BTNode *x, const Key *k, Key *max, int *changed)
{
    int found = 0, rc, i = x->n;
    if (k) i = find(x, k, &found);
    if (x->leaf) {
        if (k && !found) return MS_NOTFOUND;
        if (!k) { i = x->n - 1; *max = x->k[i]; }
        take_at(x, i);
        *changed = 1;
        return MS_OK;
    }
    BTNode c = {0};
    Key pred;
    int cchg = 0;
    if ((rc = rd(t, x->child[i], &c))) return rc;
    if (found) {                                     /* use the predecessor */
        if ((rc = del(t, &c, NULL, &pred, &cchg))) return rc;
        x->k[i] = pred;
        *changed = 1;
    } else if ((rc = del(t, &c, k, max, &cchg))) {
        return rc;
    }
    if (c.n < BT_MINK) {
        *changed = 1;
        return fix(t, x, i, &c);
    }
    return cchg ? wr(t, x->child[i], &c) : MS_OK;
}

int bt_delete(BTree *t, const char *phone, RID rid)
{
    Key k = key_make(phone, rid);
    BTNode x = {0};
    uint32_t root = ROOT(t);
    int changed = 0, rc;
    if (!root) return MS_NOTFOUND;
    if ((rc = rd(t, root, &x)) || (rc = del(t, &x, &k, NULL, &changed))) return rc;
    if (x.n == 0) {                                  /* shrink the tree */
        (t->f)->h[H_SPEC0] = x.leaf ? 0 : x.child[0];
        (t->f)->h[H_SPEC1] = HEIGHT(t) - 1;
        rc = FreeBlock(t->f, root);
    } else if (changed) {
        rc = wr(t, root, &x);
    }
    if (!rc) (t->f)->h[H_NRECORDS] = (t->f)->h[H_NRECORDS] - 1;
    return rc;
}

int bt_contains(BTree *t, const char *phone, RID rid)
{
    Key k = key_make(phone, rid);
    BTNode x = {0};
    for (uint32_t no = ROOT(t); no;) {
        int rc = rd(t, no, &x), found;
        if (rc) return rc;
        int i = find(&x, &k, &found);
        if (found) return MS_OK;
        no = x.leaf ? 0 : x.child[i];
    }
    return MS_NOTFOUND;
}

/* In-order traversal limited to [lo, hi] */
static int range(BTree *t, uint32_t no, const Key *lo, const Key *hi, RidVisit cb, void *ctx)
{
    BTNode x = {0};
    int rc = rd(t, no, &x), found, count = 0;
    if (rc) return rc;
    for (int i = find(&x, lo, &found);; i++) {
        if (!x.leaf) {
            if ((rc = range(t, x.child[i], lo, hi, cb, ctx)) < 0) return rc;
            count += rc;
        }
        if (i == x.n || key_cmp(&x.k[i], hi) > 0) return count;
        if (cb) cb(key_rid(&x.k[i]), ctx);
        count++;
    }
}

int bt_search(BTree *t, const char *phone, RidVisit cb, void *ctx)
{
    RID min = { 0, 0 }, max = { UINT32_MAX, UINT16_MAX };
    Key lo = key_make(phone, min), hi = key_make(phone, max);
    return ROOT(t) ? range(t, ROOT(t), &lo, &hi, cb, ctx) : 0;
}

static int check(BTree *t, uint32_t no, uint32_t depth, const Key *lo, const Key *hi, uint32_t *count)
{
    BTNode x = {0};
    int rc = rd(t, no, &x);
    if (rc) return rc;
    if (x.n < (depth == 1 ? 1 : BT_MINK) || x.leaf != (depth == HEIGHT(t))) return MS_CORRUPT;
    for (int i = 0; i < x.n; i++) {
        const Key *prev = i ? &x.k[i - 1] : lo;
        if ((prev && key_cmp(prev, &x.k[i]) >= 0) || (hi && key_cmp(&x.k[i], hi) >= 0))
            return MS_CORRUPT;
    }
    *count += (uint32_t)x.n;
    for (int i = 0; !x.leaf && i <= x.n; i++)
        if ((rc = check(t, x.child[i], depth + 1, i ? &x.k[i - 1] : lo, i < x.n ? &x.k[i] : hi, count)))
            return rc;
    return MS_OK;
}

int bt_check(BTree *t)
{
    uint32_t count = 0;
    int rc = ROOT(t) ? check(t, ROOT(t), 1, NULL, NULL, &count) : MS_OK;
    if (rc) return rc;
    return count == (t->f)->h[H_NRECORDS] ? MS_OK : MS_CORRUPT;
}
