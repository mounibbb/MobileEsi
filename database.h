/* Database facade: opens every file together and enforces the rules that span
 * two files. Storage modules stay independent of each other.
 * Part B: add Stations / Connexions to Database, dbOpen, dbClose, rebuild and
 * dbCheck, and extend opSubDelete to cascade over Idx4_num.
 * Cost display: wrap any op* call in IOSnapshotStart()/IOSnapshotDelta().
 * Header flushes are not block I/O and are not counted. */
#ifndef DATABASE_H
#define DATABASE_H
#include "subscribers.h"
#include "communications.h"

typedef enum { OP_OK, OP_INVALID, OP_NOT_FOUND, OP_DUPLICATE, OP_REFUSED, OP_ERROR } OpResult;
const char *opMessage(OpResult r);

typedef struct {
    TSubscriberFile subs;            /* <base>.dat .nam .num */
    TCommunicationsModule comm;      /* <base>.com .cix */
    char base[100];
    bool isOpen;
    bool rebuilt;                    /* dbOpen had to rebuild the indexes */
} Database;

/* mode 'N' erases and creates, 'O' opens. Rebuilds the indexes if the last
 * session did not close cleanly. */
OpResult dbOpen(Database *db, const char *base, char mode);
OpResult dbClose(Database *db);
/* debug: cross-checks files and indexes; some checks abort via assert */
bool dbCheck(Database *db);

OpResult opSubInsert(Database *db, const TSubscriber *r);
OpResult opSubUpdate(Database *db, const TSubscriber *r);
/* refused during an ongoing call; otherwise purges the calls, then deletes */
OpResult opSubDelete(Database *db, const char phone[PHONE_LEN]);
/* unknown subscriber: OP_NOT_FOUND; already in a call: OP_REFUSED */
OpResult opCommStart(Database *db, const char phone[PHONE_LEN], const char *start, int *comID);
OpResult opCommEnd(Database *db, int comID, const char phone[PHONE_LEN], char status, const char *end);
OpResult opCommPurge(Database *db, int comID, const char phone[PHONE_LEN]);
OpResult opCommPurgeBefore(Database *db, const char *cutoff, int *purged);

/* Initial loads into EMPTY files (OP_REFUSED otherwise). */
OpResult opSubBulkLoad(Database *db, const TSubscriber *recs, int count, double loadFactor);
/* Every phone must be a subscriber (OP_NOT_FOUND). A phone may have one 'O' call
 * at most, and it must be its last record in recs (OP_REFUSED). */
OpResult opCommBulkLoad(Database *db, const TCommRecord *recs, int count, double loadFactor);
#endif
