/* Runtime tests for Communications (TnOF) + Idx2_num (classic B-tree).
 * Previously only compiled/linked for symbol clashes -- never exercised. */
#include "communications.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DATFILE "testcomm.dat"
#define IDXFILE "testcomm.idx"

/* ------------------------------------------------------------------
 * Idx2_num invariant checker, built only from the public TNodeIdx2
 * layout in idx2_num.h (no access to idx2_num.c internals needed):
 * sorted keys, min/max fan-out (root exempted from the min), uniform
 * leaf depth, and total key count matching the header.
 * ------------------------------------------------------------------ */
typedef struct { int count, leafDepth, hasLeafDepth; } TIdxCheckCtx;

static void checkNode(TFile *idx, int blk, int depth, int isRoot,
                      const TComKey *lo, const TComKey *hi, TIdxCheckCtx *c)
{
    TNodeIdx2 n;
    assert(ReadBlock(idx, blk, &n));
    int leaf = (n.children[0] == NULL_BLOCK);

    if (!leaf) assert(n.nb >= 1);               /* an internal node always has >=1 key */
    if (!isRoot) assert(n.nb >= IDX2_MIN_KEYS); /* non-root: B-tree minimum occupancy */
    assert(n.nb <= IDX2_MAX_KEYS);

    for (int i = 1; i < n.nb; i++)
        assert(Idx2CompareKeys(n.entries[i - 1].key, n.entries[i].key) < 0);

    for (int i = 0; i < n.nb; i++) {
        if (lo) assert(Idx2CompareKeys(n.entries[i].key, *lo) > 0);
        if (hi) assert(Idx2CompareKeys(n.entries[i].key, *hi) < 0);
    }
    c->count += n.nb;
    if (leaf) {
        for (int i = 0; i < IDX2_MAX_CHILDREN; i++) assert(n.children[i] == NULL_BLOCK);
        if (!c->hasLeafDepth) { c->leafDepth = depth; c->hasLeafDepth = 1; }
        else assert(c->leafDepth == depth);     /* every leaf at the same depth */
    } else {
        for (int i = 0; i <= n.nb; i++)
            checkNode(idx, n.children[i], depth + 1, 0,
                      i == 0 ? lo : &n.entries[i - 1].key,
                      i == n.nb ? hi : &n.entries[i].key, c);
    }
}

/* Returns live key count; *outHeight (optional) gets the leaf depth (1 = root is a leaf). */
static int Idx2_Check(TFile *idx, int *outHeight)
{
    FileHeader h = GetHeader(idx);
    TIdxCheckCtx c = {0, 0, 0};
    if (h.rootBlockNum != NULL_BLOCK) checkNode(idx, h.rootBlockNum, 1, 1, NULL, NULL, &c);
    if (outHeight) *outHeight = c.hasLeafDepth ? c.leafDepth : 0;
    assert(c.count == h.recordCount);
    return c.count;
}

/* ------------------------------------------------------------------ */

static void makeKey(TComKey *k, int comID, const char phone[10])
{
    memset(k, 0, sizeof *k);
    k->comID = comID;
    memcpy(k->phoneNum, phone, 10);
}

static void cleanFiles(void) { remove(DATFILE); remove(IDXFILE); }

/* ---- 1. open/create/close/reopen persistence ---- */
static void test_persistence(void)
{
    TCommunicationsModule m;
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    int id1 = CommunicationsInsert(&m, "0500000001", "01-01-2027 10:00:00");
    int id2 = CommunicationsInsert(&m, "0500000002", "01-01-2027 10:05:00");
    assert(id1 == 1 && id2 == 2);
    assert(CommunicationsTerminate(&m, id1, "0500000001", 'T', "01-01-2027 10:30:00"));
    assert(CommunicationsPurge(&m, id1, "0500000001"));

    FileHeader hBefore = GetHeader(&m.data);
    CommunicationsClose(&m);

    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    FileHeader hAfter = GetHeader(&m.data);
    assert(hAfter.recordCount == hBefore.recordCount);
    assert(hAfter.deletedCount == hBefore.deletedCount && hAfter.deletedCount == 1);
    assert(hAfter.activeBlocks == hBefore.activeBlocks);

    /* id1 purged: no longer findable; id2 still is */
    TComKey k1, k2;
    makeKey(&k1, id1, "0500000001");
    makeKey(&k2, id2, "0500000002");
    TAddress addr;
    assert(!Idx2SearchExact(&m.index, k1, &addr));
    assert(Idx2SearchExact(&m.index, k2, &addr));

    Idx2_Check(&m.index, NULL);
    CommunicationsClose(&m);
    cleanFiles();
    puts("test_persistence: ok");
}

/* ---- 2. multi-block inserts, deep enough to force root + internal splits ---- */
#define BULK_N 20000
static void test_bulk_insert_and_terminate(void)
{
    TCommunicationsModule m;
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));

    for (int i = 0; i < BULK_N; i++) {
        char phone[16];
        snprintf(phone, sizeof phone, "05%08d", i);
        int id = CommunicationsInsert(&m, phone, "01-01-2027 00:00:00");
        assert(id == i + 1);
        if (i % 1000 == 0) Idx2_Check(&m.index, NULL); /* > COMM_RECORDS_PER_BLOCK(73): forces multi-block */
    }
    int height;
    int count = Idx2_Check(&m.index, &height);
    assert(count == BULK_N);
    assert(height >= 2); /* 20000 keys / ~146 fan-out comfortably forces height >= 2-3 */

    /* terminate every third one, both 'T' and 'D' */
    for (int i = 0; i < BULK_N; i += 3) {
        char phone[16];
        snprintf(phone, sizeof phone, "05%08d", i);
        char status = (i % 2 == 0) ? 'T' : 'D';
        assert(CommunicationsTerminate(&m, i + 1, phone, status, "01-01-2027 01:00:00"));
    }
    /* reject: bad status, already-terminated, unknown id */
    assert(!CommunicationsTerminate(&m, 1, "0500000000", 'X', "01-01-2027 01:00:00"));
    assert(!CommunicationsTerminate(&m, 1, "0500000000", 'T', "01-01-2027 01:00:00")); /* already T */
    assert(!CommunicationsTerminate(&m, BULK_N + 999, "0599999999", 'T', "01-01-2027 01:00:00"));

    CommunicationsClose(&m);
    cleanFiles();
    printf("test_bulk_insert_and_terminate: ok (%d entries, height %d)\n", count, height);
}

/* ---- 3. purge edge cases ---- */
static void test_purge_rules(void)
{
    TCommunicationsModule m;
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));

    int ongoing = CommunicationsInsert(&m, "0511111111", "01-01-2027 00:00:00");
    int terminated = CommunicationsInsert(&m, "0522222222", "01-01-2027 00:00:00");
    assert(CommunicationsTerminate(&m, terminated, "0522222222", 'T', "01-01-2027 01:00:00"));

    assert(!CommunicationsPurge(&m, ongoing, "0511111111"));       /* still 'O': refused */
    assert(CommunicationsPurge(&m, terminated, "0522222222"));     /* terminated: ok */
    assert(!CommunicationsPurge(&m, terminated, "0522222222"));    /* already purged: refused */
    assert(!CommunicationsPurge(&m, 999999, "0590000000"));        /* missing key: refused */

    assert(GetHeader(&m.data).deletedCount == 1);
    Idx2_Check(&m.index, NULL);
    CommunicationsClose(&m);
    cleanFiles();
    puts("test_purge_rules: ok");
}

/* ---- 4. CommunicationsFindAllByPhone: 0 / 1 / >200 entries for one phone ---- */
static void test_find_all_by_phone(void)
{
    TCommunicationsModule m;
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));

    const char zero[10 + 1] = "0500000000";
    const char one[10 + 1]  = "0511111111";
    const char many[10 + 1] = "0522222222";

    CommunicationsInsert(&m, one, "01-01-2027 00:00:00");
    for (int i = 0; i < 250; i++)
        CommunicationsInsert(&m, many, "01-01-2027 00:00:00"); /* spans several Idx2_num nodes */

    TAddress *addrs;
    int cnt;

    addrs = (TAddress *)&cnt;
    cnt = 99;
    assert(!CommunicationsFindAllByPhone(&m, zero, &addrs, &cnt)); /* 0 matches */
    assert(cnt == 0 && addrs == NULL);

    assert(CommunicationsFindAllByPhone(&m, one, &addrs, &cnt));
    assert(cnt == 1);
    free(addrs);

    assert(CommunicationsFindAllByPhone(&m, many, &addrs, &cnt));
    assert(cnt == 250);
    free(addrs); /* run under ASan to confirm no leak / double free */

    Idx2_Check(&m.index, NULL);
    CommunicationsClose(&m);
    cleanFiles();
    puts("test_find_all_by_phone: ok");
}

/* ---- 5. heavy churn: borrows, merges, predecessor/successor replacement,
 * root shrink, absent-key deletes that still merge children ---- */
#define CHURN_UNIVERSE 4000
static char g_phone[CHURN_UNIVERSE][16]; /* oversized vs. the 11 bytes actually
    needed, purely to keep gcc's -Wformat-truncation quiet about %08d's
    theoretical int range -- i never exceeds CHURN_UNIVERSE (4 digits) */
static int  g_id[CHURN_UNIVERSE];
static int  g_present[CHURN_UNIVERSE];

static void test_heavy_churn(void)
{
    TCommunicationsModule m;
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    memset(g_present, 0, sizeof g_present);
    srand(42);

    for (int i = 0; i < CHURN_UNIVERSE; i++)
        snprintf(g_phone[i], sizeof g_phone[i], "06%08d", i);

    int liveCount = 0;
    for (int op = 0; op < 60000; op++) {
        int id = rand() % CHURN_UNIVERSE;
        int phase = op * 3 / 60000; /* grow, mix, shrink */
        int insertChance = phase == 0 ? 85 : phase == 1 ? 45 : 10;

        if (rand() % 100 < insertChance) {
            if (!g_present[id]) {
                int comID = CommunicationsInsert(&m, g_phone[id], "01-01-2027 00:00:00");
                assert(comID > 0);
                g_id[id] = comID;
                g_present[id] = 1;
                liveCount++;
            }
        } else if (g_present[id]) {
            /* purge requires a non-'O' status first */
            assert(CommunicationsTerminate(&m, g_id[id], g_phone[id], 'T', "01-01-2027 01:00:00"));
            assert(CommunicationsPurge(&m, g_id[id], g_phone[id]));
            g_present[id] = 0;
            liveCount--;
        } else {
            /* absent-key delete path: exercises Idx2Delete on a miss,
             * which can still merge the root's children on the way down */
            TComKey miss;
            makeKey(&miss, 999999999, g_phone[id]);
            assert(!Idx2Delete(&m.index, miss));
        }
        if (op % 500 == 0) assert(Idx2_Check(&m.index, NULL) == liveCount);
    }
    assert(Idx2_Check(&m.index, NULL) == liveCount);

    /* drain everything */
    for (int id = 0; id < CHURN_UNIVERSE; id++) {
        if (!g_present[id]) continue;
        assert(CommunicationsTerminate(&m, g_id[id], g_phone[id], 'D', "01-01-2027 01:00:00"));
        assert(CommunicationsPurge(&m, g_id[id], g_phone[id]));
    }
    int finalCount = Idx2_Check(&m.index, NULL);
    assert(finalCount == 0);

    CommunicationsClose(&m);
    cleanFiles();
    printf("test_heavy_churn: ok (final live keys %d)\n", finalCount);
}

/* ---- 7. CommunicationsPurgeBefore (helpers) ---- */
#define CUTOFF "01-01-2027 00:00:00"

/* Purges, checking the result and (if >= 0) the total write count. */
static void purgeExpect(TCommunicationsModule *m, const char *cutoff, int want, long wantWrites)
{
    TIOSnapshot s = IOSnapshotStart();
    int got = CommunicationsPurgeBefore(m, cutoff);
    long reads, writes;
    IOSnapshotDelta(s, &reads, &writes);
    assert(got == want);
    if (wantWrites >= 0) assert(writes == wantWrites);
    if (want < 0) assert(reads == 0);
}

/* ---- 6. CompareDateTime, stricter date check, NULL guards ---- */
static void test_dates_and_guards(void)
{
    assert(CompareDateTime("31-12-2026 23:59:59", "01-01-2027 00:00:00") < 0); /* year */
    assert(CompareDateTime("01-02-2027 00:00:00", "31-01-2027 00:00:00") > 0); /* month */
    assert(CompareDateTime("05-05-2027 10:00:00", "05-05-2027 10:00:00") == 0);
    assert(CompareDateTime("05-05-2027 10:00:01", "05-05-2027 10:00:00") > 0);
    assert(CompareDateTime(NULL, "05-05-2027 10:00:00") < 0);

    const char *ok = "05-05-2027 10:00:00";
    assert(CompareDateTime(ok, NULL) > 0);
    assert(CompareDateTime(NULL, NULL) == 0);
    assert(CompareDateTime("bad", "also-bad") == 0);
    assert(CompareDateTime(ok, "00-05-2027 10:00:00") > 0); /* day 00 */
    assert(CompareDateTime(ok, "05-00-2027 10:00:00") > 0); /* month 00 */
    assert(CompareDateTime(ok, "05-05-2027 24:00:00") > 0); /* hour 24 */

    TCommunicationsModule m;
    TCommRecord rec;
    TAddress addr = {1, 0};
    cleanFiles();
    assert(!CommunicationsOpen(NULL, DATFILE, IDXFILE));
    CommunicationsClose(NULL);
    assert(!CommunicationsReadByAddress(NULL, addr, &rec));
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    assert(!CommunicationsReadByAddress(&m, addr, NULL));
    assert(CommunicationsInsert(&m, "0500000001", " 1-01-2027 00:00:00") == -1);
    assert(CommunicationsInsert(&m, "0500000001", "+1-01-2027 00:00:00") == -1);
    assert(CommunicationsInsert(&m, "0500000001", "01-01-2027 00:00") == -1);
    assert(CommunicationsInsert(&m, "0500000001", "01-01-2027 00:00:00 ") == -1);
    /* index closed on its own, then the whole module */
    int id = CommunicationsInsert(&m, "0500000001", "01-01-2026 00:00:00");
    assert(CommunicationsTerminate(&m, id, "0500000001", 'T', "01-06-2026 00:00:00"));
    TComKey key;
    makeKey(&key, id, "0500000001");
    CloseFile(&m.index);
    purgeExpect(&m, CUTOFF, -1, 0);
    assert(!Idx2Delete(&m.index, key));
    assert(!CommunicationsPurge(&m, id, "0500000001"));
    CommunicationsClose(&m);
    purgeExpect(&m, CUTOFF, -1, 0);
    cleanFiles();
    puts("test_dates_and_guards: ok");
}

static void endCall(TCommunicationsModule *m, int id, char status, const char *end)
{
    assert(CommunicationsTerminate(m, id, "0500000001", status, end));
}

static int isPurged(TCommunicationsModule *m, int id)
{
    TAddress a = {(id - 1) / COMM_RECORDS_PER_BLOCK + 1, (id - 1) % COMM_RECORDS_PER_BLOCK};
    TCommRecord r;
    assert(CommunicationsReadByAddress(m, a, &r) && r.comID == id);
    return r.deleted;
}

static void test_purge_before(void)
{
    TCommunicationsModule m;
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));

    TIOSnapshot s = IOSnapshotStart();
    purgeExpect(&m, CUTOFF, 0, 0);               /* empty file */
    long reads;
    IOSnapshotDelta(s, &reads, NULL);
    assert(reads == 0);
    purgeExpect(&m, NULL, -1, 0);
    purgeExpect(&m, "garbage", -1, 0);
    purgeExpect(NULL, CUTOFF, -1, 0);

    /* 100 records: block 1 is mixed, block 2 stays untouched. 100 keys fit in
     * one index leaf, so each Idx2Delete costs exactly one write. */
    for (int i = 0; i < 100; i++)
        assert(CommunicationsInsert(&m, "0500000001", "01-01-2026 00:00:00") == i + 1);
    endCall(&m, 1, 'T', "31-12-2026 23:59:59");  /* purge: year boundary */
    endCall(&m, 2, 'D', "30-11-2026 12:00:00");  /* purge */
    endCall(&m, 3, 'T', "15-06-2026 12:00:00");  /* purge */
    endCall(&m, 4, 'T', CUTOFF);                 /* equal: kept */
    endCall(&m, 5, 'D', "01-02-2027 00:00:00");  /* after: kept */
    purgeExpect(&m, CUTOFF, 3, 1 + 3);           /* 1 data write + 3 index writes */
    for (int id = 1; id <= 100; id++) assert(isPurged(&m, id) == (id <= 3)); /* 'O' kept */
    assert(GetHeader(&m.data).recordCount == 100);
    assert(GetHeader(&m.data).deletedCount == 3);
    purgeExpect(&m, CUTOFF, 0, 0);               /* second pass */
    assert(Idx2_Check(&m.index, NULL) == 97);

    /* month boundary: 31 Jan is before 1 Feb, although "31" > "01" */
    endCall(&m, 6, 'T', "31-01-2027 23:59:59");
    purgeExpect(&m, "01-02-2027 00:00:00", 2, 1 + 2);  /* ids 4 and 6; 5 is equal */
    assert(isPurged(&m, 4) && isPurged(&m, 6) && !isPurged(&m, 5));
    CommunicationsClose(&m);
    cleanFiles();

    /* multi-block data, multi-node index, then reopen */
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    for (int i = 0; i < 1000; i++)
        assert(CommunicationsInsert(&m, "0500000001", "01-01-2026 00:00:00") == i + 1);
    for (int id = 1; id <= 1000; id += 2)
        endCall(&m, id, id % 4 == 1 ? 'T' : 'D', "01-06-2026 00:00:00");
    purgeExpect(&m, CUTOFF, 500, -1);
    assert(Idx2_Check(&m.index, NULL) == 500);
    CommunicationsClose(&m);

    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    assert(GetHeader(&m.data).recordCount == 1000);
    assert(GetHeader(&m.data).deletedCount == 500);
    for (int id = 1; id <= 1000; id++) assert(isPurged(&m, id) == (id % 2));
    assert(Idx2_Check(&m.index, NULL) == 500);
    purgeExpect(&m, CUTOFF, 0, 0);
    CommunicationsClose(&m);
    cleanFiles();
    puts("test_purge_before: ok");
}

/* ---- 8. end >= start, real calendar dates, comID independent of recordCount ---- */
static void test_date_rules_and_ids(void)
{
    TCommunicationsModule m;
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    const char *p = "0500000001";
    assert(CommunicationsInsert(&m, p, "30-02-2027 00:00:00") == -1);
    assert(CommunicationsInsert(&m, p, "31-04-2027 00:00:00") == -1);
    assert(CommunicationsInsert(&m, p, "29-02-2027 00:00:00") == -1);
    assert(CommunicationsInsert(&m, p, "01-01-0000 00:00:00") == -1);
    int id = CommunicationsInsert(&m, p, "29-02-2028 10:00:00");
    assert(id == 1);
    assert(!CommunicationsTerminate(&m, id, p, 'T', "29-02-2028 09:59:59"));
    assert(CommunicationsTerminate(&m, id, p, 'T', "29-02-2028 10:00:00"));
    FileHeader h = GetHeader(&m.data);
    h.lastID = 500;                             /* as after a compaction */
    SetHeader(&m.data, h, false);
    assert(CommunicationsInsert(&m, p, "01-03-2028 00:00:00") == 501);
    CommunicationsClose(&m);
    cleanFiles();
    puts("test_date_rules_and_ids: ok");
}

/* ---- 9. Idx2BulkLoad and CommunicationsBulkLoad ---- */
static void ioSince(TIOSnapshot s, long wantReads, long wantWrites)
{
    long rd, wr;
    IOSnapshotDelta(s, &rd, &wr);
    assert(rd == wantReads && wr == wantWrites);
}

static TComEntry *makeEntries(int n)
{
    TComEntry *e = calloc((size_t)n + 1, sizeof *e);
    assert(e);
    for (int i = 0; i < n; i++) {
        char phone[32];
        snprintf(phone, sizeof phone, "05%08d", i % 500);
        makeKey(&e[i].key, i + 1, phone);
        e[i].addr = (TAddress){ i + 1, i % 73 };
    }
    srand(11);                                   /* unsorted input */
    for (int i = n - 1; i > 0; i--) {
        int j = rand() % (i + 1);
        TComEntry t = e[i]; e[i] = e[j]; e[j] = t;
    }
    return e;
}

static void idxBulkOnce(int n, double lf, int churn)
{
    TFile f;
    TComEntry *e = makeEntries(n), *copy = makeEntries(n);
    remove(IDXFILE);
    assert(OpenFile(&f, IDXFILE));
    TIOSnapshot s = IOSnapshotStart();
    assert(Idx2BulkLoad(&f, e, n, lf));
    FileHeader h = GetHeader(&f);
    ioSince(s, 0, h.activeBlocks);
    assert(h.lastBlockNum == h.activeBlocks && h.treeHeight == 0);
    assert(memcmp(e, copy, (size_t)n * sizeof *e) == 0);
    int height;
    assert(Idx2_Check(&f, &height) == n);
    if (n >= 25000) assert(height >= 3);
    for (int i = 0; i < n; i++) {
        TAddress a;
        assert(Idx2SearchExact(&f, e[i].key, &a));
        assert(a.blockNum == e[i].addr.blockNum && a.offset == e[i].addr.offset);
    }
    if (churn) {
        for (int i = 0; i < n; i += 3) assert(Idx2Delete(&f, e[i].key));
        for (int i = 0; i < n; i += 3) assert(Idx2Insert(&f, e[i].key, e[i].addr));
        assert(Idx2_Check(&f, NULL) == n);
        for (int i = 0; i < n; i++) {
            assert(Idx2Delete(&f, e[i].key));
            if (i % 997 == 0) assert(Idx2_Check(&f, NULL) == n - i - 1);
        }
        assert(Idx2_Check(&f, NULL) == 0);
        if (n > 0) assert(!Idx2BulkLoad(&f, e, n, lf));   /* drained is not fresh */
    }
    CloseFile(&f);
    free(e);
    free(copy);
}

static void test_idx2_bulk(void)
{
    static const int sizes[] = {0, 1, 71, 72, 73, 145, 146, 147, 148, 218, 219, 220, 1000, 25000};
    static const double lfs[] = {0.25, 0.50, 0.75, 0.90, 1.00};

    TFile f;
    TComEntry *e = makeEntries(10);
    remove(IDXFILE);
    assert(OpenFile(&f, IDXFILE));
    TIOSnapshot s = IOSnapshotStart();
    assert(!Idx2BulkLoad(NULL, e, 10, 0.75));
    assert(!Idx2BulkLoad(&f, NULL, 10, 0.75));
    assert(!Idx2BulkLoad(&f, e, -1, 0.75));
    assert(!Idx2BulkLoad(&f, e, 10, 0.0));
    assert(!Idx2BulkLoad(&f, e, 10, 1.01));
    f.damaged = true;
    assert(!Idx2BulkLoad(&f, e, 10, 0.75));
    f.damaged = false;
    TComEntry dup[2] = { e[0], e[0] };
    assert(!Idx2BulkLoad(&f, dup, 2, 0.75));
    assert(Idx2BulkLoad(&f, NULL, 0, 0.75));
    ioSince(s, 0, 0);
    assert(GetHeader(&f).lastBlockNum == 0 && GetHeader(&f).rootBlockNum == NULL_BLOCK);
    assert(Idx2BulkLoad(&f, e, 10, 0.75));
    s = IOSnapshotStart();
    assert(!Idx2BulkLoad(&f, e, 10, 0.75));                /* not empty */
    CloseFile(&f);
    assert(!Idx2BulkLoad(&f, e, 10, 0.75));                /* closed */
    ioSince(s, 0, 0);
    free(e);

    for (int l = 0; l < 5; l++) {
        for (int i = 0; i < 14; i++) idxBulkOnce(sizes[i], lfs[l], 1);
        for (int n = 140; n <= 460; n++) idxBulkOnce(n, lfs[l], 0);   /* every tail */
    }
    /* clamp: 0.25 builds the same tree as 72 keys per node */
    int blocks[2];
    for (int k = 0; k < 2; k++) {
        e = makeEntries(25000);
        remove(IDXFILE);
        assert(OpenFile(&f, IDXFILE));
        assert(Idx2BulkLoad(&f, e, 25000, k ? 72.5 / 146 : 0.25));
        blocks[k] = GetHeader(&f).activeBlocks;
        CloseFile(&f);
        free(e);
    }
    assert(blocks[0] == blocks[1]);
    cleanFiles();
    puts("test_idx2_bulk: ok");
}

static void test_comm_bulk(void)
{
    enum { NB = 1000 };
    static TCommRecord recs[NB];
    TCommunicationsModule m;
    memset(recs, 0, sizeof recs);
    for (int i = 0; i < NB; i++) {
        char phone[32];
        snprintf(phone, sizeof phone, "05%08d", i % 50);
        memcpy(recs[i].phoneNum, phone, 10);
        strcpy(recs[i].start, "01-01-2026 10:00:00");
        recs[i].status = i % 3 == 0 ? 'D' : 'T';
        strcpy(recs[i].end, "01-01-2026 11:00:00");
    }
    recs[NB - 1].status = 'O';
    TCommRecord withEnd = recs[NB - 1];          /* end is ignored while ongoing */
    assert(CommunicationsValidRecord(&withEnd));
    memset(recs[NB - 1].end, 0, sizeof recs[NB - 1].end);
    cleanFiles();
    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    TIOSnapshot s = IOSnapshotStart();
    assert(!CommunicationsBulkLoad(NULL, recs, NB, 0.75));
    assert(!CommunicationsBulkLoad(&m, NULL, NB, 0.75));
    assert(!CommunicationsBulkLoad(&m, recs, -1, 0.75));
    assert(!CommunicationsBulkLoad(&m, recs, NB, 0.0));
    m.index.damaged = true;
    assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));
    m.index.damaged = false;
    TCommRecord good = recs[0];
    recs[0].phoneNum[2] = 'x';               assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));
    recs[0] = good; recs[0].status = 'X';    assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));
    recs[0] = good; recs[0].deleted = 1;     assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));
    recs[0] = good; strcpy(recs[0].start, "30-02-2026 10:00:00");
    assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));
    recs[0] = good; strcpy(recs[0].end, "01-01-2026 09:00:00");
    assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));
    recs[0] = good;
    assert(CommunicationsBulkLoad(&m, NULL, 0, 0.75));
    ioSince(s, 0, 0);
    assert(CommunicationsIsEmpty(&m));

    s = IOSnapshotStart();
    assert(CommunicationsBulkLoad(&m, recs, NB, 0.75));
    FileHeader d = GetHeader(&m.data), x = GetHeader(&m.index);
    int want = (NB + COMM_RECORDS_PER_BLOCK - 1) / COMM_RECORDS_PER_BLOCK;
    ioSince(s, 0, want + x.activeBlocks);
    assert(d.lastBlockNum == want && d.activeBlocks == want);
    assert(d.recordCount == NB && d.lastID == NB && d.deletedCount == 0);
    assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));
    CommunicationsClose(&m);
    assert(!CommunicationsBulkLoad(&m, recs, NB, 0.75));

    assert(CommunicationsOpen(&m, DATFILE, IDXFILE));
    assert(GetHeader(&m.data).recordCount == NB && GetHeader(&m.data).lastID == NB);
    assert(Idx2_Check(&m.index, NULL) == NB);
    int id = CommunicationsInsert(&m, "0500000001", "01-02-2026 00:00:00");
    assert(id == NB + 1);
    TAddress at = { NB / COMM_RECORDS_PER_BLOCK + 1, NB % COMM_RECORDS_PER_BLOCK };
    TCommRecord r;
    assert(CommunicationsReadByAddress(&m, at, &r) && r.comID == id);
    at = (TAddress){ (NB - 1) / COMM_RECORDS_PER_BLOCK + 1, (NB - 1) % COMM_RECORDS_PER_BLOCK };
    assert(CommunicationsReadByAddress(&m, at, &r) && r.comID == NB && r.status == 'O');
    assert(CommunicationsTerminate(&m, id, "0500000001", 'T', "01-02-2026 01:00:00"));
    assert(CommunicationsPurge(&m, 1, "0500000000"));
    TAddress *a;
    int n;
    assert(CommunicationsFindAllByPhone(&m, "0500000001", &a, &n) && n == NB / 50 + 1);
    free(a);
    assert(CommunicationsPurgeBefore(&m, "01-01-2027 00:00:00") == NB - 1); /* all but #1 and the 'O' */
    assert(Idx2_Check(&m.index, NULL) == 1);
    CommunicationsClose(&m);
    cleanFiles();
    puts("test_comm_bulk: ok");
}

int main(void)
{
    test_idx2_bulk();
    test_comm_bulk();
    test_date_rules_and_ids();
    test_persistence();
    test_bulk_insert_and_terminate();
    test_purge_rules();
    test_find_all_by_phone();
    test_heavy_churn();
    test_dates_and_guards();
    test_purge_before();
    puts("test_communications: all tests passed");
    return 0;
}
