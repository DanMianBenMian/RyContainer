/*
 * Demand-paging glue between RyInterp's sparse guest address space and
 * RyDsc's split dyld_shared_cache files.
 *
 * Host allocates in->mem as a reserved (not committed) 12 GiB virtual range
 * and supplies a commit callback (VirtualAlloc MEM_COMMIT on Windows, a no-op
 * on iOS where mmap demand-commits anonymous pages).  On the first access to
 * a guest page, ry_pager_fault() commits it and, if it falls in the DSC VA
 * range, fills 4 KiB from the corresponding subcache file.  The interpreter
 * then fetches/executes those bytes as ordinary data -- no JIT, no PROT_EXEC.
 */
#ifndef RY_PAGER_H
#define RY_PAGER_H

#include <stdint.h>
#include "ry_dsc.h"
#include "ry_interp.h"

typedef int (*ry_pager_commit_fn)(void *ctx, uint64_t page_va);

typedef struct {
    RyDsc *dsc;
    ry_pager_commit_fn commit;
    void *commit_ctx;
} RyPager;

void ry_pager_init(RyPager *p, RyDsc *dsc, ry_pager_commit_fn commit, void *ctx);

/* Attach pager to an interpreter; bitmap is a host-owned zeroed buffer of
 * at least (mem_size / 4096 / 8) bytes. */
int ry_pager_attach(RyPager *p, RyInterp *in, uint8_t *bitmap);

/* ry_page_fault_fn implementation. */
int ry_pager_fault(RyInterp *in, uint64_t page_va, void *ctx);

#endif
