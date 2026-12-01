Texture2D<float4> frames : register(t0);
Texture2D<float4> frames_srgb : register(t1);
Texture2D<float4> stacked : register(t2);
Texture2D<float4> timed : register(t3);
Texture2D<float4> audio : register(t4);
Texture2D<float4> paused : register(t5);
Texture2D<float4> offset : register(t6);
Texture2D<float4> late_audio : register(t7);
Texture2D<float4> gap : register(t8);
Texture2D<float4> gap_sync : register(t9);
Texture2D<float4> tail : register(t10);
Texture2D<float4> ordinal : register(t11);
Texture2D<float4> audio_time : register(t12);
Texture2D<float4> assigned_video : register(t13);
Texture1D<float4> IniParams : register(t120);
RWBuffer<float4> output : register(u0);

[numthreads(1, 1, 1)]
void main()
{
	uint width, height;

	stacked.GetDimensions(width, height);
	output[0] = frames.Load(int3(64, 64, 0));
	output[1] = frames_srgb.Load(int3(64, 64, 0));
	output[2] = stacked.Load(int3(64, 64, 0));
	output[3] = float4(width, height, 0, 0);
	output[16] = stacked.Load(int3(64, height - 1, 0));
	output[4] = timed.Load(int3(64, 64, 0));
	output[5] = audio.Load(int3(64, 64, 0));
	output[6] = paused.Load(int3(64, 64, 0));
	paused.GetDimensions(width, height);
	output[7] = float4(width, height, 0, 0);
	output[8] = offset.Load(int3(64, 64, 0));
	output[9] = late_audio.Load(int3(64, 64, 0));
	output[10] = gap.Load(int3(64, 64, 0));
	output[11] = gap_sync.Load(int3(64, 64, 0));
	output[12] = tail.Load(int3(64, 64, 0));
	output[13] = ordinal.Load(int3(64, 64, 0));
	output[14] = audio_time.Load(int3(64, 64, 0));
	output[15] = IniParams.Load(int2(0, 0));
	assigned_video.GetDimensions(width, height);
	output[17] = float4(width, assigned_video.Load(int3(64, 64, 0)).a, 0, 0);
}
