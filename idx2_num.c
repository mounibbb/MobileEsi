#include <string.h>
#include <stdlib.h>
#include "idx2_num.h"

/* --------------------------------------------------------------------
 * Small helpers
 * -------------------------------------------------------------------- */

int Idx2CompareKeys(TComKey a, TComKey b) {
    int cmp = memcmp(a.phoneNum, b.phoneNum, 10);
    if (cmp != 0) return cmp;
    return (a.comID > b.comID) - (a.comID < b.comID); /* no overflow */
}

static bool ReadNode(TFile *idx, int blockNum, TNodeIdx2 *node) {
    return ReadBlock(idx, blockNum, node);
}

static bool WriteNode(TFile *idx, int blockNum, TNodeIdx2 *node) {
    return WriteBlock(idx, blockNum, node);
}

static bool IsLeaf(const TNodeIdx2 *node) {
    return node->children[0] == NULL_BLOCK;
}

static void InitEmptyNode(TNodeIdx2 *node) {
    memset(node, 0, sizeof(*node));
    node->nb = 0;
    for (int i = 0; i < IDX2_MAX_CHILDREN; i++) node->children[i] = NULL_BLOCK;
}

/* Position of the first entry >= key (standard lower-bound). */
static int FindKeyIndex(const TNodeIdx2 *node, TComKey key) {
    int i = 0;
    while (i < node->nb && Idx2CompareKeys(node->entries[i].key, key) < 0) i++;
    return i;
}

/* --------------------------------------------------------------------
 * Insert: classic top-down B-tree insertion with preemptive splitting
 * (a full node is split BEFORE we descend into it, so a single
 * top-down pass suffices -- no need to propagate splits back up).
 * -------------------------------------------------------------------- */

/* Splits the full node *child (parent->children[idx_], already in memory)
 * in two. Writes both halves and updates *parent and *child in memory; the
 * new right half is returned in *sibling. The CALLER writes the parent. */
static bool SplitChild(TFile *idx, TNodeIdx2 *parent, int idx_, int childBlockNum,
                       TNodeIdx2 *child, TNodeIdx2 *sibling) {
    int mid = IDX2_MAX_KEYS / 2; /* 73: left keeps entries[0..72] (73 keys) */
    int rightCount = child->nb - mid - 1; /* entries[mid+1..nb-1] move right */

    int siblingBlockNum = AllocBlock(idx);
    if (siblingBlockNum == NULL_BLOCK) return false;
    InitEmptyNode(sibling);
    sibling->nb = rightCount;
    for (int i = 0; i < rightCount; i++) sibling->entries[i] = child->entries[mid + 1 + i];

    bool childIsLeaf = IsLeaf(child);
    if (!childIsLeaf) {
        for (int i = 0; i <= rightCount; i++) sibling->children[i] = child->children[mid + 1 + i];
    }

    TComEntry promoted = child->entries[mid];
    child->nb = mid;

    if (!WriteNode(idx, siblingBlockNum, sibling) ||
        !WriteNode(idx, childBlockNum, child)) return false;

    /* Make room in the parent at idx_ and insert the promoted key plus
     * the new sibling pointer right after the original child-> */
    for (int i = parent->nb; i > idx_; i--) parent->entries[i] = parent->entries[i - 1];
    for (int i = parent->nb + 1; i > idx_ + 1; i--) parent->children[i] = parent->children[i - 1];
    parent->entries[idx_] = promoted;
    parent->children[idx_ + 1] = siblingBlockNum;
    parent->nb++;
    return true;
}

/* *node is the content of nodeBlockNum, already read and not full. */
static bool InsertNonFull(TFile *idx, int nodeBlockNum, TNodeIdx2 *node,
                          TComKey key, TAddress addr) {
    if (IsLeaf(node)) {
        int i = node->nb - 1;
        while (i >= 0 && Idx2CompareKeys(node->entries[i].key, key) > 0) {
            node->entries[i + 1] = node->entries[i];
            i--;
        }
        node->entries[i + 1].key = key;
        node->entries[i + 1].addr = addr;
        node->nb++;
        return WriteNode(idx, nodeBlockNum, node);
    }

    int i = FindKeyIndex(node, key); /* child index to descend into */
    int childBlockNum = node->children[i];
    TNodeIdx2 child, sibling;
    TNodeIdx2 *next = &child;
    if (!ReadNode(idx, childBlockNum, &child)) return false;

    if (child.nb == IDX2_MAX_KEYS) {
        if (!SplitChild(idx, node, i, childBlockNum, &child, &sibling)) return false;
        if (!WriteNode(idx, nodeBlockNum, node)) return false; /* parent */
        if (Idx2CompareKeys(key, node->entries[i].key) > 0) {
            childBlockNum = node->children[i + 1];
            next = &sibling;
        }
    }
    return InsertNonFull(idx, childBlockNum, next, key, addr);
}

/* recordCount = number of keys in the index. Always re-reads the header:
 * AllocBlock/FreeBlock may have changed it in the meantime. */
static void AddRecordCount(TFile *idx, int delta) {
    FileHeader h = GetHeader(idx);
    h.recordCount += delta;
    SetHeader(idx, h, false);
}

bool Idx2Insert(TFile *idx, TComKey key, TAddress addr) {
    if (idx == NULL || idx->stream == NULL || idx->damaged) return false;
    FileHeader h = GetHeader(idx);

    if (h.rootBlockNum == NULL_BLOCK) {
        int rootBlk = AllocBlock(idx); /* mutates idx's header internally (lastBlockNum, activeBlocks) */
        if (rootBlk == NULL_BLOCK) return false;
        TNodeIdx2 root;
        InitEmptyNode(&root);
        root.nb = 1;
        root.entries[0].key = key;
        root.entries[0].addr = addr;
        if (!WriteNode(idx, rootBlk, &root)) return false;

        /* Re-fetch: AllocBlock above already changed the live header
         * (lastBlockNum, activeBlocks). Reusing the earlier 'h' copy
         * here would silently stomp that change -- always get the
         * current header right before the final SetHeader. */
        FileHeader fresh = GetHeader(idx);
        fresh.rootBlockNum = rootBlk;
        SetHeader(idx, fresh, false);
        AddRecordCount(idx, 1);
        return !idx->damaged;
    }

    TNodeIdx2 root;
    if (!ReadNode(idx, h.rootBlockNum, &root)) return false;

    if (root.nb == IDX2_MAX_KEYS) {
        int oldRootBlockNum = h.rootBlockNum; /* save before any further AllocBlock calls */
        int newRootBlk = AllocBlock(idx);
        if (newRootBlk == NULL_BLOCK) return false;
        TNodeIdx2 newRoot, sibling;
        InitEmptyNode(&newRoot);
        newRoot.children[0] = oldRootBlockNum;
        if (!SplitChild(idx, &newRoot, 0, oldRootBlockNum, &root, &sibling)) /* allocates again */
            return false;
        if (!WriteNode(idx, newRootBlk, &newRoot)) return false;

        /* Same re-fetch rule: two AllocBlock calls happened above. */
        FileHeader fresh = GetHeader(idx);
        fresh.rootBlockNum = newRootBlk;
        SetHeader(idx, fresh, false);
        if (!InsertNonFull(idx, newRootBlk, &newRoot, key, addr)) return false;
    } else if (!InsertNonFull(idx, h.rootBlockNum, &root, key, addr)) {
        return false;
    }
    AddRecordCount(idx, 1);
    return !idx->damaged; /* a split may have ignored a failed write */
}

/* --------------------------------------------------------------------
 * Search
 * -------------------------------------------------------------------- */

bool Idx2SearchExact(TFile *idx, TComKey key, TAddress *outAddr) {
    if (idx == NULL || idx->stream == NULL || idx->damaged || outAddr == NULL) return false;
    FileHeader h = GetHeader(idx);
    int blk = h.rootBlockNum;

    while (blk != NULL_BLOCK) {
        TNodeIdx2 node;
        if (!ReadNode(idx, blk, &node)) return false;
        int i = FindKeyIndex(&node, key);
        if (i < node.nb && Idx2CompareKeys(node.entries[i].key, key) == 0) {
            *outAddr = node.entries[i].addr;
            return true;
        }
        if (IsLeaf(&node)) return false;
        blk = node.children[i];
    }
    return false;
}

/* In-order walk limited to the entries of one phoneNum. Keys are sorted by
 * phoneNum first, so all matches are contiguous: skip everything smaller,
 * then stop at the first larger one. Only the subtrees that can hold a match
 * are read. */
static bool CollectPhone(TFile *idx, int blockNum, const char phoneNum[10],
                         TAddress **arr, int *count, int *capacity) {
    if (blockNum == NULL_BLOCK) return true;

    TNodeIdx2 node;
    if (!ReadNode(idx, blockNum, &node)) return false;

    int i = 0;
    while (i < node.nb && memcmp(node.entries[i].key.phoneNum, phoneNum, 10) < 0) i++;

    if (!CollectPhone(idx, node.children[i], phoneNum, arr, count, capacity)) return false;
    while (i < node.nb && memcmp(node.entries[i].key.phoneNum, phoneNum, 10) == 0) {
        if (*count == *capacity) {
            int newCapacity = (*capacity == 0) ? 8 : (*capacity * 2);
            TAddress *tmp = realloc(*arr, (size_t)newCapacity * sizeof(TAddress));
            if (tmp == NULL) return false; /* *arr is still valid: caller frees it */
            *arr = tmp;
            *capacity = newCapacity;
        }
        (*arr)[(*count)++] = node.entries[i].addr;
        i++;
        if (!CollectPhone(idx, node.children[i], phoneNum, arr, count, capacity)) return false;
    }
    return true;
}

bool Idx2SearchAllByPhone(TFile *idx, const char phoneNum[10], TAddress **outAddrs, int *outCount) {
    if (outAddrs == NULL || outCount == NULL) return false;
    *outAddrs = NULL;
    *outCount = -1;
    if (idx == NULL || idx->stream == NULL || idx->damaged || phoneNum == NULL) return false;
    FileHeader h = GetHeader(idx);
    int count = 0, capacity = 0;
    if (!CollectPhone(idx, h.rootBlockNum, phoneNum, outAddrs, &count, &capacity)) {
        free(*outAddrs); /* never hand back a partial result */
        *outAddrs = NULL;
        return false;              /* *outCount stays -1 */
    }
    *outCount = count;
    return count > 0;
}

/* --------------------------------------------------------------------
 * Delete: classic B-tree deletion with borrow-from-
 * sibling and merge. MergeChildren always merges INTO the lower-
 * indexed block (children[i]) and frees the higher-indexed one
 * (children[i+1]) -- every caller below relies on that convention to
 * know where the merged content ended up.
 * -------------------------------------------------------------------- */

static bool MergeChildren(TFile *idx, TNodeIdx2 *node, int nodeBlockNum, int i) {
    int leftBlockNum = node->children[i];
    int rightBlockNum = node->children[i + 1];
    TNodeIdx2 left, right;
    if (!ReadNode(idx, leftBlockNum, &left) ||
        !ReadNode(idx, rightBlockNum, &right)) return false; /* nothing changed yet */

    left.entries[left.nb] = node->entries[i];
    for (int k = 0; k < right.nb; k++) left.entries[left.nb + 1 + k] = right.entries[k];
    if (!IsLeaf(&left)) {
        for (int k = 0; k <= right.nb; k++) left.children[left.nb + 1 + k] = right.children[k];
    }
    left.nb = left.nb + 1 + right.nb;

    for (int k = i; k < node->nb - 1; k++) node->entries[k] = node->entries[k + 1];
    for (int k = i + 1; k < node->nb; k++) node->children[k] = node->children[k + 1];
    node->nb--;

    if (!WriteNode(idx, leftBlockNum, &left) ||
        !WriteNode(idx, nodeBlockNum, node)) return false; /* keep the right block */
    FreeBlock(idx, rightBlockNum);
    return true;
}

/* Action codes so DeleteFromNode knows how the target child index may
 * have shifted after FillChild ran. */
typedef enum { FILL_OK, FILL_BORROWED, FILL_MERGED_LEFT, FILL_MERGED_RIGHT, FILL_ERROR } TFillAction;

/* Ensures node->children[childIdx] has more than IDX2_MIN_KEYS entries
 * before the caller descends into it, borrowing from a sibling or
 * merging as needed. Mutates *node (and writes affected blocks) in
 * place -- callers never need to re-read node after this. */
static TFillAction FillChild(TFile *idx, TNodeIdx2 *node, int nodeBlockNum, int childIdx) {
    TNodeIdx2 child;
    if (!ReadNode(idx, node->children[childIdx], &child)) return FILL_ERROR;
    if (child.nb > IDX2_MIN_KEYS) return FILL_OK;

    bool leftExists = childIdx > 0;
    bool rightExists = childIdx < node->nb;

    if (leftExists) {
        TNodeIdx2 left;
        if (!ReadNode(idx, node->children[childIdx - 1], &left)) return FILL_ERROR;
        if (left.nb > IDX2_MIN_KEYS) {
            /* Borrow the rightmost entry of the left sibling, rotating
             * through the parent's separator key. */
            for (int i = child.nb; i > 0; i--) child.entries[i] = child.entries[i - 1];
            if (!IsLeaf(&child)) {
                for (int i = child.nb + 1; i > 0; i--) child.children[i] = child.children[i - 1];
                child.children[0] = left.children[left.nb];
            }
            child.entries[0] = node->entries[childIdx - 1];
            node->entries[childIdx - 1] = left.entries[left.nb - 1];
            child.nb++;
            left.nb--;

            WriteNode(idx, node->children[childIdx - 1], &left);
            WriteNode(idx, node->children[childIdx], &child);
            WriteNode(idx, nodeBlockNum, node);
            return FILL_BORROWED;
        }
    }

    if (rightExists) {
        TNodeIdx2 right;
        if (!ReadNode(idx, node->children[childIdx + 1], &right)) return FILL_ERROR;
        if (right.nb > IDX2_MIN_KEYS) {
            child.entries[child.nb] = node->entries[childIdx];
            if (!IsLeaf(&child)) child.children[child.nb + 1] = right.children[0];
            node->entries[childIdx] = right.entries[0];

            for (int i = 0; i < right.nb - 1; i++) right.entries[i] = right.entries[i + 1];
            if (!IsLeaf(&right)) {
                for (int i = 0; i < right.nb; i++) right.children[i] = right.children[i + 1];
            }
            child.nb++;
            right.nb--;

            WriteNode(idx, node->children[childIdx + 1], &right);
            WriteNode(idx, node->children[childIdx], &child);
            WriteNode(idx, nodeBlockNum, node);
            return FILL_BORROWED;
        }
    }

    /* Neither sibling has slack: merge. Prefer merging with the left
     * sibling (result lands at childIdx-1); otherwise merge with the
     * right one (result stays at childIdx). */
    if (leftExists) {
        if (!MergeChildren(idx, node, nodeBlockNum, childIdx - 1)) return FILL_ERROR;
        return FILL_MERGED_LEFT;
    } else {
        if (!MergeChildren(idx, node, nodeBlockNum, childIdx)) return FILL_ERROR;
        return FILL_MERGED_RIGHT;
    }
}

static bool GetPredecessor(TFile *idx, int childBlockNum, TComEntry *out) {
    TNodeIdx2 n;
    if (!ReadNode(idx, childBlockNum, &n)) return false;
    while (!IsLeaf(&n)) {
        if (!ReadNode(idx, n.children[n.nb], &n)) return false;
    }
    *out = n.entries[n.nb - 1];
    return true;
}

static bool GetSuccessor(TFile *idx, int childBlockNum, TComEntry *out) {
    TNodeIdx2 n;
    if (!ReadNode(idx, childBlockNum, &n)) return false;
    while (!IsLeaf(&n)) {
        if (!ReadNode(idx, n.children[0], &n)) return false;
    }
    *out = n.entries[0];
    return true;
}

static bool DeleteFromNode(TFile *idx, int blockNum, TComKey key) {
    TNodeIdx2 node;
    if (!ReadNode(idx, blockNum, &node)) return false;
    int i = FindKeyIndex(&node, key);

    if (i < node.nb && Idx2CompareKeys(node.entries[i].key, key) == 0) {
        /* Key is right here. */
        if (IsLeaf(&node)) {
            for (int j = i; j < node.nb - 1; j++) node.entries[j] = node.entries[j + 1];
            node.nb--;
            WriteNode(idx, blockNum, &node);
            return true;
        }

        TNodeIdx2 leftChild, rightChild;
        if (!ReadNode(idx, node.children[i], &leftChild) ||
            !ReadNode(idx, node.children[i + 1], &rightChild)) return false;

        if (leftChild.nb > IDX2_MIN_KEYS) {
            TComEntry pred;
            if (!GetPredecessor(idx, node.children[i], &pred)) return false;
            node.entries[i] = pred;
            WriteNode(idx, blockNum, &node);
            return DeleteFromNode(idx, node.children[i], pred.key);
        } else if (rightChild.nb > IDX2_MIN_KEYS) {
            TComEntry succ;
            if (!GetSuccessor(idx, node.children[i + 1], &succ)) return false;
            node.entries[i] = succ;
            WriteNode(idx, blockNum, &node);
            return DeleteFromNode(idx, node.children[i + 1], succ.key);
        } else {
            /* Both children are at the minimum: merge them around the
             * key we're deleting, then recurse into the merged node. */
            if (!MergeChildren(idx, &node, blockNum, i)) return false;
            return DeleteFromNode(idx, node.children[i], key);
        }
    }

    /* Key isn't here: descend, making sure the child we land in can
     * afford to lose a key first. */
    if (IsLeaf(&node)) return false;

    int childIdx = i;
    TFillAction action = FillChild(idx, &node, blockNum, childIdx);
    if (action == FILL_ERROR) return false;
    if (action == FILL_MERGED_LEFT) childIdx--; /* merged content now at childIdx-1 */
    /* FILL_OK, FILL_BORROWED, FILL_MERGED_RIGHT all leave the target
     * content at the same childIdx. */

    return DeleteFromNode(idx, node.children[childIdx], key);
}

bool Idx2Delete(TFile *idx, TComKey key) {
    if (idx == NULL || idx->stream == NULL || idx->damaged) return false;
    FileHeader h = GetHeader(idx);
    if (h.rootBlockNum == NULL_BLOCK) return false;

    /* Even a failed search can merge the root's two children on the way
     * down, so the root-shrink check below must run either way. */
    bool found = DeleteFromNode(idx, h.rootBlockNum, key);
    if (idx->damaged) return false;   /* leave a damaged tree alone: it is rebuilt */

    /* Re-fetch: DeleteFromNode above may have called FreeBlock (via
     * node merges), which mutates the live header (freeListHead,
     * activeBlocks). The 'h' captured before DeleteFromNode ran is
     * stale by now -- never reuse it for a header write after this
     * point. */
    FileHeader fresh = GetHeader(idx);

    TNodeIdx2 root;
    if (!ReadNode(idx, fresh.rootBlockNum, &root)) {
        /* The root cannot be read back, even if ReadBlock only rejected its
         * number: the index is no longer trustworthy. */
        idx->damaged = true;
        return false;
    }
    if (root.nb == 0 && !IsLeaf(&root)) {
        /* Root became a single-child -> shrink the tree by one
         * level. (If root.nb==0 AND it's a leaf, the whole tree is now
         * empty -- leave rootBlockNum pointing at that empty leaf
         * rather than special-casing an empty-tree state; the next
         * insert will just reuse it.) */
        int oldRoot = fresh.rootBlockNum;
        fresh.rootBlockNum = root.children[0];
        SetHeader(idx, fresh, false);
        FreeBlock(idx, oldRoot);
    }
    if (found) AddRecordCount(idx, -1);
    return found && !idx->damaged; /* borrow/merge ignore write results */
}

/* --------------------------------------------------------------------
 * Bulk load, bottom-up, one level at a time
 * -------------------------------------------------------------------- */

static int entryCmp(const void *a, const void *b) {
    return Idx2CompareKeys(((const TComEntry *)a)->key, ((const TComEntry *)b)->key);
}

/* Allocates and writes one node of k keys (children == NULL: a leaf). */
static int EmitNode(TFile *idx, const TComEntry *e, int k, const int *children) {
    TNodeIdx2 node;
    InitEmptyNode(&node);
    node.nb = k;
    memcpy(node.entries, e, (size_t)k * sizeof *e);
    if (children != NULL) memcpy(node.children, children, (size_t)(k + 1) * sizeof *children);
    int blk = AllocBlock(idx);
    if (blk == NULL_BLOCK || !WriteNode(idx, blk, &node)) {
        idx->damaged = true;
        return NULL_BLOCK;
    }
    return blk;
}

/* One level of K entries (and K+1 child blocks if internal). e[] and child[]
 * are reused for the level above: its separators and block numbers overwrite the
 * front, always behind what is still to be read. */
typedef struct {
    TFile *idx;
    TComEntry *e;
    int *child;
    bool internal;
    int out;        /* nodes written so far at this level */
    int used;       /* child pointers consumed */
} TLevel;

static bool EmitAt(TLevel *l, int start, int k) {
    int blk = EmitNode(l->idx, l->e + start, k, l->internal ? l->child + l->used : NULL);
    if (blk == NULL_BLOCK) return false;
    l->used += k + 1;
    l->child[l->out++] = blk;
    return true;
}

/* Writes a level too big for one node; returns the number of nodes, or 0. */
static int LoadLevel(TLevel *l, int K, int target) {
    int i = 0, pending = -1, nsep = 0;   /* pending: full node not yet written */
    l->out = l->used = 0;
    while (K - i > target) {
        if (pending >= 0) {
            if (!EmitAt(l, pending, target)) return 0;
            l->e[nsep++] = l->e[pending + target];
        }
        pending = i;
        i += target + 1;
    }
    int leftover = K - i;
    if (leftover >= IDX2_MIN_KEYS) {
        if (!EmitAt(l, pending, target)) return 0;
        l->e[nsep++] = l->e[pending + target];
        if (!EmitAt(l, i, leftover)) return 0;
    } else {                              /* tail too small: merge with pending */
        int T = target + 1 + leftover;
        if (T <= IDX2_MAX_KEYS) {
            if (!EmitAt(l, pending, T)) return 0;
        } else {
            int mid = (T - 1) / 2;
            if (!EmitAt(l, pending, mid)) return 0;
            l->e[nsep++] = l->e[pending + mid];
            if (!EmitAt(l, pending + mid + 1, T - 1 - mid)) return 0;
        }
    }
    return l->out;
}

bool Idx2BulkLoad(TFile *idx, const TComEntry *entries, int count, double loadFactor) {
    if (idx == NULL || idx->stream == NULL || idx->damaged || count < 0 ||
        (count > 0 && entries == NULL) || !(loadFactor > 0.0 && loadFactor <= 1.0))
        return false;
    FileHeader h = GetHeader(idx);
    if (h.rootBlockNum != NULL_BLOCK || h.recordCount != 0) return false;
    if (count == 0) return true;

    /* every allocation happens before the first block is touched */
    TComEntry *e = malloc((size_t)count * sizeof *e);
    int *child = malloc(((size_t)count + 1) * sizeof *child);
    bool ok = false;
    if (e == NULL || child == NULL) goto done;
    memcpy(e, entries, (size_t)count * sizeof *e);
    qsort(e, (size_t)count, sizeof *e, entryCmp);
    for (int i = 1; i < count; i++)
        if (entryCmp(&e[i - 1], &e[i]) == 0) goto done;

    if (h.activeBlocks == 0) {          /* drop the free list: AllocBlock would read it */
        h.freeListHead = NULL_BLOCK;
        h.lastBlockNum = 0;
        SetHeader(idx, h, false);
    }

    int target = (int)(loadFactor * IDX2_MAX_KEYS);
    if (target < IDX2_MIN_KEYS) target = IDX2_MIN_KEYS;

    TLevel level = { idx, e, child, false, 0, 0 };
    int K = count;
    while (K > IDX2_MAX_KEYS) {
        int nodes = LoadLevel(&level, K, target);
        if (nodes == 0) goto done;
        K = nodes - 1;                  /* one separator between two nodes */
        level.internal = true;
    }
    int root = EmitNode(idx, e, K, level.internal ? child : NULL);
    if (root == NULL_BLOCK) goto done;

    h = GetHeader(idx);                 /* AllocBlock changed it */
    h.rootBlockNum = root;
    h.recordCount = count;
    if (!SetHeader(idx, h, false)) idx->damaged = true;
    ok = !idx->damaged;
done:
    free(child);
    free(e);
    return ok;
}
