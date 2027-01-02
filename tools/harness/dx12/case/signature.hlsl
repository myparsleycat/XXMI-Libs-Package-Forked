#ifdef VERTEX_SHADER
#ifdef MIXED_INPUT
void main(float3 p : POSITION, out float2 uv[2] : TEXCOORD0, out float4 position : SV_Position)
#else
void main(float3 p : POSITION, out float4 normal : TEXCOORD10_centroid,
          out float2 uv[3] : TEXCOORD0, out float4 position : SV_Position)
#endif
{
#ifndef MIXED_INPUT
    normal = float4(1, 0, 0, 1);
    uv[2] = float2(0.75, 0);
#endif
    uv[0] = float2(0.25, 0);
    uv[1] = float2(0, 0.5);
    position = float4(p, 1);
}
#endif

#ifdef PIXEL_SHADER
#ifdef MIXED_INPUT
float4 main(centroid float4 a : TEXCOORD0, float4 b : TEXCOORD1) : SV_Target
{
    return float4(1, a.x + b.y, 0.75 + a.w + b.z, 1);
}
#elif defined(STRUCT_INPUT)
struct MaterialInput
{
    float4 normal : TEXCOORD10;
    float4 colour : COLOR0;
    float2 a : TEXCOORD0;
    float4 b : TEXCOORD1;
    float4 c : TEXCOORD2;
    float4 position : SV_Position;
};

float4 material(MaterialInput input)
{
    return float4(input.normal.x, input.a.x + input.b.y, input.c.x + input.b.w, 1) + input.colour;
}

float4 main(MaterialInput input, bool frontFace : SV_IsFrontFace) : SV_Target
{
    return material(input);
}
#else
float4 main(linear centroid float4 normal : TEXCOORD10, float4 a : TEXCOORD0,
            float4 b : TEXCOORD1, float2 c : TEXCOORD2, float4 position : SV_Position) : SV_Target
{
    return float4(normal.x, a.x + b.y, c.x + a.z + b.w, 1);
}
#endif
#endif
