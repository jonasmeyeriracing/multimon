// Instanced unit sphere, so the mesh position doubles as the normal.
#include "common.hlsli"

struct Sphere
{
    float3 centre;
    float radius;
    float3 colour;
    float pad;
};

StructuredBuffer<Sphere> spheres : register(t0);

void main(float3 position : POSITION, uint instance : SV_InstanceID,
    out float4 clipPos : SV_Position, out float3 worldPos : WORLDPOS, out float3 normal : NORMAL, out float3 colour : COLOUR)
{
    const Sphere sphere = spheres[instance];
    worldPos = sphere.centre + position * sphere.radius;
    normal = position;
    colour = sphere.colour;
    clipPos = mul(float4(worldPos, 1.0), viewProj);
}
