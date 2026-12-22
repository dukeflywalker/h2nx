#version 450

/* h2nx: a CRT style's Original (vkr.c crt_draw, crt_chain.c): the game's
 * frame through its gamma ramp (as present.frag: the NV2A's ramp, 256 texels,
 * R/G/B looked up apart), box-filtered to the style's size. Each pixel here
 * is the mean of the frame's pixels under it, each weighted by how much of
 * it is covered. One triangle over the viewport (crt.vert). */
layout(set = 0, binding = 0) uniform sampler2D frame;
layout(set = 0, binding = 1) uniform sampler2D ramp;

layout(push_constant) uniform PC {
    vec2 src;           /* the frame's size */
    vec2 dst;           /* this image's */
    float gamma_on;
} pc;

layout(location = 0) out vec4 o;

vec3 px(ivec2 p)
{
    vec3 c = texelFetch(frame, p, 0).rgb;
    if (pc.gamma_on > 0.5) {
        vec3 i = (floor(c * 255.0 + 0.5) + 0.5) / 256.0;
        c = vec3(texture(ramp, vec2(i.r, 0.5)).r,
                 texture(ramp, vec2(i.g, 0.5)).g,
                 texture(ramp, vec2(i.b, 0.5)).b);
    }
    return c;
}

void main()
{
    vec2 k = pc.src / pc.dst;                   /* the frame's pixels a pixel here */
    vec2 a = floor(gl_FragCoord.xy) * k, b = a + k;
    ivec2 lo = ivec2(floor(a));
    ivec2 hi = min(min(ivec2(ceil(b)) - 1, ivec2(pc.src) - 1), lo + 7);
    vec3 sum = vec3(0.0);
    float wsum = 0.0;
    for (int y = lo.y; y <= hi.y; y++) {
        float wy = min(b.y, float(y + 1)) - max(a.y, float(y));
        for (int x = lo.x; x <= hi.x; x++) {
            float w = (min(b.x, float(x + 1)) - max(a.x, float(x))) * wy;
            sum += px(ivec2(x, y)) * w;
            wsum += w;
        }
    }
    o = vec4(sum / max(wsum, 1e-6), 1.0);
}
