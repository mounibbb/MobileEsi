/* Churns Idx1_name alone, mixed name lengths, checking invariants often. */
#include "idx1_name.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#define N 6000
static char names[N][NAME_MAX_LEN + 1];
static int in[N];
/* ---------- NameIdx_BulkLoad ---------- */
#define BN 1000
static char bNames[BN][NAME_MAX_LEN + 1], bPhones[BN][32];
static TNameKeyRef bKeys[BN];

static void seen(const char *phone, void *ctx) { (void)phone; ++*(int *)ctx; }

/* style 0: distinct short names; 1: 50 chars, shared prefix; 2: few names,
 * many phones; 3: mixed lengths. Input order is scrambled. */
static void makeKeys(int n, int style)
{
    for (int i = 0; i < n; i++) {
        int id = (int)((i * 7919L) % n);              /* 7919 is prime */
        if (style == 0) snprintf(bNames[i], sizeof bNames[i], "N%05d", id);
        else if (style == 2) snprintf(bNames[i], sizeof bNames[i], "Dup%d", id % 3);
        else {
            int pre = style == 1 ? NAME_MAX_LEN - 6 : (id * 13) % (NAME_MAX_LEN - 6);
            memset(bNames[i], 'x', pre);
            snprintf(bNames[i] + pre, sizeof bNames[i] - pre, "%06d", id);
        }
        snprintf(bPhones[i], sizeof bPhones[i], "05%08d", id);
        bKeys[i] = (TNameKeyRef){ bNames[i], bPhones[i] };
    }
}

static void checkBulk(int n, int style, double lf)
{
    TFile f;
    int h;
    long rd, wr;
    makeKeys(n, style);
    remove("bulk.nam");
    assert(OpenFile(&f, "bulk.nam"));
    TIOSnapshot t = IOSnapshotStart();
    assert(NameIdx_BulkLoad(&f, bKeys, n, lf) == 0);
    IOSnapshotDelta(t, &rd, &wr);
    assert(rd == 0 && wr == GetHeader(&f).activeBlocks);
    assert(GetHeader(&f).lastBlockNum == GetHeader(&f).activeBlocks);
    assert(NameIdx_Check(&f, &h) == n);               /* also checks treeHeight */
    for (int i = 0; i < n; i++) assert(bKeys[i].name == bNames[i]);

    for (int i = 0; i < n; i += 1 + n / 20) {
        int want = 0, got = 0;
        for (int j = 0; j < n; j++) want += strcmp(bNames[j], bNames[i]) == 0;
        assert(NameIdx_Search(&f, bNames[i], seen, &got) == want && got == want);
    }
    for (int i = 0; i < n; i += 2) assert(NameIdx_Delete(&f, bNames[i], bPhones[i]));
    assert(NameIdx_Check(&f, &h) == n / 2);
    for (int i = 0; i < n; i += 2) NameIdx_Insert(&f, bNames[i], bPhones[i]);
    assert(NameIdx_Check(&f, &h) == n);
    for (int i = 0; i < n; i++) {
        assert(NameIdx_Delete(&f, bNames[i], bPhones[i]));
        if (i % 37 == 0) assert(NameIdx_Check(&f, &h) == n - i - 1);
    }
    assert(GetHeader(&f).activeBlocks == 0);

    /* reload the drained file: its free list must not cost any read */
    t = IOSnapshotStart();
    assert(NameIdx_BulkLoad(&f, bKeys, n, lf) == 0);
    IOSnapshotDelta(t, &rd, &wr);
    assert(rd == 0 && wr == GetHeader(&f).activeBlocks);
    assert(NameIdx_Check(&f, &h) == n);
    CloseFile(&f);
}

static void bulkGuards(void)
{
    TFile f;
    makeKeys(3, 0);
    remove("bulk.nam");
    assert(OpenFile(&f, "bulk.nam"));
    TIOSnapshot t = IOSnapshotStart();
    assert(NameIdx_BulkLoad(NULL, bKeys, 3, 0.75) == -1);
    assert(NameIdx_BulkLoad(&f, NULL, 3, 0.75) == -1);
    assert(NameIdx_BulkLoad(&f, bKeys, -1, 0.75) == -1);
    assert(NameIdx_BulkLoad(&f, bKeys, 3, 0.0) == -1);
    assert(NameIdx_BulkLoad(&f, bKeys, 3, 1.01) == -1);
    TNameKeyRef dup[2] = { { "Ali", bPhones[0] }, { "ALI", bPhones[0] } };
    assert(NameIdx_BulkLoad(&f, dup, 2, 0.75) == -1);
    TNameKeyRef bad[1] = { { "", bPhones[0] } };
    assert(NameIdx_BulkLoad(&f, bad, 1, 0.75) == -1);
    long rd, wr;
    IOSnapshotDelta(t, &rd, &wr);
    assert(rd == 0 && wr == 0 && GetHeader(&f).lastBlockNum == 0);
    assert(NameIdx_BulkLoad(&f, bKeys, 3, 0.75) == 0);
    assert(NameIdx_BulkLoad(&f, bKeys, 3, 0.75) == -1);   /* not empty */
    assert(NameIdx_Check(&f, NULL) == 3);
    CloseFile(&f);
}

static void bulkTests(void)
{
    static const int sizes[] = {0, 1, 2, 10, 11, 12, 13, 50, 300, 1000};
    static const double lfs[] = {0.05, 0.25, 0.50, 0.75, 0.90, 1.00};
    bulkGuards();
    for (int s = 0; s < 4; s++)
        for (int l = 0; l < 6; l++) {
            for (int i = 0; i < 10; i++) checkBulk(sizes[i], s, lfs[l]);
            for (int n = 3; n <= 120; n++) checkBulk(n, s, lfs[l]);  /* every tail shape */
        }
    remove("bulk.nam");
    puts("bulk load: ok");
}

int main(void)
{
    bulkTests();
    int maxH = 0;
    for (unsigned seed = 1; seed <= 40; seed++) {
        TFile f;
        int count = 0, h;
        srand(seed);
        memset(in, 0, sizeof in);
        remove("stress.nam");
        assert(OpenFile(&f, "stress.nam"));
        for (int i = 0; i < N; i++) {          /* long shared prefix -> long separators */
            int pre = seed % 2 ? 44 : rand() % 45;
            memset(names[i], 'x', pre);
            snprintf(names[i] + pre, sizeof names[i] - pre, "%06d", rand() % 1000000);
        }
        for (int op = 0; op < 24000; op++) {
            int id = rand() % N, ins = op < 8000 ? 90 : op < 16000 ? 50 : 8;
            char phone[32];
            snprintf(phone, sizeof phone, "05%08d", id);
            if (rand() % 100 < ins) {
                if (!in[id]) { NameIdx_Insert(&f, names[id], phone); in[id] = 1; count++; }
            } else if (in[id]) {
                assert(NameIdx_Delete(&f, names[id], phone)); in[id] = 0; count--;
            }
            if (op % 50 == 0) assert(NameIdx_Check(&f, &h) == count);
            if (h > maxH && op % 50 == 0) maxH = h;
        }
        for (int id = 0; id < N; id++) if (in[id]) {
            char phone[32];
            snprintf(phone, sizeof phone, "05%08d", id);
            assert(NameIdx_Delete(&f, names[id], phone)); count--;
            if (count % 25 == 0) assert(NameIdx_Check(&f, &h) == count);
        }
        assert(GetHeader(&f).activeBlocks == 0);
        CloseFile(&f);
    }
    printf("stress: 40 seeds ok, max height %d\n", maxH);
    remove("stress.nam");
    return 0;
}
