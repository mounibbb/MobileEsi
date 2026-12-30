/* TP operation 5: insert a connection, purge old ones of inactive devices */
#ifndef CONNECTION_OPS_H
#define CONNECTION_OPS_H
#include "index_manager.h"

/* The subscriber and the station must exist, and the position must be inside
 * the station's coverage (otherwise refused). */
OpResult addConnection(Database *db, const char *timestamp, const char *phone,
                       int x, int y, int stID);
/* Removes connections older than the date, except for devices that have an
 * ongoing communication. */
OpResult purgeOldConnections(Database *db, const char *before, int *removed);
#endif
