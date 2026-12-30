#include <stdlib.h>
#include "query_ops.h"

/* ---------------- helpers ---------------- */

/* "DD-MM-YYYY HH:MM:SS" -> YYYYMMDDHHMMSS, or -1 if malformed */
static long long dateKey(const char *s)
{
    int d, mo, y, h, mi, se;
    if (!memchr(s, 0, 20) || strlen(s) != 19 ||
        sscanf(s, "%2d-%2d-%4d %2d:%2d:%2d", &d, &mo, &y, &h, &mi, &se) != 6 ||
        d < 1 || d > 31 || mo < 1 || mo > 12 || h < 0 || h > 23 ||
        mi < 0 || mi > 59 || se < 0 || se > 59)
        return -1;
    return ((((y * 100LL + mo) * 100 + d) * 100 + h) * 100 + mi) * 100 + se;
}

static int done(Database *db, const char *query, int result)
{
    dbPrintIO(db, query);
    return result;
}

static void printCom(const Communication *c)
{
    printf("  #%d  %s  %c  %s -> %s\n", c->comID, c->phoneNum, c->status,
           c->start, c->end[0] ? c->end : "...");
}

/* Current position of a device = its latest connection */
typedef struct { long long when; Connection c; } Latest;

static void keepLatest(const Connection *c, void *ctx)
{
    Latest *l = ctx;
    long long k = dateKey(c->timestamp);
    if (k >= l->when) {
        l->when = k;
        l->c = *c;
    }
}

/* 1 found, 0 never connected, -1 error */
static int current(Database *db, const char *phone, Connection *out)
{
    Latest l = { 0 };
    l.when = -1;
    if (dbConnectionsOf(db, phone, keepLatest, &l) < 0) return -1;
    if (l.when < 0) return 0;
    *out = l.c;
    return 1;
}

/* A device in communication, with where it is now */
typedef struct { Communication com; Connection at; double dist2; } Active;
typedef struct { Active *a; int n; } Actives;

/* One pass over Communications, then Idx4_num for each ongoing one */
static int loadActives(Database *db, Actives *list)
{
    TnBlock b;
    int cap = 0;
    list->a = NULL;
    list->n = 0;
    for (int i = 1; i <= db->com.h.nbBlocks; i++) {
        if (!tnReadBlock(&db->com, i, &b)) return 0;
        for (int j = 0; j < b.nb; j++) {
            Active x = { 0 };
            memcpy(&x.com, b.data + j * (int)sizeof x.com, sizeof x.com);
            if (x.com.status != 'O') continue;
            int found = current(db, x.com.phoneNum, &x.at);
            if (found < 0) return 0;
            if (!found) continue;
            if (list->n == cap) {
                cap = cap ? 2 * cap : 64;
                Active *p = realloc(list->a, (size_t)cap * sizeof *p);
                if (!p) return 0;
                list->a = p;
            }
            list->a[list->n++] = x;
        }
    }
    return 1;
}

static int load(const Actives *list, int stID)
{
    int n = 0;
    for (int i = 0; i < list->n; i++) n += list->a[i].at.stID == stID;
    return n;
}

static int congested(int devices, int capacity)
{
    return 10LL * devices >= 9LL * capacity;
}

static int covers(const Station *s, int x, int y)
{
    double dx = (double)x - s->x, dy = (double)y - s->y;
    return dx * dx + dy * dy <= (double)s->coverageRadius * s->coverageRadius;
}

/* 1 found, 0 absent, -1 error */
static int getStation(Database *db, int stID, Station *out)
{
    Block b;
    int i, j, found = searchStation(&db->sta, stID, &i, &j);
    if (found != 1) return found;
    if (!readBlock(&db->sta, i, &b)) return -1;
    *out = b.tab[j];
    return 1;
}

/* ---------------- Q1 ---------------- */

typedef struct { char (*phone)[PHONE_LEN + 1]; int n, failed; } Phones;
typedef struct { Communication *c; int n, failed; } History;

static void takePhone(const char *phone, void *ctx)
{
    Phones *p = ctx;
    void *q = realloc(p->phone, (size_t)(p->n + 1) * sizeof *p->phone);
    if (!q) { p->failed = 1; return; }
    p->phone = q;
    memcpy(p->phone[p->n++], phone, PHONE_LEN + 1);
}

static void takeCom(const Communication *c, void *ctx)
{
    History *h = ctx;
    Communication *q = realloc(h->c, (size_t)(h->n + 1) * sizeof *q);
    if (!q) { h->failed = 1; return; }
    h->c = q;
    h->c[h->n++] = *c;
}

static int byStart(const void *a, const void *b)
{
    long long x = dateKey(((const Communication *)a)->start);
    long long y = dateKey(((const Communication *)b)->start);
    return (x > y) - (x < y);
}

int queryHistory(Database *db, const char *name)
{
    Phones p = { 0 };
    int total = 0;
    dbResetIO(db);
    if (!name[0] || strlen(name) > NAME_LEN) return done(db, "Q1", -1);
    if (dbSearchName(db, name, 1, takePhone, &p) < 0 || p.failed) total = -1;
    else if (p.n == 0) printf("No subscriber named %s\n", name);

    for (int i = 0; total >= 0 && i < p.n; i++) {
        History h = { 0 };
        if (dbCommunicationsOf(db, p.phone[i], takeCom, &h) < 0 || h.failed) {
            total = -1;
        } else {
            printf("%s (%s): %d communication(s)\n", name, p.phone[i], h.n);
            if (h.n) qsort(h.c, (size_t)h.n, sizeof *h.c, byStart);
            for (int k = 0; k < h.n; k++) printCom(&h.c[k]);
            total += h.n;
        }
        free(h.c);
    }
    free(p.phone);
    return done(db, "Q1", total);
}

/* ---------------- Q2 ---------------- */

int queryCongested(Database *db)
{
    Actives list;
    Block b;
    int result = 0;
    dbResetIO(db);
    if (!loadActives(db, &list)) result = -1;
    for (int i = 1; result >= 0 && i <= db->sta.h.nbBlocks; i++) {
        if (!readBlock(&db->sta, i, &b)) { result = -1; break; }
        for (int j = 0; j < b.nb; j++) {
            Station s = b.tab[j];
            int n = load(&list, s.stID);
            if (!congested(n, s.maxcapacity)) continue;
            printf("Station %d is congested: %d/%d\n", s.stID, n, s.maxcapacity);
            for (int k = 0; k < list.n; k++)
                if (list.a[k].at.stID == s.stID) printCom(&list.a[k].com);
            result++;
        }
    }
    if (result == 0) printf("No congested station\n");
    free(list.a);
    return done(db, "Q2", result);          /* number of congested stations */
}

/* ---------------- Q3 ---------------- */

int queryFailures(Database *db, const char *t1, const char *t2)
{
    TnBlock b;
    Communication c;
    long long from = dateKey(t1), to = dateKey(t2);
    int count = 0;
    dbResetIO(db);
    if (from < 0 || to < from) return done(db, "Q3", -1);
    for (int i = 1; i <= db->com.h.nbBlocks; i++) {
        if (!tnReadBlock(&db->com, i, &b)) return done(db, "Q3", -1);
        for (int j = 0; j < b.nb; j++) {
            memcpy(&c, b.data + j * (int)sizeof c, sizeof c);
            if (c.status != 'D') continue;
            long long end = dateKey(c.end);
            if (end >= from && end <= to) {
                printCom(&c);
                count++;
            }
        }
    }
    printf("%d dropped communication(s)\n", count);
    return done(db, "Q3", count);
}

/* ---------------- Q4 ---------------- */

static int farthestFirst(const void *a, const void *b)
{
    double x = ((const Active *)a)->dist2, y = ((const Active *)b)->dist2;
    return (x < y) - (x > y);
}

int queryFarthest(Database *db, int stID, int n)
{
    Actives list;
    Station s;
    dbResetIO(db);
    if (n <= 0) return done(db, "Q4", -1);
    int found = getStation(db, stID, &s);
    if (found != 1) {
        if (found == 0) printf("Station %d does not exist\n", stID);
        return done(db, "Q4", found);
    }
    if (!loadActives(db, &list)) {
        free(list.a);
        return done(db, "Q4", -1);
    }
    int m = 0;                                  /* keep this station only */
    for (int k = 0; k < list.n; k++) {
        if (list.a[k].at.stID != stID) continue;
        double dx = (double)list.a[k].at.x - s.x, dy = (double)list.a[k].at.y - s.y;
        list.a[k].dist2 = dx * dx + dy * dy;
        list.a[m++] = list.a[k];
    }
    if (m) qsort(list.a, (size_t)m, sizeof *list.a, farthestFirst);
    if (n > m) n = m;
    printf("%d farthest active device(s) of station %d:\n", n, stID);
    for (int k = 0; k < n; k++)
        printf("  %s  <%d,%d>\n", list.a[k].com.phoneNum, list.a[k].at.x, list.a[k].at.y);
    free(list.a);
    return done(db, "Q4", n);
}

/* ---------------- Q5 ---------------- */

int queryHandover(Database *db, const char *phone)
{
    Actives list = { NULL, 0 };
    Connection at;
    Station s;
    Block b;
    int result = 0;
    dbResetIO(db);
    if (!memchr(phone, 0, PHONE_LEN + 1) || strlen(phone) != PHONE_LEN)
        return done(db, "Q5", -1);
    int found = current(db, phone, &at);
    if (found != 1) {
        if (found == 0) printf("%s has no connection\n", phone);
        return done(db, "Q5", found);
    }
    if (getStation(db, at.stID, &s) != 1 || !loadActives(db, &list)) {
        free(list.a);
        return done(db, "Q5", -1);
    }
    if (!congested(load(&list, s.stID), s.maxcapacity)) {
        printf("Station %d is not overloaded: no handover needed\n", s.stID);
        free(list.a);
        return done(db, "Q5", 0);
    }
    printf("%s is on overloaded station %d. Possible targets:\n", phone, at.stID);
    for (int i = 1; i <= db->sta.h.nbBlocks; i++) {
        if (!readBlock(&db->sta, i, &b)) { result = -1; break; }
        for (int j = 0; j < b.nb; j++) {
            Station t = b.tab[j];
            int n = load(&list, t.stID);
            if (t.stID == at.stID || !covers(&t, at.x, at.y) || congested(n, t.maxcapacity))
                continue;
            printf("  station %d  (load %d/%d)\n", t.stID, n, t.maxcapacity);
            result++;
        }
    }
    if (result == 0) printf("  none\n");
    free(list.a);
    return done(db, "Q5", result);
}
