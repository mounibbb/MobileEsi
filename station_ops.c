#include "station_ops.h"

static OpResult finish(Database *db, OpResult r, const char *name)
{
    dbPrintIO(db, name);
    return r;
}

static int valid(const Station *s)
{
    return s && s->coverageRadius > 0 && s->maxcapacity > 0;
}

OpResult addStation(Database *db, const Station *s)
{
    dbResetIO(db);
    if (!valid(s)) return finish(db, OP_INVALID, "add station");
    int r = insertStation(&db->sta, *s);
    return finish(db, r == 1 ? OP_OK : r == 0 ? OP_DUPLICATE : OP_ERROR, "add station");
}

OpResult modifyStation(Database *db, const Station *s)
{
    dbResetIO(db);
    if (!valid(s)) return finish(db, OP_INVALID, "update station");
    int r = updateStation(&db->sta, *s);
    return finish(db, r == 1 ? OP_OK : r == 0 ? OP_NOT_FOUND : OP_ERROR, "update station");
}

/* The latest connection of a device gives its current station */
typedef struct { char best[20]; int stID; } Latest;

/* "DD-MM-YYYY HH:MM:SS" rearranged as YYYYMMDD HH:MM:SS */
static void sortable(const char *t, char *out)
{
    snprintf(out, 20, "%.4s%.2s%.2s%.9s", t + 6, t + 3, t, t + 10);
}

static void keepLatest(const Connection *c, void *ctx)
{
    Latest *l = ctx;
    char key[20];
    sortable(c->timestamp, key);
    if (strcmp(key, l->best) >= 0) {
        strcpy(l->best, key);
        l->stID = c->stID;
    }
}

/* 1 if a device in communication is currently on this station, -1 on error */
static int inUse(Database *db, int stID)
{
    TnBlock b;
    Communication c;
    for (int i = 1; i <= db->com.h.nbBlocks; i++) {
        if (!tnReadBlock(&db->com, i, &b)) return -1;
        for (int j = 0; j < b.nb; j++) {
            memcpy(&c, b.data + j * (int)sizeof c, sizeof c);
            if (c.status != 'O') continue;
            Latest l = { "", -1 };
            if (dbConnectionsOf(db, c.phoneNum, keepLatest, &l) < 0) return -1;
            if (l.best[0] && l.stID == stID) return 1;
        }
    }
    return 0;
}

OpResult removeStation(Database *db, int stID)
{
    int i, j;
    dbResetIO(db);
    int found = searchStation(&db->sta, stID, &i, &j);
    if (found != 1)
        return finish(db, found == 0 ? OP_NOT_FOUND : OP_ERROR, "delete station");
    int used = inUse(db, stID);
    if (used != 0) return finish(db, used == 1 ? OP_REFUSED : OP_ERROR, "delete station");
    return finish(db, deleteStation(&db->sta, stID) == 1 ? OP_OK : OP_ERROR, "delete station");
}
