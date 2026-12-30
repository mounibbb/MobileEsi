#include <stdlib.h>
#include "subscriber_ops.h"

static int validPhone(const char *p)
{
    return memchr(p, 0, PHONE_LEN + 1) && strlen(p) == PHONE_LEN &&
           strspn(p, "0123456789") == PHONE_LEN;
}

static int valid(const Subscriber *s)
{
    return s && validPhone(s->phoneNum) && memchr(s->name, 0, sizeof s->name) &&
           s->name[0] && memchr(s->address, 0, sizeof s->address);
}

static OpResult finish(Database *db, OpResult r, const char *name)
{
    dbPrintIO(db, name);
    return r;
}

OpResult addSubscriber(Database *db, const Subscriber *s)
{
    dbResetIO(db);
    if (!valid(s)) return finish(db, OP_INVALID, "add subscriber");
    int r = dbInsertSubscriber(db, s);
    return finish(db, r == 1 ? OP_OK : r == 0 ? OP_DUPLICATE : OP_ERROR, "add subscriber");
}

OpResult modifySubscriber(Database *db, const Subscriber *s)
{
    dbResetIO(db);
    if (!valid(s)) return finish(db, OP_INVALID, "update subscriber");
    int r = dbUpdateSubscriber(db, s);
    return finish(db, r == 1 ? OP_OK : r == 0 ? OP_NOT_FOUND : OP_ERROR, "update subscriber");
}

/* What must be removed with the subscriber. Collected first, because the
 * files cannot be changed while the index is being read. */
typedef struct {
    int *ids, nIds;
    char (*times)[20];
    int nTimes, ongoing, failed;
} Owned;

static void takeCom(const Communication *c, void *ctx)
{
    Owned *o = ctx;
    int *p = realloc(o->ids, (size_t)(o->nIds + 1) * sizeof *p);
    if (!p) { o->failed = 1; return; }
    o->ids = p;
    o->ids[o->nIds++] = c->comID;
    if (c->status == 'O') o->ongoing = 1;
}

static void takeCon(const Connection *c, void *ctx)
{
    Owned *o = ctx;
    char (*p)[20] = realloc(o->times, (size_t)(o->nTimes + 1) * sizeof *p);
    if (!p) { o->failed = 1; return; }
    o->times = p;
    memcpy(o->times[o->nTimes++], c->timestamp, 20);
}

OpResult removeSubscriber(Database *db, const char *phone)
{
    Owned o = { 0 };
    OpResult result = OP_OK;
    dbResetIO(db);
    if (!validPhone(phone)) return finish(db, OP_INVALID, "delete subscriber");

    int found = dbSearchSubscriber(db, phone, NULL);
    if (found != 1)
        return finish(db, found == 0 ? OP_NOT_FOUND : OP_ERROR, "delete subscriber");

    if (dbCommunicationsOf(db, phone, takeCom, &o) < 0 ||
        dbConnectionsOf(db, phone, takeCon, &o) < 0 || o.failed)
        result = OP_ERROR;
    else if (o.ongoing)
        result = OP_REFUSED;

    for (int i = 0; result == OP_OK && i < o.nIds; i++)
        if (deleteCommunication(&db->com, o.ids[i]) != 1) result = OP_ERROR;
    for (int i = 0; result == OP_OK && i < o.nTimes; i++)
        if (deleteConnection(&db->con, phone, o.times[i]) != 1) result = OP_ERROR;
    if (result == OP_OK && dbDeleteSubscriber(db, phone) != 1) result = OP_ERROR;

    free(o.ids);
    free(o.times);
    return finish(db, result, "delete subscriber");
}
