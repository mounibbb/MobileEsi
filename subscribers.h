/* Subscribers: ordered LOVnS file on phoneNum, with Idx1_num and Idx1_name. */
#ifndef SUBSCRIBERS_H
#define SUBSCRIBERS_H
#include "idx1_name.h"

#define ADDR_MAX_LEN 100
#define SUB_DEFAULT_LOAD 0.75

typedef struct {
    char phone[PHONE_LEN];            /* 10 bytes, NOT null-terminated */
    int balance;
    char name[NAME_MAX_LEN + 1];
    char address[ADDR_MAX_LEN + 1];
} TSubscriber;

/* Idx1_num: one entry per data block, kept in main memory, sorted by key */
typedef struct { char key[PHONE_LEN]; TAddress addr; } TNumEntry;  /* max key, its position */

typedef struct {
    TFile data, names;
    TNumEntry *idx;
    int nbIdx, capIdx;
    char base[100];
} TSubscriberFile;

enum { SUB_OK = 0, SUB_DUPLICATE, SUB_NOT_FOUND, SUB_INVALID };

int  Sub_Open(TSubscriberFile *s, const char *base, char mode);  /* 'N' or 'O'; 0 = ok */
void Sub_Close(TSubscriberFile *s);
/* Initial load into an EMPTY subscriber file; recs may be unsorted and is not
 * modified. loadFactor in (0.0, 1.0]. Returns SUB_OK, SUB_DUPLICATE (repeated
 * phone) or SUB_INVALID (bad argument or record, or file not empty); on either
 * error nothing is written. A failed block operation or allocation exits. */
int  Sub_BulkLoad(TSubscriberFile *s, const TSubscriber *recs, int count, double loadFactor);
int  Sub_Insert(TSubscriberFile *s, const TSubscriber *r);
int  Sub_Delete(TSubscriberFile *s, const char *phone);
int  Sub_Update(TSubscriberFile *s, const TSubscriber *r);       /* key = r->phone */
int  Sub_Find(TSubscriberFile *s, const char *phone, TSubscriber *out);
/* every record in phone order; visit must not modify the file */
void Sub_ForEach(TSubscriberFile *s,
                 void (*visit)(const TSubscriber *r, void *ctx), void *ctx);
/* fills an EMPTY Idx1_name from the data file and recounts the records */
int  Sub_RebuildNames(TSubscriberFile *s, double loadFactor);
int  Sub_Check(TSubscriberFile *s);                              /* debug; returns count */
#endif
