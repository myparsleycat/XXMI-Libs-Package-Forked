StructuredBuffer<float4> game_bones : register(t0);
RWStructuredBuffer<float4> bones : register(u1);
RWBuffer<float> previous_check : register(u2);

[numthreads(1, 1, 1)]
void main()
{
    float captured_green = bones[2].g;
    float valid = abs(game_bones[0].r + captured_green - 1) < 0.5 / 255;
    bones[2] = float4(previous_check[0], valid, 0, 1);
    previous_check[0] = valid;
}
