#version 450
/* 2 of 3: the light the glass scatters, in ever smaller copies. */
layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform P { vec4 size; vec4 a; vec4 b; vec4 c; } p;   /* out w, h; step across and down; a.x: the signal (squared) */
layout(location = 0) out vec4 o;
vec3 f(vec2 uv)
{
    vec3 t = textureLod(src, uv, 0.0).rgb;
    return p.a.x > 0.5 ? t * t : t;
}
void main()
{
    vec2 uv = gl_FragCoord.xy / p.size.xy, h = p.size.zw;
    vec3 s = f(uv) * 4.0 + f(uv + h) + f(uv - h) + f(uv + vec2(h.x, -h.y)) + f(uv - vec2(h.x, -h.y));
    o = vec4(s * 0.125, 1.0);
}
