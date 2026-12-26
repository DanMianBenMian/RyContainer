#include <stdint.h>
#include <string.h>

#include "ry_pager.h"

void ry_pager_init(RyPager *p, RyDsc *dsc, ry_pager_commit_fn commit, void *ctx) {
    memset(p, 0, sizeof(*p));
    p->dsc = dsc;
    p->commit = commit;
    p->commit_ctx = ctx;
}

int ry_pager_attach(RyPager *p, RyInterp *in, uint8_t *bitmap) {
    if (!p || !in || !bitmap || !in->mem || in->mem_size == 0) return 0;
    in->page_fault = ry_pager_fault;
    in->page_fault_ctx = p;
    in->page_loaded = bitmap;
    in->page_loaded_bits = in->mem_size >> RY_PAGE_SHIFT;
    return 1;
}

int ry_pager_fault(RyInterp *in, uint64_t page_va, void *ctx) {
    RyPager *p = (RyPager *)ctx;
    if (!p || !in || !in->mem || page_va >= in->mem_size) return 0;
    if (p->commit && !p->commit(p->commit_ctx, page_va)) return 0;
    if (p->dsc) {
        uint32_t fi; uint64_t fo;
        if (ry_dsc_resolve(p->dsc, page_va, &fi, &fo)) {
            uint32_t len = (uint32_t)RY_PAGE_SIZE;
            /* Clamp to the end of the covering mapping. */
            for (uint32_t i = 0; i < p->dsc->map_count; i++) {
                const RyDscMap *m = &p->dsc->maps[i];
                if (page_va >= m->va && page_va - m->va < m->size) {
                    uint64_t left = m->size - (page_va - m->va);
                    if (len > left) len = (uint32_t)left;
                    break;
                }
            }
            memset(in->mem + page_va, 0, (size_t)RY_PAGE_SIZE);
            if (!p->dsc->read_file(p->dsc->ctx, fi, fo, in->mem + page_va, len))
                return 0;
        } else {
            memset(in->mem + page_va, 0, (size_t)RY_PAGE_SIZE);
        }
    }
    return 1;
}
