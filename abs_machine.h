#ifndef ABSMACHINE_H
#define ABSMACHINE_H

#include "file_types.h"

/* ====================================================================
 * AbsMachine: the Abstract Machine layer.
 *
 * Role: this is the ONLY code in the whole project allowed to call
 * fopen/fread/fwrite/fseek directly. Every file module above it
 * (Subscribers, Communications, Stations, Connexions, and the three
 * tree indexes) talks exclusively through these eight functions and
 * never touches the disk itself. respecting the TP's request for that.
 *
 * ==================================================================== */

/* ---- Lifecycle -------------------------------------------------- */

bool OpenFile(TFile *f, const char *filename);
void CloseFile(TFile *f);
FileHeader GetHeader(TFile *f);
bool SetHeader(TFile *f, FileHeader newHeader, bool forceFlush);

/* ---- Block I/O -----------------------------------------------------
 * blockNum is 1-based logical block number (block 0 is the header,
 * never pass 0 here). buffer must be exactly BLOCK_SIZE bytes.
 *
 * Every call that reaches the disk increments a private read/write counter
 * (see IOSnapshotStart/IOSnapshotDelta) --
 * this is the single point all I/O cost measurement relies on. */
bool ReadBlock(TFile *f, int blockNum, void *buffer);
bool WriteBlock(TFile *f, int blockNum, const void *buffer);

/* ---- Space management ----------------------------------------------
 * AllocBlock: returns a free block number to use, either recycled from
 * the free list or newly extended past lastBlockNum. The caller is
 * responsible for writing real content into it right after.
 *
 * FreeBlock: returns a block to the free list for later reuse. Stores
 * the current freeListHead into the first 4 bytes of the (zeroed)
 * block being freed, writes it, then updates freeListHead to point
 * at it. Used by: Idx1_name/Idx2_num/Idx4_num node merges, and
 * Subscribers' LOVnS physical deletion when a block empties out. */
int AllocBlock(TFile *f); // returns NULL_BLOCK on failure 
bool FreeBlock(TFile *f, int blockNum); // false means NOT freed, caller must not treat it as free 

#endif 
