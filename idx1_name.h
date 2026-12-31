/* Idx1_name: prefix B+ tree on (lowercased name, phoneNum). Leaves hold phoneNum. */
#ifndef IDX1_NAME_H
#define IDX1_NAME_H
#include "abs_machine.h"

#define PHONE_LEN 10
#define NAME_MAX_LEN 50

/* name must be 1..NAME_MAX_LEN characters; phone is 10 bytes, no terminator.
 * The caller never inserts the same (name, phone) twice: Sub_Insert ensures it.
 * Case folding covers ASCII only (accented letters are compared as they are). */
void NameIdx_Insert(TFile *f, const char *name, const char *phone);
int  NameIdx_Delete(TFile *f, const char *name, const char *phone);    /* 1 = removed */

/* calls visit() for every phone registered under this name; returns how many */
int  NameIdx_Search(TFile *f, const char *name,
                    void (*visit)(const char *phone, void *ctx), void *ctx);

/* same, for every name starting with prefix (case ignored; "" = all) */
int  NameIdx_SearchPrefix(TFile *f, const char *prefix,
                          void (*visit)(const char *phone, void *ctx), void *ctx);
typedef struct { const char *name; const char *phone; } TNameKeyRef;

/* Bottom-up load into an EMPTY index (rootBlockNum == NULL_BLOCK). Pairs must be
 * unique, ignoring case; unsorted input is accepted and not modified.
 * loadFactor in (0.0, 1.0] applies to NODE_CAP. No block is read, and each node
 * is written exactly once. Returns 0, or -1 (nothing written) on invalid input,
 * a duplicate pair, a non-empty index or lack of memory. */
int  NameIdx_BulkLoad(TFile *f, const TNameKeyRef *keys, int count, double loadFactor);
/* debug: checks order, separator bounds, leaf depth and leaf chain; returns entry count */
int  NameIdx_Check(TFile *f, int *height);
#endif
