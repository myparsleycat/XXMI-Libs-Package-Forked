cbuffer GameBones : register(b0) { float4 first_bone; };
RWStructuredBuffer<float4> bones : register(u1);

[numthreads(1, 1, 1)]
void main()
{
    float4 narrow = bones[2];
    if (!(abs(first_bone.r * 255 - 119) < 0.5))
        narrow.g = 0;
    bones[2] = narrow;
}
