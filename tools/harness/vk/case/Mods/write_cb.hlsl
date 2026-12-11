Texture1D<float4> IniParams : register(t120);
RWBuffer<float4> config : register(u0);

[numthreads(16, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    config[id.x] = id.x == 6 ? IniParams.Load(int2(150, 0)) : 0;
}
