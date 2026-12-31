#include "database.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

const char *opMessage(OpResult r)
{
    static const char *msg[] = {"ok", "invalid input", "not found", "already exists",
                                "refused", "disk or database error"};
    return (unsigned)r <= OP_ERROR ? msg[r] : "unknown result";
}

static void path(char out[128], const char *base, const char *ext)
{
    snprintf(out, 128, "%s%s", base, ext);
}

static bool exists(const char *p)
{
    errno = 0;
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL || errno != ENOENT;   /* unreadable still exists */
}

static bool damaged(const Database *db)
{
    return db->subs.data.damaged || db->subs.names.damaged ||
           db->comm.data.damaged || db->comm.index.damaged;
}

/* Pushes changed headers to the OS, so a process crash between two operations
 * loses nothing. fflush only, no fsync: power loss is not covered. */
static bool sync_(Database *db)
{
    TFile *f[] = {&db->subs.data, &db->subs.names, &db->comm.data, &db->comm.index};
    bool ok = true;
    for (int i = 0; i < 4; i++)
        if (f[i]->headerDirty) ok = SetHeader(f[i], GetHeader(f[i]), true) && ok;
    return ok && !damaged(db);
}

static OpResult finish(Database *db, OpResult r)
{
    return sync_(db) ? r : OP_ERROR;
}

static bool usable(const Database *db)
{
    return db != NULL && db->isOpen && !damaged(db);
}

/* reads (value < 0) or writes the clean flag of a closed data file */
static int cleanFlag(const char *p, int value)
{
    TFile f;
    if (!OpenFile(&f, p)) return -1;
    FileHeader h = GetHeader(&f);
    if (value >= 0) {
        h.clean = value;
        if (!SetHeader(&f, h, true)) h.clean = -1;
    }
    CloseFile(&f);
    return h.clean;
}

OpResult dbOpen(Database *db, const char *base, char mode)
{
    static const char *ext[] = {".dat", ".nam", ".num", ".com", ".cix"};
    char p[128], q[128];
    if (db == NULL) return OP_INVALID;
    memset(db, 0, sizeof *db);
    if (base == NULL || !base[0] || strlen(base) >= sizeof db->base ||
        (mode != 'N' && mode != 'O')) return OP_INVALID;
    strcpy(db->base, base);

    bool dirty = false;
    if (mode == 'N') {
        for (int i = 0; i < 5; i++) {
            path(p, base, ext[i]);
            remove(p);
            if (exists(p)) return OP_ERROR;     /* never reopen a stale file */
        }
    } else {
        path(p, base, ".dat");
        path(q, base, ".com");
        if (!exists(p) || !exists(q)) return OP_NOT_FOUND;
        int c1 = cleanFlag(p, -1), c2 = cleanFlag(q, -1);
        if (c1 < 0 || c2 < 0) return OP_ERROR;   /* unreadable: touch nothing */
        dirty = c1 != 1 || c2 != 1;
        path(p, base, ".nam");
        path(q, base, ".cix");
        dirty = dirty || !exists(p) || !exists(q);
    }
    if (dirty) {                       /* throw the indexes away, then rebuild */
        TFile empty;
        path(p, base, ".num"); remove(p);
        path(p, base, ".cix"); remove(p);
        path(p, base, ".nam"); remove(p);
        if (!OpenFile(&empty, p)) return OP_ERROR;
        CloseFile(&empty);
    }

    if (Sub_Open(&db->subs, base, mode)) return OP_ERROR;
    path(p, base, ".com");
    path(q, base, ".cix");
    if (!CommunicationsOpen(&db->comm, p, q)) { Sub_Close(&db->subs); return OP_ERROR; }

    bool ok = true;
    if (dirty)
        ok = Sub_RebuildNames(&db->subs, SUB_DEFAULT_LOAD) == SUB_OK &&
             CommunicationsRebuildIndex(&db->comm);

    /* mark "in use" before any modification */
    FileHeader h = GetHeader(&db->subs.data);
    h.clean = 0;
    SetHeader(&db->subs.data, h, false);
    h = GetHeader(&db->comm.data);
    h.clean = 0;
    SetHeader(&db->comm.data, h, false);

    if (!ok || !sync_(db)) {           /* stays dirty: retried next time */
        Sub_Close(&db->subs);
        CommunicationsClose(&db->comm);
        return OP_ERROR;
    }
    db->isOpen = true;
    db->rebuilt = dirty;
    return OP_OK;
}

OpResult dbClose(Database *db)
{
    char p[128];
    if (db == NULL || !db->isOpen) return OP_INVALID;
    bool ok = sync_(db);
    Sub_Close(&db->subs);
    CommunicationsClose(&db->comm);
    db->isOpen = false;
    if (ok) {                          /* only once every file is safely closed */
        path(p, db->base, ".dat");
        ok = cleanFlag(p, 1) == 1;
        path(p, db->base, ".com");
        ok = cleanFlag(p, 1) == 1 && ok;
    }
    return ok ? OP_OK : OP_ERROR;
}

bool dbCheck(Database *db)
{
    if (!usable(db)) return false;
    int subs = Sub_Check(&db->subs);
    if (NameIdx_Check(&db->subs.names, NULL) != subs) return false;

    FileHeader h = GetHeader(&db->comm.data);
    int live = 0, deleted = 0, previous = 0;
    for (int slot = 0; slot < h.recordCount; slot++) {
        TAddress a = { slot / COMM_RECORDS_PER_BLOCK + 1, slot % COMM_RECORDS_PER_BLOCK }, found;
        TCommRecord r;
        TSubscriber owner;
        if (!CommunicationsReadByAddress(&db->comm, a, &r)) return false;
        if (r.comID <= previous || r.comID > h.lastID) return false;  /* grows with slot */
        previous = r.comID;
        if (r.deleted) { deleted++; continue; }
        TComKey key;
        memset(&key, 0, sizeof key);
        key.comID = r.comID;
        memcpy(key.phoneNum, r.phoneNum, PHONE_LEN);
        if (!Idx2SearchExact(&db->comm.index, key, &found) ||
            found.blockNum != a.blockNum || found.offset != a.offset) return false;
        if (Sub_Find(&db->subs, r.phoneNum, &owner) != SUB_OK) return false;
        if (r.status == 'O') {                 /* must be the phone's newest call */
            TAddress *all;
            int n;
            if (!Idx2SearchAllByPhone(&db->comm.index, r.phoneNum, &all, &n)) return false;
            bool newest = all[n - 1].blockNum == a.blockNum && all[n - 1].offset == a.offset;
            free(all);
            if (!newest) return false;
        }
        live++;
    }
    return deleted == h.deletedCount && live == GetHeader(&db->comm.index).recordCount;
}

/* The phone's live calls: ids (caller frees; may be NULL), count and whether one
 * is ongoing. Idx2 returns them in comID order, which is block order, so each
 * data block is read once. opCommStart refuses a second open call, so only the
 * newest can be ongoing: with ids == NULL a single data block is read. */
static bool callsOf(Database *db, const char *phone, int **ids, int *count, bool *ongoing)
{
    TAddress *a = NULL;
    int n = 0;
    *count = 0;
    *ongoing = false;
    if (ids) *ids = NULL;
    if (!Idx2SearchAllByPhone(&db->comm.index, phone, &a, &n))
        return n == 0 && !damaged(db);     /* -1: out of memory or a read failed */
    if (ids && (*ids = malloc((size_t)n * sizeof **ids)) == NULL) { free(a); return false; }

    TBlockCommunications b;
    int loaded = NULL_BLOCK;
    for (int i = ids ? 0 : n - 1; i < n; i++) {
        if (a[i].blockNum != loaded) {
            if (!ReadBlock(&db->comm.data, a[i].blockNum, &b)) {
                free(a);
                if (ids) { free(*ids); *ids = NULL; }
                return false;
            }
            loaded = a[i].blockNum;
        }
        if (ids) (*ids)[i] = b.records[a[i].offset].comID;
        if (b.records[a[i].offset].status == 'O') *ongoing = true;
    }
    free(a);
    *count = n;
    return true;
}

static OpResult fromSub(int rc)
{
    return rc == SUB_OK ? OP_OK : rc == SUB_DUPLICATE ? OP_DUPLICATE :
           rc == SUB_NOT_FOUND ? OP_NOT_FOUND : OP_INVALID;
}

OpResult opSubInsert(Database *db, const TSubscriber *r)
{
    if (!usable(db)) return OP_ERROR;
    return finish(db, fromSub(Sub_Insert(&db->subs, r)));
}

OpResult opSubUpdate(Database *db, const TSubscriber *r)
{
    if (!usable(db)) return OP_ERROR;
    return finish(db, fromSub(Sub_Update(&db->subs, r)));
}

OpResult opSubDelete(Database *db, const char phone[PHONE_LEN])
{
    TSubscriber s;
    int *ids, n;
    bool ongoing;
    if (!usable(db)) return OP_ERROR;
    if (phone == NULL) return OP_INVALID;
    if (Sub_Find(&db->subs, phone, &s) != SUB_OK) return OP_NOT_FOUND;
    if (!callsOf(db, phone, &ids, &n, &ongoing)) return OP_ERROR;
    OpResult r = ongoing ? OP_REFUSED : OP_OK;
    for (int i = 0; i < n && r == OP_OK; i++)
        if (!CommunicationsPurge(&db->comm, ids[i], phone)) r = OP_ERROR;
    free(ids);
    if (r == OP_OK) r = fromSub(Sub_Delete(&db->subs, phone));
    return finish(db, r);
}

OpResult opCommStart(Database *db, const char phone[PHONE_LEN], const char *start, int *comID)
{
    TSubscriber s;
    int n;
    bool ongoing;
    if (!usable(db)) return OP_ERROR;
    if (phone == NULL || CompareDateTime(start, NULL) <= 0) return OP_INVALID;
    if (Sub_Find(&db->subs, phone, &s) != SUB_OK) return OP_NOT_FOUND;
    if (!callsOf(db, phone, NULL, &n, &ongoing)) return OP_ERROR;
    if (ongoing) return OP_REFUSED;
    int id = CommunicationsInsert(&db->comm, phone, start);
    OpResult r = finish(db, id < 0 ? OP_ERROR : OP_OK);
    if (r == OP_OK && comID) *comID = id;
    return r;
}

OpResult opSubBulkLoad(Database *db, const TSubscriber *recs, int count, double loadFactor)
{
    if (!usable(db)) return OP_ERROR;
    if (GetHeader(&db->subs.data).recordCount != 0) return OP_REFUSED;
    return finish(db, fromSub(Sub_BulkLoad(&db->subs, recs, count, loadFactor)));
}

typedef struct { const char *phone; int pos; } TBatchRef;

static int batchCmp(const void *a, const void *b)
{
    const TBatchRef *x = a, *y = b;
    int c = memcmp(x->phone, y->phone, PHONE_LEN);
    return c ? c : (x->pos > y->pos) - (x->pos < y->pos);
}

/* merges the sorted batch with the subscriber scan, which is in phone order */
typedef struct { const TBatchRef *ref; int n, i; bool missing; } TMatch;

static void matchPhone(const TSubscriber *s, void *ctx)
{
    TMatch *m = ctx;
    while (m->i < m->n) {
        int c = memcmp(m->ref[m->i].phone, s->phone, PHONE_LEN);
        if (c > 0) return;
        if (c < 0) m->missing = true;
        m->i++;
    }
}

OpResult opCommBulkLoad(Database *db, const TCommRecord *recs, int count, double loadFactor)
{
    if (!usable(db)) return OP_ERROR;
    if (count < 0 || (count > 0 && recs == NULL) || !(loadFactor > 0.0 && loadFactor <= 1.0))
        return OP_INVALID;
    if (!CommunicationsIsEmpty(&db->comm)) return OP_REFUSED;
    for (int i = 0; i < count; i++)
        if (!CommunicationsValidRecord(&recs[i])) return OP_INVALID;
    if (count == 0) return OP_OK;

    TBatchRef *ref = malloc((size_t)count * sizeof *ref);
    if (ref == NULL) return OP_ERROR;
    for (int i = 0; i < count; i++) ref[i] = (TBatchRef){ recs[i].phoneNum, i };
    qsort(ref, (size_t)count, sizeof *ref, batchCmp);

    OpResult r = OP_OK;
    for (int i = 0; i + 1 < count && r == OP_OK; i++)   /* 'O' only as a phone's last */
        if (recs[ref[i].pos].status == 'O' &&
            memcmp(ref[i].phone, ref[i + 1].phone, PHONE_LEN) == 0) r = OP_REFUSED;
    if (r == OP_OK) {                    /* one pass over the subscriber file */
        TMatch m = { ref, count, 0, false };
        Sub_ForEach(&db->subs, matchPhone, &m);
        if (m.missing || m.i < count) r = OP_NOT_FOUND;
    }
    free(ref);
    if (r != OP_OK) return damaged(db) ? OP_ERROR : r;
    bool ok = CommunicationsBulkLoad(&db->comm, recs, count, loadFactor);
    return finish(db, ok ? OP_OK : OP_ERROR);
}

/* Diagnoses a failed end/purge; the extra reads happen on failure only. */
static OpResult whyNot(Database *db, int comID, const char *phone, TCommRecord *rec)
{
    TComKey key;
    TAddress a;
    if (damaged(db)) return OP_ERROR;          /* no extra I/O after a failure */
    memset(&key, 0, sizeof key);
    key.comID = comID;
    memcpy(key.phoneNum, phone, PHONE_LEN);
    if (!Idx2SearchExact(&db->comm.index, key, &a))
        return damaged(db) ? OP_ERROR : OP_NOT_FOUND;
    return CommunicationsReadByAddress(&db->comm, a, rec) ? OP_OK : OP_ERROR;
}

OpResult opCommEnd(Database *db, int comID, const char phone[PHONE_LEN], char status, const char *end)
{
    TCommRecord rec;
    if (!usable(db)) return OP_ERROR;
    if (phone == NULL || (status != 'T' && status != 'D') || CompareDateTime(end, NULL) <= 0)
        return OP_INVALID;
    if (CommunicationsTerminate(&db->comm, comID, phone, status, end))
        return finish(db, OP_OK);
    OpResult r = whyNot(db, comID, phone, &rec);
    if (r != OP_OK) return r;
    if (rec.status != 'O') return OP_REFUSED;
    return CompareDateTime(end, rec.start) < 0 ? OP_INVALID : OP_ERROR;
}

OpResult opCommPurge(Database *db, int comID, const char phone[PHONE_LEN])
{
    TCommRecord rec;
    if (!usable(db)) return OP_ERROR;
    if (phone == NULL) return OP_INVALID;
    if (CommunicationsPurge(&db->comm, comID, phone)) return finish(db, OP_OK);
    OpResult r = whyNot(db, comID, phone, &rec);
    if (r != OP_OK) return r;
    return rec.status == 'O' ? OP_REFUSED : OP_ERROR;
}

OpResult opCommPurgeBefore(Database *db, const char *cutoff, int *purged)
{
    if (!usable(db)) return OP_ERROR;
    if (CompareDateTime(cutoff, NULL) <= 0) return OP_INVALID;
    int n = CommunicationsPurgeBefore(&db->comm, cutoff);
    OpResult r = finish(db, n < 0 ? OP_ERROR : OP_OK);
    if (r == OP_OK && purged) *purged = n;
    return r;
}
