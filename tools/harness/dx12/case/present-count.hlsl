// x152 is the count CustomShaderPresentCount keeps in $present_custom
Texture1D<float4> IniParams : register(t120);
RWTexture2D<float4> count : register(u0);

[numthreads(4, 4, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	float frames = IniParams.Load(int2(152, 0)).x;

	count[id.xy] = float4(frac(frames * 0.0229), frac(frames * 0.0113), frac(frames * 0.0613), 1);
}
