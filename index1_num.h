/* Idx1_num: sparse clustering table index, one entry per subscriber block,
 * sorted on the first phone of the block. Held in memory while open.
 * On disk: blocks of nRec(2) then entries firstPhone(10) block(4). */
#ifndef INDEX_NUM_H
#define INDEX_NUM_H
#ifndef IDX_COMMON
#define IDX_COMMON
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#ifndef BLOCK_SIZE
#define BLOCK_SIZE 1024
#endif
#define PHONE_LEN 10
#define NAME_MAX_LEN 50
enum { MS_OK = 0, MS_IO = -1, MS_INVAL = -2, MS_FORMAT = -3,
       MS_NOTFOUND = -4, MS_DUP = -5, MS_NOMEM = -6, MS_CORRUPT = -7 };
enum { FT_IDXNUM = 1, FT_IDXNAME, FT_IDXCOM, FT_IDXCON };
/* header fields */
enum { H_NBLOCKS, H_FREE, H_NRECORDS, H_TYPE, H_SPEC0, H_SPEC1, H_SPEC2, H_SPEC3, H_NFIELDS };
typedef enum { AM_CREATE, AM_OPEN } AMMode;

typedef struct { uint32_t block; uint16_t slot; } RID;    /* TnOF address */

typedef struct {
    FILE    *fp;
    int      wasClean, damaged;     /* damaged or killed: rebuild the index */
    long     reads, writes;         /* block I/O counters */
    uint32_t h[H_NFIELDS];
} IdxFile;
#endif

#define IDXNUM_PER_BLOCK ((BLOCK_SIZE - 8) / (PHONE_LEN + 4))

typedef struct {
    char     first[PHONE_LEN];   /* lowest phone in the block */
    uint32_t block;              /* subscriber block number */
} IdxEntry;

typedef struct {
    IdxFile   *f;
    IdxEntry *e;
    int       n, cap, dirty;
} IdxNum;

int idxnum_open(IdxNum *x, const char *path, AMMode mode);   /* loads */
int idxnum_save(IdxNum *x);
int idxnum_close(IdxNum *x);                                 /* saves */
/* Entry that covers phone: position, or -1 if the table is empty */
int idxnum_locate(const IdxNum *x, const char *phone);
int idxnum_position(const IdxNum *x, uint32_t block);
/* Insert the entry of a block, or update its key */
int idxnum_set(IdxNum *x, uint32_t block, const char *first);
int idxnum_remove(IdxNum *x, uint32_t block);
#endif
