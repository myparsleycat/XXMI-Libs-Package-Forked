Texture2D<float4> Coverage : register(t118);
SamplerState CoverageSampler : register(s0);

// This camera layout packs TEXCOORD10 and TEXCOORD11 before the UV.
float4 main(float4 tangent : TEXCOORD10, float4 normal : TEXCOORD11, float2 uv : TEXCOORD0) : SV_Target3
{
    float alpha = saturate(Coverage.Sample(CoverageSampler, uv).r);
    if (alpha == 0)
        discard;
    return float4(0, 0, 0, alpha);
}
