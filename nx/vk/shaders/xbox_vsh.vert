#version 450

/* The NV2A vertex program, interpreted per vertex on the GPU: a port of
 * nv2a_vsh_run (toolkit nv2a_vsh_interp.c), reading the program in
 * nv2a_vsh_export's format, the 192 constants and the vertex's packed inputs
 * from the frame's upload buffer. The output is the same post-program vertex
 * xbox.vert gets from the CPU path, and leaves the same way. */

layout(std430, set = 0, binding = 5) readonly buffer F { vec4 f[]; };
layout(std430, set = 0, binding = 5) readonly buffer U { uvec4 u[]; };
layout(std430, set = 0, binding = 5) readonly buffer W { uint w32[]; };   /* h2nx: raw32's words */

layout(push_constant) uniform PC {
    vec2 inv_size;      /* 1 / render target size in pixels */
    float inv_zmax;     /* 1 / depth range */
    float fog_mode;     /* 0 = fog off, else the NV097 fog mode (0x800..0x804) */
    vec2 fog_param;
    float point_size;   /* pixels (SET_POINT_SIZE / 8) */
    float point_params; /* > 0: the size is the program's oPts.x (xemu vsh.c) times this (the internal resolution scale) */
    uint in_base;       /* vec4 index of vertex 0's inputs */
    uint nin;           /* inputs per vertex */
    uint prog_base;     /* uvec4 index of the program (2 per instruction) */
    uint const_base;    /* vec4 index of c[0] */
    float squeeze2d;    /* widescreen: x of 2D vertices (w == 1) times this */
    float squeeze_all;  /* 1: every vertex (pillarboxed 4:3 picture) */
    float hud_shift;    /* 2D draws anchored to a screen edge: NDC x offset after the squeeze */
    float keep_edges;   /* 1: a full-width pass -- its vertices on the screen edges stay there */
    /* h2nx: SET_CLIP_MIN/MAX as clip planes (vkr.c pcz) */
    float clip_min, clip_max;
    float clip_mode;    /* 0 none, 1 in clip w (the title w-buffers), 2 in screen z */
    float clip_pad;
} pc;

layout(location = 0) out vec4 v_d0;
layout(location = 1) out vec4 v_d1;
layout(location = 2) out vec4 v_fog;
layout(location = 3) out vec4 v_tex0;
layout(location = 4) out vec4 v_tex1;
layout(location = 5) out vec4 v_tex2;
layout(location = 6) out vec4 v_tex3;
layout(location = 7) out float v_gx;   /* guest x, 0..1 (xbox.frag 2D clip) */
out gl_PerVertex { vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[3]; };

float fog_factor(float d)
{
    if (pc.fog_mode == 0.0)
        return 1.0;
    float px = pc.fog_param.x, py = pc.fog_param.y, fo;
    int m = int(pc.fog_mode + 0.5);
    if (m == 0x800 || m == 0x802)
        fo = px + exp2(d * py * 16.0) - 1.5;
    else if (m == 0x801 || m == 0x803)
        fo = px + exp2(-d * d * py * py * 32.0) - 1.5;
    else
        fo = px + d * py - 1.0;
    if (m == 0x802 || m == 0x803 || m == 0x804)
        fo = abs(fo);
    if (isnan(fo))
        fo = 1.0;
    return clamp(fo, 0.0, 1.0);
}

vec4 R[13];             /* R0..R11, R12 = oPos */
vec4 O[13];             /* output registers by address */
int a0;

/* The vertex's inputs. Rows (vkr_draw_vsh): nin float4 each at in_base.
 * Raw (vkr_draw_vsh_raw; nin's top bit, the rest of nin = the vec4 index of
 * the vertex streams): the guest's own bytes, read as a 25-vec4 header at
 * in_base says -- per input a format word (kind | n << 4 | stride << 8) and
 * the byte offset of the first vertex's value, then the input count and 16
 * constants. The decoding is nv2a_pb_exec.c's fetch_inputs_plan. */
vec4 IN[16];

/* h2nx: the inputs the program reads, a bit each (tools/gen_vsh_shaders.py
 * defines it for a compiled program: its source words that read v0..v15).
 * The others are never decoded: each input's decoding is ~200 instructions
 * for every format it may come in, and a compiled program that decoded all
 * 16 was ~3,900 instructions, which the GPU fetched anew at every change of
 * vertex shader (docs/SWITCH.md, runs 115-117). */
#ifndef VSH_USED
#define VSH_USED 0xFFFFu
#endif

/* h2nx: the inputs decoded without a branch. Each test here was a branch,
 * and on the Switch's GPU a branch costs four or five instructions of its
 * own and a long stall: the decoding of 16 inputs in 7 formats came to
 * thousands of instructions a program, fetched anew at every change of
 * vertex shader (docs/SWITCH.md, runs 115-117). Now every read is made and
 * the format's result picked: an input's 20 bytes are read whatever its
 * format, and a row-format vertex reads all its used rows, which may lie up
 * to 240 bytes past the draw's data (vkr.c pads the buffer, VKR_READ_PAD).
 * The values are the same as the branching version's, to the bit. */
/* h2nx: the inputs' formats as specialization constants (vkr.c vsig_of,
 * key words 47-50): a compiled program built for a draw's own formats
 * decodes each input one way, about half its instructions (docs/SWITCH.md,
 * run 140). VSIG0-2 hold inputs 0-14, five to a word, 6 bits each: the kind
 * (0 the header's constant, 1 none -- past the draw's inputs, 2-7 as
 * below) and from bit 3 the component count; VSIG3 input 15 in bits 0-5,
 * bit 30 every read input on a 4-byte boundary, bit 31 on. Off (0): the
 * formats from the header, as before. */
layout(constant_id = 300) const uint VSIG0 = 0u;
layout(constant_id = 301) const uint VSIG1 = 0u;
layout(constant_id = 302) const uint VSIG2 = 0u;
layout(constant_id = 303) const uint VSIG3 = 0u;

uint vsig(uint k)
{
    uint w = VSIG3;
    if (k < 5u) w = VSIG0;
    else if (k < 10u) w = VSIG1;
    else if (k < 15u) w = VSIG2;
    return (w >> ((k % 5u) * 6u)) & 63u;
}

uint funnel(uint lo, uint hi, uint sh)  /* the 4 bytes sh bits into lo:hi */
{
    /* mix(), not ?: -- glslang makes a branch of ?: when an operand is an expression */
    return mix((lo >> sh) | (hi << (32u - sh)), lo, sh == 0u);
}

void load_inputs()
{
    const bool sig_on = (VSIG3 & 0x80000000u) != 0u;
    if (!sig_on && (pc.nin & 0x80000000u) == 0u) {
        uint vbase = pc.in_base + uint(gl_VertexIndex) * pc.nin;
        for (uint k = 0u; k < 16u; k++)
            if ((VSH_USED & (1u << k)) != 0u) {
                vec4 v = f[vbase + k];
                IN[k] = mix(vec4(0.0), v, bvec4(k < pc.nin));
            } else
                IN[k] = vec4(0.0);
        return;
    }
    uint H = pc.in_base;
    uint nin = u[H + 8u].x;
    uint base = (pc.nin & 0x7FFFFFFFu) * 16u;
    const vec4 dflt = vec4(0.0, 0.0, 0.0, 1.0);
    for (uint k = 0u; k < 16u; k++) {
        if ((VSH_USED & (1u << k)) == 0u) {
            IN[k] = vec4(0.0);
            continue;
        }
        uint fm = u[H + (k >> 2)][k & 3u];
        uint kind = fm & 15u, n = (fm >> 4) & 7u;
        if (sig_on) {
            kind = vsig(k) & 7u;
            n = vsig(k) >> 3;
        }
        uint b = base + u[H + 4u + (k >> 2)][k & 3u] + uint(gl_VertexIndex) * (fm >> 8);
        uint w = b >> 2, sh = (b & 3u) * 8u;
        if (sig_on && (VSIG3 & 0x40000000u) != 0u)
            sh = 0u;
        uint w0 = w32[w], w1 = w32[w + 1u], w2 = w32[w + 2u], w3 = w32[w + 3u], w4 = w32[w + 4u];
        uint q0 = funnel(w0, w1, sh), q1 = funnel(w1, w2, sh);
        uint q2 = funnel(w2, w3, sh), q3 = funnel(w3, w4, sh);
        bvec4 has = lessThan(uvec4(0u, 1u, 2u, 3u), uvec4(n));     /* the components it gives */
        /* 2: D3DCOLOR (B, G, R, A in memory order) */
        vec4 r2 = vec4(float((q0 >> 16) & 255u), float((q0 >> 8) & 255u), float(q0 & 255u), float(q0 >> 24)) / 255.0;
        /* 3: floats */
        vec4 r3 = mix(dflt, uintBitsToFloat(uvec4(q0, q1, q2, q3)), has);
        /* 4: unsigned bytes, normalized */
        vec4 r4 = mix(dflt, vec4(float(q0 & 255u), float((q0 >> 8) & 255u), float((q0 >> 16) & 255u),
                                 float(q0 >> 24)) / 255.0, has);
        /* 5, 6: shorts, normalized or not */
        vec4 sv = vec4(float(int(q0 << 16) >> 16), float(int(q0) >> 16), float(int(q1 << 16) >> 16), float(int(q1) >> 16));
        vec4 r5 = mix(dflt, sv / 32767.0, has), r6 = mix(dflt, sv, has);
        /* 7: NORMPACKED3 (11, 11, 10 bits) */
        int v7 = int(q0);
        vec4 r7 = vec4(float((v7 << 21) >> 21) / 1023.0, float((v7 << 10) >> 21) / 1023.0, float(v7 >> 22) / 511.0, 1.0);
        /* 0: the constant value */
        vec4 r0 = f[H + 9u + k];
        vec4 d = dflt;
        d = mix(d, r0, bvec4(kind == 0u)); d = mix(d, r2, bvec4(kind == 2u));
        d = mix(d, r3, bvec4(kind == 3u)); d = mix(d, r4, bvec4(kind == 4u));
        d = mix(d, r5, bvec4(kind == 5u)); d = mix(d, r6, bvec4(kind == 6u));
        d = mix(d, r7, bvec4(kind == 7u));
        if (sig_on)
            IN[k] = kind == 1u ? vec4(0.0) : d;
        else
            IN[k] = mix(vec4(0.0), d, bvec4(k < nin));
    }
}

vec4 src(uint w, uint vbase)
{
    uint mux = w & 3u;
    vec4 s;
    if (mux == 1u)
        s = R[(w >> 2) & 15u];
    else if (mux == 2u)
        s = IN[(w >> 6) & 15u];
    else {
        int ci = int((w >> 20) & 255u) + (((w >> 11) & 1u) != 0u ? a0 : 0);
        if (ci < 0 || ci >= 192)
            ci = 0;
        s = f[pc.const_base + uint(ci)];
    }
    s = vec4(s[(w >> 12) & 3u], s[(w >> 14) & 3u], s[(w >> 16) & 3u], s[(w >> 18) & 3u]);
    return ((w >> 10) & 1u) != 0u ? -s : s;
}

void masked(inout vec4 d, vec4 v, uint m)
{
    if ((m & 8u) != 0u) d.x = v.x;
    if ((m & 4u) != 0u) d.y = v.y;
    if ((m & 2u) != 0u) d.z = v.z;
    if ((m & 1u) != 0u) d.w = v.w;
}

vec4 mac(uint op, vec4 a, vec4 b, vec4 c)
{
    switch (op) {
    case 1u:  return a;
    case 2u:  return a * b;
    case 3u:  return a + c;
    case 4u:  return a * b + c;
    case 5u:  return vec4(dot(a.xyz, b.xyz));
    case 6u:  return vec4(dot(a.xyz, b.xyz) + b.w);
    case 7u:  return vec4(dot(a, b));
    case 8u:  return vec4(1.0, a.y * b.y, a.z, b.w);
    case 9u:  return min(a, b);
    case 10u: return vec4(a.x >= b.x ? a.x : b.x, a.y >= b.y ? a.y : b.y,
                          a.z >= b.z ? a.z : b.z, a.w >= b.w ? a.w : b.w);
    case 11u: return vec4(lessThan(a, b));
    case 12u: return vec4(greaterThanEqual(a, b));
    case 13u: a0 = int(floor(a.x + 0.001)); return a;
    }
    return a;
}

vec4 ilu(uint op, vec4 c)
{
    float x = c.x;
    switch (op) {
    case 1u: return c;
    case 2u: return vec4(x == 0.0 ? uintBitsToFloat(0x7F800000u) : 1.0 / x);
    case 3u: {
        float r = 1.0 / x;
        if (abs(r) < 5.42101e-20) r = r < 0.0 ? -5.42101e-20 : 5.42101e-20;
        if (abs(r) > 1.884467e19) r = r < 0.0 ? -1.884467e19 : 1.884467e19;
        return vec4(r);
    }
    case 4u: return vec4(inversesqrt(abs(x)));
    case 5u: {
        float fl = floor(x);
        return vec4(exp2(fl), x - fl, exp2(x), 1.0);
    }
    case 6u: {
        float ax = abs(x);
        if (ax == 0.0) {
            float ninf = uintBitsToFloat(0xFF800000u);
            return vec4(ninf, 1.0, ninf, 1.0);
        }
        float e = floor(log2(ax));
        return vec4(e, ax / exp2(e), log2(ax), 1.0);
    }
    case 7u: {
        float nl = max(c.x, 0.0), nh = max(c.y, 0.0);
        float p = clamp(c.w, -127.9961, 127.9961);
        return vec4(1.0, nl, c.x > 0.0 ? pow(nh, p) : 0.0, 1.0);
    }
    }
    return c;
}

/* One instruction (nv2a_vsh_export: ctl, the output address, the three
 * source words). */
void step(uint ctl, uint oaddr, uint sa, uint sb, uint sc)
{
    uint mop = ctl & 15u, iop = (ctl >> 4) & 7u;
    uint mmask = (ctl >> 8) & 15u, imask = (ctl >> 12) & 15u;
    uint tdst = (ctl >> 16) & 15u, omask = (ctl >> 20) & 15u;
    vec4 a = src(sa, 0u), b = src(sb, 0u), c = src(sc, 0u);
    vec4 mr = vec4(0.0), ir = vec4(0.0);
    if (mop != 0u)
        mr = mac(mop, a, b, c);
    if (iop != 0u)
        ir = ilu(iop, c);
    if (mop != 0u && mop != 13u && mmask != 0u && tdst <= 12u)
        masked(R[tdst], mr, mmask);
    if (iop != 0u && imask != 0u) {
        /* Paired with a MAC op the ILU can only write R1. */
        uint it = mop != 0u ? 1u : tdst;
        if (it <= 12u)
            masked(R[it], ir, imask);
    }
    if (omask != 0u) {
        vec4 v = ((ctl >> 24) & 1u) != 0u ? ir : mr;
        if (((ctl >> 25) & 1u) != 0u) {
            if (oaddr == 0u)
                masked(R[12], v, omask);
            else if (oaddr < 13u)
                masked(O[oaddr], v, omask);
        }
        /* writes to c[] never reach here: those programs stay on the CPU */
    }
}

void main()
{
    load_inputs();
    for (int i = 0; i < 13; i++) {
        R[i] = vec4(0.0);
        O[i] = vec4(0.0);
    }
    O[3].w = 1.0; O[4].w = 1.0;
    O[9].w = 1.0; O[10].w = 1.0; O[11].w = 1.0; O[12].w = 1.0;
    a0 = 0;

    /* The program. tools/gen_vsh_shaders.py replaces the lines between the
     * two markers with one step(...) per instruction, its words written
     * out, for each program in build/vsh-progs: the compiler then folds
     * every test in step, src, mac, ilu and masked away. */
    /*VSH-PROGRAM-BEGIN*/
    for (uint s = 0u; s < 136u; s++) {
        uvec4 i0 = u[pc.prog_base + 2u * s];
        uvec4 i1 = u[pc.prog_base + 2u * s + 1u];
        step(i0.x, i0.y, i0.z, i0.w, i1.x);
        if (((i0.x >> 26) & 1u) != 0u)
            break;
    }
    /*VSH-PROGRAM-END*/

    vec4 pos = R[12];
    float w = pos.w;
    vec2 ndc = pos.xy * pc.inv_size * 2.0 - 1.0;
    /* 2D (screen space, w == 1): keep 4:3 proportions around the centre --
     * except vertices on the screen's left/right edge (full-screen quads:
     * fades, colour/blur passes), which stay at the edges of the 16:9 frame. */
    if (pc.squeeze_all > 0.5)
        ndc.x *= pc.squeeze2d;
    else if (w == 1.0 && pc.keep_edges < 1.5 && (pc.keep_edges < 0.5 || abs(ndc.x) < 0.999))
        ndc.x = ndc.x * pc.squeeze2d + pc.hud_shift;   /* HUD at the edges (vkr_backend.c) */
    /* Back to clip space: the program divided by w with RCC, whose
     * reciprocal is clamped to 1.884467e19 -- undo that, not 1/w. A vertex
     * almost exactly on the camera plane (|w| < 5.4e-20: the camera drifting
     * into the floor at the start gate) otherwise came back near x = y = 0,
     * the screen centre: the floor stretched to the vanishing point (the
     * rider) for a frame. Every other vertex gets ndc * w as before. */
    float rw = w == 0.0 ? 1.884467e19 : 1.0 / w;
    if (abs(rw) > 1.884467e19) rw = rw < 0.0 ? -1.884467e19 : 1.884467e19;
    /* h2nx: W-buffering (SET_CONTROL0 Z_PERSPECTIVE; vkr.c sends -near w in
     * inv_zmax). Halo 2 asks for it, and its programs then leave screen z
     * near the far end for everything (within 0.05%): ordered by z, a far
     * backdrop drew over the station outside the windows. The NV2A orders by
     * w; 1 - near/w orders the same way and, being linear in 1/w, is
     * interpolated exactly (z_clip = w - near). */
    float zc = pc.inv_zmax < 0.0 ? w + pc.inv_zmax : pos.z * pc.inv_zmax / rw;
    gl_Position = vec4(ndc / rw, zc, w);
    /* h2nx: the near plane at screen z = 0, as the executor clips program
     * draws (RECOMP_PROGRAM_NEAR_ZERO). Depth clamp (vkr.c) turned off
     * Vulkan's own z clipping, which did this before. Any positive scale of
     * pos.z gives that plane. */
#ifdef NEAR_OPEN
    /* SET_ZMIN_MAX_CONTROL's ZCLAMP: the NV2A clamps the depth of what lies
     * before the near plane and draws it (vkr.c, near_open). A variant of its
     * own, so the other shaders and the console's pipeline cache stay. */
    gl_ClipDistance[0] = 1.0;
#else
    gl_ClipDistance[0] = pos.z / rw;
#endif
    /* h2nx: the depth range SET_CLIP_MIN..MAX when SET_ZMIN_MAX_CONTROL
     * culls (nx_vk_backend.c): in w for a W-buffered title -- w is a clip
     * coordinate, so the planes are exact per pixel -- else in screen z,
     * times w to make it linear in clip space as the plane above. Halo 2's
     * cinematic depth of field splits its scene at the focal depth this way. */
    if (pc.clip_mode > 1.5) {
        gl_ClipDistance[1] = (pos.z - pc.clip_min) / rw;
        gl_ClipDistance[2] = (pc.clip_max - pos.z) / rw;
    } else if (pc.clip_mode > 0.5) {
        gl_ClipDistance[1] = w - pc.clip_min;
        gl_ClipDistance[2] = pc.clip_max - w;
    } else {
        gl_ClipDistance[1] = 1.0;
        gl_ClipDistance[2] = 1.0;
    }
    /* Vertex colours are clamped to 0..1 before interpolation (NV2A, xemu). */
    v_d0 = clamp(O[3], 0.0, 1.0); v_d1 = clamp(O[4], 0.0, 1.0);
    v_fog = vec4(fog_factor(O[5].x), 0.0, 0.0, 0.0);
    v_tex0 = O[9]; v_tex1 = O[10]; v_tex2 = O[11]; v_tex3 = O[12];
    v_gx = pos.x * pc.inv_size.x;
    /* The NV2A's point size tops out at 64 pixels (SET_POINT_SIZE is 6.3
     * fixed point; Xbox D3D's MaxPointSize is 64): a particle program whose
     * oPts grows near the camera -- the trick-multiplier pickup sparkle --
     * otherwise drew screen-sized sprites, 224 of them a frame, 50-100 ms of
     * GPU time at 5120x1440. */
    gl_PointSize = pc.point_params > 0.0 ? clamp(O[6].x, 1.0, 64.0) * pc.point_params : pc.point_size;
}
