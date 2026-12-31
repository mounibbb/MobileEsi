#define _POSIX_C_SOURCE 200809L   /* strnlen */
#include "idx1_name.h"
#include "sub_io.h"
#include <assert.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define DATA_SIZE (BLOCK_SIZE - 4 * (int)sizeof(int))   /* 4080 */
/* usable bytes per node; tests lower it to force rare tree shapes */
#ifndef NODE_CAP
#define NODE_CAP DATA_SIZE
#endif

/* ---------- on-disk slotted page ---------- */
typedef struct {
    int isLeaf, nb;
    int aux;          /* internal: first child; leaf: next leaf */
    int dataStart;    /* lowest byte used by the string area */
    unsigned char data[DATA_SIZE];   /* slots grow forward, strings backward */
} TPage;

typedef struct { char phone[PHONE_LEN]; unsigned short strOff, strLen; } TLeafSlot;        /* 14B */
typedef struct { char sepPhone[PHONE_LEN]; unsigned short strOff, strLen; int child; } TIntSlot; /* 20B */

_Static_assert(sizeof(TPage) == BLOCK_SIZE, "page size");

/* ---------- decoded form used in memory ---------- */
typedef struct {
    char name[NAME_MAX_LEN + 1];
    char phone[PHONE_LEN];   /* all zero = "no phone", sorts before every real one */
    int child;               /* internal only: subtree with keys >= this one */
} TEntry;

/* splits and bulk load need room for three maximum-size internal entries */
_Static_assert(NODE_CAP >= 3 * (int)(sizeof(TIntSlot) + NAME_MAX_LEN + 1), "NODE_CAP too small");

#define MAX_ENT 300          /* a page holds at most 4080/16 leaf entries, plus spill */

typedef struct {
    int isLeaf, nb, aux;
    TEntry e[MAX_ENT];
} TNode;

static int keyCmp(const char *n1, const char *p1, const char *n2, const char *p2)
{
    int c = strcmp(n1, n2);
    return c ? c : memcmp(p1, p2, PHONE_LEN);
}

static int entSize(const TNode *n, const TEntry *e)
{
    return (int)((n->isLeaf ? sizeof(TLeafSlot) : sizeof(TIntSlot)) + strlen(e->name) + 1);
}

static int nodeSize(const TNode *n)
{
    int s = 0;
    for (int i = 0; i < n->nb; i++) s += entSize(n, &n->e[i]);
    return s;
}

static TNode *newNode(int isLeaf)
{
    TNode *n = calloc(1, sizeof *n);
    if (!n) { fprintf(stderr, "out of memory\n"); exit(EXIT_FAILURE); }
    n->isLeaf = isLeaf;
    n->aux = NULL_BLOCK;
    return n;
}

static void load(TFile *f, int blk, TNode *n)
{
    TPage p;
    mustRead(f, blk, &p);
    n->isLeaf = p.isLeaf; n->nb = p.nb; n->aux = p.aux;
    for (int i = 0; i < p.nb; i++) {
        TEntry *e = &n->e[i];
        int off, len;
        if (p.isLeaf) {
            TLeafSlot s;
            memcpy(&s, p.data + i * sizeof s, sizeof s);
            memcpy(e->phone, s.phone, PHONE_LEN);
            off = s.strOff; len = s.strLen; e->child = NULL_BLOCK;
        } else {
            TIntSlot s;
            memcpy(&s, p.data + i * sizeof s, sizeof s);
            memcpy(e->phone, s.sepPhone, PHONE_LEN);
            off = s.strOff; len = s.strLen; e->child = s.child;
        }
        memcpy(e->name, p.data + off, len + 1);
    }
}

/* Rewriting the whole page from the decoded node keeps it compact at all times. */
static void store(TFile *f, int blk, const TNode *n)
{
    TPage p;
    memset(&p, 0, sizeof p);
    p.isLeaf = n->isLeaf; p.nb = n->nb; p.aux = n->aux;
    int top = DATA_SIZE;
    assert(nodeSize(n) <= NODE_CAP);
    for (int i = 0; i < n->nb; i++) {
        const TEntry *e = &n->e[i];
        unsigned short len = (unsigned short)strlen(e->name);
        top -= len + 1;
        memcpy(p.data + top, e->name, len + 1);
        if (n->isLeaf) {
            TLeafSlot s;
            memcpy(s.phone, e->phone, PHONE_LEN);
            s.strOff = (unsigned short)top; s.strLen = len;
            memcpy(p.data + i * sizeof s, &s, sizeof s);
        } else {
            TIntSlot s;
            memset(&s, 0, sizeof s);
            memcpy(s.sepPhone, e->phone, PHONE_LEN);
            s.strOff = (unsigned short)top; s.strLen = len; s.child = e->child;
            memcpy(p.data + i * sizeof s, &s, sizeof s);
        }
    }
    p.dataStart = top;
    mustWrite(f, blk, &p);
}

static void makeKey(TEntry *k, const char *name, const char *phone)
{
    memset(k, 0, sizeof *k);
    for (int i = 0; i < NAME_MAX_LEN && name[i]; i++)
        k->name[i] = (char)tolower((unsigned char)name[i]);
    if (phone) memcpy(k->phone, phone, PHONE_LEN);
    k->child = NULL_BLOCK;
}

/* number of entries <= key; also the child index to follow (0 = aux) */
static int upperBound(const TNode *n, const TEntry *k)
{
    int lo = 0, hi = n->nb;
    while (lo < hi) {
        int m = (lo + hi) / 2;
        if (keyCmp(n->e[m].name, n->e[m].phone, k->name, k->phone) <= 0) lo = m + 1;
        else hi = m;
    }
    return lo;
}

static int childAt(const TNode *n, int i) { return i == 0 ? n->aux : n->e[i - 1].child; }

static void insertAt(TNode *n, int i, const TEntry *e)
{
    assert(n->nb < MAX_ENT);
    memmove(&n->e[i + 1], &n->e[i], (n->nb - i) * sizeof *e);
    n->e[i] = *e;
    n->nb++;
}

static void removeAt(TNode *n, int i)
{
    memmove(&n->e[i], &n->e[i + 1], (n->nb - i - 1) * sizeof n->e[0]);
    n->nb--;
}

/* split rule: shortest prefix of R.name that is > L.name, else full name + phone */
static void separator(const TEntry *L, const TEntry *R, TEntry *sep)
{
    memset(sep, 0, sizeof *sep);
    if (strcmp(L->name, R->name) != 0) {
        int k = 0;
        while (L->name[k] == R->name[k]) k++;
        memcpy(sep->name, R->name, k + 1);
    } else {
        strcpy(sep->name, R->name);
        memcpy(sep->phone, R->phone, PHONE_LEN);
    }
}

/* first index of the right half, balancing bytes rather than entry count */
static int splitPoint(const TNode *n)
{
    int total = nodeSize(n), acc = 0, i = 0;
    while (i < n->nb - 1 && acc + entSize(n, &n->e[i]) <= total / 2)
        acc += entSize(n, &n->e[i++]);
    return i ? i : 1;
}

/* n no longer fits in blk: move its right half to a new block.
 * *up receives the separator and the new block, for the parent. */
static void splitNode(TFile *f, int blk, TNode *n, TEntry *up)
{
    int m = splitPoint(n), rblk = mustAlloc(f);
    TNode *r = newNode(n->isLeaf);
    if (n->isLeaf) {
        separator(&n->e[m - 1], &n->e[m], up);
        r->nb = n->nb - m;
        memcpy(r->e, &n->e[m], r->nb * sizeof r->e[0]);
        r->aux = n->aux;
        n->aux = rblk;
    } else {
        if (m > n->nb - 2) m = n->nb - 2;   /* keep a key on the right */
        *up = n->e[m];                       /* middle separator moves up unchanged */
        r->aux = n->e[m].child;
        r->nb = n->nb - m - 1;
        memcpy(r->e, &n->e[m + 1], r->nb * sizeof r->e[0]);
    }
    up->child = rblk;
    n->nb = m;
    store(f, rblk, r);
    store(f, blk, n);
    free(r);
}

/* returns 1 if blk split; *up then holds the separator and the new right block */
static int insertRec(TFile *f, int blk, const TEntry *k, TEntry *up)
{
    TNode *n = newNode(1);
    load(f, blk, n);
    int i = upperBound(n, k), split = 0;

    if (n->isLeaf) {
        insertAt(n, i, k);
    } else {
        TEntry child;
        if (!insertRec(f, childAt(n, i), k, &child)) { free(n); return 0; }
        insertAt(n, i, &child);
    }

    if (nodeSize(n) <= NODE_CAP) {
        store(f, blk, n);
    } else {
        splitNode(f, blk, n, up);
        split = 1;
    }
    free(n);
    return split;
}

/* the tree gains a level above oldRoot; returns the new root block */
static int growRoot(TFile *f, int oldRoot, const TEntry *up)
{
    TNode *root = newNode(0);
    root->aux = oldRoot;
    insertAt(root, 0, up);
    int blk = mustAlloc(f);
    store(f, blk, root);
    free(root);
    return blk;
}

/* re-reads the live header: AllocBlock/FreeBlock change it too */
static void setRoot(TFile *f, int root, int heightDelta, int countDelta)
{
    FileHeader h = GetHeader(f);
    h.rootBlockNum = root;
    h.treeHeight += heightDelta;
    h.recordCount += countDelta;
    SetHeader(f, h, false);
}

void NameIdx_Insert(TFile *f, const char *name, const char *phone)
{
    TEntry k, up;
    makeKey(&k, name, phone);
    int root0 = GetHeader(f).rootBlockNum, grew = 0;
    if (root0 == NULL_BLOCK) {
        TNode *n = newNode(1);
        insertAt(n, 0, &k);
        root0 = mustAlloc(f);
        store(f, root0, n);
        free(n);
    } else if (insertRec(f, root0, &k, &up)) {
        root0 = growRoot(f, root0, &up);
        grew = 1;
    }
    setRoot(f, root0, grew, 1);
}

/* Child i of parent is underfull. Merge it with a neighbour if both fit in one
 * page. Otherwise, if one of two internal nodes has no key left, share the
 * entries between them. Returns 1 if parent changed. */
static int fixChild(TFile *f, TNode *parent, int i)
{
    if (parent->nb == 0) return 0;
    int s = (i < parent->nb) ? i : i - 1;          /* separator between the two */
    int lblk = childAt(parent, s), rblk = childAt(parent, s + 1);
    TNode *l = newNode(1), *r = newNode(1);
    load(f, lblk, l);
    load(f, rblk, r);

    TEntry down = parent->e[s];
    down.child = r->aux;
    int need = nodeSize(l) + nodeSize(r) + (l->isLeaf ? 0 : entSize(l, &down));
    int merged = need <= NODE_CAP;
    int share = !merged && !l->isLeaf && (l->nb == 0 || r->nb == 0);
    if (merged || share) {
        if (l->isLeaf) l->aux = r->aux;            /* unlink r from the leaf chain */
        else insertAt(l, l->nb, &down);
        assert(l->nb + r->nb <= MAX_ENT);
        memcpy(&l->e[l->nb], r->e, r->nb * sizeof r->e[0]);
        l->nb += r->nb;
    }
    if (merged) {
        store(f, lblk, l);
        mustFree(f, rblk);
        removeAt(parent, s);
    } else if (share) {                            /* split again, into the same blocks */
        int m = splitPoint(l);
        if (m > l->nb - 2) m = l->nb - 2;
        parent->e[s] = l->e[m];
        parent->e[s].child = rblk;
        r->aux = l->e[m].child;
        r->nb = l->nb - m - 1;
        memcpy(r->e, &l->e[m + 1], r->nb * sizeof r->e[0]);
        l->nb = m;
        store(f, lblk, l);
        store(f, rblk, r);
    }
    free(l);
    free(r);
    return merged || share;
}

enum { DEL_NOT_FOUND, DEL_OK, DEL_UNDERFULL, DEL_SPLIT };

/* Stores a node changed by a deletion. A new separator can be longer than the
 * one it replaces, so the node may have to split (*up is then filled). */
static int settle(TFile *f, int blk, TNode *n, TEntry *up)
{
    if (nodeSize(n) > NODE_CAP) { splitNode(f, blk, n, up); return DEL_SPLIT; }
    store(f, blk, n);
    return nodeSize(n) < NODE_CAP / 4 ? DEL_UNDERFULL : DEL_OK;
}

static int deleteRec(TFile *f, int blk, const TEntry *k, int isRoot, TEntry *up)
{
    TNode *n = newNode(1);
    load(f, blk, n);
    int i = upperBound(n, k), res = DEL_OK, changed = 0;

    if (n->isLeaf) {
        if (i == 0 || keyCmp(n->e[i - 1].name, n->e[i - 1].phone, k->name, k->phone) != 0) {
            res = DEL_NOT_FOUND;
        } else {
            removeAt(n, i - 1);
            changed = 1;
        }
    } else {
        TEntry childUp;
        res = deleteRec(f, childAt(n, i), k, 0, &childUp);
        if (res == DEL_SPLIT) {
            insertAt(n, i, &childUp);
            changed = 1;
        } else if (res == DEL_UNDERFULL) {
            changed = fixChild(f, n, i);
            res = DEL_OK;
        }
    }

    if (changed) {
        if (isRoot && n->nb == 0) {                /* shrink the tree */
            mustFree(f, blk);
            setRoot(f, n->isLeaf ? NULL_BLOCK : n->aux, n->isLeaf ? 0 : -1, 0);
            res = DEL_OK;
        } else {
            res = settle(f, blk, n, up);
        }
    }
    free(n);
    return res;
}

int NameIdx_Delete(TFile *f, const char *name, const char *phone)
{
    TEntry k;
    int root = GetHeader(f).rootBlockNum;
    if (root == NULL_BLOCK) return 0;
    makeKey(&k, name, phone);
    TEntry up;
    int res = deleteRec(f, root, &k, 1, &up), grew = 0;
    if (res == DEL_NOT_FOUND) return 0;
    root = GetHeader(f).rootBlockNum;              /* the tree may have shrunk */
    if (res == DEL_SPLIT) { root = growRoot(f, root, &up); grew = 1; }
    setRoot(f, root, grew, -1);
    return 1;
}

static int scan(TFile *f, const char *name, int prefix,
                void (*visit)(const char *, void *), void *ctx)
{
    TEntry k;
    int found = 0, blk = GetHeader(f).rootBlockNum;
    if (blk == NULL_BLOCK) return 0;
    if (strnlen(name, NAME_MAX_LEN + 1) > NAME_MAX_LEN) return 0;  /* would be cut */
    makeKey(&k, name, NULL);                       /* (name, "") = before all phones */
    size_t len = strlen(k.name) + (prefix ? 0 : 1);  /* exact: compare the '\0' too */
    TNode *n = newNode(1);
    load(f, blk, n);
    while (!n->isLeaf) load(f, childAt(n, upperBound(n, &k)), n);

    int i = upperBound(n, &k);
    for (;;) {
        for (; i < n->nb; i++) {
            if (strncmp(n->e[i].name, k.name, len) != 0) goto done;
            visit(n->e[i].phone, ctx);
            found++;
        }
        if (n->aux == NULL_BLOCK) break;
        load(f, n->aux, n);
        i = 0;
    }
done:
    free(n);
    return found;
}

int NameIdx_Search(TFile *f, const char *name,
                   void (*visit)(const char *, void *), void *ctx)
{
    return scan(f, name, 0, visit, ctx);
}

int NameIdx_SearchPrefix(TFile *f, const char *prefix,
                         void (*visit)(const char *, void *), void *ctx)
{
    return scan(f, prefix, 1, visit, ctx);
}

/* ---------- bottom-up bulk load ---------- */
static int entryCmp(const void *a, const void *b)
{
    const TEntry *x = a, *y = b;
    return keyCmp(x->name, x->phone, y->name, y->phone);
}

/* Appends e to n if the node stays within cap; a first entry is always taken. */
static int fits(const TNode *n, int size, const TEntry *e, int cap)
{
    int s = size + entSize(n, e);
    return s <= NODE_CAP && (n->nb == 0 || s <= cap);
}

/* Writes the leaf level, chained left to right. sep[] receives one separator per
 * leaf after the first. Returns the number of separators. */
static int loadLeaves(TFile *f, const TEntry *keys, int count, int cap,
                      TNode *n, TEntry *sep, int *firstBlk)
{
    int nsep = 0, size = 0, blk = mustAlloc(f);
    *firstBlk = blk;
    n->isLeaf = 1;
    n->nb = 0;
    for (int i = 0; i < count; i++) {
        if (!fits(n, size, &keys[i], cap)) {
            int next = mustAlloc(f);
            n->aux = next;
            store(f, blk, n);
            separator(&keys[i - 1], &keys[i], &sep[nsep]);
            sep[nsep++].child = next;
            blk = next;
            n->nb = size = 0;
        }
        size += entSize(n, &keys[i]);
        n->e[n->nb++] = keys[i];
    }
    n->aux = NULL_BLOCK;
    store(f, blk, n);
    return nsep;
}

/* Builds one internal level over the children firstChild, sep[0].child, ...
 * The separators promoted to the next level overwrite the front of sep[] (always
 * behind the read position). Returns how many; *firstBlk is the leftmost node. */
static int loadLevel(TFile *f, TEntry *sep, int nsep, int firstChild, int cap,
                     TNode *n, int *firstBlk)
{
    int nup = 0, i = 0, aux = firstChild;
    n->isLeaf = 0;
    for (;;) {
        int end = i, size = 0;
        n->nb = 0;
        while (end < nsep && fits(n, size, &sep[end], cap)) {
            size += entSize(n, &sep[end]);
            n->e[n->nb++] = sep[end++];
        }
        if (end == nsep - 1) {          /* promoting it would leave no right node */
            if (n->nb >= 2) {           /* promote the previous one instead */
                n->nb--;
                end--;
            } else {                    /* tiny cap: keep it in this node */
                assert(size + entSize(n, &sep[end]) <= NODE_CAP);
                n->e[n->nb++] = sep[end++];
            }
        }
        assert(n->nb >= 1);
        n->aux = aux;
        int blk = mustAlloc(f);
        store(f, blk, n);
        if (nup == 0) *firstBlk = blk;
        else sep[nup - 1].child = blk;
        if (end == nsep) return nup;
        aux = sep[end].child;           /* read before the slot can be reused */
        sep[nup++] = sep[end];
        i = end + 1;
    }
}

int NameIdx_BulkLoad(TFile *f, const TNameKeyRef *keys, int count, double loadFactor)
{
    if (f == NULL || f->stream == NULL || f->damaged || count < 0 || (count > 0 && keys == NULL) ||
        !(loadFactor > 0.0 && loadFactor <= 1.0) ||
        GetHeader(f).rootBlockNum != NULL_BLOCK || GetHeader(f).recordCount != 0) return -1;
    if (count == 0) return 0;
    for (int i = 0; i < count; i++)
        if (keys[i].name == NULL || keys[i].phone == NULL || keys[i].name[0] == '\0' ||
            strnlen(keys[i].name, NAME_MAX_LEN + 1) > NAME_MAX_LEN) return -1;

    /* every allocation happens before the first block is touched */
    TEntry *ent = malloc((size_t)count * sizeof *ent);
    TEntry *sep = malloc((size_t)count * sizeof *sep);
    TNode *n = calloc(1, sizeof *n);    /* not newNode(): it exits on failure */
    int rc = -1;
    if (ent == NULL || sep == NULL || n == NULL) goto done;
    for (int i = 0; i < count; i++) makeKey(&ent[i], keys[i].name, keys[i].phone);
    qsort(ent, (size_t)count, sizeof *ent, entryCmp);
    for (int i = 1; i < count; i++)
        if (entryCmp(&ent[i - 1], &ent[i]) == 0) goto done;

    int cap = (int)(loadFactor * NODE_CAP);
    if (cap < 1) cap = 1;

    FileHeader h = GetHeader(f);
    if (h.activeBlocks == 0) {          /* drop the free list: AllocBlock would read it */
        h.freeListHead = NULL_BLOCK;
        h.lastBlockNum = 0;
        SetHeader(f, h, false);
    }

    int root, height = 0;
    int nsep = loadLeaves(f, ent, count, cap, n, sep, &root);
    for (; nsep > 0; height++)
        nsep = loadLevel(f, sep, nsep, root, cap, n, &root);

    h = GetHeader(f);                   /* AllocBlock changed it */
    h.rootBlockNum = root;
    h.treeHeight = height;
    h.recordCount = count;
    SetHeader(f, h, false);
    rc = 0;
done:
    free(n);
    free(sep);
    free(ent);
    return rc;
}

/* ---------- invariant checker ---------- */
typedef struct { int count, leafDepth, nextExpected; TEntry last; int hasLast; } TCheck;

static void checkRec(TFile *f, int blk, int depth,
                     const TEntry *lo, const TEntry *hi, TCheck *c)
{
    TNode *n = newNode(1);
    load(f, blk, n);
    for (int i = 0; i < n->nb; i++) {
        const TEntry *e = &n->e[i];
        if (lo) assert(keyCmp(e->name, e->phone, lo->name, lo->phone) >= 0);
        if (hi) assert(keyCmp(e->name, e->phone, hi->name, hi->phone) < 0);
        if (i) assert(keyCmp(n->e[i-1].name, n->e[i-1].phone, e->name, e->phone) < 0);
    }
    if (n->isLeaf) {
        if (c->leafDepth == 0) c->leafDepth = depth;
        assert(c->leafDepth == depth);
        if (c->hasLast) assert(c->nextExpected == blk);
        c->nextExpected = n->aux;
        c->hasLast = 1;
        c->count += n->nb;
    } else {
        assert(n->nb >= 1);
        for (int i = 0; i <= n->nb; i++)
            checkRec(f, childAt(n, i), depth + 1,
                     i == 0 ? lo : &n->e[i - 1], i == n->nb ? hi : &n->e[i], c);
    }
    free(n);
}

int NameIdx_Check(TFile *f, int *height)
{
    TCheck c;
    memset(&c, 0, sizeof c);
    FileHeader h = GetHeader(f);
    if (h.rootBlockNum != NULL_BLOCK) {
        checkRec(f, h.rootBlockNum, 1, NULL, NULL, &c);
        assert(c.nextExpected == NULL_BLOCK);
    }
    if (height) *height = c.leafDepth;
    assert(h.treeHeight == (c.leafDepth ? c.leafDepth - 1 : 0));
    assert(c.count == h.recordCount);
    return c.count;
}
