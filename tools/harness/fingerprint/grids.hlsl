Texture2D<float4> Source : register(t0);
SamplerState LinearClamp : register(s0);
RWStructuredBuffer<uint> Samples : register(u0);

[numthreads(64, 1, 1)]
void main(uint i : SV_DispatchThreadID)
{
    uint side = i >= 320 ? 32 : i >= 64 ? 16 : 8;
    uint index = i - (i >= 320 ? 320 : i >= 64 ? 64 : 0);
    float2 uv = (float2(index % side, index / side) + 0.5f) / side;
    uint4 value = asuint(Source.SampleLevel(LinearClamp, uv, 0));
    [unroll]
    for (uint c = 0; c < 4; ++c)
        Samples[4 * i + c] = value[c];
}
