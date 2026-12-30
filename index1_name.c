#include <stdlib.h>
#include <string.h>
#include "index1_name.h"

static int phone_valid(const char *s)
{
    return strlen(s) == PHONE_LEN && strspn(s, "0123456789") == PHONE_LEN;
}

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
#define PB_MIN (PB_CAP * 2 / 5)

typedef struct { int split; PBItem sep; } Up;   /* sep.child = new right node */

static int cmp(const uint8_t *a, int al, const uint8_t *b, int bl)
{
    int c = memcmp(a, b, (size_t)(al < bl ? al : bl));
    return c ? c : al - bl;
}

int pb_separator_len(const uint8_t *a, int alen, const uint8_t *b, int blen)
{
    int i = 0;
    while (i < alen && i < blen && a[i] == b[i]) i++;
    return i < blen ? i + 1 : blen;
}

static int item_size(const PBItem *it, int leaf) { return 1 + it->len + (leaf ? 0 : 4); }

static int node_size(const PBNode *x)
{
    int s = PB_HDR;
    for (int i = 0; i < x->n; i++) s += item_size(&x->it[i], x->leaf);
    return s;
}

static int rd(PBTree *t, uint32_t no, PBNode *x)
{
    uint8_t b[BLOCK_SIZE];
    int rc = ReadBlock(t->f, no, b);
    if (rc) return rc;
    x->leaf = b[0];
    x->n = get16(b + 2);
    x->link = get32(b + 8);
    if (x->n >= PB_MAXN) return MS_CORRUPT;
    int off = PB_HDR;
    for (int i = 0; i < x->n; i++) {
        PBItem *it = &x->it[i];
        if (off >= PB_CAP) return MS_CORRUPT;
        it->len = b[off++];
        if (it->len > PB_KEY_MAX || off + it->len + (x->leaf ? 0 : 4) > PB_CAP) return MS_CORRUPT;
        memcpy(it->key, b + off, it->len);
        off += it->len;
        it->child = 0;
        if (!x->leaf) { it->child = get32(b + off); off += 4; }
    }
    return MS_OK;
}

static int wr(PBTree *t, uint32_t no, const PBNode *x)
{
    uint8_t b[BLOCK_SIZE] = {0};
    int off = PB_HDR;
    if (node_size(x) > PB_CAP) return MS_CORRUPT;
    b[0] = (uint8_t)x->leaf;
    put16(b + 2, (uint16_t)x->n);
    put16(b + 4, (uint16_t)(node_size(x) - PB_HDR));
    put32(b + 8, x->link);
    for (int i = 0; i < x->n; i++) {
        const PBItem *it = &x->it[i];
        b[off++] = it->len;
        memcpy(b + off, it->key, it->len);
        off += it->len;
        if (!x->leaf) { put32(b + off, it->child); off += 4; }
    }
    return WriteBlock(t->f, no, b);
}

int pb_open(PBTree *t, const char *path, AMMode mode)
{
    int rc = OpenFile(&t->f, path, FT_IDXNAME, mode);
    if (rc) return rc;
    if (mode == AM_CREATE) {
        (t->f)->h[H_SPEC3] = PB_CAP;
    } else if ((t->f)->h[H_SPEC3] != PB_CAP) {
        t->f->damaged = 1;
        CloseFile(t->f);
        t->f = NULL;
        return MS_FORMAT;
    }
    return MS_OK;
}

int pb_close(PBTree *t)
{
    int rc = t->f ? CloseFile(t->f) : MS_OK;
    t->f = NULL;
    return rc;
}

static int make_key(PBItem *it, const char *name, const char *phone)
{
    size_t n = name ? strlen(name) : 0;
    if (!n || n > NAME_MAX_LEN || !phone_valid(phone)) return MS_INVAL;
    memset(it, 0, sizeof *it);
    for (size_t i = 0; i < n; i++)
        it->key[i] = (uint8_t)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] + 32 : name[i]);
    memcpy(it->key + n + 1, phone, PHONE_LEN);
    it->len = (uint8_t)(n + 1 + PHONE_LEN);
    return MS_OK;
}

/* Number of items <= key */
static int upper(const PBNode *x, const uint8_t *key, int len)
{
    int i = 0;
    while (i < x->n && cmp(x->it[i].key, x->it[i].len, key, len) <= 0) i++;
    return i;
}

static uint32_t child_at(const PBNode *x, int i) { return i ? x->it[i - 1].child : x->link; }

static void item_in(PBNode *x, int i, const PBItem *it)
{
    memmove(&x->it[i + 1], &x->it[i], (size_t)(x->n - i) * sizeof *it);
    x->it[i] = *it;
    x->n++;
}

static void item_out(PBNode *x, int i)
{
    memmove(&x->it[i], &x->it[i + 1], (size_t)(x->n - i - 1) * sizeof x->it[0]);
    x->n--;
}

/* Distributes all[0..n-1] between l and r by bytes; fills the separator.
 * For leaves the separator is the shortest prefix; for internal nodes the
 * middle separator moves up. The caller sets the leaf links. */
static void divide(const PBItem *all, int n, int leaf, PBNode *l, PBNode *r, PBItem *sep)
{
    int total = 0, cum = 0, m = 0;
    for (int i = 0; i < n; i++) total += item_size(&all[i], leaf);
    while (m < n - (leaf ? 1 : 2) && (m == 0 || cum + item_size(&all[m], leaf) <= total / 2))
        cum += item_size(&all[m++], leaf);
    l->leaf = r->leaf = leaf;
    l->n = m;
    memcpy(l->it, all, (size_t)m * sizeof *all);
    memset(sep, 0, sizeof *sep);
    if (leaf) {
        sep->len = (uint8_t)pb_separator_len(all[m - 1].key, all[m - 1].len,
                                             all[m].key, all[m].len);
        memcpy(sep->key, all[m].key, sep->len);
    } else {
        *sep = all[m];
        r->link = all[m].child;
        m++;
    }
    r->n = n - m;
    memcpy(r->it, all + m, (size_t)r->n * sizeof *all);
}

/* Write x, splitting it first if it overflows */
static int finish(PBTree *t, uint32_t no, PBNode *x, Up *up)
{
    up->split = 0;
    if (node_size(x) <= PB_CAP) return wr(t, no, x);
    PBNode *r = calloc(1, sizeof *r), *l = calloc(1, sizeof *l);
    uint32_t rno = 0;
    int rc = (r && l) ? AllocBlock(t->f, &rno) : MS_NOMEM;
    if (!rc) {
        divide(x->it, x->n, x->leaf, l, r, &up->sep);
        if (x->leaf) { r->link = x->link; l->link = rno; }
        else l->link = x->link;
        up->sep.child = rno;
        up->split = 1;
        rc = wr(t, rno, r);
        if (!rc) rc = wr(t, no, l);
    }
    free(r);
    free(l);
    return rc;
}

/* The child at position ci of x is under-filled: merge or redistribute it
 * with a sibling. x is changed in memory; the caller writes it. */
static int rebalance(PBTree *t, PBNode *x, int ci)
{
    if (!x->n) return MS_CORRUPT;
    int s = ci > 0 ? ci - 1 : 0, rc;
    uint32_t lno = child_at(x, s), rno = child_at(x, s + 1);
    PBNode *l = calloc(1, sizeof *l), *r = calloc(1, sizeof *r);
    PBItem *all = calloc(2 * PB_MAXN, sizeof *all);
    rc = (l && r && all) ? rd(t, lno, l) : MS_NOMEM;
    if (!rc) rc = rd(t, rno, r);
    if (!rc) {
        int n = l->n, leaf = l->leaf;
        memcpy(all, l->it, (size_t)l->n * sizeof *all);
        if (!leaf) {                        /* bring the separator down */
            all[n] = x->it[s];
            all[n++].child = r->link;
        }
        memcpy(all + n, r->it, (size_t)r->n * sizeof *all);
        n += r->n;
        int size = PB_HDR;
        for (int i = 0; i < n; i++) size += item_size(&all[i], leaf);
        if (size <= PB_CAP) {               /* merge into the left node */
            l->n = n;
            memcpy(l->it, all, (size_t)n * sizeof *all);
            if (leaf) l->link = r->link;
            item_out(x, s);
            rc = wr(t, lno, l);
            if (!rc) rc = FreeBlock(t->f, rno);
        } else {                            /* redistribute */
            PBItem sep;
            uint32_t llink = l->link, rlink = r->link;
            divide(all, n, leaf, l, r, &sep);
            if (leaf) { l->link = llink; r->link = rlink; }
            else l->link = llink;
            sep.child = rno;
            x->it[s] = sep;
            rc = wr(t, lno, l);
            if (!rc) rc = wr(t, rno, r);
        }
    }
    free(l);
    free(r);
    free(all);
    return rc;
}

/* del = 0 inserts k, del = 1 removes it. Reports a split of this node. */
static int modify(PBTree *t, uint32_t no, const PBItem *k, int del, Up *up, int *under)
{
    PBNode *x = calloc(1, sizeof *x);
    if (!x) return MS_NOMEM;
    int rc = rd(t, no, x), changed = 0;
    up->split = 0;
    if (rc) goto out;
    int i = upper(x, k->key, k->len);
    if (x->leaf) {
        int found = i && !cmp(x->it[i - 1].key, x->it[i - 1].len, k->key, k->len);
        if (del) {
            if (!found) { rc = MS_NOTFOUND; goto out; }
            item_out(x, i - 1);
        } else {
            if (found) { rc = MS_DUP; goto out; }
            item_in(x, i, k);
        }
        changed = 1;
    } else {
        Up cu;
        int cunder = 0;
        if ((rc = modify(t, child_at(x, i), k, del, &cu, &cunder))) goto out;
        if (cu.split) {
            item_in(x, i, &cu.sep);
            changed = 1;
        } else if (cunder) {
            if ((rc = rebalance(t, x, i))) goto out;
            changed = 1;
        }
    }
    if (changed) rc = finish(t, no, x, up);
    if (under) *under = !up->split && node_size(x) < PB_MIN;
out:
    free(x);
    return rc;
}

static int new_root(PBTree *t, uint32_t left, const PBItem *sep)
{
    PBNode *x = calloc(1, sizeof *x);
    uint32_t no;
    int rc = x ? AllocBlock(t->f, &no) : MS_NOMEM;
    if (!rc) {
        x->leaf = left == 0;
        x->link = left;
        x->n = 1;
        x->it[0] = *sep;
        rc = wr(t, no, x);
    }
    if (!rc) {
        (t->f)->h[H_SPEC0] = no;
        (t->f)->h[H_SPEC1] = HEIGHT(t) + 1;
        if (!left) (t->f)->h[H_SPEC2] = no;
    }
    free(x);
    return rc;
}

int pb_insert(PBTree *t, const char *name, const char *phone)
{
    PBItem k;
    Up up;
    int rc = make_key(&k, name, phone);
    if (rc) return rc;
    if (!ROOT(t)) {
        rc = new_root(t, 0, &k);
    } else {
        rc = modify(t, ROOT(t), &k, 0, &up, NULL);
        if (!rc && up.split) rc = new_root(t, ROOT(t), &up.sep);
    }
    if (!rc) (t->f)->h[H_NRECORDS] = (t->f)->h[H_NRECORDS] + 1;
    return rc;
}

int pb_delete(PBTree *t, const char *name, const char *phone)
{
    PBItem k;
    Up up;
    int rc = make_key(&k, name, phone), under = 0;
    if (rc) return rc;
    if (!ROOT(t)) return MS_NOTFOUND;
    if ((rc = modify(t, ROOT(t), &k, 1, &up, &under))) return rc;
    if (up.split) {                      /* a longer separator overflowed it */
        rc = new_root(t, ROOT(t), &up.sep);
    } else {
        PBNode *x = calloc(1, sizeof *x);
        uint32_t root = ROOT(t);
        rc = x ? rd(t, root, x) : MS_NOMEM;
        if (!rc && x->n == 0) {
            (t->f)->h[H_SPEC0] = x->leaf ? 0 : x->link;
            (t->f)->h[H_SPEC1] = HEIGHT(t) - 1;
            if (x->leaf) (t->f)->h[H_SPEC2] = 0;
            rc = FreeBlock(t->f, root);
        }
        free(x);
    }
    if (!rc) (t->f)->h[H_NRECORDS] = (t->f)->h[H_NRECORDS] - 1;
    return rc;
}

static int descend(PBTree *t, const uint8_t *key, int len, PBNode *x)
{
    int rc = rd(t, ROOT(t), x);
    while (!rc && !x->leaf) rc = rd(t, child_at(x, upper(x, key, len)), x);
    return rc;
}

int pb_contains(PBTree *t, const char *name, const char *phone)
{
    PBItem k;
    int rc = make_key(&k, name, phone);
    if (rc) return rc;
    if (!ROOT(t)) return MS_NOTFOUND;
    PBNode *x = calloc(1, sizeof *x);
    if (!x) return MS_NOMEM;
    if (!(rc = descend(t, k.key, k.len, x))) {
        int i = upper(x, k.key, k.len);
        rc = i && !cmp(x->it[i - 1].key, x->it[i - 1].len, k.key, k.len) ? MS_OK : MS_NOTFOUND;
    }
    free(x);
    return rc;
}

int pb_search(PBTree *t, const char *name, int exact, PhoneVisit cb, void *ctx)
{
    PBItem k;
    int rc = make_key(&k, name, "0000000000"), count = 0;
    if (rc) return rc;
    if (!ROOT(t)) return 0;
    int plen = (int)strlen(name) + (exact ? 1 : 0);    /* exact includes 0x00 */
    PBNode *x = calloc(1, sizeof *x);
    if (!x) return MS_NOMEM;
    rc = descend(t, k.key, plen, x);
    for (int i = 0; !rc; i++) {
        if (i >= x->n) {
            if (!x->link || (rc = rd(t, x->link, x))) break;
            i = 0;
        }
        const PBItem *it = &x->it[i];
        if (cmp(it->key, it->len, k.key, plen) < 0) continue;
        if (it->len < plen || memcmp(it->key, k.key, (size_t)plen)) break;
        char phone[PHONE_LEN + 1] = {0};
        memcpy(phone, it->key + it->len - PHONE_LEN, PHONE_LEN);
        if (cb) cb(phone, ctx);
        count++;
    }
    free(x);
    return rc ? rc : count;
}

static int check(PBTree *t, uint32_t no, uint32_t depth, const PBItem *lo, const PBItem *hi,
                 uint32_t *count, uint32_t *expect)
{
    PBNode *x = calloc(1, sizeof *x);
    if (!x) return MS_NOMEM;
    int rc = rd(t, no, x);
    if (!rc && (x->n < 1 || x->leaf != (depth == HEIGHT(t)))) rc = MS_CORRUPT;
    for (int i = 0; !rc && i < x->n; i++) {
        const PBItem *it = &x->it[i];
        if ((i && cmp(x->it[i - 1].key, x->it[i - 1].len, it->key, it->len) >= 0) ||
            (lo && cmp(it->key, it->len, lo->key, lo->len) < 0) ||
            (hi && cmp(it->key, it->len, hi->key, hi->len) >= 0))
            rc = MS_CORRUPT;
    }
    if (!rc && x->leaf) {
        if (no != *expect) rc = MS_CORRUPT;
        *expect = x->link;
        *count += (uint32_t)x->n;
    }
    for (int i = 0; !rc && !x->leaf && i <= x->n; i++)
        rc = check(t, child_at(x, i), depth + 1, i ? &x->it[i - 1] : lo,
                   i < x->n ? &x->it[i] : hi, count, expect);
    free(x);
    return rc;
}

int pb_check(PBTree *t)
{
    uint32_t count = 0, expect = (t->f)->h[H_SPEC2];
    int rc = ROOT(t) ? check(t, ROOT(t), 1, NULL, NULL, &count, &expect) : MS_OK;
    if (rc) return rc;
    return count == (t->f)->h[H_NRECORDS] && !expect ? MS_OK : MS_CORRUPT;
}
