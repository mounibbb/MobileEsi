/* TOF file for the stations: contiguous file ordered on stID. */
#ifndef TOF_H
#define TOF_H

#include <stdio.h>

#define B 10                        /* records per block */

/* The record */
typedef struct {
    int stID;                       /* unique key */
    int x, y;                       /* position */
    int coverageRadius;
    int maxcapacity;                /* simultaneous communications */
} Station;

typedef struct {
    int nb;                         /* records used in the block */
    Station tab[B];
} Block;

typedef struct {
    int nbBlocks;
    int nbRecords;
} Header;

typedef struct {
    FILE *f;
    Header h;                       /* copy of the header in memory */
    long reads, writes;             /* block I/O counters */
} TOFile;

/* Block level. Blocks are numbered from 1. All return 1 on success. */
int openTOF(TOFile *file, const char *path, char mode);  /* 'n' new, 'o' old */
int closeTOF(TOFile *file);                              /* saves the header */
int readBlock(TOFile *file, int i, Block *buf);
int writeBlock(TOFile *file, int i, const Block *buf);
int allocBlock(TOFile *file);                            /* new block number */

/* Record level */
/* Binary search. *i, *j: position of the station, or where to insert it.
 * Returns 1 found, 0 not found, -1 read error. */
int searchStation(TOFile *file, int stID, int *i, int *j);
/* 1 done, 0 duplicate (insert) or absent (update, delete), -1 I/O error */
int insertStation(TOFile *file, Station s);
int updateStation(TOFile *file, Station s);
int deleteStation(TOFile *file, int stID);
void displayStations(TOFile *file);

#endif
