#include <string.h>
#include "LOVnS.h"

/* ---------------- block level ---------------- */

static long offsetOf(int i)
{
    return (long)sizeof(LovHeader) + (long)(i - 1) * (long)sizeof(LovBlock);
}

static int writeHeader(LovFile *file)
{
    return fseek(file->f, 0, SEEK_SET) == 0 &&
           fwrite(&file->h, sizeof(LovHeader), 1, file->f) == 1;
}

int openLOV(LovFile *file, const char *path, char mode)
{
    memset(file, 0, sizeof *file);
    file->f = fopen(path, mode == 'n' ? "wb+" : "rb+");
    if (file->f == NULL) return 0;
    if (mode == 'n' ? writeHeader(file)
                    : fread(&file->h, sizeof(LovHeader), 1, file->f) == 1)
        return 1;
    fclose(file->f);
    file->f = NULL;
    return 0;
}

int closeLOV(LovFile *file)
{
    if (file->f == NULL) return 0;
    int ok = writeHeader(file);
    if (fclose(file->f) != 0) ok = 0;
    file->f = NULL;
    return ok;
}

int lovReadBlock(LovFile *file, int i, LovBlock *buf)
{
    if (i < 1 || i > file->h.nbBlocks) return 0;
    if (fseek(file->f, offsetOf(i), SEEK_SET) != 0 ||
        fread(buf, sizeof(LovBlock), 1, file->f) != 1) return 0;
    file->reads++;
    return 1;
}

int lovWriteBlock(LovFile *file, int i, const LovBlock *buf)
{
    if (i < 1 || i > file->h.nbBlocks) return 0;
    if (fseek(file->f, offsetOf(i), SEEK_SET) != 0 ||
        fwrite(buf, sizeof(LovBlock), 1, file->f) != 1) return 0;
    file->writes++;
    return 1;
}

int lovAllocBlock(LovFile *file)
{
    int i = file->h.freeHead;
    if (i == 0) return ++file->h.nbBlocks;      /* the caller writes it */
    LovBlock buf;
    if (!lovReadBlock(file, i, &buf)) return 0;
    file->h.freeHead = buf.next;
    return i;
}

int lovFreeBlock(LovFile *file, int i)
{
    LovBlock buf;
    memset(&buf, 0, sizeof buf);
    buf.next = file->h.freeHead;
    if (!lovWriteBlock(file, i, &buf)) return 0;
    file->h.freeHead = i;
    return 1;
}

/* ---------------- records inside a block ---------------- */

static int recSize(const char *p)
{
    unsigned short n;
    memcpy(&n, p, 2);
    return n;
}

static int validPhone(const char *phone)
{
    return strlen(phone) == PHONE_LEN && strspn(phone, "0123456789") == PHONE_LEN;
}

static int validSubscriber(const Subscriber *s)
{
    return memchr(s->phoneNum, 0, sizeof s->phoneNum) && validPhone(s->phoneNum) &&
           memchr(s->name, 0, sizeof s->name) && s->name[0] != '\0' &&
           memchr(s->address, 0, sizeof s->address);
}

/* Subscriber -> variable-size record; returns its size */
static int pack(const Subscriber *s, char *p)
{
    unsigned char nl = (unsigned char)strlen(s->name);
    unsigned char al = (unsigned char)strlen(s->address);
    unsigned short size = (unsigned short)(18 + nl + al);
    memcpy(p, &size, 2);
    memcpy(p + 2, s->phoneNum, PHONE_LEN);
    memcpy(p + 12, &s->balance, 4);
    p[16] = (char)nl;
    p[17] = (char)al;
    memcpy(p + 18, s->name, nl);
    memcpy(p + 18 + nl, s->address, al);
    return size;
}

static void unpack(const char *p, Subscriber *s)
{
    int nl = (unsigned char)p[16], al = (unsigned char)p[17];
    memset(s, 0, sizeof *s);
    memcpy(s->phoneNum, p + 2, PHONE_LEN);
    memcpy(&s->balance, p + 12, 4);
    memcpy(s->name, p + 18, nl);
    memcpy(s->address, p + 18 + nl, al);
}

/* Walks the list. Leaves in buf the block where phone is, or should go:
 * *i its number (0 if the list is empty), *prev its predecessor,
 * *pos the byte offset. Returns 1 found, 0 not found, -1 read error. */
static int locate(LovFile *file, const char *phone, LovBlock *buf,
                  int *i, int *prev, int *pos)
{
    *i = file->h.head;
    *prev = 0;
    *pos = 0;
    while (*i != 0) {
        if (!lovReadBlock(file, *i, buf)) return -1;
        for (*pos = 0; *pos < buf->used; *pos += recSize(buf->data + *pos)) {
            int c = memcmp(buf->data + *pos + 2, phone, PHONE_LEN);
            if (c >= 0) return c == 0;
        }
        if (buf->next == 0) break;
        *prev = *i;
        *i = buf->next;
    }
    return 0;
}

/* Puts rec at pos in block i (already in buf) and writes it. If it does not
 * fit, the block is split in two halves (by bytes). */
static int putRecord(LovFile *file, int i, LovBlock *buf, int pos, const char *rec)
{
    char tmp[SPACE + MAX_REC];
    int size = recSize(rec), total = buf->used + size;

    memcpy(tmp, buf->data, pos);
    memcpy(tmp + pos, rec, size);
    memcpy(tmp + pos + size, buf->data + pos, buf->used - pos);
    buf->nb++;

    if (total <= SPACE) {
        memcpy(buf->data, tmp, total);
        buf->used = total;
        return lovWriteBlock(file, i, buf);
    }

    int cut = 0, count = 0;
    while (cut < total / 2) {
        cut += recSize(tmp + cut);
        count++;
    }

    LovBlock right;
    memset(&right, 0, sizeof right);
    int r = lovAllocBlock(file);
    if (r == 0) return 0;
    right.nb = buf->nb - count;
    right.used = total - cut;
    right.next = buf->next;
    memcpy(right.data, tmp + cut, right.used);

    memset(buf->data, 0, SPACE);
    memcpy(buf->data, tmp, cut);
    buf->nb = count;
    buf->used = cut;
    buf->next = r;
    return lovWriteBlock(file, r, &right) && lovWriteBlock(file, i, buf);
}

static void cutRecord(LovBlock *buf, int pos)
{
    int size = recSize(buf->data + pos);
    memmove(buf->data + pos, buf->data + pos + size, buf->used - pos - size);
    buf->used -= size;
    buf->nb--;
}

/* ---------------- record level ---------------- */

int searchSubscriber(LovFile *file, const char *phone, Subscriber *out)
{
    LovBlock buf;
    int i, prev, pos;
    if (!validPhone(phone)) return -1;
    int found = locate(file, phone, &buf, &i, &prev, &pos);
    if (found == 1 && out != NULL) unpack(buf.data + pos, out);
    return found;
}

int insertSubscriber(LovFile *file, const Subscriber *s)
{
    LovBlock buf;
    char rec[MAX_REC];
    int i, prev, pos;
    if (!validSubscriber(s)) return -1;
    int found = locate(file, s->phoneNum, &buf, &i, &prev, &pos);
    if (found != 0) return found == 1 ? 0 : -1;

    pack(s, rec);
    if (i == 0) {                               /* empty list */
        memset(&buf, 0, sizeof buf);
        i = lovAllocBlock(file);
        if (i == 0) return -1;
        file->h.head = i;
    }
    if (!putRecord(file, i, &buf, pos, rec)) return -1;
    file->h.nbRecords++;
    return 1;
}

int updateSubscriber(LovFile *file, const Subscriber *s)
{
    LovBlock buf;
    char rec[MAX_REC];
    int i, prev, pos;
    if (!validSubscriber(s)) return -1;
    int found = locate(file, s->phoneNum, &buf, &i, &prev, &pos);
    if (found != 1) return found;

    pack(s, rec);                               /* the size may change */
    cutRecord(&buf, pos);
    return putRecord(file, i, &buf, pos, rec) ? 1 : -1;
}

int deleteSubscriber(LovFile *file, const char *phone)
{
    LovBlock buf, before;
    int i, prev, pos;
    if (!validPhone(phone)) return -1;
    int found = locate(file, phone, &buf, &i, &prev, &pos);
    if (found != 1) return found;

    cutRecord(&buf, pos);
    if (buf.nb > 0) {
        if (!lovWriteBlock(file, i, &buf)) return -1;
    } else {                                    /* remove the empty block */
        if (prev == 0) {
            file->h.head = buf.next;
        } else {
            if (!lovReadBlock(file, prev, &before)) return -1;
            before.next = buf.next;
            if (!lovWriteBlock(file, prev, &before)) return -1;
        }
        if (!lovFreeBlock(file, i)) return -1;
    }
    file->h.nbRecords--;
    return 1;
}

void displaySubscribers(LovFile *file)
{
    LovBlock buf;
    Subscriber s;
    printf("%d subscriber(s)\n", file->h.nbRecords);
    for (int i = file->h.head; i != 0; i = buf.next) {
        if (!lovReadBlock(file, i, &buf)) return;
        printf("Block %d (%d records, %d/%d bytes)\n", i, buf.nb, buf.used, SPACE);
        for (int pos = 0; pos < buf.used; pos += recSize(buf.data + pos)) {
            unpack(buf.data + pos, &s);
            printf("  %s  %d DA  %s, %s\n", s.phoneNum, s.balance, s.name, s.address);
        }
    }
}
