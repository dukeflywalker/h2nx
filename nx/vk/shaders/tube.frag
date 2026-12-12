#version 450
/* 3 of 3: the tube. 480 lines, each a soft stroke of light that swells where
 * it is bright (so there are no dark gaps: the Xbox fills every line), the
 * light scattered in the glass, the phosphors' colours, and the faint weave
 * of the slot mask. */
layout(set = 0, binding = 0) uniform sampler2D sig;
layout(set = 0, binding = 1) uniform sampler2D glow;
layout(push_constant) uniform P {
    vec4 size;          /* out w, h; lines; - */
    vec4 a;             /* mask, how far bright spots wash it out, beam, its swelling */
    vec4 b;             /* how much the glass takes, the lines' own sum, brightness, 1 / the screen's gamma */
    vec4 c;             /* the glow's colour (1: the glass adds none) */
} p;
layout(location = 0) out vec4 o;

void main()
{
    vec2 q = gl_FragCoord.xy, uv = q / p.size.xy;
    float ly = uv.y * p.size.z - 0.5, base = floor(ly), f = ly - base;
    vec3 sum = vec3(0.0), ws = vec3(0.0);
    for (int k = -1; k <= 2; k++) {
        vec3 x = textureLod(sig, vec2(uv.x, (base + float(k) + 0.5) / p.size.z), 0.0).rgb;
        vec3 s = 1.0 / (p.a.z + p.a.w * x);             /* x: the light's square root */
        vec3 d = (f - float(k)) * s;
        vec3 w = exp2(d * d * -0.72135) * s * 0.39894;
        sum += x * x * w;
        ws += w;
    }
    vec3 lit = mix(sum / ws, sum, p.b.y);
    lit = lit * (1.0 - p.b.x) + textureLod(glow, uv, 0.0).rgb * p.c.rgb;
    /* the phosphors (SMPTE C) on this screen's primaries */
    lit = max(vec3(dot(lit, vec3(0.9395, 0.0502, 0.0103)), dot(lit, vec3(0.0178, 0.9658, 0.0164)),
                   dot(lit, vec3(-0.0016, -0.0044, 1.0060))), 0.0);
    /* the slot mask: red, green and blue stripes, every other trio half a
     * slot lower, a dim bridge between slots */
    ivec2 i = ivec2(q);
    int trio = i.x / 3, sub = i.x - trio * 3, row = (i.y + (trio & 1) * 2) & 3;
    vec3 m = vec3(1.0 - p.a.x);
    m[sub] = 1.0 + 0.5 * p.a.x;
    m *= row == 0 ? 1.0 - 0.6 * p.a.x : 1.0 + 0.2 * p.a.x;
    m = mix(m, vec3(1.0), clamp(dot(lit, vec3(0.3333)) * p.a.y, 0.0, 1.0));
    lit *= m * p.b.z;
    lit /= 1.0 + max(lit - 0.85, 0.0) * 0.6;            /* a shoulder, no hard clip */
    vec3 c = pow(clamp(lit, 0.0, 1.0), vec3(p.b.w));
    /* under a step of an 8-bit channel, so that the dark slopes do not band */
    float n = fract(52.9829189 * fract(dot(q, vec2(0.06711056, 0.00583715))));
    o = vec4(c + (n - 0.5) / 255.0, 1.0);
}
