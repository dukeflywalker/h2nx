/* dsp_compat.h -- what xemu's DSP files take from QEMU, for this tree. */
#ifndef DSP_COMPAT_H
#define DSP_COMPAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

#define DPRINTF(...) do { } while (0)

/* A check that fails must not end the game: it leaves the DSP's run (a
 * longjmp to dsp_run_frame, dsp.c), which reports it once and gives the
 * frame back; the APU then mixes as it did without the DSPs. */
#if defined(__GNUC__)
__attribute__((noreturn, cold))
#endif
void dsp_fault(const char *what, const char *file, int line);
#undef assert
#define assert(x) ((x) ? (void)0 : dsp_fault(#x, __FILE__, __LINE__))

#endif
