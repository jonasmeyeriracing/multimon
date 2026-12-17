// Scene resources, sphere animation and per-view drawing.
#include "scene.h"

#include <math.h>
#include <random>

#include "ground_ps.h"
#include "ground_vs.h"
#include "sphere_ps.h"
#include "sphere_vs.h"

using namespace DirectX;

namespace
{
    const XMFLOAT3 kCameraPosition = { 0.0f, 2.5f, 0.0f };

    struct ViewConstants
    {
        XMFLOAT4X4 viewProj;
        XMFLOAT3 cameraPos;
    };
    constexpr UINT kViewConstantCount = sizeof(ViewConstants) / sizeof(float);

    ComPtr<ID3D12Resource> CreateUploadBuffer(ID3D12Device* device, UINT64 size, void** mapped)
    {
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC desc = {};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        ComPtr<ID3D12Resource> buffer;
        Check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&buffer)), "Create upload buffer");
        const D3D12_RANGE noRead = {};
        Check(buffer->Map(0, &noRead, mapped), "Map upload buffer");
        return buffer;
    }

    XMFLOAT3 HueToColour(float hue)
    {
        XMFLOAT3 rgb;
        XMStoreFloat3(&rgb, XMColorHSVToRGB(XMVectorSet(hue, 0.8f, 0.9f, 1.0f)));
        return rgb;
    }
}

void Scene::Init(ID3D12Device* device)
{
    CreateMotions();
    CreateMesh(device);
    CreatePipelines(device);
    for (UINT i = 0; i < kFrameSlots; ++i)
        m_instances[i] = CreateUploadBuffer(device, sizeof(SphereInstance) * kMaxSpheres, reinterpret_cast<void**>(&m_instanceData[i]));
}

void Scene::CreateMotions()
{
    // Fixed seed so every run looks the same.
    std::mt19937 rng(1234);
    const auto random = [&](float low, float high) { return low + (high - low) * float(rng() / 4294967296.0); };

    m_motions.resize(kMaxSpheres);
    for (int i = 0; i < kMaxSpheres; ++i)
    {
        SphereMotion& m = m_motions[i];
        m.radius = random(0.3f, 0.9f);
        m.height = random(0.8f, 5.5f);
        m.bob = random(0.1f, 0.8f);
        m.bobSpeed = random(0.8f, 2.5f);
        m.phase = random(0.0f, XM_2PI);
        m.colour = HueToColour(random(0.0f, 1.0f));
        if (i % 2)
        {
            // Circles the camera, sweeping across all three monitors.
            m.azimuth = random(-XM_PI, XM_PI);
            m.distance = random(7.0f, 22.0f);
            m.orbitSpeed = random(0.15f, 0.45f) * (i % 4 == 1 ? 1.0f : -1.0f);
            m.localOrbit = 0.0f;
            m.localSpeed = 0.0f;
        }
        else
        {
            // Circles a fixed point in front of the rig.
            m.azimuth = random(-1.4f, 1.4f);
            m.distance = random(9.0f, 26.0f);
            m.orbitSpeed = 0.0f;
            m.localOrbit = random(1.0f, 4.0f);
            m.localSpeed = random(0.5f, 1.8f) * (i % 4 == 0 ? 1.0f : -1.0f);
        }
    }
}

void Scene::CreateMesh(ID3D12Device* device)
{
    const UINT slices = 48, stacks = 24;
    std::vector<XMFLOAT3> vertices;
    std::vector<uint16_t> indices;
    for (UINT stack = 0; stack <= stacks; ++stack)
    {
        const float polar = XM_PI * stack / stacks;
        for (UINT slice = 0; slice <= slices; ++slice)
        {
            const float around = XM_2PI * slice / slices;
            vertices.push_back({ sinf(polar) * cosf(around), cosf(polar), sinf(polar) * sinf(around) });
        }
    }
    for (UINT stack = 0; stack < stacks; ++stack)
    {
        for (UINT slice = 0; slice < slices; ++slice)
        {
            const uint16_t a = uint16_t(stack * (slices + 1) + slice);
            const uint16_t b = uint16_t(a + slices + 1);
            for (const int index : { a + 0, a + 1, b + 0, b + 0, a + 1, b + 1 })
                indices.push_back(uint16_t(index));
        }
    }
    m_indexCount = UINT(indices.size());

    const UINT vertexBytes = UINT(vertices.size() * sizeof(XMFLOAT3));
    const UINT indexBytes = UINT(indices.size() * sizeof(uint16_t));
    uint8_t* mapped = nullptr;
    m_meshBuffer = CreateUploadBuffer(device, vertexBytes + indexBytes, reinterpret_cast<void**>(&mapped));
    memcpy(mapped, vertices.data(), vertexBytes);
    memcpy(mapped + vertexBytes, indices.data(), indexBytes);
    m_vertexView = { m_meshBuffer->GetGPUVirtualAddress(), vertexBytes, sizeof(XMFLOAT3) };
    m_indexView = { m_meshBuffer->GetGPUVirtualAddress() + vertexBytes, indexBytes, DXGI_FORMAT_R16_UINT };
}

void Scene::CreatePipelines(ID3D12Device* device)
{
    D3D12_ROOT_PARAMETER parameters[2] = {};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants.Num32BitValues = kViewConstantCount;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

    D3D12_ROOT_SIGNATURE_DESC rootDesc = {};
    rootDesc.NumParameters = _countof(parameters);
    rootDesc.pParameters = parameters;
    rootDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    ComPtr<ID3DBlob> blob, error;
    Check(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error), "D3D12SerializeRootSignature");
    Check(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature)), "CreateRootSignature");

    const D3D12_INPUT_ELEMENT_DESC position = { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
    desc.pRootSignature = m_rootSignature.Get();
    desc.VS = { g_sphere_vs, sizeof(g_sphere_vs) };
    desc.PS = { g_sphere_ps, sizeof(g_sphere_ps) };
    desc.InputLayout = { &position, 1 };
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.DepthStencilState.DepthEnable = TRUE;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = kBackBufferFormat;
    desc.DSVFormat = kDepthFormat;
    desc.SampleDesc.Count = 1;
    Check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_spherePipeline)), "Create sphere pipeline");

    desc.VS = { g_ground_vs, sizeof(g_ground_vs) };
    desc.PS = { g_ground_ps, sizeof(g_ground_ps) };
    desc.InputLayout = {};
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    Check(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&m_groundPipeline)), "Create ground pipeline");
}

void Scene::Update(double animationTime, int sphereCount, UINT slot)
{
    m_slot = slot;
    m_sphereCount = UINT(sphereCount);
    for (UINT i = 0; i < m_sphereCount; ++i)
    {
        const SphereMotion& m = m_motions[i];
        const float azimuth = float(m.azimuth + fmod(m.orbitSpeed * animationTime, double(XM_2PI)));
        const float local = float(m.phase + fmod(m.localSpeed * animationTime, double(XM_2PI)));
        const float bob = float(m.phase + fmod(m.bobSpeed * animationTime, double(XM_2PI)));

        SphereInstance instance = {};
        instance.centre.x = kCameraPosition.x + sinf(azimuth) * m.distance + cosf(local) * m.localOrbit;
        instance.centre.y = m.height + sinf(bob) * m.bob;
        instance.centre.z = kCameraPosition.z + cosf(azimuth) * m.distance + sinf(local) * m.localOrbit;
        instance.radius = m.radius;
        instance.colour = m.colour;
        m_instanceData[slot][i] = instance;
    }
}

void Scene::DrawView(ID3D12GraphicsCommandList* cmd, const RECT& view, float yawDegrees, float horizontalFovDegrees) const
{
    const float width = float(view.right - view.left);
    const float height = float(view.bottom - view.top);
    const float yaw = XMConvertToRadians(yawDegrees);
    const float verticalFov = 2.0f * atanf(tanf(XMConvertToRadians(horizontalFovDegrees) * 0.5f) * height / width);

    const XMMATRIX viewMatrix = XMMatrixLookToLH(XMLoadFloat3(&kCameraPosition), XMVectorSet(sinf(yaw), 0.0f, cosf(yaw), 0.0f), XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
    const XMMATRIX projection = XMMatrixPerspectiveFovLH(verticalFov, width / height, 0.1f, 600.0f);
    ViewConstants constants;
    XMStoreFloat4x4(&constants.viewProj, viewMatrix * projection);
    constants.cameraPos = kCameraPosition;

    const D3D12_VIEWPORT viewport = { float(view.left), float(view.top), width, height, 0.0f, 1.0f };
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &view);

    cmd->SetGraphicsRootSignature(m_rootSignature.Get());
    cmd->SetGraphicsRoot32BitConstants(0, kViewConstantCount, &constants, 0);
    cmd->SetGraphicsRootShaderResourceView(1, m_instances[m_slot]->GetGPUVirtualAddress());

    cmd->SetPipelineState(m_spherePipeline.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->IASetVertexBuffers(0, 1, &m_vertexView);
    cmd->IASetIndexBuffer(&m_indexView);
    cmd->DrawIndexedInstanced(m_indexCount, m_sphereCount, 0, 0, 0);

    cmd->SetPipelineState(m_groundPipeline.Get());
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    cmd->DrawInstanced(4, 1, 0, 0);
}
