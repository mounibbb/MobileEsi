#include "connection_ops.h"

static OpResult finish(Database *db, OpResult r, const char *name)
{
    dbPrintIO(db, name);
    return r;
}

OpResult addConnection(Database *db, const char *timestamp, const char *phone,
                       int x, int y, int stID)
{
    Connection c = { 0 };
    Block b;
    int i, j;
    dbResetIO(db);
    if (!memchr(timestamp, 0, sizeof c.timestamp) || !memchr(phone, 0, sizeof c.phoneNum) ||
        strlen(phone) != PHONE_LEN)
        return finish(db, OP_INVALID, "add connection");

    int found = dbSearchSubscriber(db, phone, NULL);
    if (found != 1)
        return finish(db, found == 0 ? OP_NOT_FOUND : OP_INVALID, "add connection");
    found = searchStation(&db->sta, stID, &i, &j);
    if (found != 1)
        return finish(db, found == 0 ? OP_NOT_FOUND : OP_ERROR, "add connection");
    if (!readBlock(&db->sta, i, &b)) return finish(db, OP_ERROR, "add connection");

    Station s = b.tab[j];
    double dx = (double)x - s.x, dy = (double)y - s.y;
    if (dx * dx + dy * dy > (double)s.coverageRadius * s.coverageRadius)
        return finish(db, OP_REFUSED, "add connection");

    strcpy(c.timestamp, timestamp);
    strcpy(c.phoneNum, phone);
    c.x = x;
    c.y = y;
    c.stID = stID;
    int r = insertConnection(&db->con, &c);           /* Idx4_num follows */
    return finish(db, db->error ? OP_ERROR : r == 1 ? OP_OK : OP_INVALID, "add connection");
}

OpResult purgeOldConnections(Database *db, const char *before, int *removed)
{
    dbResetIO(db);
    int n = purgeConnections(&db->con, &db->com, before);
    if (removed) *removed = n < 0 ? 0 : n;
    return finish(db, db->error ? OP_ERROR : n < 0 ? OP_INVALID : OP_OK,
                  "purge connections");
}
