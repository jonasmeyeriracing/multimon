// Constants and lighting shared by the sphere and ground shaders.
cbuffer View : register(b0)
{
    row_major float4x4 viewProj;
    float3 cameraPos;
};

static const float3 kSunDirection = normalize(float3(-0.4, 0.8, -0.45));
static const float3 kFogColour = float3(0.10, 0.14, 0.22);

float3 Shade(float3 albedo, float3 normal)
{
    const float3 ambient = lerp(float3(0.10, 0.09, 0.08), float3(0.22, 0.27, 0.35), normal.y * 0.5 + 0.5);
    return albedo * (ambient + saturate(dot(normal, kSunDirection)) * float3(1.0, 0.95, 0.85));
}

float4 Finish(float3 linearColour, float3 worldPos)
{
    const float fog = 1.0 - exp(-distance(worldPos, cameraPos) * 0.012);
    return float4(pow(saturate(lerp(linearColour, kFogColour, fog)), 1.0 / 2.2), 1.0);
}
