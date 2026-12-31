#define _POSIX_C_SOURCE 200809L   /* fork */
#include "database.h"
#include <assert.h>
#include <string.h>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <stdlib.h>

static TSubscriber make(int i)
{
    TSubscriber r;
    char phone[32];
    memset(&r, 0, sizeof r);
    snprintf(phone, sizeof phone, "05%08d", i);
    memcpy(r.phone, phone, PHONE_LEN);
    snprintf(r.name, sizeof r.name, "%s %d", i % 2 ? "Amine" : "Amira", i);
    strcpy(r.address, "Alger");
    return r;
}

static void count(const char *p, void *c) { (void)p; ++*(int *)c; }

static void rules(void)
{
    Database db;
    int id, id2, n = 0;
    assert(dbOpen(&db, "tdb", 'N') == OP_OK);
    TSubscriber a = make(1), b = make(2), ghost = make(99);
    assert(opSubInsert(&db, &a) == OP_OK && opSubInsert(&db, &b) == OP_OK);
    assert(opSubInsert(&db, &a) == OP_DUPLICATE);
    assert(opCommStart(&db, ghost.phone, "01-01-2027 10:00:00", &id) == OP_NOT_FOUND);
    assert(opCommStart(&db, a.phone, "30-02-2027 10:00:00", &id) == OP_INVALID);
    assert(opCommStart(&db, a.phone, "01-01-2027 10:00:00", &id) == OP_OK);
    assert(opCommStart(&db, a.phone, "01-01-2027 10:01:00", &id2) == OP_REFUSED);
    assert(opSubDelete(&db, a.phone) == OP_REFUSED);
    assert(opCommPurge(&db, id, a.phone) == OP_REFUSED);
    assert(opCommEnd(&db, 999, a.phone, 'T', "01-01-2027 11:00:00") == OP_NOT_FOUND);
    assert(opCommEnd(&db, id, a.phone, 'T', "01-01-2027 09:00:00") == OP_INVALID);
    assert(opCommEnd(&db, id, a.phone, 'T', "01-01-2027 11:00:00") == OP_OK);
    assert(opCommEnd(&db, id, a.phone, 'D', "01-01-2027 11:00:00") == OP_REFUSED);
    assert(opCommStart(&db, b.phone, "01-01-2027 10:00:00", &id2) == OP_OK);
    assert(NameIdx_SearchPrefix(&db.subs.names, "ami", count, &n) == 2);
    assert(NameIdx_SearchPrefix(&db.subs.names, "AMIN", count, &n) == 1);
    assert(NameIdx_Search(&db.subs.names, "ami", count, &n) == 0);
    assert(dbCheck(&db));
    /* history, then an ongoing call: found from the newest record alone */
    int id3;
    assert(opCommStart(&db, a.phone, "02-01-2027 10:00:00", &id3) == OP_OK);
    assert(opCommStart(&db, a.phone, "02-01-2027 10:01:00", &id3) == OP_REFUSED);
    assert(opSubDelete(&db, a.phone) == OP_REFUSED);
    assert(opCommEnd(&db, id3, a.phone, 'T', "02-01-2027 11:00:00") == OP_OK);
    assert(dbCheck(&db));
    assert(opSubDelete(&db, a.phone) == OP_OK);             /* cascades */
    assert(GetHeader(&db.comm.data).deletedCount == 2 && dbCheck(&db));
    assert(dbClose(&db) == OP_OK);
    assert(dbOpen(&db, "tdb", 'O') == OP_OK && !db.rebuilt && dbCheck(&db));
    assert(dbClose(&db) == OP_OK);
    puts("rules: ok");
}

#ifndef _WIN32
/* child modifies the database and dies without closing; parent reopens */
static void crash(void)
{
    Database db;
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        assert(dbOpen(&db, "tdb", 'N') == OP_OK);
        for (int i = 0; i < 3000; i++) {
            TSubscriber r = make(i);
            int id;
            assert(opSubInsert(&db, &r) == OP_OK);
            assert(opCommStart(&db, r.phone, "01-01-2027 10:00:00", &id) == OP_OK);
            if (i % 3 == 0) {
                assert(opCommEnd(&db, id, r.phone, 'D', "01-01-2027 11:00:00") == OP_OK);
                if (i % 6 == 0) assert(opSubDelete(&db, r.phone) == OP_OK);
            }
        }
        _exit(0);                                   /* no dbClose */
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && status == 0);
    assert(dbOpen(&db, "tdb", 'O') == OP_OK && db.rebuilt);
    assert(GetHeader(&db.subs.data).recordCount == 2500);
    assert(GetHeader(&db.comm.data).recordCount == 3000);
    assert(GetHeader(&db.comm.data).deletedCount == 500);
    assert(dbCheck(&db));
    assert(dbClose(&db) == OP_OK);
    assert(dbOpen(&db, "tdb", 'O') == OP_OK && !db.rebuilt);
    assert(dbClose(&db) == OP_OK);
    assert(remove("tdb.cix") == 0);                  /* lost index: rebuilt */
    assert(dbOpen(&db, "tdb", 'O') == OP_OK && db.rebuilt && dbCheck(&db));
    assert(dbClose(&db) == OP_OK);
    puts("crash recovery: ok");
}
#endif

static void bulkLoads(void)
{
    enum { NS = 2000, NC = 5000 };
    static TSubscriber subs[NS];
    static TCommRecord recs[NC];
    Database db;
    for (int i = 0; i < NS; i++) subs[i] = make(i);
    memset(recs, 0, sizeof recs);
    for (int i = 0; i < NC; i++) {
        memcpy(recs[i].phoneNum, subs[i % NS].phone, PHONE_LEN);
        strcpy(recs[i].start, "01-01-2027 10:00:00");
        strcpy(recs[i].end, "01-01-2027 11:00:00");
        recs[i].status = i >= NC - 100 ? 'O' : 'T';
        if (recs[i].status == 'O') memset(recs[i].end, 0, sizeof recs[i].end);
    }
    assert(dbOpen(&db, "tdb", 'N') == OP_OK);
    assert(opCommBulkLoad(&db, recs, NC, 0.75) == OP_NOT_FOUND);
    assert(opSubBulkLoad(&db, subs, NS, 0.75) == OP_OK);
    assert(opSubBulkLoad(&db, subs, NS, 0.75) == OP_REFUSED);
    TCommRecord good = recs[7];
    memcpy(recs[7].phoneNum, "0599999999", PHONE_LEN);
    assert(opCommBulkLoad(&db, recs, NC, 0.75) == OP_NOT_FOUND);
    recs[7] = good;
    recs[7].status = 'O';                       /* followed by later calls */
    memset(recs[7].end, 0, sizeof recs[7].end);
    assert(opCommBulkLoad(&db, recs, NC, 0.75) == OP_REFUSED);
    recs[7] = good;
    good = recs[NC - 2];
    memcpy(recs[NC - 2].phoneNum, recs[NC - 1].phoneNum, PHONE_LEN);  /* two 'O' */
    assert(opCommBulkLoad(&db, recs, NC, 0.75) == OP_REFUSED);
    recs[NC - 2] = good;
    assert(opCommBulkLoad(&db, recs, NC, 2.0) == OP_INVALID);
    assert(CommunicationsIsEmpty(&db.comm));
    assert(opCommBulkLoad(&db, recs, NC, 0.75) == OP_OK);
    assert(opCommBulkLoad(&db, recs, NC, 0.75) == OP_REFUSED);
    assert(dbCheck(&db));
    int id;
    assert(opCommStart(&db, recs[NC - 1].phoneNum, "02-01-2027 00:00:00", &id) == OP_REFUSED);
    assert(dbClose(&db) == OP_OK);

    /* drained subscriber file can be bulk loaded again */
    assert(dbOpen(&db, "tdb", 'N') == OP_OK);
    for (int i = 0; i < 100; i++) assert(opSubInsert(&db, &subs[i]) == OP_OK);
    for (int i = 0; i < 100; i++) assert(opSubDelete(&db, subs[i].phone) == OP_OK);
    assert(opSubBulkLoad(&db, subs, NS, 0.75) == OP_OK && dbCheck(&db));
    db.comm.index.damaged = true;
    assert(opCommBulkLoad(&db, recs, NC, 0.75) == OP_ERROR);
    assert(opSubBulkLoad(&db, subs, NS, 0.75) == OP_ERROR);
    assert(dbClose(&db) == OP_ERROR);

    /* dirty open: .cix rebuilt by bulk load, without reading a single .cix block */
    assert(dbOpen(&db, "tdb", 'O') == OP_OK && opCommBulkLoad(&db, recs, NC, 0.75) == OP_OK);
    assert(dbClose(&db) == OP_OK);
    assert(remove("tdb.cix") == 0);
    TIOSnapshot s = IOSnapshotStart();
    assert(dbOpen(&db, "tdb", 'O') == OP_OK && db.rebuilt);
    long rd, wr;
    IOSnapshotDelta(s, &rd, &wr);
    /* .dat is scanned twice (Idx1_num, Idx1_name), .com once */
    assert(rd == 2 * GetHeader(&db.subs.data).activeBlocks + GetHeader(&db.comm.data).activeBlocks);
    assert(wr == GetHeader(&db.subs.names).activeBlocks + GetHeader(&db.comm.index).activeBlocks);
    assert(dbCheck(&db));
    assert(dbClose(&db) == OP_OK);
    puts("bulk loads: ok");
}

static void moreOps(void)
{
    Database db;
    int id, n = -5;
    assert(dbOpen(&db, "tdb", 'N') == OP_OK);
    TSubscriber s[2] = { make(1), make(1) };
    assert(opSubInsert(&db, &s[0]) == OP_OK && opSubDelete(&db, s[0].phone) == OP_OK);
    FileHeader before = GetHeader(&db.subs.data);        /* drained file */
    assert(opSubBulkLoad(&db, s, 2, 0.75) == OP_DUPLICATE);
    assert(opSubBulkLoad(&db, s, 1, 0.0) == OP_INVALID);
    FileHeader after = GetHeader(&db.subs.data);         /* rejected: untouched */
    assert(after.lastBlockNum == before.lastBlockNum && after.freeListHead == before.freeListHead);
    assert(opSubBulkLoad(&db, s, 1, 0.75) == OP_OK);
    assert(opSubDelete(&db, make(9).phone) == OP_NOT_FOUND);
    TSubscriber u = make(1);
    strcpy(u.name, "Renamed");
    u.balance = 7;
    assert(opSubUpdate(&db, &u) == OP_OK);
    assert(opCommStart(&db, u.phone, "01-01-2026 10:00:00", &id) == OP_OK);
    assert(opCommEnd(&db, id, u.phone, 'T', "01-01-2026 11:00:00") == OP_OK);
    assert(opCommPurgeBefore(&db, "bad", &n) == OP_INVALID && n == -5);
    assert(opCommPurgeBefore(&db, "01-01-2027 00:00:00", &n) == OP_OK && n == 1);
    assert(dbCheck(&db) && dbClose(&db) == OP_OK);
    puts("more operations: ok");
}

/* a failed physical write must keep the database marked dirty */
static void failedWrite(void)
{
    Database db;
    assert(dbOpen(&db, "tdb", 'O') == OP_OK);
    TSubscriber r = make(5000);
    int id;
    assert(opSubInsert(&db, &r) == OP_OK);
    assert(freopen("tdb.cix", "rb", db.comm.index.stream) != NULL);
    assert(opCommStart(&db, r.phone, "01-01-2027 10:00:00", &id) == OP_ERROR);
    assert(opSubInsert(&db, &r) == OP_ERROR);
    assert(dbClose(&db) == OP_ERROR);
    assert(dbOpen(&db, "tdb", 'O') == OP_OK && db.rebuilt && dbCheck(&db));
    assert(dbClose(&db) == OP_OK);
    puts("failed write: ok");
}

/* an unreadable data file must be reported without deleting any index */
static void unreadable(void)
{
    Database db;
    assert(dbOpen(&db, "tdb", 'N') == OP_OK && dbClose(&db) == OP_OK);
    FILE *f = fopen("tdb.com", "wb");               /* truncated: no header */
    assert(f);
    fclose(f);
    assert(dbOpen(&db, "tdb", 'O') == OP_ERROR);
    const char *kept[] = {"tdb.nam", "tdb.num", "tdb.cix"};
    for (int i = 0; i < 3; i++) {
        assert((f = fopen(kept[i], "rb")) != NULL);
        fclose(f);
    }
    puts("unreadable data file: ok");
}

int main(void)
{
    rules();
#ifndef _WIN32
    crash();
#endif
    bulkLoads();
    moreOps();
    failedWrite();
    unreadable();
    const char *e[] = {".dat", ".nam", ".num", ".com", ".cix"};
    for (int i = 0; i < 5; i++) { char p[32]; snprintf(p, sizeof p, "tdb%s", e[i]); remove(p); }
    return 0;
}
