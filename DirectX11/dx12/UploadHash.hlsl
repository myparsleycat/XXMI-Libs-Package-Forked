ByteAddressBuffer source : register(t0);
StructuredBuffer<uint> shifts : register(t1);
RWStructuredBuffer<uint> hashes : register(u0);
groupshared uint partial[128];

uint shift_crc(uint crc, uint level)
{
	uint base = level * 1024;
	return shifts[base + (crc & 255)] ^ shifts[base + 256 + ((crc >> 8) & 255)]
		^ shifts[base + 512 + ((crc >> 16) & 255)] ^ shifts[base + 768 + (crc >> 24)];
}

[RootSignature("SRV(t0), SRV(t1), UAV(u0)")]
[numthreads(128, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
	uint4 words = source.Load4((group.x * 128 + lane) * 16);
	uint crc = shift_crc(words.x, 0);
	crc = shift_crc(crc ^ words.y, 0);
	crc = shift_crc(crc ^ words.z, 0);
	partial[lane] = shift_crc(crc ^ words.w, 0);
	GroupMemoryBarrierWithGroupSync();

	[unroll] for (uint level = 0; level < 7; ++level) {
		uint step = 1u << level;
		if ((lane & (2 * step - 1)) == 0)
			partial[lane] = shift_crc(partial[lane], level + 1) ^ partial[lane + step];
		GroupMemoryBarrierWithGroupSync();
	}
	if (!lane)
		hashes[group.x] = partial[0];
}
