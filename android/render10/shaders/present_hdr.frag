#version 450
// Present pass for an HDR10 swap chain (option BIOSHOCK_HDR_OUTPUT). The back buffer holds the game's finished picture; its
// alpha holds how far the scene was above white before the game's tone mapping cut it off (tonemap.frag with HDR defined),
// and HUD draws fade it out (hdr_blend in r10_vulkan.c). Everything up to white keeps the look of the normal picture.
layout(location = 0) in vec2 uv;
layout(set = 0, binding = 0) uniform sampler2D image;
layout(location = 0) out vec4 color;
layout(constant_id = 0) const float white = 203.0;   // nits of the picture's white
layout(constant_id = 1) const float peak = 540.0;    // nits of the display
layout(constant_id = 2) const int marks = 0;         // 1 (QA): normal picture, bright parts marked red to yellow
// As in present.frag; 2 is added to curve[0].y when this frame's alpha is valid.
layout(push_constant) uniform Push { layout(offset = 32) vec4 curve[6]; };
float point(int i) { float v = curve[i >> 2][i & 3]; return i == 1 && v >= 2.0 ? v - 2.0 : v; }
float ramp(float x)
{
    float at = sqrt(clamp(x, 0.0, 1.0)) * 23.0;
    int i = min(int(at), 22);
    float x0 = float(i * i), x1 = float((i + 1) * (i + 1));
    return mix(point(i), point(i + 1), (at * at - x0) / (x1 - x0));
}
// A game picture smaller than the display (render resolution): Catmull-Rom in five bilinear taps (its corners
// left out) instead of the blur of one, limited to the range of the taps against halos. The same size takes one tap.
vec4 picture()
{
    vec2 size = vec2(textureSize(image, 0)), texels = fwidth(uv) * size;
    if (max(texels.x, texels.y) > 0.99) return texture(image, uv);
    vec2 at = uv * size, c = floor(at - 0.5) + 0.5, f = at - c, f2 = f * f, f3 = f2 * f;
    vec2 w0 = f2 - 0.5 * (f3 + f), w1 = 1.5 * f3 - 2.5 * f2 + 1.0, w3 = 0.5 * (f3 - f2), w2 = 1.0 - w0 - w1 - w3, w = w1 + w2;
    vec2 a = (c - 1.0) / size, b = (c + w2 / w) / size, d = (c + 2.0) / size;
    vec4 m = textureLod(image, b, 0.0), l = textureLod(image, vec2(a.x, b.y), 0.0), r = textureLod(image, vec2(d.x, b.y), 0.0),
         t = textureLod(image, vec2(b.x, a.y), 0.0), u = textureLod(image, vec2(b.x, d.y), 0.0);
    vec4 sum = m * (w.x * w.y) + l * (w0.x * w.y) + r * (w3.x * w.y) + t * (w.x * w0.y) + u * (w.x * w3.y);
    sum /= w.x * w.y + (w0.x + w3.x) * w.y + w.x * (w0.y + w3.y);
    return clamp(sum, min(m, min(min(l, r), min(t, u))), max(m, max(max(l, r), max(t, u))));
}
void main()
{
    vec4 c = picture();
    bool lit = curve[0].y >= 2.0;
    if (curve[0].x < -1.5) c.rgb = pow(c.rgb, vec3(-2.0 - curve[0].x));
    else if (curve[0].x >= 0.0) c.rgb = vec3(ramp(c.r), ramp(c.g), ramp(c.b));
    float over = lit ? exp2(c.a * 3.0) - 1.0 : 0.0;             // 0 = white or darker, 7 = eight times white
    if (marks != 0) {
        color = vec4(over > 0.02 ? vec3(1.0, clamp(over / 3.0, 0.0, 1.0), 0.0) : c.rgb, 1.0);
        return;
    }
    float room = max(peak / white - 1.0, 0.01);
    vec3 nits = pow(c.rgb, vec3(2.2)) * white * (1.0 + room * (1.0 - exp(-over / room)));
    nits = mat3(0.6274, 0.0691, 0.0164, 0.3293, 0.9195, 0.0880, 0.0433, 0.0114, 0.8956) * nits;   // BT.709 -> BT.2020
    vec3 y = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(0.1593017578125));                         // SMPTE ST 2084
    color = vec4(pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375)), 1.0);
}
