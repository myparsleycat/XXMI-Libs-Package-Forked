StructuredBuffer<float4> inputBuffer : register(t9);
RWStructuredBuffer<float4> outputBuffer : register(u2);
Texture1D<float4> params : register(t120);

[numthreads(4, 1, 1)]
void main(uint i : SV_DispatchThreadID)
{
    uint row = 58 + (uint)inputBuffer[i].x;
    outputBuffer[i] += inputBuffer[i] * (params[23].y + params[row].z);
}
