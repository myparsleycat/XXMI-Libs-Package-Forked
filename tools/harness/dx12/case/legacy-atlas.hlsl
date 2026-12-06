Texture2D<float4> Base : register(t3);
Texture2D<float4> Normal : register(t4);
Texture2D<float4> Mask : register(t5);
Texture2D<float4> Material : register(t6);
Texture2D<float4> Detail : register(t7);
SamplerState Linear : register(s0);

cbuffer MaterialConstants : register(b2)
{
    float4 tint;
    float4 fallback;
};

float4 main(float4 texcoord : TEXCOORD0) : SV_Target0
{
    float bias = fallback.w + 0.125;
    float4 base = Base.SampleBias(Linear, texcoord.xy, bias);
    float4 normal = Normal.SampleBias(Linear, texcoord.xy, bias);
    float4 mask = Mask.SampleBias(Linear, texcoord.xy, bias);
    float4 material = Material.SampleBias(Linear, texcoord.xy, bias);
    float4 detail = Detail.Sample(Linear, texcoord.xy);
    float value = base.a > 0.5 ? tint.x : fallback.x;
    return (base + normal + mask + material + detail + value) * 0.125;
}
