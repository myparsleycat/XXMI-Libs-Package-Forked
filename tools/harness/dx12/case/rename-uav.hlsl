Texture1D<float4> IniParams : register(t120);
RWTexture2D<float4> tint : register(u0);

[numthreads(4, 4, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    float green = IniParams.Load(int2(150, 0)).x;
    tint[id.xy] = float4(1 - green, green, 0, 1);
}
