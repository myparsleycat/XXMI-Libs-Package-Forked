Texture2D<float4> videos[8] : register(t0);
Texture1D<float4> IniParams : register(t120);
RWBuffer<float4> output : register(u0);

[numthreads(1, 1, 1)]
void main()
{
	[unroll]
	for (uint i = 0; i < 8; i++)
		output[i] = videos[i].Load(int3(64, 64, 0));
	output[16] = IniParams.Load(int2(0, 0));
	uint width, height;
	videos[0].GetDimensions(width, height);
	output[17] = float4(width, height, 0, 0);
}
