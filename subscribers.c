#define _POSIX_C_SOURCE 200809L   /* strnlen */
#include "subscribers.h"
#include "sub_io.h"
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define CAP (BLOCK_SIZE - 2 * (int)sizeof(int))           /* 4088 */
#define FIXED (2 + 1 + PHONE_LEN + 4)                     /* recLen, deleted, phone, balance */
#define REC_MAX (FIXED + NAME_MAX_LEN + 1 + ADDR_MAX_LEN + 1)
#define OFF_PHONE 3
#define OFF_BAL (OFF_PHONE + PHONE_LEN)

typedef struct { int nextBlock; int usedBytes; unsigned char data[CAP]; } TBlockSub;
_Static_assert(sizeof(TBlockSub) == BLOCK_SIZE, "block size");
_Static_assert(2 * REC_MAX < CAP, "a two-way split must always suffice");

/* ---------- record encoding ---------- */
static int recLen(const unsigned char *p)
{
    unsigned short n;
    memcpy(&n, p, sizeof n);
    return n;
}

static int encode(const TSubscriber *r, unsigned char *p)
{
    size_t nl = strlen(r->name) + 1, al = strlen(r->address) + 1;
    unsigned short len = (unsigned short)(FIXED + nl + al);
    memcpy(p, &len, 2);
    p[2] = 0;                                   /* deleted: unused, deletion is physical */
    memcpy(p + OFF_PHONE, r->phone, PHONE_LEN);
    memcpy(p + OFF_BAL, &r->balance, sizeof(int));
    memcpy(p + FIXED, r->name, nl);
    memcpy(p + FIXED + nl, r->address, al);
    return len;
}

static void decode(const unsigned char *p, TSubscriber *r)
{
    memset(r, 0, sizeof *r);
    memcpy(r->phone, p + OFF_PHONE, PHONE_LEN);
    memcpy(&r->balance, p + OFF_BAL, sizeof(int));
    strcpy(r->name, (const char *)p + FIXED);
    strcpy(r->address, (const char *)p + FIXED + strlen(r->name) + 1);
}

/* offset of phone in the block, or of the place where it belongs */
static int locate(const unsigned char *data, int used, const char *phone, int *found)
{
    int off = 0;
    *found = 0;
    while (off < used) {
        int c = memcmp(data + off + OFF_PHONE, phone, PHONE_LEN);
        if (c >= 0) { *found = (c == 0); break; }
        off += recLen(data + off);
    }
    return off;
}

/* ---------- Idx1_num ---------- */
static int idxSearch(const TSubscriberFile *s, const char *phone)   /* first key >= phone */
{
    int lo = 0, hi = s->nbIdx;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (memcmp(s->idx[m].key, phone, PHONE_LEN) < 0) lo = m + 1;
        else hi = m;
    }
    return lo;
}

static void idxInsert(TSubscriberFile *s, int i)
{
    if (s->nbIdx == s->capIdx) {
        s->capIdx = s->capIdx ? 2 * s->capIdx : 64;
        s->idx = realloc(s->idx, s->capIdx * sizeof *s->idx);
        if (!s->idx) { fprintf(stderr, "out of memory\n"); exit(EXIT_FAILURE); }
    }
    memmove(&s->idx[i + 1], &s->idx[i], (s->nbIdx - i) * sizeof *s->idx);
    s->nbIdx++;
}

static void idxRemove(TSubscriberFile *s, int i)
{
    memmove(&s->idx[i], &s->idx[i + 1], (s->nbIdx - i - 1) * sizeof *s->idx);
    s->nbIdx--;
}

/* entry i describes block blk: key and position of its last record */
static void idxSet(TSubscriberFile *s, int i, int blk, const unsigned char *data, int used)
{
    int off = 0;
    while (off + recLen(data + off) < used) off += recLen(data + off);
    memcpy(s->idx[i].key, data + off + OFF_PHONE, PHONE_LEN);
    s->idx[i].addr = (TAddress){ blk, off };
}

static void idxRebuild(TSubscriberFile *s)
{
    TBlockSub b;
    for (int blk = GetHeader(&s->data).firstBlockNum; blk != NULL_BLOCK; blk = b.nextBlock) {
        mustRead(&s->data, blk, &b);
        if (b.usedBytes == 0) continue;          /* damaged chain: nothing to index */
        idxInsert(s, s->nbIdx);
        idxSet(s, s->nbIdx - 1, blk, b.data, b.usedBytes);
    }
}

static void setFirst(TSubscriberFile *s, int blk)
{
    FileHeader h = GetHeader(&s->data);
    h.firstBlockNum = blk;
    SetHeader(&s->data, h, false);
}

/* Forces block 0 out, so a crash cannot leave a chain that points past
 * lastBlockNum or starts at a freed block. A failure sets data.damaged. */
static void flushHeader(TSubscriberFile *s)
{
    SetHeader(&s->data, GetHeader(&s->data), true);
}

static void addCount(TSubscriberFile *s, int delta)
{
    FileHeader h = GetHeader(&s->data);
    h.recordCount += delta;
    SetHeader(&s->data, h, false);
}

/* OpenFile creates a missing file, so 'N' and 'O' are enforced here */
static int openAs(TFile *f, const char *path, char mode)
{
    if (mode == 'N') {
        if (remove(path) != 0 && errno != ENOENT) return -1;   /* never reuse a stale file */
    } else {
        FILE *probe = fopen(path, "rb");
        if (!probe) return -1;
        fclose(probe);
    }
    return OpenFile(f, path) ? 0 : -1;
}

/* ---------- open / close ---------- */
static void fileName(char *out, size_t n, const char *base, const char *ext)
{
    snprintf(out, n, "%s%s", base, ext);
}

int Sub_Open(TSubscriberFile *s, const char *base, char mode)
{
    char p[128];
    if (s == NULL || base == NULL || base[0] == '\0') return -1;
    memset(s, 0, sizeof *s);
    if ((mode != 'N' && mode != 'O') || strlen(base) >= sizeof s->base) return -1;
    snprintf(s->base, sizeof s->base, "%s", base);
    fileName(p, sizeof p, base, ".dat");
    if (openAs(&s->data, p, mode)) return -1;
    fileName(p, sizeof p, base, ".nam");
    if (openAs(&s->names, p, mode)) {
        CloseFile(&s->data);
        if (mode == 'N') { fileName(p, sizeof p, base, ".dat"); remove(p); }
        return -1;
    }

    fileName(p, sizeof p, base, ".num");
    if (mode == 'O') {
        FILE *f = fopen(p, "rb");
        int n = 0;
        if (f && fread(&n, sizeof n, 1, f) == 1) {
            TNumEntry e;
            while (s->nbIdx < n && fread(&e, sizeof e, 1, f) == 1) {
                idxInsert(s, s->nbIdx);
                s->idx[s->nbIdx - 1] = e;
            }
        }
        if (f) fclose(f);
        if (!f || s->nbIdx != GetHeader(&s->data).activeBlocks) { s->nbIdx = 0; idxRebuild(s); }
    }
    remove(p);   /* no backup while open, so a stale one is never loaded */
    return 0;
}

void Sub_Close(TSubscriberFile *s)
{
    if (s == NULL || s->data.stream == NULL) return; /* never opened / already closed:
        nothing to flush, and s->base may be empty -- don't create a stray .num file */
    char p[128];
    fileName(p, sizeof p, s->base, ".num");
    FILE *f = fopen(p, "wb");
    if (f) {
        fwrite(&s->nbIdx, sizeof s->nbIdx, 1, f);
        if (s->nbIdx > 0)                  /* idx is NULL on an empty file */
            fwrite(s->idx, sizeof *s->idx, s->nbIdx, f);
        fclose(f);
    }
    CloseFile(&s->data);
    CloseFile(&s->names);
    free(s->idx);
    s->idx = NULL;
    s->nbIdx = s->capIdx = 0;
}

/* ---------- LOVnS primitives (they do not touch Idx1_name) ---------- */
static int putRecord(TSubscriberFile *s, const TSubscriber *r)
{
    unsigned char rec[REC_MAX], tmp[CAP + REC_MAX];
    int len = encode(r, rec), found;
    TBlockSub b;

    if (s->nbIdx == 0) {
        memset(&b, 0, sizeof b);
        b.nextBlock = NULL_BLOCK;
        b.usedBytes = len;
        memcpy(b.data, rec, len);
        int first = mustAlloc(&s->data);
        flushHeader(s);
        mustWrite(&s->data, first, &b);
        setFirst(s, first);
        idxInsert(s, 0);
        idxSet(s, 0, first, b.data, len);
        return SUB_OK;
    }

    int i = idxSearch(s, r->phone);
    if (i == s->nbIdx) i--;                      /* larger than everything: last block */
    int blk = s->idx[i].addr.blockNum;
    mustRead(&s->data, blk, &b);
    int off = locate(b.data, b.usedBytes, r->phone, &found);
    if (found) return SUB_DUPLICATE;

    int total = b.usedBytes + len;
    memcpy(tmp, b.data, off);
    memcpy(tmp + off, rec, len);
    memcpy(tmp + off + len, b.data + off, b.usedBytes - off);

    if (total <= CAP) {
        memcpy(b.data, tmp, total);
        b.usedBytes = total;
        mustWrite(&s->data, blk, &b);
        idxSet(s, i, blk, b.data, total);
        return SUB_OK;
    }

    /* split: cut on the record boundary nearest the middle */
    int cut = 0;
    while (cut + recLen(tmp + cut) <= total / 2) cut += recLen(tmp + cut);
    if (total - cut > CAP) cut += recLen(tmp + cut);
    assert(cut > 0 && cut <= CAP && total - cut <= CAP);

    TBlockSub right;
    memset(&right, 0, sizeof right);
    right.nextBlock = b.nextBlock;
    right.usedBytes = total - cut;
    memcpy(right.data, tmp + cut, right.usedBytes);
    int rblk = mustAlloc(&s->data);
    flushHeader(s);

    memset(b.data, 0, CAP);
    memcpy(b.data, tmp, cut);
    b.usedBytes = cut;
    b.nextBlock = rblk;
    mustWrite(&s->data, rblk, &right);
    mustWrite(&s->data, blk, &b);
    idxSet(s, i, blk, b.data, cut);
    idxInsert(s, i + 1);
    idxSet(s, i + 1, rblk, right.data, right.usedBytes);
    return SUB_OK;
}

/* physical deletion; *old receives the removed record */
static int dropRecord(TSubscriberFile *s, const char *phone, TSubscriber *old)
{
    TBlockSub b;
    int found, i = idxSearch(s, phone);
    if (i == s->nbIdx) return SUB_NOT_FOUND;
    int blk = s->idx[i].addr.blockNum;
    mustRead(&s->data, blk, &b);
    int off = locate(b.data, b.usedBytes, phone, &found);
    if (!found) return SUB_NOT_FOUND;

    decode(b.data + off, old);
    int len = recLen(b.data + off);
    memmove(b.data + off, b.data + off + len, b.usedBytes - off - len);
    b.usedBytes -= len;
    memset(b.data + b.usedBytes, 0, len);

    if (b.usedBytes > 0) {
        mustWrite(&s->data, blk, &b);
        idxSet(s, i, blk, b.data, b.usedBytes);
    } else {                                     /* unlink: idx[i-1] is the predecessor */
        if (i == 0) {
            setFirst(s, b.nextBlock);
            flushHeader(s);
        } else {
            TBlockSub prev;
            int pblk = s->idx[i - 1].addr.blockNum;
            mustRead(&s->data, pblk, &prev);
            prev.nextBlock = b.nextBlock;
            mustWrite(&s->data, pblk, &prev);
        }
        mustFree(&s->data, blk);
        idxRemove(s, i);
    }
    return SUB_OK;
}

/* same key in Idx1_name, which ignores case */
static int sameName(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

/* ---------- public operations ---------- */
static int valid(const TSubscriber *r)
{
    size_t n = strnlen(r->name, sizeof r->name), a = strnlen(r->address, sizeof r->address);
    for (int i = 0; i < PHONE_LEN; i++)
        if (r->phone[i] < '0' || r->phone[i] > '9') return 0;
    return n >= 1 && n <= NAME_MAX_LEN && a <= ADDR_MAX_LEN;
}

int Sub_Insert(TSubscriberFile *s, const TSubscriber *r)
{
    if (s == NULL || r == NULL || !valid(r)) return SUB_INVALID;
    int rc = putRecord(s, r);
    if (rc != SUB_OK) return rc;
    addCount(s, 1);
    NameIdx_Insert(&s->names, r->name, r->phone);
    return SUB_OK;
}

/* ---------- bulk load ---------- */
static int phoneCmp(const void *a, const void *b)
{
    const TSubscriber *x = *(const TSubscriber *const *)a;
    const TSubscriber *y = *(const TSubscriber *const *)b;
    return memcmp(x->phone, y->phone, PHONE_LEN);
}

static void *mustMalloc(size_t n)
{
    void *p = malloc(n);
    if (!p) { fprintf(stderr, "out of memory\n"); exit(EXIT_FAILURE); }
    return p;
}

/* writes the finished block and records it in Idx1_num */
static void flushBlock(TSubscriberFile *s, int blk, const TBlockSub *b)
{
    mustWrite(&s->data, blk, b);
    idxInsert(s, s->nbIdx);
    idxSet(s, s->nbIdx - 1, blk, b->data, b->usedBytes);
}

/* packs records, already sorted by phone, into a new chain of blocks */
static void loadBlocks(TSubscriberFile *s, const TSubscriber **order, int count, int target)
{
    FileHeader h = GetHeader(&s->data);
    if (h.activeBlocks == 0 && h.lastBlockNum > 0) { /* drop the free list:
            AllocBlock would read it. On disk too, as its blocks get overwritten. */
        h.freeListHead = NULL_BLOCK;
        h.lastBlockNum = 0;
        SetHeader(&s->data, h, true);
    }

    TBlockSub b;
    unsigned char rec[REC_MAX];
    memset(&b, 0, sizeof b);
    int first = mustAlloc(&s->data), blk = first;
    for (int i = 0; i < count; i++) {
        int len = encode(order[i], rec);
        if (b.usedBytes > 0 && b.usedBytes + len > target) {
            int next = mustAlloc(&s->data);
            b.nextBlock = next;
            flushBlock(s, blk, &b);
            memset(&b, 0, sizeof b);
            blk = next;
        }
        memcpy(b.data + b.usedBytes, rec, len);
        b.usedBytes += len;
    }
    b.nextBlock = NULL_BLOCK;
    flushBlock(s, blk, &b);
    setFirst(s, first);                 /* re-reads the live header */
    addCount(s, count);
}

int Sub_BulkLoad(TSubscriberFile *s, const TSubscriber *recs, int count, double loadFactor)
{
    if (s == NULL || s->data.stream == NULL || s->names.stream == NULL ||
        s->data.damaged || s->names.damaged || count < 0 || (count > 0 && recs == NULL) ||
        !(loadFactor > 0.0 && loadFactor <= 1.0)) return SUB_INVALID;
    FileHeader h = GetHeader(&s->data);
    if (h.firstBlockNum != NULL_BLOCK || h.recordCount != 0 || s->nbIdx != 0 ||
        GetHeader(&s->names).rootBlockNum != NULL_BLOCK ||
        GetHeader(&s->names).recordCount != 0) return SUB_INVALID;
    for (int i = 0; i < count; i++)
        if (!valid(&recs[i])) return SUB_INVALID;
    if (count == 0) return SUB_OK;

    const TSubscriber **order = mustMalloc((size_t)count * sizeof *order);
    TNameKeyRef *keys = mustMalloc((size_t)count * sizeof *keys);
    for (int i = 0; i < count; i++) {
        order[i] = &recs[i];
        keys[i] = (TNameKeyRef){ recs[i].name, recs[i].phone };
    }
    qsort(order, (size_t)count, sizeof *order, phoneCmp);
    int rc = SUB_OK;
    for (int i = 1; i < count && rc == SUB_OK; i++)
        if (phoneCmp(&order[i - 1], &order[i]) == 0) rc = SUB_DUPLICATE;

    if (rc == SUB_OK) {
        int target = (int)(loadFactor * CAP);
        loadBlocks(s, order, count, target < 1 ? 1 : target);
        /* input is already validated: only lack of memory can fail here */
        if (NameIdx_BulkLoad(&s->names, keys, count, loadFactor) != 0) {
            fprintf(stderr, "name index bulk load failed\n");
            exit(EXIT_FAILURE);
        }
    }
    free(keys);
    free(order);
    return rc;
}

int Sub_Delete(TSubscriberFile *s, const char *phone)
{
    if (s == NULL || phone == NULL) return SUB_NOT_FOUND;
    TSubscriber old;
    int rc = dropRecord(s, phone, &old);
    if (rc != SUB_OK) return rc;
    addCount(s, -1);
    int removed = NameIdx_Delete(&s->names, old.name, old.phone);
    assert(removed);
    (void)removed;
    return SUB_OK;
}

int Sub_Update(TSubscriberFile *s, const TSubscriber *r)
{
    TBlockSub b;
    TSubscriber old;
    unsigned char rec[REC_MAX];
    int found, i;
    if (s == NULL || r == NULL || !valid(r)) return SUB_INVALID;
    i = idxSearch(s, r->phone);
    if (i == s->nbIdx) return SUB_NOT_FOUND;
    int blk = s->idx[i].addr.blockNum;
    mustRead(&s->data, blk, &b);
    int off = locate(b.data, b.usedBytes, r->phone, &found);
    if (!found) return SUB_NOT_FOUND;
    decode(b.data + off, &old);

    int len = encode(r, rec);
    if (len == recLen(b.data + off)) {           /* same size: overwrite, 1 read + 1 write */
        memcpy(b.data + off, rec, len);
        mustWrite(&s->data, blk, &b);
    } else {                                     /* size changed: remove and reinsert */
        int rc = dropRecord(s, r->phone, &old);
        assert(rc == SUB_OK);
        rc = putRecord(s, r);
        assert(rc == SUB_OK);
        (void)rc;
    }
    if (!sameName(old.name, r->name)) {
        NameIdx_Delete(&s->names, old.name, old.phone);
        NameIdx_Insert(&s->names, r->name, r->phone);
    }
    return SUB_OK;
}

int Sub_Find(TSubscriberFile *s, const char *phone, TSubscriber *out)
{
    if (s == NULL || phone == NULL || out == NULL) return SUB_NOT_FOUND;
    TBlockSub b;
    int found, i = idxSearch(s, phone);
    if (i == s->nbIdx) return SUB_NOT_FOUND;
    mustRead(&s->data, s->idx[i].addr.blockNum, &b);
    int off = locate(b.data, b.usedBytes, phone, &found);
    if (!found) return SUB_NOT_FOUND;
    decode(b.data + off, out);
    return SUB_OK;
}

void Sub_ForEach(TSubscriberFile *s,
                 void (*visit)(const TSubscriber *r, void *ctx), void *ctx)
{
    TBlockSub b;
    TSubscriber r;
    for (int blk = GetHeader(&s->data).firstBlockNum; blk != NULL_BLOCK; blk = b.nextBlock) {
        mustRead(&s->data, blk, &b);
        for (int off = 0; off < b.usedBytes; off += recLen(b.data + off)) {
            decode(b.data + off, &r);
            visit(&r, ctx);
        }
    }
}

typedef struct { char name[NAME_MAX_LEN + 1]; char phone[PHONE_LEN]; } TPair;
typedef struct { TPair *p; int n, cap; } TPairs;

static void collectPair(const TSubscriber *r, void *ctx)
{
    TPairs *v = ctx;
    if (v->n == v->cap) {
        v->cap = v->cap ? 2 * v->cap : 64;
        v->p = realloc(v->p, (size_t)v->cap * sizeof *v->p);
        if (!v->p) { fprintf(stderr, "out of memory\n"); exit(EXIT_FAILURE); }
    }
    memcpy(v->p[v->n].name, r->name, sizeof r->name);
    memcpy(v->p[v->n].phone, r->phone, PHONE_LEN);
    v->n++;
}

int Sub_RebuildNames(TSubscriberFile *s, double loadFactor)
{
    if (s == NULL || s->data.stream == NULL || s->names.stream == NULL ||
        s->data.damaged || s->names.damaged ||
        GetHeader(&s->names).rootBlockNum != NULL_BLOCK) return SUB_INVALID;
    TPairs v = {0};
    Sub_ForEach(s, collectPair, &v);
    TNameKeyRef *keys = mustMalloc((size_t)v.n * sizeof *keys + 1);
    for (int i = 0; i < v.n; i++) keys[i] = (TNameKeyRef){ v.p[i].name, v.p[i].phone };
    int rc = NameIdx_BulkLoad(&s->names, keys, v.n, loadFactor) ? SUB_INVALID : SUB_OK;
    if (rc == SUB_OK) {
        FileHeader h = GetHeader(&s->data);
        h.recordCount = v.n;          /* the saved counts may be stale */
        h.activeBlocks = s->nbIdx;    /* blocks actually on the chain */
        SetHeader(&s->data, h, false);
    }
    free(keys);
    free(v.p);
    return rc;
}

int Sub_Check(TSubscriberFile *s)
{
    TBlockSub b;
    char prev[PHONE_LEN] = {0};
    int count = 0, i = 0;
    FileHeader h = GetHeader(&s->data);
    for (int blk = h.firstBlockNum; blk != NULL_BLOCK; blk = b.nextBlock, i++) {
        mustRead(&s->data, blk, &b);
        assert(i < s->nbIdx && s->idx[i].addr.blockNum == blk);
        assert(b.usedBytes > 0 && b.usedBytes <= CAP);
        int off = 0, last = 0;
        for (; off < b.usedBytes; off += recLen(b.data + off), count++) {
            assert(memcmp(prev, b.data + off + OFF_PHONE, PHONE_LEN) < 0);
            memcpy(prev, b.data + off + OFF_PHONE, PHONE_LEN);
            last = off;
        }
        assert(off == b.usedBytes && s->idx[i].addr.offset == last);
        assert(memcmp(prev, s->idx[i].key, PHONE_LEN) == 0);
    }
    assert(i == s->nbIdx && i == h.activeBlocks);
    assert(count == h.recordCount);
    return count;
}
