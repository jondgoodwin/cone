// render's pick test's pipeline, land's and water's case: its vertex stage
// lifts the mesh along z by the material's first parameter, and its fragment
// stage writes a colour (which a pick drops) and, if the second parameter is
// above 0, discards the half of the mesh with u below 0.5. Compiled by
// tools/shaders/shaders.py and embedded in pick.cone.

import renderframe;

struct Params {
    float4 values;                 // x: the lift; y: above 0, cut the low-u half
};

[[vk::binding(0, 1)]] ConstantBuffer<Params> params;

struct VertexInput {
    float3 position : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD;
};

struct VertexOutput {
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD;
};

[shader("vertex")]
VertexOutput vertexMain(VertexInput input, uint id : SV_VulkanInstanceID) {
    VertexOutput output;
    float4 world = mul(instances[id].model, float4(input.position, 1.0));
    world.z += params.values.x;
    output.position = mul(frame.viewProjection, world);
    output.normal = input.normal;
    output.uv = input.uv;
    return output;
}

[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    if (params.values.y > 0.0 && input.uv.x < 0.5) {
        discard;
    }
    return float4(input.normal * 0.5 + 0.5, 0.5);
}
