#version 450
/* The tube television's light at the screen's own resolution (vkr.c
 * tube_record), for a frame drawn above the guest's 640x480: docked, in play,
 * the whole tube "looks fantastic... a little too blurry on the big screen".
 * Kept: the tube's light, the glow in its glass, the phosphors' colours. Left
 * out: what blurred -- the cable, the flicker filter, the 480 lines, the
 * mask. The stair-steps they hid are smoothed along their edges instead,
 * after the well-known form of FXAA (Timothy Lottes, NVIDIA, 2009). */
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1) uniform sampler2D glow;
layout(push_constant) uniform P {
    vec4 size;          /* out w, h; 1 / source w, h */
    vec4 a;             /* the power, the black lift; edges: 1 smoothed; - */
    vec4 b;             /* how much the glass takes, -, brightness, 1 / the screen's gamma */
    vec4 c;
} p;
layout(location = 0) out vec4 o;

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec3 at(vec2 uv) { return textureLod(src, uv, 0.0).rgb; }

vec3 smoothed(vec2 uv)
{
    vec2 px = p.size.zw;
    vec3 m = at(uv);
    float lm = luma(m), nw = luma(at(uv + vec2(-px.x, -px.y))), ne = luma(at(uv + vec2(px.x, -px.y))),
          sw = luma(at(uv + vec2(-px.x, px.y))), se = luma(at(uv + vec2(px.x, px.y)));
    float lo = min(lm, min(min(nw, ne), min(sw, se))), hi = max(lm, max(max(nw, ne), max(sw, se)));
    if (hi - lo < max(0.04, hi * 0.125))
        return m;                                   /* no edge here */
    vec2 d = vec2(-((nw + ne) - (sw + se)), (nw + sw) - (ne + se));
    float small = max((nw + ne + sw + se) * 0.03125, 0.0078125);
    d = clamp(d / (min(abs(d.x), abs(d.y)) + small), vec2(-8.0), vec2(8.0)) * px;
    vec3 near = 0.5 * (at(uv - d * 0.1666667) + at(uv + d * 0.1666667));
    vec3 wide = near * 0.5 + 0.25 * (at(uv - d * 0.5) + at(uv + d * 0.5));
    float lw = luma(wide);
    return lw < lo || lw > hi ? near : wide;
}

void main()
{
    vec2 uv = gl_FragCoord.xy / p.size.xy;
    vec3 v = p.a.z > 0.5 ? smoothed(uv) : at(uv);
    float b = p.a.y, k = pow(b, p.a.x);
    vec3 lit = max((pow(v * (1.0 - b) + b, vec3(p.a.x)) - k) / (1.0 - k), 0.0);
    lit = (lit * (1.0 - p.b.x) + textureLod(glow, uv, 0.0).rgb) * p.b.z;
    lit = max(vec3(dot(lit, vec3(0.9395, 0.0502, 0.0103)), dot(lit, vec3(0.0178, 0.9658, 0.0164)),
                   dot(lit, vec3(-0.0016, -0.0044, 1.0060))), 0.0);
    lit /= 1.0 + max(lit - 0.85, 0.0) * 0.6;
    vec3 c = pow(clamp(lit, 0.0, 1.0), vec3(p.b.w));
    float n = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    o = vec4(c + (n - 0.5) / 255.0, 1.0);
}
