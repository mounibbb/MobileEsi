#ifndef TYPES_AND_ABSMACHINE_H
#define TYPES_AND_ABSMACHINE_H

#include <stdio.h>
#include <stdbool.h>

/* ------------------------------------------------------------------
 * Global constants
 * ------------------------------------------------------------------ */

#define BLOCK_SIZE 4096   
#define NULL_BLOCK (-1)   

// Block numbering is 1-based

/* ------------------------------------------------------------------
 * TAddress: a pointer to a record anywhere in any file.
 * For Idx1_num specifically, offset is the exact byte offset of the
 * referenced block's LAST record within that block's data area (see idxSet in
 * subscribers.c).
 * ------------------------------------------------------------------ */
typedef struct {
    int blockNum;
    int offset;
} TAddress; // 8 bytes 

/* ------------------------------------------------------------------
 * FileHeader: lives in block 0 of every file on disk.
 * Every file module (Subscribers, Communications, Stations, Connexions,
 * and the disk-resident Idx1_name / Idx2_num / Idx4_num trees) keeps one
 * of these as the first thing in its block 0.
 * ------------------------------------------------------------------ */
typedef struct {
    int lastBlockNum;   /* high-water mark: highest block number ever allocated */
    int freeListHead;   /* head of the free-block list, -1 if empty */
    int activeBlocks;   /* number of blocks currently in use (not on free list) */
    int rootBlockNum;   /* root node, used ONLY by tree-structured files
                           (Idx1_name, Idx2_num, Idx4_num); set to -1 and
                           ignored by every other file */
    int firstBlockNum;  /* head of the block chain, used ONLY by Subscribers
                           (LOVnS is a linked list, not an array -- its head
                           can move after deletions/compaction, so it must
                           live in the header); set to -1 and ignored
                           everywhere else */
    int recordCount;    /* logical record count, for reporting / "list contents" */
    int treeHeight;     /* B+ tree files (Idx1_name, Idx4_num) only: 0 = the root
                           is a leaf. Increment on every root split, decrement on
                           every root shrink. Idx1_name also keeps isLeaf in each
                           node. 0 elsewhere, including Idx2_num, which detects a
                           leaf by children[0] == NULL_BLOCK. */
    int deletedCount;   /* count of LOGICALLY deleted (tombstoned) records,
                           universal across any file that uses logical
                           deletion (Communications, Connexions, Stations).
                           Mirrors the course's `nDel` in `t_header`. Stays
                           0 and unused for files with PHYSICAL deletion
                           (Subscribers' LOVnS has no tombstones to count).
                           Primary consumer: Stations' TOF reorg-warning
                           threshold (deletedCount / (lastBlockNum*194) >
                           0.30, per the design doc; check lastBlockNum > 0
                           and cast to double) -- but every logical-
                           delete code path project-wide should increment
                           this, not just Stations, so "list contents /
                           display characteristics" can report a live vs.
                           tombstoned breakdown for any file on request. */
    int clean;          /* data files only: 1 = closed cleanly by the Database
                           facade; 0 = its indexes are rebuilt on next open */
    int lastID;         /* Communications: highest comID ever given, kept apart
                           from recordCount so compaction cannot reuse one */
} FileHeader; /* 40 bytes, fits comfortably in block 0 */


/* ------------------------------------------------------------------
 * TFile: one open file handle, used for ANY of the data/index files.
 * Every AbsMachine call takes one of these. Keeping the FILE* and the
 * header resident together means we never re-read block 0 just to get
 * lastBlockNum or freeListHead.
 * ------------------------------------------------------------------ */
typedef struct {
    FILE *stream;          /* underlying C file handle */
    FileHeader header;     /* header kept resident in memory the whole session */
    bool headerDirty;      /* true if header changed since last flush to disk */
    char filename[128];    /* for diagnostics / re-opening */
    bool damaged;          /* sticky: a physical read/write/flush failed */
} TFile;

/* ------------------------------------------------------------------
 * I/O counters are incremented INSIDE ReadBlock/WriteBlock only, and
 * kept `static` inside AbsMachine.c -- NOT exposed here. Application
 * code must go through IOSnapshotStart()/IOSnapshotDelta() below; this
 * keeps the Abstract Machine encapsulated
 * instead of letting callers peek at or mutate raw globals.
 *
 * Usage: call IOSnapshotStart() before an operation, then
 * IOSnapshotDelta(start, &reads, &writes) after it to report "this
 * operation cost N reads / M writes" on screen
 * ------------------------------------------------------------------ */
typedef struct {
    long reads;
    long writes;
} TIOSnapshot;

TIOSnapshot IOSnapshotStart(void);
void IOSnapshotDelta(TIOSnapshot start, long *outReads, long *outWrites);

#endif 
