StructuredBuffer<float4> game_bones : register(t0);
RWStructuredBuffer<float4> bones : register(u1);

[numthreads(1, 1, 1)]
void main()
{
    float4 narrow = bones[2];
    bool valid = abs(narrow.g * 255 - 136) < 0.5
        && abs(game_bones[0].r * 255 - 119) < 0.5;
    bones[2] = float4(valid, valid, valid, 1);
}
