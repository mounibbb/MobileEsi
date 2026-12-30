/* TnOF file (unordered, contiguous, fixed-size records), used for both
 * Communications and Connections. Each file holds one kind of record. */
#ifndef TNOF_H
#define TNOF_H

#include <stdio.h>

#define TN_SPACE 1000               /* bytes for records in a block */

typedef struct {
    int  comID;                     /* unique, assigned on insertion */
    char phoneNum[11];
    char start[20];                 /* "DD-MM-YYYY HH:MM:SS" */
    char end[20];                   /* empty while status is 'O' */
    char status;                    /* 'O' ongoing, 'T' terminated, 'D' dropped */
} Communication;

typedef struct {
    char timestamp[20];             /* "DD-MM-YYYY HH:MM:SS" */
    char phoneNum[11];
    int  x, y;                      /* device position */
    int  stID;
} Connection;

typedef struct {
    int  nb;                        /* records in the block */
    char data[TN_SPACE];
} TnBlock;

typedef struct {
    int recSize;                    /* size of the records of this file */
    int nbBlocks;
    int nbRecords;
    int nextID;                     /* next comID (communications only) */
} TnHeader;

typedef struct {
    FILE *f;
    TnHeader h;                     /* copy of the header in memory */
    long reads, writes;             /* block I/O counters */
} TnFile;

/* ---- shared engine. mode: 'n' new, 'o' old. Return 1 on success ---- */
int openCommunications(TnFile *file, const char *path, char mode);
int openConnections(TnFile *file, const char *path, char mode);
int closeTnOF(TnFile *file);
int tnReadBlock(TnFile *file, int i, TnBlock *buf);
int tnWriteBlock(TnFile *file, int i, const TnBlock *buf);
int tnAllocBlock(TnFile *file);

/* ---- record functions: 1 done/found, 0 absent, -1 error or bad data ---- */
int insertCommunication(TnFile *file, Communication *c);   /* sets c->comID */
int searchCommunication(TnFile *file, int comID, Communication *out, int *i, int *j);
int endCommunication(TnFile *file, int comID, char status, const char *end);
int deleteCommunication(TnFile *file, int comID);
int purgeCommunications(TnFile *file, const char *before); /* number removed */
void displayCommunications(TnFile *file);

int insertConnection(TnFile *file, const Connection *c);
/* first connection of that phone */
int searchConnection(TnFile *file, const char *phone, Connection *out, int *i, int *j);
int deleteConnection(TnFile *file, const char *phone, const char *timestamp);
/* Removes old connections, keeping phones with an ongoing communication
 * (com may be NULL). Returns the number removed. */
int purgeConnections(TnFile *file, TnFile *com, const char *before);
void displayConnections(TnFile *file);

#endif
