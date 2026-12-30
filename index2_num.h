/* Idx2_num: non-clustering B-tree. Keys live in all nodes.
 * Node: isLeaf(1) pad(1) nKeys(2) pad(4) child[BT_ORDER](4 each) keys(16 each) */
#ifndef BTREE_H
#define BTREE_H
#include <string.h>
#ifndef IDX_COMMON
#define IDX_COMMON
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#ifndef BLOCK_SIZE
#define BLOCK_SIZE 1024
#endif
#define PHONE_LEN 10
#define NAME_MAX_LEN 50
enum { MS_OK = 0, MS_IO = -1, MS_INVAL = -2, MS_FORMAT = -3,
       MS_NOTFOUND = -4, MS_DUP = -5, MS_NOMEM = -6, MS_CORRUPT = -7 };
enum { FT_IDXNUM = 1, FT_IDXNAME, FT_IDXCOM, FT_IDXCON };
/* header fields */
enum { H_NBLOCKS, H_FREE, H_NRECORDS, H_TYPE, H_SPEC0, H_SPEC1, H_SPEC2, H_SPEC3, H_NFIELDS };
typedef enum { AM_CREATE, AM_OPEN } AMMode;

typedef struct { uint32_t block; uint16_t slot; } RID;    /* TnOF address */

typedef struct {
    FILE    *fp;
    int      wasClean, damaged;     /* damaged or killed: rebuild the index */
    long     reads, writes;         /* block I/O counters */
    uint32_t h[H_NFIELDS];
} IdxFile;
#endif

/* Composite key of both phone indexes: phone(10) block(4) slot(2), big-endian,
 * so memcmp orders by phone then record address and every key is unique. */
#define KEY_LEN 16
typedef struct { uint8_t b[KEY_LEN]; } Key;
typedef void (*RidVisit)(RID rid, void *ctx);

static inline Key key_make(const char *phone, RID r)
{
    Key k;
    memcpy(k.b, phone, PHONE_LEN);
    for (int i = 0; i < 4; i++) k.b[10 + i] = (uint8_t)(r.block >> (8 * (3 - i)));
    k.b[14] = (uint8_t)(r.slot >> 8);
    k.b[15] = (uint8_t)r.slot;
    return k;
}

static inline RID key_rid(const Key *k)
{
    RID r = { 0, 0 };
    for (int i = 0; i < 4; i++) r.block = (r.block << 8) | k->b[10 + i];
    r.slot = (uint16_t)((k->b[14] << 8) | k->b[15]);
    return r;
}

static inline int key_cmp(const Key *a, const Key *b) { return memcmp(a->b, b->b, KEY_LEN); }

#ifndef BT_ORDER
#define BT_ORDER 51                      /* maximum number of children */
#endif
#define BT_MAXK (BT_ORDER - 1)
#define BT_MINK ((BT_ORDER + 1) / 2 - 1) /* non-root nodes */
_Static_assert(BT_ORDER >= 4 && 8 + 4 * BT_ORDER + KEY_LEN * BT_MAXK <= BLOCK_SIZE,
               "bad BT_ORDER");

typedef struct {
    int      leaf, n;
    Key      k[BT_MAXK + 1];             /* one spare slot for overflow */
    uint32_t child[BT_ORDER + 1];
} BTNode;

typedef struct { IdxFile *f; } BTree;

int bt_open(BTree *t, const char *path, AMMode mode);
int bt_close(BTree *t);
int bt_insert(BTree *t, const char *phone, RID rid);
int bt_delete(BTree *t, const char *phone, RID rid);
int bt_contains(BTree *t, const char *phone, RID rid);      /* MS_OK / MS_NOTFOUND */
int bt_search(BTree *t, const char *phone, RidVisit cb, void *ctx);  /* count */
int bt_check(BTree *t);                                     /* MS_OK / error */
#endif
