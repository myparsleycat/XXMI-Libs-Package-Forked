#ifdef DHASH_VULKAN
struct SampleMip { uint level; };
[[vk::push_constant]] ConstantBuffer<SampleMip> Mip;
#define SAMPLE_LEVEL Mip.level
#else
#define SAMPLE_LEVEL 0
#endif
Texture2D<float4> Source : register(t0);
SamplerState LinearClamp : register(s0);
RWStructuredBuffer<uint> Bits : register(u0);

// 9 samples per row, 8 rows.
groupshared float SampleValue[72];

// One bit per comparison.
groupshared uint HashBits[64];

// Equal contribution from all four channels.
static const float4 ChannelWeights = float4(0.25f, 0.25f, 0.25f, 0.25f);

// Encode a value from 0..16 into a 16-bit thermometer code.
uint Thermometer16(uint value)
{
    return (1u << value) - 1u;
}

#ifdef DHASH_DX12
[RootSignature("DescriptorTable(SRV(t0)), UAV(u0), StaticSampler(s0, filter=FILTER_MIN_MAG_LINEAR_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP, addressW=TEXTURE_ADDRESS_CLAMP)")]
#endif
[numthreads(64, 1, 1)]
void main(uint3 GroupThreadID : SV_GroupThreadID)
{
    uint i = GroupThreadID.x;

    uint x = i & 7u;
    uint y = i >> 3u;

    // Sample the left position for each comparison.
    float2 uv = float2(((float)x + 0.5f) / 9.0f, ((float)y + 0.5f) / 8.0f);

    float4 color = Source.SampleLevel(LinearClamp, uv, SAMPLE_LEVEL);
    SampleValue[i + y] = dot(color, ChannelWeights);

    // Sample the rightmost column. The other right-hand samples
    // are already covered by the next thread's left-hand sample.
    if (i < 8u)
    {
        float2 uv_last = float2(8.5f / 9.0f, ((float)i + 0.5f) / 8.0f);

        float4 last = Source.SampleLevel(LinearClamp, uv_last, SAMPLE_LEVEL);
        SampleValue[i * 9u + 8u] = dot(last, ChannelWeights);
    }

    // All 72 samples must be available before comparison.
    GroupMemoryBarrierWithGroupSync();

    // Calculate one dHash bit per thread.
    uint sample_index = i + y;

    HashBits[i] = SampleValue[sample_index] > SampleValue[sample_index + 1u] ? 1u : 0u;

    // All 64 comparison bits must be available before packing.
    GroupMemoryBarrierWithGroupSync();

    // Pack the hash into two 32-bit words.
    if (i == 0u)
    {
        uint hash_low = 0u;
        uint hash_high = 0u;

        [unroll]
        for (uint b = 0u; b < 32u; ++b)
        {
            hash_low |= HashBits[b] << b;
            hash_high |= HashBits[b + 32u] << b;
        }

        // Zero dHash fallback: encode RGBA using thermometer codes.
        if ((hash_low | hash_high) == 0u)
        {
            float4 color = Source.SampleLevel(LinearClamp, float2(0.5f, 0.5f), SAMPLE_LEVEL);

            // Quantize each channel to 17 levels (0..16).
            // Explicit floor(+0.5) matches Python's half-up rounding.
            uint4 q = (uint4)floor(saturate(color) * 16.0f + 0.5f);

            // Generate 16-bit thermometer codes.
            uint r = Thermometer16(q.r);
            uint g = Thermometer16(q.g);
            uint b = Thermometer16(q.b);
            uint a = Thermometer16(q.a);

            // Pack four 16-bit channels into 64 bits.
            // Bits[0] = lower 32 bits (B, A)
            // Bits[1] = upper 32 bits (R, G)
            hash_low = (b << 16u) | a;
            hash_high = (r << 16u) | g;
        }

        // Output layout:
        // Bits[0] = hash bits  0..31
        // Bits[1] = hash bits 32..63
        Bits[0] = hash_low;
        Bits[1] = hash_high;
    }
}
