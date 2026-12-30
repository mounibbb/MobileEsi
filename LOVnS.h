/* LOVnS file for the subscribers: linked list of blocks, ordered on phoneNum,
 * variable-size records, no straddling. */
#ifndef LOVNS_H
#define LOVNS_H

#include <stdio.h>

#define PHONE_LEN 10
#define NAME_LEN  50
#define ADDR_LEN  100
#define SPACE     1000              /* bytes for records in a block */
/* stored record: size(2) phone(10) balance(4) nameLen(1) addrLen(1) name address */
#define MAX_REC   (18 + NAME_LEN + ADDR_LEN)

/* The record (in memory) */
typedef struct {
    char phoneNum[PHONE_LEN + 1];   /* unique key */
    int  balance;                   /* DA */
    char name[NAME_LEN + 1];        /* variable size */
    char address[ADDR_LEN + 1];     /* variable size */
} Subscriber;

typedef struct {
    int  next;                      /* next block, 0 = end of list */
    int  nb;                        /* records in the block */
    int  used;                      /* bytes used in data */
    char data[SPACE];               /* records stored one after another */
} LovBlock;

typedef struct {
    int head;                       /* first block of the list */
    int freeHead;                   /* first free block */
    int nbBlocks;                   /* blocks allocated in the file */
    int nbRecords;
} LovHeader;

typedef struct {
    FILE *f;
    LovHeader h;                    /* copy of the header in memory */
    long reads, writes;             /* block I/O counters */
} LovFile;

/* Block level. Blocks are numbered from 1. They return 1 on success. */
int openLOV(LovFile *file, const char *path, char mode);   /* 'n' new, 'o' old */
int closeLOV(LovFile *file);                               /* saves the header */
int lovReadBlock(LovFile *file, int i, LovBlock *buf);
int lovWriteBlock(LovFile *file, int i, const LovBlock *buf);
int lovAllocBlock(LovFile *file);                          /* number, 0 = error */
int lovFreeBlock(LovFile *file, int i);

/* Record level: 1 done/found, 0 duplicate or absent, -1 error or bad data */
int searchSubscriber(LovFile *file, const char *phone, Subscriber *out);
int insertSubscriber(LovFile *file, const Subscriber *s);
int updateSubscriber(LovFile *file, const Subscriber *s);  /* by phoneNum */
int deleteSubscriber(LovFile *file, const char *phone);
void displaySubscribers(LovFile *file);

#endif
