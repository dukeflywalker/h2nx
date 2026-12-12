#version 450
/* The picture as a tube television shows it (vkr.c tube_record), 1 of 3: the
 * signal, twice as wide, as the square root of the light the tube gives off.
 *  - The Xbox's video encoder. Halo 2 asks it for flicker filter 3 and the
 *    soft display filter (AvSendTVEncoderOption 0x0B = 3, 0x0E = 1, read from
 *    the running game). By the CX25871's data sheet (Conexant 100381B, 1.3.18
 *    and 3.6.2.7) level 3 is its 3-line filter: each line with a quarter of
 *    the ones above and below. Not said there: how soft the soft filter is.
 *  - The cable and the set. The line's 640 pixels take 52.1 us (12.3 MHz);
 *    the set passes brightness to about 4 MHz and colour to about 0.5 MHz:
 *    colour is blurred over some eight pixels (a Gaussian of 3.3).
 *  - The tube's light: ITU-R BT.1886, the power 2.4 with a little black lift,
 *    black itself left black. */
layout(set = 0, binding = 0) uniform sampler2D src;
layout(push_constant) uniform P {
    vec4 size;          /* out w, h; 1 / source w, h */
    vec4 a;             /* brightness: its softness, the set's sharpness; flicker filter (0.5: three lines); colour */
    vec4 b;             /* the power, the black lift */
    vec4 c;
} p;
layout(location = 0) out vec4 o;

vec3 at(vec2 uv)        /* three lines, 1/4 1/2 1/4: halfway to the one above and halfway to the one below */
{
    vec2 h = vec2(0.0, p.size.w * p.a.z);
    vec3 c = 0.5 * (textureLod(src, uv - h, 0.0).rgb + textureLod(src, uv + h, 0.0).rgb);
    return vec3(dot(c, vec3(0.299, 0.587, 0.114)), dot(c, vec3(0.5959, -0.2746, -0.3213)),
                dot(c, vec3(0.2115, -0.5227, 0.3112)));
}

void main()
{
    vec2 uv = gl_FragCoord.xy / p.size.xy, dx = vec2(p.size.z, 0.0);
    vec3 c0 = at(uv), n1 = at(uv - dx) + at(uv + dx), n2 = at(uv - 2.0 * dx) + at(uv + 2.0 * dx);
    float y = c0.x * (1.0 - 2.0 * p.a.x + 2.0 * p.a.y) + n1.x * p.a.x - n2.x * p.a.y;
    vec2 q = c0.yz * 0.122 + n1.yz * 0.1166 + n2.yz * 0.1016
           + (at(uv - 3.5 * dx).yz + at(uv + 3.5 * dx).yz) * 0.1394
           + (at(uv - 5.5 * dx).yz + at(uv + 5.5 * dx).yz) * 0.0620
           + (at(uv - 7.5 * dx).yz + at(uv + 7.5 * dx).yz) * 0.0193;
    q *= p.a.w;
    vec3 v = clamp(vec3(y + 0.9563 * q.x + 0.6210 * q.y, y - 0.2721 * q.x - 0.6474 * q.y, y - 1.1070 * q.x + 1.7046 * q.y), 0.0, 1.0);
    float b = p.b.y, k = pow(b, p.b.x);                 /* the lift, and the light it leaves in black */
    vec3 lit = (pow(v * (1.0 - b) + b, vec3(p.b.x)) - k) / (1.0 - k);
    o = vec4(sqrt(max(lit, 0.0)), 1.0);
}
