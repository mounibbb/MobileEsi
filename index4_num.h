/* Idx4_num: non-clustering B+ tree. All entries are in linked leaves.
 * Internal: isLeaf(1) pad nKeys(2) pad(4) child[BP_ORDER] keys
 * Leaf:     isLeaf(1) pad nKeys(2) nextLeaf(4) pad(4) keys */
#ifndef BPLUS_TREE_H
#define BPLUS_TREE_H
#include "index2_num.h"

#ifndef BP_ORDER
#define BP_ORDER 51                               /* children of an internal node */
#endif
#ifndef BP_LEAF_CAP
#define BP_LEAF_CAP ((BLOCK_SIZE - 12) / KEY_LEN) /* keys in a leaf */
#endif
#define BP_MINK ((BP_ORDER + 1) / 2 - 1)
#define BP_LEAF_MIN ((BP_LEAF_CAP + 1) / 2)
#define BP_ARR (BP_ORDER > BP_LEAF_CAP + 1 ? BP_ORDER : BP_LEAF_CAP + 1)
_Static_assert(BP_ORDER >= 4 && 8 + 4 * BP_ORDER + KEY_LEN * (BP_ORDER - 1) <= BLOCK_SIZE,
               "bad BP_ORDER");
_Static_assert(BP_LEAF_CAP >= 3 && 12 + KEY_LEN * BP_LEAF_CAP <= BLOCK_SIZE, "bad BP_LEAF_CAP");

typedef struct {
    int      leaf, n;
    uint32_t next;                  /* leaves only */
    Key      k[BP_ARR];
    uint32_t child[BP_ORDER + 1];   /* internal only */
} BPNode;

typedef struct { IdxFile *f; } BPTree;

int bp_open(BPTree *t, const char *path, AMMode mode);
int bp_close(BPTree *t);
int bp_insert(BPTree *t, const char *phone, RID rid);
int bp_delete(BPTree *t, const char *phone, RID rid);
int bp_contains(BPTree *t, const char *phone, RID rid);
int bp_search(BPTree *t, const char *phone, RidVisit cb, void *ctx);  /* count */
int bp_check(BPTree *t);
#endif
