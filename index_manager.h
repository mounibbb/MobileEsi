/* Links the data files (LOVnS, TnOF, TOF) with the four indexes.
 *   Idx1_num  : clustering table index on phoneNum  (subscribers)
 *   Idx1_name : prefix B+ tree on name              (subscribers)
 *   Idx2_num  : B-tree on phoneNum                  (communications)
 *   Idx4_num  : B+ tree on phoneNum                 (connections)
 * Communications and connections: use the TnOF functions on db->com and
 * db->con; the hooks keep Idx2_num and Idx4_num up to date.
 * Subscribers: use the db functions below. Stations have no index. */
#ifndef INDEX_MANAGER_H
#define INDEX_MANAGER_H
#include "index1_num.h"
#include "index2_num.h"
#include "index4_num.h"
#include "index1_name.h"
#include "LOVnS.h"
#include "TnOF.h"
#include "TOF.h"

typedef struct {
    LovFile sub;
    TnFile  com, con;
    TOFile  sta;
    IdxNum  num;
    PBTree  name;
    BTree   comIdx;
    BPTree  conIdx;
    char    dir[200];
    int     error;                  /* an index update failed */
    int     rebuilt;                /* indexes were rebuilt by dbOpen */
} Database;

/* dir must exist. Returns 1 on success. */
int dbOpen(Database *db, const char *dir);
int dbClose(Database *db);
int dbRebuild(Database *db);        /* rebuild the four indexes from the data */
int dbCheck(Database *db);          /* 1 if data and indexes agree */

/* 1 done/found, 0 duplicate or absent, -1 error */
int dbInsertSubscriber(Database *db, const Subscriber *s);
int dbSearchSubscriber(Database *db, const char *phone, Subscriber *out);
int dbUpdateSubscriber(Database *db, const Subscriber *s);
int dbDeleteSubscriber(Database *db, const char *phone);

/* Searches through the indexes; each returns the number of matches */
int dbSearchName(Database *db, const char *name, int exact, PhoneVisit cb, void *ctx);
int dbCommunicationsOf(Database *db, const char *phone,
                       void (*cb)(const Communication *c, void *ctx), void *ctx);
int dbConnectionsOf(Database *db, const char *phone,
                    void (*cb)(const Connection *c, void *ctx), void *ctx);
#endif
