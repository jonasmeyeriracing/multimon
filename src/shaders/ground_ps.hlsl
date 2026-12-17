// Ground with an anti-aliased grid every 2 metres.
#include "common.hlsli"

float4 main(float4 clipPos : SV_Position, float3 worldPos : WORLDPOS) : SV_Target
{
    const float2 cell = worldPos.xz * 0.5;
    const float2 width = fwidth(cell);
    const float2 edge = abs(frac(cell - 0.5) - 0.5);
    const float2 lines = saturate(1.5 - edge / max(width, 0.0001)) * saturate(1.0 - width * 2.0);
    const float3 albedo = lerp(float3(0.10, 0.11, 0.12), float3(0.45, 0.50, 0.55), max(lines.x, lines.y));
    return Finish(Shade(albedo, float3(0.0, 1.0, 0.0)), worldPos);
}
