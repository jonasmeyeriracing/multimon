// Lit sphere with a small specular highlight.
#include "common.hlsli"

float4 main(float4 clipPos : SV_Position, float3 worldPos : WORLDPOS, float3 normal : NORMAL, float3 colour : COLOUR) : SV_Target
{
    const float3 n = normalize(normal);
    const float3 halfway = normalize(kSunDirection + normalize(cameraPos - worldPos));
    const float specular = pow(saturate(dot(n, halfway)), 60.0) * 0.5;
    return Finish(Shade(colour, n) + specular, worldPos);
}
