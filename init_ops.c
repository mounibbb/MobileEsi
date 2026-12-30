#include <stdlib.h>
#include <time.h>
#include "init_ops.h"

/* ---------------- random data ---------------- */

static int rnd(int n)
{
    return (int)((((unsigned)rand() << 15) ^ (unsigned)rand()) % (unsigned)n);
}

static void randomDate(char *out, int month, int year)
{
    char t[80];
    snprintf(t, sizeof t, "%02d-%02d-%04d %02d:%02d:%02d",
             1 + rnd(28), month, year, rnd(24), rnd(60), rnd(60));
    memcpy(out, t, 19);
    out[19] = '\0';
}

/* In increasing phone order, so the list is ready for bulk loading */
static void randomSubscribers(Subscriber *s, int n)
{
    static const char *first[] = { "Amine", "Sara", "Yacine", "Lina", "Karim", "Nadia",
                                   "Walid", "Imene", "Sofiane", "Meriem" };
    static const char *last[] = { "Benali", "Benamar", "Saidi", "Zerrouki", "Haddad",
                                  "Mansouri", "Belkacem", "Cherif" };
    static const char *city[] = { "Alger", "Oran", "Constantine", "Annaba", "Setif", "Blida" };
    long phone = 50000000L;
    for (int i = 0; i < n; i++) {
        memset(&s[i], 0, sizeof s[i]);
        phone += 1 + rnd(1000);
        char num[32];
        snprintf(num, sizeof num, "%010ld", 500000000L + phone % 500000000L);
        memcpy(s[i].phoneNum, num, PHONE_LEN);
        s[i].balance = rnd(5000);
        snprintf(s[i].name, sizeof s[i].name, "%s %s", first[rnd(10)], last[rnd(8)]);
        snprintf(s[i].address, sizeof s[i].address, "%d Street %d, %s",
                 1 + rnd(200), 1 + rnd(50), city[rnd(6)]);
    }
}

static int fill(Database *db, int nSub, int nSta, int nCom, Subscriber *s, Station *st)
{
    randomSubscribers(s, nSub);
    if (!bulkLoadSubscribers(&db->sub, s, nSub)) return 0;

    for (int i = 0; i < nSta; i++) {
        st[i].stID = i + 1;
        st[i].x = rnd(1000);
        st[i].y = rnd(1000);
        st[i].coverageRadius = 250 + rnd(250);
        /* small capacities, so that some stations get congested */
        st[i].maxcapacity = 3 + rnd(1 + nSub / (3 * nSta));
        if (insertStation(&db->sta, st[i]) != 1) return 0;
    }

    /* one connection per subscriber, inside the coverage of its station */
    for (int i = 0; i < nSub; i++) {
        const Station *a = &st[rnd(nSta)];
        int half = a->coverageRadius * 7 / 10;      /* square inside the circle */
        Connection c = { 0 };
        randomDate(c.timestamp, 12, 2026);
        strcpy(c.phoneNum, s[i].phoneNum);
        c.x = a->x - half + rnd(2 * half + 1);
        c.y = a->y - half + rnd(2 * half + 1);
        c.stID = a->stID;
        if (insertConnection(&db->con, &c) != 1) return 0;
    }

    /* communications: at most one ongoing per subscriber */
    char *busy = calloc((size_t)nSub, 1);
    if (!busy) return 0;
    int ok = 1;
    for (int i = 0; ok && i < nCom; i++) {
        int k = rnd(nSub), kind = rnd(10);       /* 4 ongoing, 4 ended, 2 dropped */
        if (kind < 4 && busy[k]) kind = 4 + rnd(6);
        Communication c = { 0 };
        strcpy(c.phoneNum, s[k].phoneNum);
        randomDate(c.start, kind < 4 ? 12 : 11, 2026);
        ok = insertCommunication(&db->com, &c) == 1;
        if (kind < 4) {
            busy[k] = 1;
        } else if (ok) {
            char end[20];
            memcpy(end, c.start, sizeof end);
            memcpy(end + 11, "23:59:59", 8);     /* same day, after the start */
            ok = endCommunication(&db->com, c.comID, kind < 8 ? 'T' : 'D', end) == 1;
        }
    }
    free(busy);
    return ok;
}

OpResult generateData(Database *db, int nSub, int nSta, int nCom)
{
    static const char *files[] = { "subscribers.dat", "communications.dat", "connections.dat",
        "stations.dat", "idx1_num.idx", "idx1_name.idx", "idx2_num.idx", "idx4_num.idx" };
    char dir[sizeof db->dir], path[256];
    if (nSub < 1 || nSub > 100000 || nSta < 1 || nSta > 1000 || nCom < 0 || nCom > 100000)
        return OP_INVALID;

    strcpy(dir, db->dir);
    dbClose(db);
    for (int i = 0; i < 8; i++) {
        snprintf(path, sizeof path, "%s/%s", dir, files[i]);
        remove(path);
    }
    if (!dbOpen(db, dir)) return OP_ERROR;
    dbResetIO(db);

    Subscriber *s = malloc((size_t)nSub * sizeof *s);
    Station *st = malloc((size_t)nSta * sizeof *st);
    int ok = s && st;

    /* indexes are switched off while loading, then built once */
    void (*onBlock)(void *, int, const char *) = db->sub.onBlock;
    void (*onCom)(void *, const char *, int, int, int) = db->com.onRecord;
    void (*onCon)(void *, const char *, int, int, int) = db->con.onRecord;
    db->sub.onBlock = NULL;
    db->com.onRecord = db->con.onRecord = NULL;
    srand((unsigned)time(NULL));
    ok = ok && fill(db, nSub, nSta, nCom, s, st);
    db->sub.onBlock = onBlock;
    db->com.onRecord = onCom;
    db->con.onRecord = onCon;
    if (!dbRebuild(db)) ok = 0;
    if (!ok) db->error = 1;

    free(s);
    free(st);
    dbPrintIO(db, "bulk loading");
    return ok ? OP_OK : OP_ERROR;
}

/* ---------------- listing ---------------- */

void listFiles(Database *db)
{
    dbResetIO(db);
    printf("\n--- Subscribers ---\n");
    displaySubscribers(&db->sub);
    printf("\n--- Stations ---\n");
    displayStations(&db->sta);
    printf("\n--- Communications ---\n");
    displayCommunications(&db->com);
    printf("\n--- Connections ---\n");
    displayConnections(&db->con);
    dbPrintIO(db, "list files");
}

/* ---------------- characteristics ---------------- */

static double percent(double part, double whole) { return whole > 0 ? 100.0 * part / whole : 0; }

static void dataFile(const char *name, const char *org, int blocks, int records, double load)
{
    printf("  %-16s %-6s %6d blocks %7d records   load %5.1f%%\n",
           name, org, blocks, records, load);
}

static void treeIndex(const char *name, const char *type, const IdxFile *f)
{
    printf("  %-10s %-14s %7u entries   height %u   %u blocks allocated\n", name, type,
           (unsigned)f->h[H_NRECORDS], (unsigned)f->h[H_SPEC1], (unsigned)f->h[H_NBLOCKS]);
}

void showCharacteristics(Database *db)
{
    LovBlock b;
    int blocks = 0;
    long used = 0;
    dbResetIO(db);
    for (int i = db->sub.h.head; i != 0; i = b.next) {
        if (!lovReadBlock(&db->sub, i, &b)) break;
        blocks++;
        used += b.used;
    }

    int perCom = TN_SPACE / (int)sizeof(Communication);
    int perCon = TN_SPACE / (int)sizeof(Connection);
    printf("\nData files (block size in bytes: LOVnS %zu, TOF %zu, TnOF %zu)\n",
           sizeof(LovBlock), sizeof(Block), sizeof(TnBlock));
    dataFile("subscribers", "LOVnS", blocks, db->sub.h.nbRecords,
             percent((double)used, (double)blocks * SPACE));
    dataFile("communications", "TnOF", db->com.h.nbBlocks, db->com.h.nbRecords,
             percent(db->com.h.nbRecords, (double)db->com.h.nbBlocks * perCom));
    dataFile("connections", "TnOF", db->con.h.nbBlocks, db->con.h.nbRecords,
             percent(db->con.h.nbRecords, (double)db->con.h.nbBlocks * perCon));
    dataFile("stations", "TOF", db->sta.h.nbBlocks, db->sta.h.nbRecords,
             percent(db->sta.h.nbRecords, (double)db->sta.h.nbBlocks * B));
    printf("  records per block: communications %d, connections %d, stations %d;"
           " subscribers are variable (%d bytes of space)\n", perCom, perCon, B, SPACE);

    printf("\nIndexes (node size %d bytes)\n", BLOCK_SIZE);
    printf("  %-10s %-14s %7d entries   in memory, one per subscriber block\n",
           "Idx1_num", "table", db->num.n);
    treeIndex("Idx1_name", "prefix B+ tree", db->name.f);
    treeIndex("Idx2_num", "B-tree", db->comIdx.f);
    treeIndex("Idx4_num", "B+ tree", db->conIdx.f);
    printf("  orders: B-tree %d, B+ tree %d (leaf capacity %d)\n",
           BT_ORDER, BP_ORDER, (int)BP_LEAF_CAP);

    printf("\nIdx1_num (first phone -> block), first 20 entries\n");
    for (int i = 0; i < db->num.n && i < 20; i++)
        printf("  %.10s -> %u\n", db->num.e[i].first, (unsigned)db->num.e[i].block);
    dbPrintIO(db, "characteristics");
}
