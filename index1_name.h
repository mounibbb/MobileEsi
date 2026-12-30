/* Idx1_name: simple prefix B+ tree.
 * Full key (leaves): lowercased name, 0x00, phone. Unique even for homonyms.
 * Internal nodes keep only the SHORTEST separator s with left < s <= right.
 * Node: isLeaf(1) pad nKeys(2) usedBytes(2) pad(2) link(4)
 *       link = next leaf, or leftmost child
 * Leaf entry: len(1) key.  Internal entry: len(1) separator child(4). */
#ifndef PREFIX_BTREE_H
#define PREFIX_BTREE_H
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

#ifndef PB_CAP
#define PB_CAP BLOCK_SIZE               /* usable bytes; lower it to test splits */
#endif
#define PB_HDR 12
#define PB_KEY_MAX (NAME_MAX_LEN + 1 + PHONE_LEN)
#define PB_MAXN (PB_CAP / 6 + 4)
_Static_assert(PB_CAP >= 384 && PB_CAP <= BLOCK_SIZE, "bad PB_CAP");

typedef struct {
    uint8_t  len;
    uint8_t  key[PB_KEY_MAX];
    uint32_t child;                     /* internal: subtree with keys >= key */
} PBItem;

typedef struct {
    int      leaf, n;
    uint32_t link;
    PBItem   it[PB_MAXN];
} PBNode;

typedef struct { IdxFile *f; } PBTree;
typedef void (*PhoneVisit)(const char *phone, void *ctx);

int pb_open(PBTree *t, const char *path, AMMode mode);
int pb_close(PBTree *t);
int pb_insert(PBTree *t, const char *name, const char *phone);
int pb_delete(PBTree *t, const char *name, const char *phone);
int pb_contains(PBTree *t, const char *name, const char *phone);
/* exact = 1: that name; exact = 0: all names starting with it. Returns count. */
int pb_search(PBTree *t, const char *name, int exact, PhoneVisit cb, void *ctx);
int pb_check(PBTree *t);
/* Length of the shortest prefix of b that is greater than a (requires a < b) */
int pb_separator_len(const uint8_t *a, int alen, const uint8_t *b, int blen);
#endif
