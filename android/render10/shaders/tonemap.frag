#version 450
// The game's ToneMapPixelShader (80d66746182cb02c) with the texel centres of its 16^3 colour table: the original samples the
// table at the plain colour, so an identity table turns everything below 8/255 into black (option BIOSHOCK_R10_SHADOW_DETAIL).
// PLAIN: the original lookup. HDR: alpha = log2 of how far the scene is above white / 3 (see present_hdr.frag).
layout(set = 0, binding = 0, std140) uniform Globals { vec4 c[18]; };
layout(set = 0, binding = 16) uniform sampler s0;
layout(set = 0, binding = 17) uniform sampler s1;
layout(set = 0, binding = 18) uniform sampler s2;
layout(set = 0, binding = 32) uniform texture2D framebuffer;
layout(set = 0, binding = 33) uniform texture2D bloom;
layout(set = 0, binding = 34) uniform texture3D table;
layout(location = 1) in vec4 uv;
layout(location = 0) out vec4 color;
void main()
{
    vec4 scene = texture(sampler2D(framebuffer, s0), uv.xy);
    vec3 light = (texture(sampler2D(bloom, s1), uv.zw).rgb * c[13].y + scene.rgb) * c[13].z;
    vec3 x = pow(max(clamp(light, 0.0, 1.0), vec3(1e-8)), vec3(0.454545));
#ifndef PLAIN
    x = x * 0.9375 + 0.03125;
#endif
    float alpha = clamp(scene.a, 0.0, 1.0);
#ifdef HDR
    alpha = clamp(log2(max(max(light.r, max(light.g, light.b)), 1.0)) / 3.0, 0.0, 1.0);
#endif
    color = vec4(texture(sampler3D(table, s2), x).rgb, alpha);
}
