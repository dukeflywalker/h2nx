#version 450
/* ... and back up, each added to the next larger (blended over it, which the
 * blend constants weigh). */
layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform P { vec4 size; vec4 a; vec4 b; vec4 c; } p;   /* out w, h; step; a.x: weight */
layout(location = 0) out vec4 o;
void main()
{
    vec2 uv = gl_FragCoord.xy / p.size.xy, h = p.size.zw;
    vec3 s = textureLod(src, uv + vec2(-2.0 * h.x, 0.0), 0.0).rgb + textureLod(src, uv + vec2(2.0 * h.x, 0.0), 0.0).rgb
           + textureLod(src, uv + vec2(0.0, -2.0 * h.y), 0.0).rgb + textureLod(src, uv + vec2(0.0, 2.0 * h.y), 0.0).rgb
           + 2.0 * (textureLod(src, uv + vec2(h.x, h.y), 0.0).rgb + textureLod(src, uv + vec2(-h.x, h.y), 0.0).rgb
                    + textureLod(src, uv + vec2(h.x, -h.y), 0.0).rgb + textureLod(src, uv + vec2(-h.x, -h.y), 0.0).rgb);
    o = vec4(s * (p.a.x / 12.0), 1.0);
}
