/* TP queries Q1-Q5. Each prints its results and its I/O cost, and returns
 * the number of results, or -1 on bad input or file error. */
#ifndef QUERY_OPS_H
#define QUERY_OPS_H
#include "index_manager.h"

/* Q1: communication history of the subscriber(s) with this name */
int queryHistory(Database *db, const char *name);
/* Q2: ongoing communications of each congested station (>= 90% capacity) */
int queryCongested(Database *db);
/* Q3: dropped communications that ended in [t1, t2] */
int queryFailures(Database *db, const char *t1, const char *t2);
/* Q4: the n active devices of station stID that are farthest from it */
int queryFarthest(Database *db, int stID, int n);
/* Q5: stations that can take over phone from its congested station */
int queryHandover(Database *db, const char *phone);
#endif
