#include <string.h>
#include "TnOF.h"

/* ================= shared engine ================= */

static long offsetOf(int i)
{
    return (long)sizeof(TnHeader) + (long)(i - 1) * (long)sizeof(TnBlock);
}

static int writeHeader(TnFile *file)
{
    return fseek(file->f, 0, SEEK_SET) == 0 &&
           fwrite(&file->h, sizeof(TnHeader), 1, file->f) == 1;
}

static int openTnOF(TnFile *file, const char *path, char mode, int recSize)
{
    memset(file, 0, sizeof *file);
    file->f = fopen(path, mode == 'n' ? "wb+" : "rb+");
    if (file->f == NULL) return 0;
    if (mode == 'n') {
        file->h.recSize = recSize;
        file->h.nextID = 1;
        if (writeHeader(file)) return 1;
    } else if (fread(&file->h, sizeof(TnHeader), 1, file->f) == 1 &&
               file->h.recSize == recSize) {
        return 1;
    }
    fclose(file->f);
    file->f = NULL;
    return 0;
}

int openCommunications(TnFile *file, const char *path, char mode)
{
    return openTnOF(file, path, mode, sizeof(Communication));
}

int openConnections(TnFile *file, const char *path, char mode)
{
    return openTnOF(file, path, mode, sizeof(Connection));
}

int closeTnOF(TnFile *file)
{
    if (file->f == NULL) return 0;
    int ok = writeHeader(file);
    if (fclose(file->f) != 0) ok = 0;
    file->f = NULL;
    return ok;
}

int tnReadBlock(TnFile *file, int i, TnBlock *buf)
{
    if (i < 1 || i > file->h.nbBlocks) return 0;
    if (fseek(file->f, offsetOf(i), SEEK_SET) != 0 ||
        fread(buf, sizeof(TnBlock), 1, file->f) != 1) return 0;
    file->reads++;
    return 1;
}

int tnWriteBlock(TnFile *file, int i, const TnBlock *buf)
{
    if (i < 1 || i > file->h.nbBlocks) return 0;
    if (fseek(file->f, offsetOf(i), SEEK_SET) != 0 ||
        fwrite(buf, sizeof(TnBlock), 1, file->f) != 1) return 0;
    file->writes++;
    return 1;
}

int tnAllocBlock(TnFile *file)
{
    return ++file->h.nbBlocks;          /* the caller writes it */
}

static int perBlock(const TnFile *file) { return TN_SPACE / file->h.recSize; }

static char *slot(const TnFile *file, TnBlock *buf, int j)
{
    return buf->data + j * file->h.recSize;
}

/* Insert at the end of the file */
static int append(TnFile *file, const void *rec)
{
    TnBlock buf;
    int i = file->h.nbBlocks;
    if (i > 0 && !tnReadBlock(file, i, &buf)) return 0;
    if (i == 0 || buf.nb == perBlock(file)) {
        i = tnAllocBlock(file);
        memset(&buf, 0, sizeof buf);
    }
    memcpy(slot(file, &buf, buf.nb), rec, file->h.recSize);
    buf.nb++;
    if (!tnWriteBlock(file, i, &buf)) return 0;
    file->h.nbRecords++;
    return 1;
}

/* Physical deletion: the last record of the file fills the hole.
 * Note: that record changes address (matters for an index). */
static int removeAt(TnFile *file, int i, int j)
{
    TnBlock buf, last;
    int n = file->h.nbBlocks;
    if (!tnReadBlock(file, n, &last)) return 0;
    last.nb--;
    if (i == n) {
        if (j != last.nb)
            memcpy(slot(file, &last, j), slot(file, &last, last.nb), file->h.recSize);
    } else {
        if (!tnReadBlock(file, i, &buf)) return 0;
        memcpy(slot(file, &buf, j), slot(file, &last, last.nb), file->h.recSize);
        if (!tnWriteBlock(file, i, &buf)) return 0;
    }
    if (last.nb == 0) file->h.nbBlocks--;
    else if (!tnWriteBlock(file, n, &last)) return 0;
    file->h.nbRecords--;
    return 1;
}

/* Sequential search: first record accepted by match */
typedef int (*Match)(const void *rec, const void *arg);

static int find(TnFile *file, Match match, const void *arg, void *out, int *i, int *j)
{
    TnBlock buf;
    for (int b = 1; b <= file->h.nbBlocks; b++) {
        if (!tnReadBlock(file, b, &buf)) return -1;
        for (int s = 0; s < buf.nb; s++)
            if (match(slot(file, &buf, s), arg)) {
                if (out) memcpy(out, slot(file, &buf, s), file->h.recSize);
                if (i) *i = b;
                if (j) *j = s;
                return 1;
            }
    }
    return 0;
}

/* "DD-MM-YYYY HH:MM:SS" -> YYYYMMDDHHMMSS (comparable), -1 if malformed */
static long long dateKey(const char *s)
{
    int d, mo, y, h, mi, se;
    if (strlen(s) != 19 ||
        sscanf(s, "%2d-%2d-%4d %2d:%2d:%2d", &d, &mo, &y, &h, &mi, &se) != 6 ||
        d < 1 || d > 31 || mo < 1 || mo > 12 || h < 0 || h > 23 ||
        mi < 0 || mi > 59 || se < 0 || se > 59)
        return -1;
    return ((((y * 100LL + mo) * 100 + d) * 100 + h) * 100 + mi) * 100 + se;
}

static int validPhone(const char *p)
{
    return strlen(p) == 10 && strspn(p, "0123456789") == 10;
}

/* ================= communications ================= */

static int byComID(const void *rec, const void *arg)
{
    return ((const Communication *)rec)->comID == *(const int *)arg;
}

int insertCommunication(TnFile *file, Communication *c)
{
    Communication r;
    if (!validPhone(c->phoneNum) || dateKey(c->start) < 0) return -1;
    memset(&r, 0, sizeof r);            /* a new communication is ongoing */
    r.comID = file->h.nextID;
    strcpy(r.phoneNum, c->phoneNum);
    strcpy(r.start, c->start);
    r.status = 'O';
    if (!append(file, &r)) return -1;
    file->h.nextID++;
    *c = r;
    return 1;
}

int searchCommunication(TnFile *file, int comID, Communication *out, int *i, int *j)
{
    Communication r;                    /* records are copied, not cast */
    TnBlock buf;
    for (int b = 1; b <= file->h.nbBlocks; b++) {
        if (!tnReadBlock(file, b, &buf)) return -1;
        for (int s = 0; s < buf.nb; s++) {
            memcpy(&r, slot(file, &buf, s), sizeof r);
            if (byComID(&r, &comID)) {
                if (out) *out = r;
                if (i) *i = b;
                if (j) *j = s;
                return 1;
            }
        }
    }
    return 0;
}

int endCommunication(TnFile *file, int comID, char status, const char *end)
{
    Communication c;
    TnBlock buf;
    int i, j, found = searchCommunication(file, comID, &c, &i, &j);
    if (found != 1) return found;
    if (c.status != 'O' || (status != 'T' && status != 'D') ||
        dateKey(end) < dateKey(c.start)) return -1;
    c.status = status;
    strcpy(c.end, end);
    if (!tnReadBlock(file, i, &buf)) return -1;
    memcpy(slot(file, &buf, j), &c, sizeof c);
    return tnWriteBlock(file, i, &buf) ? 1 : -1;
}

int deleteCommunication(TnFile *file, int comID)
{
    int i, j, found = searchCommunication(file, comID, NULL, &i, &j);
    if (found != 1) return found;
    return removeAt(file, i, j) ? 1 : -1;
}

int purgeCommunications(TnFile *file, const char *before)
{
    long long limit = dateKey(before);
    TnBlock buf;
    Communication c;
    int count = 0, i = 1;
    if (limit < 0) return -1;
    while (i <= file->h.nbBlocks) {
        int j;
        if (!tnReadBlock(file, i, &buf)) return -1;
        for (j = 0; j < buf.nb; j++) {
            memcpy(&c, slot(file, &buf, j), sizeof c);
            if (c.status != 'O' && dateKey(c.end) < limit) break;
        }
        if (j == buf.nb) { i++; continue; }
        if (!removeAt(file, i, j)) return -1;   /* then read block i again */
        count++;
    }
    return count;
}

void displayCommunications(TnFile *file)
{
    TnBlock buf;
    Communication c;
    printf("%d communication(s)\n", file->h.nbRecords);
    for (int i = 1; i <= file->h.nbBlocks; i++) {
        if (!tnReadBlock(file, i, &buf)) return;
        for (int j = 0; j < buf.nb; j++) {
            memcpy(&c, slot(file, &buf, j), sizeof c);
            printf("  #%d  %s  %c  %s -> %s\n", c.comID, c.phoneNum, c.status,
                   c.start, c.end[0] ? c.end : "...");
        }
    }
}

/* ================= connections ================= */

typedef struct { const char *phone, *timestamp; } ConKey;   /* NULL = any time */

static int byConKey(const void *rec, const void *arg)
{
    Connection c;
    const ConKey *k = arg;
    memcpy(&c, rec, sizeof c);
    return strcmp(c.phoneNum, k->phone) == 0 &&
           (k->timestamp == NULL || strcmp(c.timestamp, k->timestamp) == 0);
}

int insertConnection(TnFile *file, const Connection *c)
{
    Connection r;
    if (!validPhone(c->phoneNum) || dateKey(c->timestamp) < 0) return -1;
    memset(&r, 0, sizeof r);
    strcpy(r.timestamp, c->timestamp);
    strcpy(r.phoneNum, c->phoneNum);
    r.x = c->x;
    r.y = c->y;
    r.stID = c->stID;
    return append(file, &r) ? 1 : -1;
}

int searchConnection(TnFile *file, const char *phone, Connection *out, int *i, int *j)
{
    ConKey k = { phone, NULL };
    return find(file, byConKey, &k, out, i, j);
}

int deleteConnection(TnFile *file, const char *phone, const char *timestamp)
{
    ConKey k = { phone, timestamp };
    int i, j, found = find(file, byConKey, &k, NULL, &i, &j);
    if (found != 1) return found;
    return removeAt(file, i, j) ? 1 : -1;
}

static int isOngoingFor(const void *rec, const void *phone)
{
    Communication c;
    memcpy(&c, rec, sizeof c);
    return c.status == 'O' && strcmp(c.phoneNum, phone) == 0;
}

int purgeConnections(TnFile *file, TnFile *com, const char *before)
{
    long long limit = dateKey(before);
    TnBlock buf;
    Connection c;
    int count = 0, i = 1;
    if (limit < 0) return -1;
    while (i <= file->h.nbBlocks) {
        int j;
        if (!tnReadBlock(file, i, &buf)) return -1;
        for (j = 0; j < buf.nb; j++) {
            memcpy(&c, slot(file, &buf, j), sizeof c);
            if (dateKey(c.timestamp) >= limit) continue;
            int busy = com ? find(com, isOngoingFor, c.phoneNum, NULL, NULL, NULL) : 0;
            if (busy < 0) return -1;
            if (!busy) break;
        }
        if (j == buf.nb) { i++; continue; }
        if (!removeAt(file, i, j)) return -1;
        count++;
    }
    return count;
}

void displayConnections(TnFile *file)
{
    TnBlock buf;
    Connection c;
    printf("%d connection(s)\n", file->h.nbRecords);
    for (int i = 1; i <= file->h.nbBlocks; i++) {
        if (!tnReadBlock(file, i, &buf)) return;
        for (int j = 0; j < buf.nb; j++) {
            memcpy(&c, slot(file, &buf, j), sizeof c);
            printf("  %s  %s  <%d,%d>  station %d\n",
                   c.timestamp, c.phoneNum, c.x, c.y, c.stID);
        }
    }
}
