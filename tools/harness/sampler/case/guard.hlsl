StructuredBuffer<uint> rangeFirst : register(t11);
StructuredBuffer<uint> rangeLast : register(t12);
StructuredBuffer<uint> skipped : register(t13);
StructuredBuffer<uint> gap : register(t14);
StructuredBuffer<uint> assigned : register(t15);
RWBuffer<uint> output : register(u1);

[numthreads(1, 1, 1)]
void main()
{
	output[0] = rangeFirst[0] + rangeLast[0] + skipped[0] + gap[0] + assigned[0];
}
