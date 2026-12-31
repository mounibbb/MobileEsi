#ifndef IDX2_NUM_H
#define IDX2_NUM_H

#include "file_types.h"
#include "abs_machine"

/* ====================================================================
 * Idx2_num: non-clustering B-tree index on Communications, composite
 * key (phoneNum, comID). The STRUCT field order below is (comID,
 * phoneNum) purely for byte-layout reasons (avoids mid-struct padding
 * -- see design doc's Final Revision). The LOGICAL comparison order
 * used everywhere in idx2_num.c is phoneNum first, comID second --
 * the struct layout and the sort order are deliberately different
 * things. Never compare two TComKey values field-by-field yourself;
 * always go through Idx2CompareKeys.
 * ==================================================================== */

#define IDX2_MAX_KEYS     146  /* N-1, per locked capacity table (N=147) */
#define IDX2_MAX_CHILDREN 147  /* N */
#define IDX2_MIN_KEYS      72  /* underflow threshold used by delete's
                                  borrow/merge logic (a touch below the
                                  73/72 split halves, so both halves of
                                  any split already satisfy it) */

typedef struct {
    int  comID;
    char phoneNum[10];
} TComKey; /* 16B: 14 raw + 2 trailing pad */

typedef struct {
    TComKey  key;
    TAddress addr; /* where the real Communications record lives */
} TComEntry; /* 24B */

/* One physical node = one block, for BOTH internal nodes and leaves.
 * This is a classic (non-B+) B-tree: a node is a LEAF iff its first
 * child slot is NULL_BLOCK (by construction every child slot of a leaf
 * is NULL_BLOCK) -- no separate isLeaf flag needed, unlike the B+
 * trees elsewhere in this project (see design doc). nb = number of
 * keys currently stored, 0..IDX2_MAX_KEYS. */
typedef struct {
    int nb;
    int children[IDX2_MAX_CHILDREN];
    TComEntry entries[IDX2_MAX_KEYS];
} TNodeIdx2;
_Static_assert(sizeof(TNodeIdx2) == BLOCK_SIZE,
               "TNodeIdx2 must be exactly one block");

/* phoneNum compared as 10 raw bytes (memcmp, NOT strcmp -- it's a
 * fixed-width field, not a C-string), comID as tiebreaker. Returns
 * <0, 0, >0 like memcmp/strcmp. */
int Idx2CompareKeys(TComKey a, TComKey b);

bool Idx2Insert(TFile *idx, TComKey key, TAddress addr);
bool Idx2Delete(TFile *idx, TComKey key);
bool Idx2SearchExact(TFile *idx, TComKey key, TAddress *outAddr);

/* Idx2Insert does not look for duplicates: the caller passes each key once
 * (comID is never reused).
 * Idx2SearchAllByPhone sets *outCount to 0 when there is no match and to -1 on
 * a read or memory failure; it returns false in both cases.
 *
 * Range search: reads only the nodes that can hold this phoneNum (roughly
 * the tree height plus the nodes containing matches). Returns false if there
 * are none (or on a read/memory failure). Caller owns *outAddrs (free() it) when this returns true. */
bool Idx2SearchAllByPhone(TFile *idx, const char phoneNum[10],
                          TAddress **outAddrs, int *outCount);

/* Bottom-up load of an EMPTY index. entries may be unsorted and are not
 * modified. 0 block reads, exactly one write per node.
 * Nodes hold (int)(loadFactor * IDX2_MAX_KEYS) keys, clamped to at least
 * IDX2_MIN_KEYS so every non-root node is valid (loadFactor below about 0.5
 * therefore behaves like 0.5); the last one or two nodes of a level may differ.
 * "Empty" means rootBlockNum == NULL_BLOCK: an index drained by Idx2Delete still
 * has an empty root leaf and is refused. Pass a fresh index file.
 * Returns false with nothing written on bad arguments, a duplicate key, a
 * non-empty index or lack of memory. A block or header failure returns false
 * and leaves idx->damaged set. */
bool Idx2BulkLoad(TFile *idx, const TComEntry *entries, int count, double loadFactor);

#endif 
