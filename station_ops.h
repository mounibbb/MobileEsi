/* TP operation 4: insert / update / delete a station */
#ifndef STATION_OPS_H
#define STATION_OPS_H
#include "index_manager.h"

OpResult addStation(Database *db, const Station *s);
OpResult modifyStation(Database *db, const Station *s);      /* stID is fixed */
/* Refused while the station serves an ongoing communication */
OpResult removeStation(Database *db, int stID);
#endif
