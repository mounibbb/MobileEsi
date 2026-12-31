/* wrappers over AbsMachine for Subscribers and Idx1_name: a failed
 * block operation stops the program instead of going on with bad data. */
#ifndef SUB_IO_H
#define SUB_IO_H
#include <stdio.h>
#include <stdlib.h>
#include "abs_machine.h"

static inline void ioFail(const TFile *f, const char *op, int blk)
{
    fprintf(stderr, "%s failed: %s, block %d\n", op, f->filename, blk);
    exit(EXIT_FAILURE);
}
static inline void mustRead(TFile *f, int blk, void *buf)
{ if (!ReadBlock(f, blk, buf)) ioFail(f, "ReadBlock", blk); }
static inline void mustWrite(TFile *f, int blk, const void *buf)
{ if (!WriteBlock(f, blk, buf)) ioFail(f, "WriteBlock", blk); }
static inline int mustAlloc(TFile *f)
{ int blk = AllocBlock(f); if (blk == NULL_BLOCK) ioFail(f, "AllocBlock", blk); return blk; }
static inline void mustFree(TFile *f, int blk)
{ if (!FreeBlock(f, blk)) ioFail(f, "FreeBlock", blk); }
#endif
