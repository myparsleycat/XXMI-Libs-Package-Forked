Texture2D<float4> video : register(t0);
Texture2D<float4> concurrent_video : register(t1);
RWBuffer<float4> output : register(u0);

[numthreads(1, 1, 1)]
void main()
{
	output[0] = video.Load(int3(64, 64, 0));
	output[2] = concurrent_video.Load(int3(64, 64, 0));
}
