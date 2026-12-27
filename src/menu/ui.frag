#version 450 core
// ImGui works in sRGB-encoded values. This replaces its fragment shader when the swapchain expects something else.
layout(location = 0) out vec4 fColor;
layout(set = 0, binding = 0) uniform texture2D _Texture;
layout(set = 1, binding = 0) uniform sampler _Sampler;
layout(location = 0) in struct { vec4 Color; vec2 UV; } In;

const float kPaperWhiteNits = 203.0;

vec3 srgb_to_linear(vec3 c)
{
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045)));
}

vec3 pq_encode(vec3 nits)
{
    vec3 y = pow(max(nits, 0.0) / 10000.0, vec3(0.1593017578125));
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375));
}

const mat3 kBt709ToBt2020 = mat3(
    0.6274, 0.0691, 0.0164,
    0.3293, 0.9195, 0.0880,
    0.0433, 0.0114, 0.8956);

// Added to the coordinates of the menu's blurred background, see overlay.cpp
const float kRawTexture = 4.0;

void main()
{
    if (In.UV.x > kRawTexture * 0.5) // the swapchain's own values
    {
        fColor = In.Color * textureLod(sampler2D(_Texture, _Sampler), In.UV - kRawTexture, 0.0);
        return;
    }
    vec4 c = In.Color * texture(sampler2D(_Texture, _Sampler), In.UV);
    vec3 lin = srgb_to_linear(c.rgb);
#if defined(OUTPUT_SRGB_FORMAT)
    fColor = vec4(lin, c.a);
#elif defined(OUTPUT_HDR10)
    fColor = vec4(pq_encode(kBt709ToBt2020 * lin * kPaperWhiteNits), c.a);
#elif defined(OUTPUT_SCRGB)
    fColor = vec4(lin * (kPaperWhiteNits / 80.0), c.a);
#endif
}
