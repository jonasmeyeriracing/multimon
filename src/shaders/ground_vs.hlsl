// Large ground quad centred on the camera, generated from the vertex index.
#include "common.hlsli"

void main(uint id : SV_VertexID, out float4 clipPos : SV_Position, out float3 worldPos : WORLDPOS)
{
    const float2 corner = float2(id & 1, id >> 1) * 2.0 - 1.0;
    worldPos = float3(cameraPos.x + corner.x * 400.0, 0.0, cameraPos.z + corner.y * 400.0);
    clipPos = mul(float4(worldPos, 1.0), viewProj);
}
