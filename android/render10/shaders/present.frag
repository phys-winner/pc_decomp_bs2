#version 450
layout(location = 0) in vec2 uv;
layout(set = 0, binding = 0) uniform sampler2D image;
layout(location = 0) out vec4 color;
// Display gamma ramp of the game's brightness page (r10_dxgi.c): value i is the output at (i / 23)^2.
// curve[0].x: -1 = no ramp, -2 - g = the ramp is x^g (r10_gamma_curve).
layout(push_constant) uniform Push { layout(offset = 32) vec4 curve[6]; };
float ramp(float x)
{
    float at = sqrt(clamp(x, 0.0, 1.0)) * 23.0;
    int i = min(int(at), 22);
    float x0 = float(i * i), x1 = float((i + 1) * (i + 1));
    return mix(curve[i >> 2][i & 3], curve[(i + 1) >> 2][(i + 1) & 3], (at * at - x0) / (x1 - x0));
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
    vec3 c = picture().rgb;
    if (curve[0].x < -1.5) c = pow(c, vec3(-2.0 - curve[0].x));
    else if (curve[0].x >= 0.0) c = vec3(ramp(c.r), ramp(c.g), ramp(c.b));
    color = vec4(c, 1.0);
}
