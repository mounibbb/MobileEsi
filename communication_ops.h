/* TP operation 3: start / terminate a communication, purge old ones */
#ifndef COMMUNICATION_OPS_H
#define COMMUNICATION_OPS_H
#include "index_manager.h"

/* The subscriber must exist and have no ongoing communication.
 * start: "DD-MM-YYYY HH:MM:SS". The new comID is returned in *comID. */
OpResult startCommunication(Database *db, const char *phone, const char *start, int *comID);
/* status: 'T' terminated or 'D' dropped */
OpResult stopCommunication(Database *db, int comID, char status, const char *end);
/* Removes T and D communications that ended before the date */
OpResult purgeOldCommunications(Database *db, const char *before, int *removed);
#endif
