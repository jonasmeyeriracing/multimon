// Animated spheres over a ground grid, drawn once per view.
#pragma once

#include "gpu.h"
#include "settings.h"

#include <DirectXMath.h>

constexpr int kMaxSpheres = 1000;

class Scene
{
public:
    void Init(ID3D12Device* device);

    void Update(double animationTime, int sphereCount, UINT slot);

    void DrawView(ID3D12GraphicsCommandList* cmd, const RECT& view, float yawDegrees, float horizontalFovDegrees) const;

private:
    struct SphereInstance
    {
        DirectX::XMFLOAT3 centre;
        float radius;
        DirectX::XMFLOAT3 colour;
        float pad;
    };

    struct SphereMotion
    {
        float azimuth, distance, height, radius;
        float orbitSpeed, localOrbit, localSpeed, bob, bobSpeed, phase;
        DirectX::XMFLOAT3 colour;
    };

    void CreateMotions();
    void CreateMesh(ID3D12Device* device);
    void CreatePipelines(ID3D12Device* device);

    std::vector<SphereMotion> m_motions;
    UINT m_indexCount = 0;
    UINT m_sphereCount = 0;

    ComPtr<ID3D12RootSignature> m_rootSignature;
    ComPtr<ID3D12PipelineState> m_spherePipeline;
    ComPtr<ID3D12PipelineState> m_groundPipeline;
    ComPtr<ID3D12Resource> m_meshBuffer;
    D3D12_VERTEX_BUFFER_VIEW m_vertexView = {};
    D3D12_INDEX_BUFFER_VIEW m_indexView = {};
    ComPtr<ID3D12Resource> m_instances[kFrameSlots];
    SphereInstance* m_instanceData[kFrameSlots] = {};
    UINT m_slot = 0;
};
