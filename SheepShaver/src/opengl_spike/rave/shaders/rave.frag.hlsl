// Part of SheepRazor. Copyright (C) 2026 Isaac Braud. GNU GPL, version 2 or later.
// Fragment shader of the RAVE engine's GPU backend (SheepRazor/src/rave/rave_gpu.cpp).
// tools/rave/mkshaders.py compiles this for each kind of GPU.

Texture2D tex : register(t0, space2);
SamplerState smp : register(s0, space2);

cbuffer FU : register(b0, space3)
{
	float4 a;		// Textured, texture operation, alpha test, alpha reference
	float4 b;		// x: depth from 1/w instead of z
};

struct FIn
{
	float4 color : TEXCOORD0;
	float2 uv : TEXCOORD1;
	float3 kd : TEXCOORD2;
	float3 ks : TEXCOORD3;
	noperspective float inv_w : TEXCOORD4;
	noperspective float z : TEXCOORD5;
	float rq : TEXCOORD6;		// 0, or 1/q: see the vertex shader
};

struct FOut
{
	float4 color : SV_Target0;
	float depth : SV_Depth;
};

FOut main(FIn i)
{
	float4 c = i.color;
	float3 kd = i.kd, ks = i.ks;
	if (i.rq > 0.5) {
		float k = 1.0 / i.rq;
		c *= k;
		kd *= k;
		ks *= k;
	}
	if (a.x > 0.5) {
		float4 t = tex.Sample(smp, i.uv);
		int op = int(a.y);
		float3 rgb = t.rgb;
		float alpha = c.a;
		if (op & 4)
			rgb = t.a * t.rgb + (1.0 - t.a) * c.rgb;	// Decal
		else
			alpha *= t.a;
		if (op & 1)
			rgb *= kd;
		if (op & 2)
			rgb += ks;
		c = float4(rgb, alpha);
	}

	int f = int(a.z);
	float r = a.w;
	bool pass = true;
	if (f == 1) pass = c.a < r;
	else if (f == 2) pass = c.a == r;
	else if (f == 3) pass = c.a <= r;
	else if (f == 4) pass = c.a > r;
	else if (f == 5) pass = c.a != r;
	else if (f == 6) pass = c.a >= r;
	if (!pass)
		discard;

	FOut o;
	o.color = saturate(c);
	o.depth = b.x > 0.5 ? 1.0 / (1.0 + max(i.inv_w, 0.0)) : i.z;
	return o;
}
