#include <errno.h>
#include <string.h>
#include "abs_machine.h"

/* Counters are static: fully private to the Abstract Machine. Callers
 * only see them through IOSnapshotStart()/IOSnapshotDelta(). */
static long g_read_count = 0;
static long g_write_count = 0;

/* --------------------------------------------------------------------
 * Internal helpers (static = private to this file, not exposed above)
 * -------------------------------------------------------------------- */

/* physical header I/O. Block 0 is always written as one FULL
 * BLOCK_SIZE block so every
 * file's size on disk is an exact multiple of BLOCK_SIZE from the
 * moment it's created, not just once block 1 happens to be written. */
static bool RawReadHeader(FILE *stream, FileHeader *out) {
    char block[BLOCK_SIZE];
    if (fseek(stream, 0, SEEK_SET) != 0) return false;
    size_t got = fread(block, 1, BLOCK_SIZE, stream);
    if (ferror(stream)) {
        clearerr(stream); // real read error, however many bytes arrived
        return false;
    }
    if (got < sizeof(FileHeader)) return false; // too short: not one of our files 
    memcpy(out, block, sizeof(FileHeader));
    return true;
}

static bool RawWriteHeader(FILE *stream, const FileHeader *in) {
    char block[BLOCK_SIZE];
    memset(block, 0, BLOCK_SIZE);
    memcpy(block, in, sizeof(FileHeader));
    if (fseek(stream, 0, SEEK_SET) != 0) return false;
    if (fwrite(block, 1, BLOCK_SIZE, stream) != BLOCK_SIZE) return false;
    return fflush(stream) == 0;
}

/* physical block I/O, addressed by logical block number.
 * Block 0 is reserved for the header, so logical block N lives at
 * physical byte offset N * BLOCK_SIZE. */
static bool RawReadBlock(FILE *stream, int blockNum, void *buffer) {
    long offset = (long)blockNum * BLOCK_SIZE;
    if (fseek(stream, offset, SEEK_SET) != 0) return false;
    size_t got = fread(buffer, 1, BLOCK_SIZE, stream);
    if (got < BLOCK_SIZE) {
        if (ferror(stream)) {
            /* A real I/O error, not just "block doesn't exist past EOF
             * yet" */
            clearerr(stream);
            return false;
        }
        /* Short read because the block is past current EOF (e.g. a
         * block number that was just bumped by AllocBlock but never
         * physically written) -- hand back a zeroed block. */
        memset((char *)buffer + got, 0, BLOCK_SIZE - got);
    }
    return true;
}

static bool RawWriteBlock(FILE *stream, int blockNum, const void *buffer) {
    long offset = (long)blockNum * BLOCK_SIZE;
    if (fseek(stream, offset, SEEK_SET) != 0) return false;
    if (fwrite(buffer, 1, BLOCK_SIZE, stream) != BLOCK_SIZE) return false;
    return fflush(stream) == 0;
}

/* --------------------------------------------------------------------
 * Lifecycle
 * -------------------------------------------------------------------- */

bool OpenFile(TFile *f, const char *filename) {
    if (f == NULL || filename == NULL) return false;
    if (strlen(filename) >= sizeof(f->filename)) return false; 

    memset(f, 0, sizeof(*f));
    strncpy(f->filename, filename, sizeof(f->filename) - 1);
    f->filename[sizeof(f->filename) - 1] = '\0'; // guarantee termination

    // Try to open an existing file first ("r+b": read/write, must exist).
    errno = 0; // so the ENOENT test below can't see a stale value
    f->stream = fopen(filename, "r+b");
    if (f->stream != NULL) {
        if (!RawReadHeader(f->stream, &f->header)) {
            fclose(f->stream);
            f->stream = NULL;
            return false;
        }
        f->headerDirty = false;
        return true;
    }

    if (errno != ENOENT) return false;

    // Doesn't exist yet: create it fresh ("w+b": create/truncate, read/write).
    f->stream = fopen(filename, "w+b");
    if (f->stream == NULL) return false;

    f->header.lastBlockNum = 0;   
    f->header.freeListHead = NULL_BLOCK;
    f->header.activeBlocks = 0;
    f->header.rootBlockNum = NULL_BLOCK;  // meaningless for non-tree files 
    f->header.firstBlockNum = NULL_BLOCK; // meaningless outside Subscribers 
    f->header.recordCount = 0;
    f->header.treeHeight = 0;   // meaningless outside Idx1_name/Idx4_num 
    f->header.deletedCount = 0;
    f->headerDirty = true;

    if (!RawWriteHeader(f->stream, &f->header)) {
        fclose(f->stream);
        f->stream = NULL;
        return false;
    }
    f->headerDirty = false;
    return true;
}

void CloseFile(TFile *f) {
    if (f == NULL || f->stream == NULL) return;
    if (f->damaged) {          // never leave a damaged file marked clean
        f->header.clean = 0;
        f->headerDirty = true;
    }
    if (f->headerDirty) {
        if (RawWriteHeader(f->stream, &f->header)) {
            f->headerDirty = false;
        } else {
            f->damaged = true;
        }
        // If the flush failed, headerDirty stays true !
    }
    fclose(f->stream);
    f->stream = NULL;
}

/* --------------------------------------------------------------------
 * Header access -- pure in-memory operations, no disk I/O, no counter
 * increments. The header only actually hits disk in CloseFile, or
 * immediately when forceFlush is requested here.
 * -------------------------------------------------------------------- */

FileHeader GetHeader(TFile *f) {
    if (f == NULL) { 
        FileHeader empty = {0};
        empty.freeListHead = empty.rootBlockNum = empty.firstBlockNum = NULL_BLOCK;
        return empty;
    }
    return f->header;
}

bool SetHeader(TFile *f, FileHeader newHeader, bool forceFlush) {
    if (f == NULL || f->stream == NULL) return false; 

    f->header = newHeader;
    f->headerDirty = true;
    if (forceFlush) {
        if (RawWriteHeader(f->stream, &f->header)) {
            f->headerDirty = false;
            return true;
        }
        f->damaged = true;
        return false; // flush failed: stays dirty, caller is told 
    }
    return true;
}

/* --------------------------------------------------------------------
 * Block I/O -- the single point for I/O cost measurement.
 * Both guard against bad block numbers before touching disk or the
 * counters: blockNum must be a real, previously-allocated block
 * (1 <= blockNum <= lastBlockNum). Note AllocBlock bumps lastBlockNum
 * BEFORE returning the new number, so a freshly allocated block always
 * passes this check even before its first WriteBlock.
 * -------------------------------------------------------------------- */

bool ReadBlock(TFile *f, int blockNum, void *buffer) {
    if (f == NULL || f->stream == NULL || buffer == NULL) return false;
    if (blockNum < 1 || blockNum > f->header.lastBlockNum) return false;

    bool ok = RawReadBlock(f->stream, blockNum, buffer);
    g_read_count++; // counted even on failure: bcz it was still a disk access attempt 
    if (!ok) f->damaged = true;
    return ok;
}

bool WriteBlock(TFile *f, int blockNum, const void *buffer) {
    if (f == NULL || f->stream == NULL || buffer == NULL) return false;
    if (blockNum < 1 || blockNum > f->header.lastBlockNum) return false;

    bool ok = RawWriteBlock(f->stream, blockNum, buffer);
    g_write_count++;
    if (!ok) f->damaged = true;
    return ok;
}

/* --------------------------------------------------------------------
 * Space management: free-list based allocator.
 * -------------------------------------------------------------------- */

int AllocBlock(TFile *f) {
    if (f == NULL || f->stream == NULL) return NULL_BLOCK;

    if (f->header.freeListHead != NULL_BLOCK) {
        /* Recycle a previously freed block. Its first 4 bytes hold the
         * next pointer in the free chain (written there by FreeBlock). */
        int reused = f->header.freeListHead;
        char buffer[BLOCK_SIZE];

        if (!ReadBlock(f, reused, buffer)) {
            /* Can't trust the free list anymore if we can't read its
             * head. fail loudly rather than corrupt freeListHead
             * with garbage. */
            return NULL_BLOCK;
        }

        int nextFree;
        memcpy(&nextFree, buffer, sizeof(int));
        if (nextFree < 1 || nextFree > f->header.lastBlockNum)
            nextFree = NULL_BLOCK;     // garbage: end the list, at worst leaking blocks 

        FileHeader h = f->header;
        h.freeListHead = nextFree;
        h.activeBlocks++;
        SetHeader(f, h, false);

        return reused;
    }

    // Nothing to recycle: extend the file by one block. 
    FileHeader h = f->header;
    h.lastBlockNum++;
    h.activeBlocks++;
    SetHeader(f, h, false);

    return h.lastBlockNum;
}

bool FreeBlock(TFile *f, int blockNum) {
    if (f == NULL || f->stream == NULL) return false;
    if (blockNum < 1 || blockNum > f->header.lastBlockNum) return false;

    /* Zero the block, stash the current free-list head as its "next"
     * pointer in the first 4 bytes, write it out, then make it the new
     * head. This threads all freed blocks into one singly-linked list
     * living inside the blocks themselves -- no extra storage needed. */
    char buffer[BLOCK_SIZE];
    memset(buffer, 0, BLOCK_SIZE);
    memcpy(buffer, &f->header.freeListHead, sizeof(int));

    /* WriteBlock's own guard re-checks blockNum against lastBlockNum,
     * which is fine -- it's the same bound we just checked above. */
    if (!WriteBlock(f, blockNum, buffer)) {
        return false; // header untouched: block was NOT freed 
    }

    FileHeader h = f->header;
    h.freeListHead = blockNum;
    h.activeBlocks--;
    SetHeader(f, h, false);
    return true;
}

/* --------------------------------------------------------------------
 * I/O snapshot helpers, for "display cost of this operation"
 * -------------------------------------------------------------------- */

TIOSnapshot IOSnapshotStart(void) {
    TIOSnapshot s;
    s.reads = g_read_count;
    s.writes = g_write_count;
    return s;
}

void IOSnapshotDelta(TIOSnapshot start, long *outReads, long *outWrites) {
    if (outReads != NULL) *outReads = g_read_count - start.reads;
    if (outWrites != NULL) *outWrites = g_write_count - start.writes;
}
