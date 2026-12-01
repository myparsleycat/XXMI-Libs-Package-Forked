StructuredBuffer<float4> game_bones : register(t0);
RWStructuredBuffer<float4> bones : register(u1);

[numthreads(1, 1, 1)]
void main()
{
    float4 colour = bones[2];
    colour.r = game_bones[0].r;
    bones[2] = colour;
}
