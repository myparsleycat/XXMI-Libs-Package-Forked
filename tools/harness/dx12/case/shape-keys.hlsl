struct Vertex {
    float3 position;
    float3 normal;
    float4 tangent;
};

RWStructuredBuffer<Vertex> result : register(u5);
StructuredBuffer<Vertex> base : register(t50);
StructuredBuffer<Vertex> target : register(t51);
Texture1D<float4> params : register(t120);

[numthreads(1, 1, 1)]
void main(uint i : SV_DispatchThreadID)
{
    float weight = params[88].x;
    result[i].position += (target[i].position - base[i].position) * weight;
    result[i].normal += (target[i].normal - base[i].normal) * weight;
    result[i].tangent += (target[i].tangent - base[i].tangent) * weight;
}
