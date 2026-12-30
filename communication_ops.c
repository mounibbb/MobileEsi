#include "communication_ops.h"

static OpResult finish(Database *db, OpResult r, const char *name)
{
    dbPrintIO(db, name);
    return r;
}

static void seeOngoing(const Communication *c, void *ctx)
{
    if (c->status == 'O') *(int *)ctx = 1;
}

OpResult startCommunication(Database *db, const char *phone, const char *start, int *comID)
{
    Communication c = { 0 };
    int busy = 0;
    dbResetIO(db);
    if (!memchr(phone, 0, sizeof c.phoneNum) || strlen(phone) != PHONE_LEN ||
        !memchr(start, 0, sizeof c.start))
        return finish(db, OP_INVALID, "start communication");

    int found = dbSearchSubscriber(db, phone, NULL);
    if (found != 1)
        return finish(db, found == 0 ? OP_NOT_FOUND : OP_INVALID, "start communication");
    if (dbCommunicationsOf(db, phone, seeOngoing, &busy) < 0)
        return finish(db, OP_ERROR, "start communication");
    if (busy) return finish(db, OP_REFUSED, "start communication");

    strcpy(c.phoneNum, phone);
    strcpy(c.start, start);
    int r = insertCommunication(&db->com, &c);        /* Idx2_num follows */
    if (r == 1 && comID) *comID = c.comID;
    return finish(db, db->error ? OP_ERROR : r == 1 ? OP_OK : OP_INVALID,
                  "start communication");
}

OpResult stopCommunication(Database *db, int comID, char status, const char *end)
{
    dbResetIO(db);
    if (!memchr(end, 0, 20)) return finish(db, OP_INVALID, "end communication");
    /* phoneNum and address do not change, so no index is touched */
    int r = endCommunication(&db->com, comID, status, end);
    return finish(db, r == 1 ? OP_OK : r == 0 ? OP_NOT_FOUND : OP_INVALID,
                  "end communication");
}

OpResult purgeOldCommunications(Database *db, const char *before, int *removed)
{
    dbResetIO(db);
    int n = purgeCommunications(&db->com, before);
    if (removed) *removed = n < 0 ? 0 : n;
    return finish(db, db->error ? OP_ERROR : n < 0 ? OP_INVALID : OP_OK,
                  "purge communications");
}
