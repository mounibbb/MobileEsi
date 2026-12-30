/* TP operation 1: initialization (bulk loading), listing, characteristics */
#ifndef INIT_OPS_H
#define INIT_OPS_H
#include "index_manager.h"

/* REPLACES all files with random data. db must be open. */
OpResult generateData(Database *db, int nSub, int nSta, int nCom);
void listFiles(Database *db);               /* contents of the four files */
void showCharacteristics(Database *db);     /* files and indexes */
#endif
