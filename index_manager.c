#include "index_manager.h"

/* ---------------- hooks called by the data files ---------------- */

static void onBlock(void *ctx, int block, const char *first)
{
    Database *db = ctx;
    int rc = first ? idxnum_set(&db->num, (uint32_t)block, first)
                   : idxnum_remove(&db->num, (uint32_t)block);
    if (rc) db->error = 1;
}

static void onCom(void *ctx, const char *phone, int i, int j, int added)
{
    Database *db = ctx;
    RID r = { (uint32_t)i, (uint16_t)j };
    if (added ? bt_insert(&db->comIdx, phone, r) : bt_delete(&db->comIdx, phone, r))
        db->error = 1;
}

static void onCon(void *ctx, const char *phone, int i, int j, int added)
{
    Database *db = ctx;
    RID r = { (uint32_t)i, (uint16_t)j };
    if (added ? bp_insert(&db->conIdx, phone, r) : bp_delete(&db->conIdx, phone, r))
        db->error = 1;
}

/* ---------------- open, rebuild, close ---------------- */

static void pathOf(const Database *db, char *out, const char *file)
{
    snprintf(out, 256, "%s/%s", db->dir, file);
}

static char modeOf(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 'n';
    fclose(f);
    return 'o';
}

static int closeIndexes(Database *db)
{
    if (db->error) {                        /* leave them marked unclean */
        if (db->num.f) db->num.f->damaged = 1;
        if (db->name.f) db->name.f->damaged = 1;
        if (db->comIdx.f) db->comIdx.f->damaged = 1;
        if (db->conIdx.f) db->conIdx.f->damaged = 1;
    }
    int a = idxnum_close(&db->num), b = pb_close(&db->name);
    int c = bt_close(&db->comIdx), d = bp_close(&db->conIdx);
    return !a && !b && !c && !d;
}

static int openIndexes(Database *db, AMMode mode)
{
    char p[256];
    pathOf(db, p, "idx1_num.idx");
    if (idxnum_open(&db->num, p, mode)) return 0;
    pathOf(db, p, "idx1_name.idx");
    if (pb_open(&db->name, p, mode)) return 0;
    pathOf(db, p, "idx2_num.idx");
    if (bt_open(&db->comIdx, p, mode)) return 0;
    pathOf(db, p, "idx4_num.idx");
    return !bp_open(&db->conIdx, p, mode);
}

static int unpackName(const char *p, char *phone, char *name)
{
    int nl = (unsigned char)p[16];
    unsigned short size;
    memcpy(&size, p, 2);
    memcpy(phone, p + 2, PHONE_LEN);
    phone[PHONE_LEN] = '\0';
    memcpy(name, p + 18, nl);
    name[nl] = '\0';
    return size;
}

int dbRebuild(Database *db)
{
    LovBlock sb;
    TnBlock tb;
    Communication c;
    Connection n;
    closeIndexes(db);
    db->error = 0;
    db->rebuilt = 1;
    if (!openIndexes(db, AM_CREATE)) return 0;
    for (int i = db->sub.h.head; i != 0; i = sb.next) {
        if (!lovReadBlock(&db->sub, i, &sb)) return 0;
        onBlock(db, i, sb.data + 2);
        for (int pos = 0; pos < sb.used;) {
            char phone[PHONE_LEN + 1], name[NAME_MAX_LEN + 1];
            pos += unpackName(sb.data + pos, phone, name);
            if (pb_insert(&db->name, name, phone)) db->error = 1;
        }
    }
    for (int i = 1; i <= db->com.h.nbBlocks; i++) {
        if (!tnReadBlock(&db->com, i, &tb)) return 0;
        for (int j = 0; j < tb.nb; j++) {
            memcpy(&c, tb.data + j * (int)sizeof c, sizeof c);
            onCom(db, c.phoneNum, i, j, 1);
        }
    }
    for (int i = 1; i <= db->con.h.nbBlocks; i++) {
        if (!tnReadBlock(&db->con, i, &tb)) return 0;
        for (int j = 0; j < tb.nb; j++) {
            memcpy(&n, tb.data + j * (int)sizeof n, sizeof n);
            onCon(db, n.phoneNum, i, j, 1);
        }
    }
    return !db->error;
}

int dbOpen(Database *db, const char *dir)
{
    char p[256];
    memset(db, 0, sizeof *db);
    if (strlen(dir) >= sizeof db->dir) return 0;
    strcpy(db->dir, dir);

    pathOf(db, p, "subscribers.dat");
    int ok = openLOV(&db->sub, p, modeOf(p));
    pathOf(db, p, "communications.dat");
    ok = ok && openCommunications(&db->com, p, modeOf(p));
    pathOf(db, p, "connections.dat");
    ok = ok && openConnections(&db->con, p, modeOf(p));
    pathOf(db, p, "stations.dat");
    ok = ok && openTOF(&db->sta, p, modeOf(p));
    if (!ok) { dbClose(db); return 0; }

    int clean = openIndexes(db, AM_OPEN) && db->num.f->wasClean && db->name.f->wasClean &&
                db->comIdx.f->wasClean && db->conIdx.f->wasClean;
    if (!clean && !dbRebuild(db)) { db->error = 1; dbClose(db); return 0; }

    db->sub.onBlock = onBlock;
    db->com.onRecord = onCom;
    db->con.onRecord = onCon;
    db->sub.ctx = db->com.ctx = db->con.ctx = db;
    return 1;
}

int dbClose(Database *db)
{
    int ok = closeIndexes(db);
    if (db->sub.f && !closeLOV(&db->sub)) ok = 0;
    if (db->com.f && !closeTnOF(&db->com)) ok = 0;
    if (db->con.f && !closeTnOF(&db->con)) ok = 0;
    if (db->sta.f && !closeTOF(&db->sta)) ok = 0;
    return ok;
}

/* ---------------- subscribers ---------------- */

/* Idx1_num gives the block where the LOVnS search must start */
static void useIndex(Database *db, const char *phone)
{
    int k = idxnum_locate(&db->num, phone);
    db->sub.hint = k < 0 ? 0 : (int)db->num.e[k].block;
    db->sub.hintPrev = k > 0 ? (int)db->num.e[k - 1].block : 0;
}

static int hasPhone(const char *p) { return memchr(p, 0, PHONE_LEN + 1) && strlen(p) == PHONE_LEN; }

int dbSearchSubscriber(Database *db, const char *phone, Subscriber *out)
{
    if (!hasPhone(phone)) return -1;
    useIndex(db, phone);
    int r = searchSubscriber(&db->sub, phone, out);
    db->sub.hint = 0;
    return r;
}

int dbInsertSubscriber(Database *db, const Subscriber *s)
{
    if (!hasPhone(s->phoneNum)) return -1;
    useIndex(db, s->phoneNum);
    int r = insertSubscriber(&db->sub, s);
    db->sub.hint = 0;
    if (r == 1 && pb_insert(&db->name, s->name, s->phoneNum)) db->error = 1;
    return db->error ? -1 : r;
}

int dbUpdateSubscriber(Database *db, const Subscriber *s)
{
    Subscriber old;
    if (!hasPhone(s->phoneNum)) return -1;
    int r = dbSearchSubscriber(db, s->phoneNum, &old);
    if (r != 1) return r;
    useIndex(db, s->phoneNum);
    r = updateSubscriber(&db->sub, s);
    db->sub.hint = 0;
    if (r == 1 && strcmp(old.name, s->name) != 0 &&
        (pb_delete(&db->name, old.name, old.phoneNum) ||
         pb_insert(&db->name, s->name, s->phoneNum)))
        db->error = 1;
    return db->error ? -1 : r;
}

int dbDeleteSubscriber(Database *db, const char *phone)
{
    Subscriber old;
    int r = dbSearchSubscriber(db, phone, &old);
    if (r != 1) return r;
    useIndex(db, phone);
    r = deleteSubscriber(&db->sub, phone);
    db->sub.hint = 0;
    if (r == 1 && pb_delete(&db->name, old.name, old.phoneNum)) db->error = 1;
    return db->error ? -1 : r;
}

/* ---------------- searches through the indexes ---------------- */

int dbSearchName(Database *db, const char *name, int exact, PhoneVisit cb, void *ctx)
{
    return pb_search(&db->name, name, exact, cb, ctx);
}

typedef struct {
    TnFile *file;
    void (*com)(const Communication *, void *);
    void (*con)(const Connection *, void *);
    void *ctx;
} Fetch;

/* Reads the record at the address given by the index */
static void fetch(RID r, void *ctx)
{
    Fetch *f = ctx;
    TnBlock b;
    Communication c;
    Connection n;
    if (!tnReadBlock(f->file, (int)r.block, &b) || r.slot >= b.nb) return;
    if (f->com) {
        memcpy(&c, b.data + r.slot * (int)sizeof c, sizeof c);
        f->com(&c, f->ctx);
    } else if (f->con) {
        memcpy(&n, b.data + r.slot * (int)sizeof n, sizeof n);
        f->con(&n, f->ctx);
    }
}

int dbCommunicationsOf(Database *db, const char *phone,
                       void (*cb)(const Communication *, void *), void *ctx)
{
    Fetch f = { &db->com, cb, NULL, ctx };
    if (!hasPhone(phone)) return -1;
    return bt_search(&db->comIdx, phone, fetch, &f);
}

int dbConnectionsOf(Database *db, const char *phone,
                    void (*cb)(const Connection *, void *), void *ctx)
{
    Fetch f = { &db->con, NULL, cb, ctx };
    if (!hasPhone(phone)) return -1;
    return bp_search(&db->conIdx, phone, fetch, &f);
}

/* ---------------- consistency ---------------- */

int dbCheck(Database *db)
{
    LovBlock sb;
    TnBlock tb;
    int blocks = 0, subs = 0;
    if (db->error || pb_check(&db->name) || bt_check(&db->comIdx) || bp_check(&db->conIdx))
        return 0;
    for (int i = db->sub.h.head; i != 0; i = sb.next, blocks++) {
        if (!lovReadBlock(&db->sub, i, &sb) || blocks >= db->num.n ||
            db->num.e[blocks].block != (uint32_t)i ||
            memcmp(db->num.e[blocks].first, sb.data + 2, PHONE_LEN)) return 0;
        for (int pos = 0; pos < sb.used; subs++) {
            char phone[PHONE_LEN + 1], name[NAME_MAX_LEN + 1];
            pos += unpackName(sb.data + pos, phone, name);
            if (pb_contains(&db->name, name, phone)) return 0;
        }
    }
    if (blocks != db->num.n || subs != db->sub.h.nbRecords ||
        (uint32_t)subs != db->name.f->h[H_NRECORDS] ||
        (uint32_t)db->com.h.nbRecords != db->comIdx.f->h[H_NRECORDS] ||
        (uint32_t)db->con.h.nbRecords != db->conIdx.f->h[H_NRECORDS]) return 0;
    for (int i = 1; i <= db->com.h.nbBlocks; i++) {
        if (!tnReadBlock(&db->com, i, &tb)) return 0;
        for (int j = 0; j < tb.nb; j++) {
            Communication c;
            RID r = { (uint32_t)i, (uint16_t)j };
            memcpy(&c, tb.data + j * (int)sizeof c, sizeof c);
            if (bt_contains(&db->comIdx, c.phoneNum, r)) return 0;
        }
    }
    for (int i = 1; i <= db->con.h.nbBlocks; i++) {
        if (!tnReadBlock(&db->con, i, &tb)) return 0;
        for (int j = 0; j < tb.nb; j++) {
            Connection n;
            RID r = { (uint32_t)i, (uint16_t)j };
            memcpy(&n, tb.data + j * (int)sizeof n, sizeof n);
            if (bp_contains(&db->conIdx, n.phoneNum, r)) return 0;
        }
    }
    return 1;
}
