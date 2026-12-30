#include <string.h>
#include "TOF.h"

/* ---------------- block level ---------------- */

static long offset(int i)
{
    return (long)sizeof(Header) + (long)(i - 1) * (long)sizeof(Block);
}

static int writeHeader(TOFile *file)
{
    return fseek(file->f, 0, SEEK_SET) == 0 &&
           fwrite(&file->h, sizeof(Header), 1, file->f) == 1;
}

int openTOF(TOFile *file, const char *path, char mode)
{
    memset(file, 0, sizeof *file);
    file->f = fopen(path, mode == 'n' ? "wb+" : "rb+");
    if (file->f == NULL) return 0;
    if (mode == 'n' ? writeHeader(file)
                    : fread(&file->h, sizeof(Header), 1, file->f) == 1)
        return 1;
    fclose(file->f);
    file->f = NULL;
    return 0;
}

int closeTOF(TOFile *file)
{
    if (file->f == NULL) return 0;
    int ok = writeHeader(file);
    if (fclose(file->f) != 0) ok = 0;
    file->f = NULL;
    return ok;
}

int readBlock(TOFile *file, int i, Block *buf)
{
    if (i < 1 || i > file->h.nbBlocks) return 0;
    if (fseek(file->f, offset(i), SEEK_SET) != 0 ||
        fread(buf, sizeof(Block), 1, file->f) != 1) return 0;
    file->reads++;
    return 1;
}

int writeBlock(TOFile *file, int i, const Block *buf)
{
    if (i < 1 || i > file->h.nbBlocks) return 0;
    if (fseek(file->f, offset(i), SEEK_SET) != 0 ||
        fwrite(buf, sizeof(Block), 1, file->f) != 1) return 0;
    file->writes++;
    return 1;
}

int allocBlock(TOFile *file)
{
    return ++file->h.nbBlocks;          /* the caller writes it */
}

/* ---------------- record level ---------------- */

int searchStation(TOFile *file, int stID, int *i, int *j)
{
    Block buf;
    int low = 1, high = file->h.nbBlocks, target = 1;

    *i = 1;
    *j = 0;
    if (high == 0) return 0;

    /* last block whose first key is <= stID */
    while (low <= high) {
        int mid = (low + high) / 2;
        if (!readBlock(file, mid, &buf)) return -1;
        if (buf.tab[0].stID <= stID) {
            target = mid;
            if (stID <= buf.tab[buf.nb - 1].stID) break;
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    if (!readBlock(file, target, &buf)) return -1;

    /* binary search inside the block */
    int lo = 0, hi = buf.nb - 1;
    *i = target;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (buf.tab[m].stID == stID) {
            *j = m;
            return 1;
        }
        if (buf.tab[m].stID < stID) lo = m + 1;
        else hi = m - 1;
    }
    *j = lo;
    return 0;
}

int insertStation(TOFile *file, Station s)
{
    Block buf;
    int i, j;
    int found = searchStation(file, s.stID, &i, &j);
    if (found != 0) return found == 1 ? 0 : -1;

    for (;;) {
        if (j == B) {                   /* goes into the next block */
            i++;
            j = 0;
        }
        if (i > file->h.nbBlocks) {
            i = allocBlock(file);
            memset(&buf, 0, sizeof buf);
        } else if (!readBlock(file, i, &buf)) {
            return -1;
        }
        if (buf.nb < B) {               /* room: shift and stop */
            memmove(&buf.tab[j + 1], &buf.tab[j], (buf.nb - j) * sizeof(Station));
            buf.tab[j] = s;
            buf.nb++;
            if (!writeBlock(file, i, &buf)) return -1;
            break;
        }
        Station last = buf.tab[B - 1];  /* full: the last record moves on */
        memmove(&buf.tab[j + 1], &buf.tab[j], (B - 1 - j) * sizeof(Station));
        buf.tab[j] = s;
        if (!writeBlock(file, i, &buf)) return -1;
        s = last;
        i++;
        j = 0;
    }
    file->h.nbRecords++;
    return 1;
}

int updateStation(TOFile *file, Station s)
{
    Block buf;
    int i, j;
    int found = searchStation(file, s.stID, &i, &j);
    if (found != 1) return found;
    if (!readBlock(file, i, &buf)) return -1;
    buf.tab[j] = s;
    return writeBlock(file, i, &buf) ? 1 : -1;
}

int deleteStation(TOFile *file, int stID)
{
    Block buf, next;
    int i, j;
    int found = searchStation(file, stID, &i, &j);
    if (found != 1) return found;
    if (!readBlock(file, i, &buf)) return -1;

    memmove(&buf.tab[j], &buf.tab[j + 1], (buf.nb - j - 1) * sizeof(Station));
    buf.nb--;

    while (i < file->h.nbBlocks) {      /* pull one record from each next block */
        if (!readBlock(file, i + 1, &next)) return -1;
        buf.tab[buf.nb++] = next.tab[0];
        if (!writeBlock(file, i, &buf)) return -1;
        memmove(&next.tab[0], &next.tab[1], (next.nb - 1) * sizeof(Station));
        next.nb--;
        buf = next;
        i++;
    }
    if (buf.nb == 0) file->h.nbBlocks--;
    else if (!writeBlock(file, i, &buf)) return -1;

    file->h.nbRecords--;
    return 1;
}

void displayStations(TOFile *file)
{
    Block buf;
    printf("%d station(s) in %d block(s)\n", file->h.nbRecords, file->h.nbBlocks);
    for (int i = 1; i <= file->h.nbBlocks; i++) {
        if (!readBlock(file, i, &buf)) return;
        for (int j = 0; j < buf.nb; j++) {
            Station s = buf.tab[j];
            printf("  stID=%d  position=<%d,%d>  radius=%d  capacity=%d  (block %d)\n",
                   s.stID, s.x, s.y, s.coverageRadius, s.maxcapacity, i);
        }
    }
}
