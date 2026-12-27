#ifndef RY_SPTM_H
#define RY_SPTM_H

#include <stdint.h>
#include "ry_interp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Install the SPTM/TXM monitor-call emulator on `in`.
 * `scratch_va` is the guest-visible per-CPU output area returned by
 * SPTM_FN_OUTPUT_AREA (endpoint 0x32); MAP_PAGE writes replaced-PTE results
 * there, which XNU immediately reloads from EL1. */
void ry_sptm_install(RyInterp *in, uint64_t scratch_va);
uint64_t ry_sptm_call_count(void);
uint32_t ry_sptm_last_endpoint(void);

#ifdef __cplusplus
}
#endif
#endif
