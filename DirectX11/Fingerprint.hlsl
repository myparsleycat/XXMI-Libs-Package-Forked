#ifdef DHASH_VULKAN
struct SampleMip { uint level; };
[[vk::push_constant]] ConstantBuffer<SampleMip> Mip;
#define SAMPLE_LEVEL Mip.level
#else
#define SAMPLE_LEVEL 0
#endif

Texture2D<float4> Source : register(t0);
SamplerState LinearClamp : register(s0);
RWStructuredBuffer<uint> Cells : register(u0);

#ifdef DHASH_DX12
[RootSignature("DescriptorTable(SRV(t0)), UAV(u0), StaticSampler(s0, filter=FILTER_MIN_MAG_LINEAR_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP, addressW=TEXTURE_ADDRESS_CLAMP)")]
#endif
[numthreads(4, 4, 1)]
void main(uint3 cell : SV_GroupThreadID)
{
    float4 sum = 0;
    [unroll]
    for (uint y = 0; y < 4; ++y)
    {
        [unroll]
        for (uint x = 0; x < 4; ++x)
        {
            float2 uv = (cell.xy * 4 + uint2(x, y) + 0.5f) / 16.0f;
            sum += Source.SampleLevel(LinearClamp, uv, SAMPLE_LEVEL);
        }
    }
    uint4 q = (uint4)floor(saturate(sum / 16.0f) * 255.0f + 0.5f);
    Cells[cell.y * 4 + cell.x] = q.r | (q.g << 8) | (q.b << 16) | (q.a << 24);
}
