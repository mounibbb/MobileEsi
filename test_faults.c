/* Makes one allocation fail. GNU ld only (--wrap). */
#define _POSIX_C_SOURCE 200809L
#include "database.h"
#include <sys/wait.h>
#include <unistd.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>

static int failRealloc, failMalloc, failCalloc;  /* k: fail the k-th call from now */
static int failAny;                  /* same, counting all three together */
static int hit(int *k) { return *k && --*k == 0; }
void *__real_realloc(void *p, size_t n);
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t size);
void *__wrap_realloc(void *p, size_t n)
{ return hit(&failRealloc) || hit(&failAny) ? NULL : __real_realloc(p, n); }
void *__wrap_malloc(size_t n)
{ return hit(&failMalloc) || hit(&failAny) ? NULL : __real_malloc(n); }
void *__wrap_calloc(size_t n, size_t size)
{ return hit(&failCalloc) || hit(&failAny) ? NULL : __real_calloc(n, size); }

/* lets the parent tell exit() apart from a crash; skips leak reports */
static void exited(void) { _exit(3); }

/* NameIdx_BulkLoad returns -1 and writes nothing whichever allocation fails */
static void nameIndexOom(void)
{
    TFile f;
    TNameKeyRef key = { "Amine", "0500000001" };
    int *counters[] = { &failMalloc, &failCalloc };
    for (int c = 0; c < 2; c++) {
        remove("tfl.idx");                       /* each pass needs an empty index */
        assert(OpenFile(&f, "tfl.idx"));
        for (int k = 1;; k++) {
            TIOSnapshot t = IOSnapshotStart();
            *counters[c] = k;
            int rc = NameIdx_BulkLoad(&f, &key, 1, 0.75);
            int fired = *counters[c] == 0;
            *counters[c] = 0;
            if (!fired) { assert(rc == 0); break; }
            long rd, wr;
            IOSnapshotDelta(t, &rd, &wr);
            assert(rc == -1 && wr == 0 && GetHeader(&f).lastBlockNum == 0);
        }
        CloseFile(&f);
    }
    remove("tfl.idx");
}

/* Sub_BulkLoad exits on lack of memory: the database must reopen empty */
static int subBulkOom(void)
{
    static TSubscriber subs[100];
    for (int i = 0; i < 100; i++) {
        char phone[32];
        snprintf(phone, sizeof phone, "05%08d", i);
        memset(&subs[i], 0, sizeof subs[i]);
        memcpy(subs[i].phone, phone, PHONE_LEN);
        strcpy(subs[i].name, "Amine");
    }
    for (int k = 1;; k++) {
        fflush(stdout);
        pid_t pid = fork();
        assert(pid >= 0);
        if (pid == 0) {
            Database db;
            assert(dbOpen(&db, "tfl", 'N') == OP_OK);
            atexit(exited);
            failAny = k;
            OpResult r = opSubBulkLoad(&db, subs, 100, 0.75);
            failAny = 0;
            _exit(r == OP_OK ? 0 : 1);
        }
        int status;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
        if (WEXITSTATUS(status) == 0) return k - 1;
        assert(WEXITSTATUS(status) == 3);
        Database db;
        assert(dbOpen(&db, "tfl", 'O') == OP_OK);
        assert(GetHeader(&db.subs.data).recordCount == 0);
        assert(opSubBulkLoad(&db, subs, 100, 0.75) == OP_OK);
        assert(dbCheck(&db) && dbClose(&db) == OP_OK);
    }
}

int main(void)
{
    Database db;
    TSubscriber s;
    int id, other = -5;
    memset(&s, 0, sizeof s);
    memcpy(s.phone, "0500000001", PHONE_LEN);
    strcpy(s.name, "Amine");
    assert(dbOpen(&db, "tfl", 'N') == OP_OK && opSubInsert(&db, &s) == OP_OK);

    /* out of memory while looking for calls is not "no calls" */
    assert(opCommStart(&db, s.phone, "01-01-2027 10:00:00", &id) == OP_OK);
    failRealloc = 1;
    assert(opCommStart(&db, s.phone, "01-01-2027 10:01:00", &other) == OP_ERROR && other == -5);
    failRealloc = 1;
    assert(opSubDelete(&db, s.phone) == OP_ERROR);
    assert(dbCheck(&db));
    assert(dbClose(&db) == OP_OK);

    /* every allocation of a communication bulk load: a failure leaves it retryable */
    TCommRecord rec[200];
    memset(rec, 0, sizeof rec);
    for (int i = 0; i < 200; i++) {
        memcpy(rec[i].phoneNum, s.phone, PHONE_LEN);
        strcpy(rec[i].start, "01-01-2027 10:00:00");
        strcpy(rec[i].end, "01-01-2027 11:00:00");
        rec[i].status = 'T';
    }
    assert(dbOpen(&db, "tfl", 'N') == OP_OK && opSubInsert(&db, &s) == OP_OK);
    int failures = 0;
    for (int k = 1;; k++) {
        failAny = k;
        OpResult r = opCommBulkLoad(&db, rec, 200, 0.75);
        failAny = 0;
        if (r == OP_OK) break;
        assert(r == OP_ERROR && CommunicationsIsEmpty(&db.comm));
        failures++;
    }
    assert(failures >= 3 && dbCheck(&db) && dbClose(&db) == OP_OK);
    nameIndexOom();
    int subFailures = subBulkOom();
    assert(subFailures >= 3);
    const char *e[] = {".dat", ".nam", ".num", ".com", ".cix"};
    for (int i = 0; i < 5; i++) { char p[32]; snprintf(p, sizeof p, "tfl%s", e[i]); remove(p); }
    printf("faults: ok (bulk load allocation failures: %d calls, %d subscribers)\n",
           failures, subFailures);
    return 0;
}
