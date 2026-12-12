/*
 * A frame the translated DSP program did not do as the interpreter did
 * (RECOMP_APU_DSP_CHECK=1 RECOMP_APU_DSP_CHECK_SAVE=<file>), instruction by
 * instruction: where they part.
 *
 *   dsp_translate.py --trace trace.c gp-XXXXXXXX.bin
 *   cc -O1 -w -DDSP_XLAT -I../../src/apu/dsp -o replay replay.c trace.c \
 *      ../../src/apu/dsp/dsp_cpu.c ../../src/apu/dsp/dsp_dma.c
 *   ./replay <file>
 */
#include "dsp_compat.h"
typedef struct { uint32_t pc; int64_t a, b; uint32_t v[8]; } step_t;
static step_t *log_[2];
static unsigned n_[2];
static int way_;
#define MAXSTEP 400000
void xlat_trace(uint32_t pc, int64_t a, int64_t b, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1,
                uint32_t r0, uint32_t r1, uint32_t r4, uint32_t r5)
{
    step_t s = { pc, a, b, { x0, x1, y0, y1, r0, r1, r4, r5 } };
    if (n_[way_] < MAXSTEP) log_[way_][n_[way_]++] = s;
}
#include "../../src/apu/dsp/dsp.c"

int main(int argc, char **argv)
{
    static DSPState start, dsp;
    static uint32_t w0[0xF000 / 4], win[0x10000 / 4], end[2][0xF000 / 4];
    static uint8_t plain[4096];
    FILE *f = fopen(argv[1], "rb");
    unsigned i, j, k;
    if (!f || fread(&start, sizeof start, 1, f) != 1 || fread(w0, sizeof w0, 1, f) != 1 || fread(&s_xfers, sizeof s_xfers, 1, f) != 1)
        return 1;
    for (i = 0; i < s_xfers; i++) {
        fread(&s_xfer[i], sizeof s_xfer[i], 1, f);
        s_xfer[i].data = malloc(s_xfer[i].len + 1);
        fread(s_xfer[i].data, 1, s_xfer[i].len, f);
    }
    s_replay = true;
    log_[0] = malloc(MAXSTEP * sizeof(step_t)); log_[1] = malloc(MAXSTEP * sizeof(step_t));
    for (way_ = 1; way_ >= 0; way_--) {
        dsp_init(&dsp, win, NULL, check_scratch, check_fifo, start.is_gp);
        memcpy(win, w0, sizeof w0);
        memcpy(dsp.core.registers, start.core.registers, sizeof start.core.registers);
        memcpy(dsp.core.stack, start.core.stack, sizeof start.core.stack);
        dsp.core.pc = start.core.pc;
        dsp.interrupts = start.interrupts;
        { DSPDMAState d = start.dma; d.mem_opaque = dsp.dma.mem_opaque; d.mem_read = dsp.dma.mem_read; d.mem_write = dsp.dma.mem_write;
          d.rw_opaque = NULL; d.scratch_rw = check_scratch; d.fifo_rw = check_fifo; dsp.dma = d; }
        s_xfer_next = 0;
        if (way_) {
            dsp.xlat = dsp_xlats;
            run(&dsp, 1 << 20, true);
            for (i = 0; i < n_[1]; i++) plain[log_[1][i].pc] = 1;
        } else {
            dsp_core_t *c = &dsp.core; uint32_t *g = c->registers;
            s_running = &dsp;
            while (!c->is_idle && c->cycle_count < 1 << 20) {
                uint32_t pc = c->pc;
                dsp56k_execute_instruction(c);
                c->cycle_count += c->instr_cycle;
                if (plain[pc])
                    xlat_trace(pc, (int64_t)(((uint64_t)g[10] << 56) | ((uint64_t)g[12] << 32) | ((uint64_t)g[8] << 8)) >> 8,
                               (int64_t)(((uint64_t)g[11] << 56) | ((uint64_t)g[13] << 32) | ((uint64_t)g[9] << 8)) >> 8,
                               g[4], g[5], g[6], g[7], g[16], g[17], g[20], g[21]);
            }
        }
        memcpy(end[way_], win, sizeof end[0]);
    }
    printf("%u steps interpreted, %u translated\n", n_[0], n_[1]);
    for (i = 0; i < n_[0] && i < n_[1]; i++)
        {
        if (!((log_[0][i].v[0] ^ log_[1][i].v[0]) & ~0x71u))
            log_[1][i].v[0] = log_[0][i].v[0];      /* sr read: flags not kept */
        if (memcmp(&log_[0][i], &log_[1][i], sizeof(step_t))) {
            for (j = i > 12 ? i - 12 : 0; j < i + 2; j++)
                for (way_ = 0; way_ < 2; way_++) {
                    step_t *s = &log_[way_][j];
                    if (way_ && j < i) continue;
                    printf("%s %04X %06X a %014llX b %014llX x0 %06X x1 %06X y0 %06X y1 %06X r0 %04X r1 %04X r4 %04X r5 %04X\n",
                           way_ ? "tr" : "in", s->pc, win[0x2800 + s->pc], (long long)s->a & 0xFFFFFFFFFFFFFFLL, (long long)s->b & 0xFFFFFFFFFFFFFFLL,
                           s->v[0], s->v[1], s->v[2], s->v[3], s->v[4], s->v[5], s->v[6], s->v[7]);
                }
            break;
        }
        }
    for (i = k = 0; i < 0xF000 / 4; i++)
        if (end[0][i] != end[1][i] && k++ < 10)
            printf("word %04X: %06X, translated %06X\n", i, end[0][i], end[1][i]);
    return 0;
}
