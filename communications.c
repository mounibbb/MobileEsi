#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include "communications.h"

/* phoneNum is a fixed 10-byte field, not null-terminated: must be exactly
 * 10 ASCII digits */
static bool isValidPhone(const char phoneNum[10]) {
    if (phoneNum == NULL) return false;
    for (int i = 0; i < 10; i++)
        if (phoneNum[i] < '0' || phoneNum[i] > '9') return false;
    return true;
}

/* Exactly "dd-mm-yyyy hh:mm:ss": a digit or the exact separator at every
 * position then a real calendar date (leap years included) and time. */
static bool isValidDateTime(const char *s) {
    static const char shape[] = "00-00-0000 00:00:00"; 
    if (s == NULL) return false;
    for (int i = 0; i < 19; i++) { // a short string fails at its '\0'
        if (shape[i] == '0') {
            if (!isdigit((unsigned char)s[i])) return false;
        } else if (s[i] != shape[i]) {
            return false;
        }
    }
    if (s[19] != '\0') return false;
#define TWO(i) ((s[i] - '0') * 10 + (s[(i) + 1] - '0'))
    int d = TWO(0), mo = TWO(3), h = TWO(11), mi = TWO(14), se = TWO(17);
    int y = TWO(6) * 100 + TWO(8);
#undef TWO
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (y < 1 || mo < 1 || mo > 12) return false;
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    return d >= 1 && d <= days[mo - 1] + (mo == 2 && leap) &&
           h <= 23 && mi <= 59 && se <= 59;
}

int CompareDateTime(const char *d1, const char *d2) {
    bool ok1 = isValidDateTime(d1), ok2 = isValidDateTime(d2);
    if (!ok1 || !ok2) return ok1 - ok2; // invalid sorts first 

    // Fixed-width digits: compare year, month, day, then "hh:mm:ss".
    int c = memcmp(d1 + 6, d2 + 6, 4);
    if (c == 0) c = memcmp(d1 + 3, d2 + 3, 2);
    if (c == 0) c = memcmp(d1, d2, 2);
    if (c == 0) c = memcmp(d1 + 11, d2 + 11, 8);
    return (c > 0) - (c < 0);
}

bool CommunicationsOpen(TCommunicationsModule *m, const char *dataFilename, const char *indexFilename) {
    if (m == NULL) return false;
    if (!OpenFile(&m->data, dataFilename)) return false;
    if (!OpenFile(&m->index, indexFilename)) {
        CloseFile(&m->data);
        return false;
    }
    return true;
}

void CommunicationsClose(TCommunicationsModule *m) {
    if (m == NULL) return;
    CloseFile(&m->data);
    CloseFile(&m->index);
}

static bool usable(const TCommunicationsModule *m) {
    return m != NULL && m->data.stream != NULL && m->index.stream != NULL &&
           !m->data.damaged && !m->index.damaged;
}

int CommunicationsInsert(TCommunicationsModule *m, const char phoneNum[10], const char *start) {
    if (!usable(m) || !isValidPhone(phoneNum) || !isValidDateTime(start)) return -1;

    FileHeader h = GetHeader(&m->data);
    long slotSeq = h.recordCount; 
    /* 0-based: total records ever inserted so far.
     * Communications never reuses a deleted slot,
     * so this doubles as "next append position". */

    // max() also covers files written before lastID existed 
    int comID = (h.lastID > h.recordCount ? h.lastID : h.recordCount) + 1;
    int blockIndex0 = (int)(slotSeq / COMM_RECORDS_PER_BLOCK);
    int slotInBlock = (int)(slotSeq % COMM_RECORDS_PER_BLOCK);

    /* Blocks are allocated strictly in order and never freed, so the block
     * holding this slot is always blockIndex0+1 (1-based). It may already
     * exist when slotInBlock == 0, if an earlier insert failed after
     * AllocBlock: reuse it instead of allocating a second one. */
    TBlockCommunications block;
    int blockNum = blockIndex0 + 1;
    if (slotInBlock == 0) {
        if (GetHeader(&m->data).lastBlockNum < blockNum &&
            AllocBlock(&m->data) != blockNum) return -1;
        memset(&block, 0, sizeof(block));
    } else if (!ReadBlock(&m->data, blockNum, &block)) {
        return -1;
    }

    TCommRecord *rec = &block.records[slotInBlock];
    rec->comID = comID;
    memcpy(rec->phoneNum, phoneNum, 10);
    strncpy(rec->start, start, sizeof(rec->start) - 1); // stops at '\0' 
    rec->start[sizeof(rec->start) - 1] = '\0';
    memset(rec->end, 0, 20);
    rec->status = 'O';
    rec->deleted = 0;

    if (!WriteBlock(&m->data, blockNum, &block)) return -1;

    TComKey key;
    memset(&key, 0, sizeof(key)); // padding bytes too 
    key.comID = comID;
    memcpy(key.phoneNum, phoneNum, 10);
    TAddress addr;
    addr.blockNum = blockNum;
    addr.offset = slotInBlock;

    if (!Idx2Insert(&m->index, key, addr)) return -1;

    /* Re-fetch before this final write: AllocBlock above (when
     * slotInBlock==0) already changed m->data's live header
     * (lastBlockNum, activeBlocks). Reusing the 'h' captured at the
     * top of this function would silently stomp that change -- same
     * hazard documented in idx2_num.c's Idx2Insert/Idx2Delete. */
    FileHeader fresh = GetHeader(&m->data);
    fresh.recordCount = (int)slotSeq + 1;
    fresh.lastID = comID;
    SetHeader(&m->data, fresh, false);

    return comID;
}

bool CommunicationsReadByAddress(TCommunicationsModule *m, TAddress addr, TCommRecord *out) {
    if (m == NULL || out == NULL) return false;
    if (addr.offset < 0 || addr.offset >= COMM_RECORDS_PER_BLOCK) return false;
    TBlockCommunications block;
    if (!ReadBlock(&m->data, addr.blockNum, &block)) return false;
    *out = block.records[addr.offset];
    return true;
}

// Reads the record's block once, so the caller can write it back directly. 
static TCommRecord *ReadForUpdate(TCommunicationsModule *m, TAddress addr,
                                  TBlockCommunications *block) {
    if (addr.offset < 0 || addr.offset >= COMM_RECORDS_PER_BLOCK) return NULL;
    if (!ReadBlock(&m->data, addr.blockNum, block)) return NULL;
    return &block->records[addr.offset];
}

bool CommunicationsTerminate(TCommunicationsModule *m, int comID, const char phoneNum[10],
                              char newStatus, const char *end) {
    if (!usable(m) || !isValidPhone(phoneNum) || !isValidDateTime(end)) return false;
    if (newStatus != 'T' && newStatus != 'D') return false;

    TComKey key;
    memset(&key, 0, sizeof(key)); // padding bytes too 
    key.comID = comID;
    memcpy(key.phoneNum, phoneNum, 10);

    TAddress addr;
    if (!Idx2SearchExact(&m->index, key, &addr)) return false;

    TBlockCommunications block;
    TCommRecord *rec = ReadForUpdate(m, addr, &block);
    if (rec == NULL || rec->deleted || rec->status != 'O') return false;
    if (CompareDateTime(end, rec->start) < 0) return false; // ends before it began 

    rec->status = newStatus;
    strncpy(rec->end, end, sizeof(rec->end) - 1);
    rec->end[sizeof(rec->end) - 1] = '\0';
    return WriteBlock(&m->data, addr.blockNum, &block);
}

/* Counts it only if the index entry
 * actually came out, so deletedCount never drifts ahead of Idx2_num. */
static bool RemoveFromIndex(TCommunicationsModule *m, TComKey key) {
    if (!Idx2Delete(&m->index, key)) return false;
    FileHeader fresh = GetHeader(&m->data);
    fresh.deletedCount++;
    SetHeader(&m->data, fresh, false);
    return true;
}

bool CommunicationsPurge(TCommunicationsModule *m, int comID, const char phoneNum[10]) {
    if (!usable(m) || !isValidPhone(phoneNum)) return false;

    TComKey key;
    memset(&key, 0, sizeof(key)); 
    key.comID = comID;
    memcpy(key.phoneNum, phoneNum, 10);

    TAddress addr;
    if (!Idx2SearchExact(&m->index, key, &addr)) return false;

    TBlockCommunications block;
    TCommRecord *rec = ReadForUpdate(m, addr, &block);
    if (rec == NULL || rec->deleted || rec->status == 'O') return false; // purged or ongoing 

    rec->deleted = 1;
    if (!WriteBlock(&m->data, addr.blockNum, &block)) return false;

    return RemoveFromIndex(m, key);
}

int CommunicationsPurgeBefore(TCommunicationsModule *m, const char *cutoffDate) {
    if (!usable(m) || !isValidDateTime(cutoffDate)) return -1;

    int total = GetHeader(&m->data).recordCount; // slots ever used 
    int purged = 0;
    TBlockCommunications block;
    TComKey doomed[COMM_RECORDS_PER_BLOCK];

    for (int first = 0; first < total; first += COMM_RECORDS_PER_BLOCK) {
        int blockNum = first / COMM_RECORDS_PER_BLOCK + 1;
        if (!ReadBlock(&m->data, blockNum, &block)) return -1;

        int nDoomed = 0;
        for (int i = 0; i < COMM_RECORDS_PER_BLOCK && first + i < total; i++) {
            TCommRecord *rec = &block.records[i];
            if (rec->deleted || rec->status == 'O') continue;
            if (CompareDateTime(rec->end, cutoffDate) >= 0) continue;

            rec->deleted = 1;
            memset(&doomed[nDoomed], 0, sizeof(doomed[nDoomed]));
            doomed[nDoomed].comID = rec->comID;
            memcpy(doomed[nDoomed].phoneNum, rec->phoneNum, 10);
            nDoomed++;
        }
        if (nDoomed == 0) continue;

        if (!WriteBlock(&m->data, blockNum, &block)) return -1;
        for (int i = 0; i < nDoomed; i++)
            if (RemoveFromIndex(m, doomed[i])) purged++;
        if (m->index.damaged) return -1;
    }
    return purged;
}

static void makeEntry(TComEntry *e, const char phoneNum[10], int comID, int slot) {
    memset(e, 0, sizeof *e);
    e->key.comID = comID;
    memcpy(e->key.phoneNum, phoneNum, 10);
    e->addr.blockNum = slot / COMM_RECORDS_PER_BLOCK + 1;
    e->addr.offset = slot % COMM_RECORDS_PER_BLOCK;
}

bool CommunicationsValidRecord(const TCommRecord *r) {
    if (r == NULL || !isValidPhone(r->phoneNum) || !isValidDateTime(r->start) || r->deleted)
        return false;
    if (r->status == 'O') return true;          // end is ignored 
    return (r->status == 'T' || r->status == 'D') && isValidDateTime(r->end) &&
           CompareDateTime(r->end, r->start) >= 0;
}

bool CommunicationsIsEmpty(TCommunicationsModule *m) {
    if (m == NULL) return false;
    FileHeader d = GetHeader(&m->data), x = GetHeader(&m->index);
    return d.lastBlockNum == 0 && d.recordCount == 0 && d.activeBlocks == 0 &&
           d.lastID == 0 && x.rootBlockNum == NULL_BLOCK && x.recordCount == 0;
}

bool CommunicationsBulkLoad(TCommunicationsModule *m, const TCommRecord *recs, int count,
                            double loadFactor) {
    if (!usable(m) || count < 0 || (count > 0 && recs == NULL) ||
        !(loadFactor > 0.0 && loadFactor <= 1.0) || !CommunicationsIsEmpty(m))
        return false;
    for (int i = 0; i < count; i++)
        if (!CommunicationsValidRecord(&recs[i])) return false;
    if (count == 0) return true;

    TComEntry *entries = malloc((size_t)count * sizeof *entries);
    if (entries == NULL) return false;

    TBlockCommunications block;
    FileHeader before = GetHeader(&m->data);
    bool ok = false;
    for (int i = 0; i < count; i++) {
        int slot = i % COMM_RECORDS_PER_BLOCK;
        if (slot == 0) memset(&block, 0, sizeof block);
        TCommRecord *r = &block.records[slot];
        r->comID = i + 1;
        memcpy(r->phoneNum, recs[i].phoneNum, 10);
        memcpy(r->start, recs[i].start, 19);
        if (recs[i].status != 'O') memcpy(r->end, recs[i].end, 19);
        r->status = recs[i].status;
        makeEntry(&entries[i], r->phoneNum, r->comID, i);
        if (slot == COMM_RECORDS_PER_BLOCK - 1 || i == count - 1) {
            int blk = AllocBlock(&m->data);
            if (blk == NULL_BLOCK || !WriteBlock(&m->data, blk, &block)) {
                m->data.damaged = true;
                goto done;
            }
        }
    }
    if (!Idx2BulkLoad(&m->index, entries, count, loadFactor)) goto done;

    FileHeader h = GetHeader(&m->data);     // AllocBlock changed it 
    h.recordCount = count;
    h.deletedCount = 0;
    h.lastID = count;
    if (!SetHeader(&m->data, h, false)) m->data.damaged = true;
    ok = usable(m);
done:
    // on failure the data file must still look empty, even if headers are flushed 
    if (!ok) SetHeader(&m->data, before, false);
    free(entries);
    return ok;
}

bool CommunicationsRebuildIndex(TCommunicationsModule *m) {
    if (!usable(m)) return false;
    FileHeader x = GetHeader(&m->index);
    if (x.rootBlockNum != NULL_BLOCK || x.recordCount != 0) return false;
    FileHeader h = GetHeader(&m->data);
    if (h.recordCount < 0) return false;
    TComEntry *entries = malloc((size_t)h.recordCount * sizeof *entries + 1);
    if (entries == NULL) return false;

    int deleted = 0, live = 0, lastID = h.lastID;
    bool ok = false;
    TBlockCommunications block;
    for (int slot = 0; slot < h.recordCount; slot++) {
        int off = slot % COMM_RECORDS_PER_BLOCK;
        // the on-disk lastBlockNum may lag behind: ReadBlock then fails 
        if (off == 0 && !ReadBlock(&m->data, slot / COMM_RECORDS_PER_BLOCK + 1, &block))
            goto done;
        const TCommRecord *rec = &block.records[off];
        if (rec->comID > lastID) lastID = rec->comID;
        if (rec->deleted) { deleted++; continue; }
        makeEntry(&entries[live++], rec->phoneNum, rec->comID, slot);
    }
    if (!Idx2BulkLoad(&m->index, entries, live, COMM_DEFAULT_LOAD)) goto done;
    h = GetHeader(&m->data);
    h.deletedCount = deleted;
    h.lastID = lastID;
    ok = SetHeader(&m->data, h, false);
done:
    free(entries);
    return ok;
}

bool CommunicationsFindAllByPhone(TCommunicationsModule *m, const char phoneNum[10],
                                   TAddress **outAddrs, int *outCount) {
    if (outCount != NULL) *outCount = -1;
    if (!usable(m) || !isValidPhone(phoneNum) || outAddrs == NULL || outCount == NULL) return false;
    return Idx2SearchAllByPhone(&m->index, phoneNum, outAddrs, outCount);
}
