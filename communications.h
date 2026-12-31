#ifndef COMMUNICATIONS_H
#define COMMUNICATIONS_H

#include "abs_machine.h"
#include "idx2_num.h" 

/* comID stays first so the
 * compiler inserts no padding: 4+10+20+20+1+1 = 56 bytes. */
typedef struct {
    int comID;
    char phoneNum[10]; // fixed field, NOT null-terminated: print with %.10s 
    char start[20];    // "dd-mm-yyyy hh:mm:ss" 
    char end[20];      // meaningful only if status is 'T' or 'D' 
    char status;       // 'O', 'T' or 'D' 
    char deleted;      // 0/1, logical deletion 
} TCommRecord;

#define COMM_RECORDS_PER_BLOCK 73
#define COMM_DEFAULT_LOAD 0.75   // Idx2_num load used when rebuilding 

/* ReadBlock/WriteBlock always move BLOCK_SIZE bytes, so the struct must be
 * EXACTLY that big. A smaller one gets overflowed on every read. */
typedef struct {
    TCommRecord records[COMM_RECORDS_PER_BLOCK];
    char unused[BLOCK_SIZE - COMM_RECORDS_PER_BLOCK * sizeof(TCommRecord)];
} TBlockCommunications;

_Static_assert(sizeof(TCommRecord) == 56, "unexpected record size");
_Static_assert(sizeof(TBlockCommunications) == BLOCK_SIZE, "block must be exactly BLOCK_SIZE");

typedef struct {
    TFile data;  // TnOF data file 
    TFile index; // Idx2_num 
} TCommunicationsModule;

bool CommunicationsOpen(TCommunicationsModule *m, const char *dataFilename, const char *indexFilename);
void CommunicationsClose(TCommunicationsModule *m);
/* Returns the new comID, or -1 on failure. */
int CommunicationsInsert(TCommunicationsModule *m, const char phoneNum[10], const char *start);
bool CommunicationsReadByAddress(TCommunicationsModule *m, TAddress addr, TCommRecord *out);
/* newStatus must be 'T' or 'D'; only an ongoing ('O') record can change. */
bool CommunicationsTerminate(TCommunicationsModule *m, int comID, const char phoneNum[10],
                             char newStatus, const char *end);
/* Logical delete + index removal. Refuses an ongoing ('O') communication:
 * terminate it first. Also false if not found or already purged. */
bool CommunicationsPurge(TCommunicationsModule *m, int comID, const char phoneNum[10]);
/* <0, 0, >0 as d1 is before, equal to or after d2. Both use
 * "dd-mm-yyyy hh:mm:ss"; an invalid or NULL string sorts before a valid one. */
int CompareDateTime(const char *d1, const char *d2);
/* Purges every 'T'/'D' record whose end is strictly before cutoffDate.
 * Returns the number purged, or -1 on a NULL or closed handle, invalid date (no I/O) or
 * data block or index read/write failure. A mid-scan failure leaves a PARTIAL purge:
 * earlier blocks stay purged. recordCount is unchanged. A record whose index
 * key is not found is tombstoned but not counted. */
int CommunicationsPurgeBefore(TCommunicationsModule *m, const char *cutoffDate);
/* A record CommunicationsBulkLoad accepts: live (deleted == 0), 10-digit phone,
 * real dates, status 'O', 'T' or 'D', end >= start unless 'O' (end ignored). */
bool CommunicationsValidRecord(const TCommRecord *r);
/* true if neither file has ever held a record */
bool CommunicationsIsEmpty(TCommunicationsModule *m);
/* Initial load of an EMPTY module, in the order given. recs[i].comID is ignored:
 * record i gets comID i+1. Tombstones are not accepted.
 * Data blocks are always packed FULL (only the last is partial), because
 * CommunicationsInsert computes a slot from recordCount; loadFactor applies to
 * Idx2_num only. 0 reads, one write per data block and index node.
 * false on bad input or a non-empty module (nothing written), lack of memory, or
 * a write failure (handle left damaged). After data blocks were written (e.g. no
 * memory for the index) the data header is rolled back, so the module still
 * reads as empty and, unless damaged, the load can be retried. */
bool CommunicationsBulkLoad(TCommunicationsModule *m, const TCommRecord *recs, int count,
                            double loadFactor);
/* Fills an EMPTY Idx2_num from the data file (one pass, then one bulk load) and
 * recounts deletedCount and lastID. recordCount is the slot cursor: trusted. */
bool CommunicationsRebuildIndex(TCommunicationsModule *m);
/* Addresses come from Idx2SearchAllByPhone. */
bool CommunicationsFindAllByPhone(TCommunicationsModule *m, const char phoneNum[10],
                                  TAddress **outAddrs, int *outCount);

#endif
