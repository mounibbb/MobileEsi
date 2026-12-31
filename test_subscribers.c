#include "subscribers.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#define makeDir(p) _mkdir(p)
#define removeDir(p) _rmdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define makeDir(p) mkdir(p, 0700)
#define removeDir(p) rmdir(p)
#endif
#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

#define UNIVERSE 20000
static int longNames, maxHeight;
static TSubscriber model[UNIVERSE];
static int present[UNIVERSE];

static void randomSub(TSubscriber *r, int id, int nameSpace)
{
    static const char *first[] = {"Ali","Amine","Amira","Sara","Samir","Yacine","Lina","Nadia"};
    char phone[32];
    memset(r, 0, sizeof *r);
    snprintf(phone, sizeof phone, "05%08d", id * 37);
    memcpy(r->phone, phone, PHONE_LEN);
    r->balance = rand() % 10000;
    int v = rand() % nameSpace;
    snprintf(r->name, sizeof r->name, "%s %d", first[v % 8], v);
    if (rand() % 10 == 0)                           /* long names */
        snprintf(r->name, sizeof r->name, "%s %0*d", first[v % 8], 44, v);
    if (longNames) {                                /* max length, shared prefix */
        memset(r->name, 'x', NAME_MAX_LEN);
        char num[16];
        snprintf(num, sizeof num, "%06d", v);
        memcpy(r->name + NAME_MAX_LEN - 6, num, 6);
    }
    int al = rand() % ADDR_MAX_LEN;
    memset(r->address, 'a' + rand() % 26, al);
}

typedef struct { const char *name; int seen; } TCtx;

static void onPhone(const char *phone, void *ctx)
{
    TCtx *c = ctx;
    char tmp[PHONE_LEN + 1] = {0};
    memcpy(tmp, phone, PHONE_LEN);
    int id = atoi(tmp + 2) / 37;
    assert(present[id] && strcasecmp(model[id].name, c->name) == 0);
    c->seen++;
}

static void verify(TSubscriberFile *s, int full)
{
    int n = 0;
    for (int i = 0; i < UNIVERSE; i++) n += present[i];
    assert(Sub_Check(s) == n);
    int h;
    assert(NameIdx_Check(&s->names, &h) == n);
    if (h > maxHeight) maxHeight = h;
    for (int i = 0; i < UNIVERSE; i += full ? 1 : 97) {
        if (!present[i]) continue;
        TSubscriber out;
        assert(Sub_Find(s, model[i].phone, &out) == SUB_OK);
        assert(memcmp(&out, &model[i], sizeof out) == 0);
    }
    for (int k = 0; k < (full ? 200 : 20); k++) {   /* name search vs. brute force */
        int id = rand() % UNIVERSE;
        if (!present[id]) continue;
        TCtx c = { model[id].name, 0 };
        int want = 0;
        for (int i = 0; i < UNIVERSE; i++)
            want += present[i] && strcasecmp(model[i].name, c.name) == 0;
        assert(NameIdx_Search(&s->names, c.name, onPhone, &c) == want && c.seen == want);
    }
}

static void run(unsigned seed, int nameSpace, int ops)
{
    TSubscriberFile s;
    srand(seed);
    maxHeight = 0;
    memset(present, 0, sizeof present);
    assert(Sub_Open(&s, "t", 'N') == 0);
    for (int op = 0; op < ops; op++) {
        int id = rand() % UNIVERSE;
        int phase = op * 3 / ops;                   /* grow, mix, shrink */
        int dice = rand() % 100;
        int ins = phase == 0 ? 85 : phase == 1 ? 40 : 5;
        TSubscriber r;
        randomSub(&r, id, nameSpace);
        if (dice < ins) {
            int rc = Sub_Insert(&s, &r);
            assert(rc == (present[id] ? SUB_DUPLICATE : SUB_OK));
            if (rc == SUB_OK) { model[id] = r; present[id] = 1; }
        } else if (dice < ins + 10) {
            assert(Sub_Update(&s, &r) == (present[id] ? SUB_OK : SUB_NOT_FOUND));
            if (present[id]) model[id] = r;
        } else {
            assert(Sub_Delete(&s, r.phone) == (present[id] ? SUB_OK : SUB_NOT_FOUND));
            present[id] = 0;
        }
        if (op % 4000 == 0) verify(&s, 0);
        if (op == ops / 2) {                        /* close and reopen */
            Sub_Close(&s);
            if (seed % 2) remove("t.num");           /* lost backup: must rebuild */
            assert(Sub_Open(&s, "t", 'O') == 0);
            verify(&s, 1);
        }
    }
    verify(&s, 1);
    for (int i = 0; i < UNIVERSE; i++)              /* drain to empty */
        if (present[i]) { assert(Sub_Delete(&s, model[i].phone) == SUB_OK); present[i] = 0; }
    verify(&s, 1);
    assert(s.data.header.activeBlocks == 0);
    printf("seed %u names %d%s: ok (max tree height %d, index blocks left %d)\n",
           seed, nameSpace, longNames ? " long" : "", maxHeight, s.names.header.activeBlocks);
    Sub_Close(&s);
}

static void ioDemo(void)
{
    TSubscriberFile s;
    TSubscriber r;
    int h;
    srand(1);
    assert(Sub_Open(&s, "demo", 'N') == 0);
    for (int i = 0; i < 10000; i++) { randomSub(&r, i * 2, 5000); Sub_Insert(&s, &r); }
    NameIdx_Check(&s.names, &h);
    printf("10000 subscribers: %d data blocks, %d name-index blocks, height %d\n",
           s.data.header.activeBlocks, s.names.header.activeBlocks, h);
    randomSub(&r, 5001, 5000);
#define COST(label, call) do { TIOSnapshot t = IOSnapshotStart(); long rd, wr; call; \
    IOSnapshotDelta(t, &rd, &wr); printf("  %-8s %ld reads, %ld writes\n", label, rd, wr); } while (0)
    COST("insert", Sub_Insert(&s, &r));
    COST("find", Sub_Find(&s, r.phone, &r));
    r.balance++;
    COST("update", Sub_Update(&s, &r));
    COST("delete", Sub_Delete(&s, r.phone));
    Sub_Close(&s);
}

static void countPhone(const char *phone, void *ctx) { (void)phone; (*(int *)ctx)++; }

static void edgeCases(void)
{
    TSubscriberFile s;
    TSubscriber r, bad, out;
    int seen = 0;
    assert(Sub_Open(&s, "edge", 'X') != 0);
    assert(Sub_Open(&s, "edge", 'N') == 0);
    Sub_Close(&s);                                  /* empty file */
    assert(Sub_Open(&s, "edge", 'O') == 0);
    assert(Sub_Check(&s) == 0);

    memset(&r, 0, sizeof r);
    memcpy(r.phone, "0500000001", PHONE_LEN);
    strcpy(r.name, "Meriem");
    bad = r; bad.phone[3] = 'a';
    assert(Sub_Insert(&s, &bad) == SUB_INVALID);
    bad = r; bad.name[0] = 0;
    assert(Sub_Insert(&s, &bad) == SUB_INVALID);
    bad = r; memset(bad.name, 'n', sizeof bad.name);
    assert(Sub_Insert(&s, &bad) == SUB_INVALID);
    bad = r; memset(bad.address, 'a', sizeof bad.address);
    assert(Sub_Insert(&s, &bad) == SUB_INVALID);

    assert(Sub_Insert(&s, &r) == SUB_OK);
    assert(NameIdx_Search(&s.names, "mERIEM", countPhone, &seen) == 1 && seen == 1);
    assert(!NameIdx_Delete(&s.names, "absent", r.phone));
    strcpy(r.name, "MERIEM");                       /* case-only change */
    TIOSnapshot t = IOSnapshotStart();
    long rd, wr;
    assert(Sub_Update(&s, &r) == SUB_OK);
    IOSnapshotDelta(t, &rd, &wr);
    assert(rd == 1 && wr == 1);                     /* name index untouched */
    assert(Sub_Find(&s, r.phone, &out) == SUB_OK && strcmp(out.name, "MERIEM") == 0);
    assert(NameIdx_Check(&s.names, NULL) == 1);
    Sub_Close(&s);
    puts("edge cases: ok");
}

/* ---------- bulk load ---------- */
#define BULK 5000
#define BLK_CAP (BLOCK_SIZE - 8)
typedef struct { int next, used; unsigned char data[BLK_CAP]; } TRawSub;
typedef struct { int isLeaf, nb, aux, dataStart; unsigned char data[BLOCK_SIZE - 16]; } TRawPage;

static TSubscriber load[BULK], copy[BULK];

static int encodedLen(const TSubscriber *r)
{
    return 17 + (int)strlen(r->name) + 1 + (int)strlen(r->address) + 1;
}

static int byPhone(const void *a, const void *b)
{
    return memcmp(((const TSubscriber *)a)->phone, ((const TSubscriber *)b)->phone, PHONE_LEN);
}

static void makeLoad(void)
{
    static const char *first[] = {"Ali","AMINE","amira","Sara","saMIR","Yacine","LINA","Nadia"};
    srand(7);
    memset(load, 0, sizeof load);
    for (int i = 0; i < BULK; i++) {
        TSubscriber *r = &load[i];
        char phone[32];
        int id = (int)((i * 7919L) % BULK);             /* scrambled order */
        snprintf(phone, sizeof phone, "05%08d", id * 2); /* gaps for later inserts */
        memcpy(r->phone, phone, PHONE_LEN);
        r->balance = rand() % 10000;
        snprintf(r->name, sizeof r->name, "%s %d", first[rand() % 8], rand() % 200);
        memset(r->address, 'a' + i % 26, rand() % (ADDR_MAX_LEN + 1));
    }
}

static void assertEmpty(TSubscriberFile *s)
{
    FileHeader d = GetHeader(&s->data), n = GetHeader(&s->names);
    assert(d.lastBlockNum == 0 && d.firstBlockNum == NULL_BLOCK && d.recordCount == 0);
    assert(n.lastBlockNum == 0 && n.rootBlockNum == NULL_BLOCK && n.recordCount == 0);
    assert(s->nbIdx == 0 && Sub_Check(s) == 0 && NameIdx_Check(&s->names, NULL) == 0);
}

static void bulkGuards(void)
{
    TSubscriberFile s, closed;
    TSubscriber r[3];
    long rd, wr;
    makeLoad();
    memcpy(r, load, sizeof r);
    memset(&closed, 0, sizeof closed);
    assert(Sub_Open(&s, "bulk", 'N') == 0);

    TIOSnapshot t = IOSnapshotStart();
    assert(Sub_BulkLoad(NULL, r, 3, 0.75) == SUB_INVALID);
    assert(Sub_BulkLoad(&closed, r, 3, 0.75) == SUB_INVALID);
    assert(Sub_BulkLoad(&s, NULL, 3, 0.75) == SUB_INVALID);
    assert(Sub_BulkLoad(&s, r, -1, 0.75) == SUB_INVALID);
    assert(Sub_BulkLoad(&s, r, 3, 0.0) == SUB_INVALID);
    assert(Sub_BulkLoad(&s, r, 3, 1.5) == SUB_INVALID);
    r[2].phone[0] = 'x';
    assert(Sub_BulkLoad(&s, r, 3, 0.75) == SUB_INVALID);
    r[2] = r[0];
    assert(Sub_BulkLoad(&s, r, 3, 0.75) == SUB_DUPLICATE);
    assert(Sub_BulkLoad(&s, NULL, 0, 0.75) == SUB_OK);
    IOSnapshotDelta(t, &rd, &wr);
    r[2] = load[2];
    s.data.damaged = true;
    assert(Sub_BulkLoad(&s, r, 3, 0.75) == SUB_INVALID);
    assert(Sub_RebuildNames(&s, 0.75) == SUB_INVALID);
    s.data.damaged = false;
    s.names.damaged = true;
    assert(Sub_BulkLoad(&s, r, 3, 0.75) == SUB_INVALID);
    s.names.damaged = false;
    assert(Sub_RebuildNames(NULL, 0.75) == SUB_INVALID);
    assert(Sub_RebuildNames(&closed, 0.75) == SUB_INVALID);
    IOSnapshotDelta(t, &rd, &wr);
    assert(rd == 0 && wr == 0);
    assertEmpty(&s);

    assert(Sub_Insert(&s, &load[0]) == SUB_OK);
    t = IOSnapshotStart();
    assert(Sub_BulkLoad(&s, &load[1], 3, 0.75) == SUB_INVALID);
    IOSnapshotDelta(t, &rd, &wr);
    assert(rd == 0 && wr == 0 && Sub_Check(&s) == 1);

    /* drained file: blocks sit on the free lists, loading still reads nothing */
    assert(Sub_Delete(&s, load[0].phone) == SUB_OK);
    t = IOSnapshotStart();
    assert(Sub_BulkLoad(&s, load, 200, 0.75) == SUB_OK);
    IOSnapshotDelta(t, &rd, &wr);
    assert(rd == 0 && wr == s.data.header.activeBlocks + s.names.header.activeBlocks);
    assert(Sub_Check(&s) == 200 && NameIdx_Check(&s.names, NULL) == 200);
    Sub_Close(&s);
    puts("bulk load guards: ok");
}

/* per-level node count and fill, printed for the report */
static void nameStats(TFile *f, int height)
{
    int level[BULK], n = 1;
    level[0] = GetHeader(f).rootBlockNum;
    for (int d = 0; d <= height; d++) {
        static int next[BULK];
        int m = 0;
        long used = 0;
        for (int i = 0; i < n; i++) {
            TRawPage p;
            assert(ReadBlock(f, level[i], &p));
            int slot = p.isLeaf ? 14 : 20;
            used += p.nb * slot + (BLOCK_SIZE - 16 - p.dataStart);
            if (p.isLeaf) continue;
            next[m++] = p.aux;
            for (int k = 0; k < p.nb; k++)         /* child is the last int of a slot */
                memcpy(&next[m++], p.data + k * slot + 16, sizeof(int));
        }
        printf("  name index level %d: %d node(s), average fill %.1f%%\n",
               d, n, 100.0 * used / (n * (BLOCK_SIZE - 16)));
        memcpy(level, next, m * sizeof *next);
        n = m;
    }
}

static void bulkLoadTest(void)
{
    TSubscriberFile s, ref;
    static TSubscriber sorted[BULK];
    static TNameKeyRef keys[BULK];
    long rd, wr, rdIdx, wrIdx;
    const int target = (int)(SUB_DEFAULT_LOAD * BLK_CAP);

    makeLoad();
    memcpy(copy, load, sizeof load);

    /* the name index alone, to split the global counters between the two files */
    for (int i = 0; i < BULK; i++) keys[i] = (TNameKeyRef){ load[i].name, load[i].phone };
    assert(Sub_Open(&ref, "ref", 'N') == 0);
    TIOSnapshot t = IOSnapshotStart();
    assert(NameIdx_BulkLoad(&ref.names, keys, BULK, SUB_DEFAULT_LOAD) == 0);
    IOSnapshotDelta(t, &rdIdx, &wrIdx);
    assert(rdIdx == 0 && wrIdx == ref.names.header.activeBlocks);
    Sub_Close(&ref);

    assert(Sub_Open(&s, "bulk", 'N') == 0);
    t = IOSnapshotStart();
    assert(Sub_BulkLoad(&s, load, BULK, SUB_DEFAULT_LOAD) == SUB_OK);
    IOSnapshotDelta(t, &rd, &wr);
    assert(memcmp(load, copy, sizeof load) == 0);

    /* expected block count from an independent greedy packing */
    memcpy(sorted, load, sizeof load);
    qsort(sorted, BULK, sizeof *sorted, byPhone);
    int expect = 1, used = 0;
    for (int i = 0; i < BULK; i++) {
        int len = encodedLen(&sorted[i]);
        if (used > 0 && used + len > target) { expect++; used = 0; }
        used += len;
    }
    int nd = s.data.header.activeBlocks, ni = s.names.header.activeBlocks;
    assert(nd == expect && s.nbIdx == nd);
    assert(rd == 0 && ni == wrIdx && wr == nd + wrIdx);
    assert(Sub_Check(&s) == BULK);
    int h;
    assert(NameIdx_Check(&s.names, &h) == BULK);   /* h = number of levels */

    long total = 0;
    int prevUsed = 0, seenBlocks = 0;
    for (int blk = s.data.header.firstBlockNum; blk != NULL_BLOCK; seenBlocks++) {
        TRawSub b;
        assert(ReadBlock(&s.data, blk, &b));
        assert(b.used <= target);
        unsigned short len;
        memcpy(&len, b.data, 2);
        if (seenBlocks) assert(prevUsed + len > target);   /* nothing more fitted */
        prevUsed = b.used;
        total += b.used;
        blk = b.next;
    }
    assert(seenBlocks == nd);
    printf("bulk load of %d subscribers, u = %.2f\n", BULK, SUB_DEFAULT_LOAD);
    printf("  LOVnS: %d blocks, average fill %.1f%%, 0 reads, %ld writes\n",
           nd, 100.0 * total / ((double)nd * BLK_CAP), wr - wrIdx);
    printf("  name index: %d nodes, %d levels (treeHeight %d), 0 reads, %ld writes\n",
           ni, h, s.names.header.treeHeight, wrIdx);
    nameStats(&s.names, s.names.header.treeHeight);

    /* reopen with the .num backup, then rebuilt from the data file */
    static TNumEntry saved[BULK];
    memcpy(saved, s.idx, nd * sizeof *saved);
    for (int pass = 0; pass < 2; pass++) {
        Sub_Close(&s);
        if (pass) assert(remove("bulk.num") == 0);
        t = IOSnapshotStart();
        assert(Sub_Open(&s, "bulk", 'O') == 0);
        IOSnapshotDelta(t, &rd, &wr);
        assert(rd == (pass ? nd : 0) && wr == 0 && s.nbIdx == nd);
        for (int i = 0; i < nd; i++)
            assert(memcmp(saved[i].key, s.idx[i].key, PHONE_LEN) == 0 &&
                   saved[i].addr.blockNum == s.idx[i].addr.blockNum &&
                   saved[i].addr.offset == s.idx[i].addr.offset);
        assert(Sub_Check(&s) == BULK);
    }

    for (int i = 0; i < BULK; i += 3) {             /* inserts into the gaps */
        TSubscriber r = load[i];
        r.phone[PHONE_LEN - 1]++;                   /* even -> odd */
        assert(Sub_Insert(&s, &r) == SUB_OK);
    }
    for (int i = 1; i < BULK; i += 3) assert(Sub_Delete(&s, load[i].phone) == SUB_OK);
    for (int i = 2; i < BULK; i += 3) {
        TSubscriber r = load[i];
        snprintf(r.name, sizeof r.name, "Renamed %d", i % 50);
        memset(r.address, 'z', i % (ADDR_MAX_LEN + 1));
        assert(Sub_Update(&s, &r) == SUB_OK);
    }
    int live = BULK + (BULK + 2) / 3 - (BULK + 1) / 3;
    assert(Sub_Check(&s) == live && NameIdx_Check(&s.names, NULL) == live);
    Sub_Close(&s);
    puts("bulk load: ok");
}

static int exists(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}

static void openFailures(void)
{
    TSubscriberFile s;
    char base[121], path[140];
    memset(base, 'b', 120);
    base[120] = '\0';
    assert(Sub_Open(&s, base, 'N') != 0);
    snprintf(path, sizeof path, "%s.dat", base);
    assert(!exists(path));
    base[100] = '\0';                                /* exactly 100: still too long */
    assert(Sub_Open(&s, base, 'N') != 0);

    /* the directory must not be empty, or remove() in openAs deletes it */
    remove("nodir.nam/x");
    removeDir("nodir.nam");
    assert(makeDir("nodir.nam") == 0);
    FILE *f = fopen("nodir.nam/x", "w");
    assert(f);
    fclose(f);
    assert(Sub_Open(&s, "nodir", 'N') != 0);
    assert(!exists("nodir.dat"));
    assert(remove("nodir.nam/x") == 0 && removeDir("nodir.nam") == 0);
    puts("open failures: ok");
}

int main(void)
{
    edgeCases();
    openFailures();
    bulkGuards();
    bulkLoadTest();
    run(1, 50000, 3000);      /* small: few splits */
    run(2, 50000, 60000);     /* mostly distinct names */
    run(3, 8, 60000);         /* massive duplicates: splits between equal names */
    run(4, 2000, 60000);
    longNames = 1;
    run(5, 100000, 60000);    /* deep tree: internal splits and merges */
    run(6, 5, 60000);         /* same, long duplicated names */
    longNames = 0;
    ioDemo();
    return 0;
}
