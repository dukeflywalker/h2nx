/*
 * The title's DSP programs translated to C ahead of time
 * (tools/dsp/dsp_translate.py), run in place of the interpreter.
 *
 * A translation holds the program words it was made from; it runs only while
 * program memory holds the same ones.
 */
#ifndef DSP_XLAT_H
#define DSP_XLAT_H

#include "dsp_cpu.h"

typedef struct {
    uint32_t addr, word;
} dsp_xlat_word_t;

typedef struct {
    const char *name;           /* NULL: the end of the list */
    bool is_gp;
    const dsp_xlat_word_t *words;
    uint32_t num_words;
    /* From core->pc until the frame is done (core->is_idle), max cycles have
     * gone by, or something it leaves to the interpreter. 0: nothing done. */
    int (*run)(dsp_core_t *core, uint32_t max);
} dsp_xlat_t;

extern const dsp_xlat_t dsp_xlats[];    /* in the generated file */

#endif
