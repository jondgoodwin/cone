// slangc: -fp-mode precise
//
// The render package's pick pass (pick.cone): the vertex stages that place a
// mesh in the view down a ray, depth only. Each is the picture's own vertex
// work (lit.slang, pbr.slang) with nothing after it but the alpha test: the
// position by the instance's model matrix, a skinned mesh's by its bones
// (skinning.slang), a flutter mesh's leaves turned (flutter.slang, the module
// pbr.slang's vertexSway calls too, and '-fp-mode precise' as it has). Group 0
// is the renderer's, bound with the pick's own buffers, so 'frame.viewProjection'
// is the ray's.
//
// Compiled ahead of time to pick.spv by tools/shaders/shaders.py and embedded
// in pick.cone. A mesh that cuts out is drawn with the fragment stage of its
// shadow caster (shadowcutlit.slang, shadowcutpbr.slang: 'fragmentCut'), the
// one compiled alpha test, so 'CutOutput' here is theirs, field for field, and
// group 1 is its material's. Anything else writes its depth and nothing more.

import renderframe;
import skinning;
import flutter;

// pbr.slang's material, for the flutter's most turn (foliage.z)
struct PbrParams {
    float4 baseColor;              // 0
    float4 surface;                // 16
    float4 film;                   // 32
    float4 filmNoise;              // 48
    float4 wet;                    // 64
    float4 maps;                   // 80
    float4 emissive;               // 96
    float4 foliage;                // 112: z the flutter's most turn (radians, 0: none)
};

[[vk::binding(0, 1)]] ConstantBuffer<PbrParams> material;

struct PlainInput {
    float3 position : POSITION;    // location 0, vertex buffer 0
};

struct SkinnedInput {
    float3 position : POSITION;    // location 0, vertex buffer 0
    uint4 joints : BLENDINDICES;   // location 1, vertex buffer 1
    float4 weights : BLENDWEIGHT;  // location 2, vertex buffer 2
};

struct SwayInput {
    float3 position : POSITION;    // location 0, vertex buffer 0
    float4 sway : COLOR;           // location 1, vertex buffer 1
};

struct CutInput {
    float3 position : POSITION;    // location 0, vertex buffer 0
    float2 uv : TEXCOORD;          // location 1, vertex buffer 1
};

struct SkinnedCutInput {
    float3 position : POSITION;    // location 0, vertex buffer 0
    float2 uv : TEXCOORD;          // location 1, vertex buffer 1
    uint4 joints : BLENDINDICES;   // location 2, vertex buffer 2
    float4 weights : BLENDWEIGHT;  // location 3, vertex buffer 3
};

struct SwayCutInput {
    float3 position : POSITION;    // location 0, vertex buffer 0
    float2 uv : TEXCOORD;          // location 1, vertex buffer 1
    float4 sway : COLOR;           // location 2, vertex buffer 2
};

struct CutOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
    nointerpolation float tintAlpha : COLOR;
};

// The clip position of the model point 'position' of the instance 'inst'
float4 pickClip(Instance inst, float3 position) {
    float4 world = mul(inst.model, float4(position, 1.0));
    return mul(frame.viewProjection, world);
}

// 'position' with its leaf turned
float3 swayed(float3 position, float4 sway) {
    float3 p = position;
    float3 normal = float3(0.0, 1.0, 0.0);
    flutterLeaf(sway.xyz, sway.w, material.foliage.z, frame.viewport.z, p, normal);
    return p;
}

CutOutput cutOutput(Instance inst, float3 position, float2 uv) {
    CutOutput output;
    output.position = pickClip(inst, position);
    output.uv = uv;
    output.tintAlpha = inst.tint.a;
    return output;
}

[shader("vertex")]
float4 vertexPlain(PlainInput input, uint id : SV_VulkanInstanceID) : SV_Position {
    return pickClip(instances[id], input.position);
}

[shader("vertex")]
float4 vertexSkinned(SkinnedInput input, uint id : SV_VulkanInstanceID) : SV_Position {
    BoneXform skin = vertexSkin(id, input.joints, input.weights);
    return pickClip(instances[id], skinPoint(skin, input.position));
}

[shader("vertex")]
float4 vertexSway(SwayInput input, uint id : SV_VulkanInstanceID) : SV_Position {
    return pickClip(instances[id], swayed(input.position, input.sway));
}

[shader("vertex")]
CutOutput vertexCut(CutInput input, uint id : SV_VulkanInstanceID) {
    return cutOutput(instances[id], input.position, input.uv);
}

[shader("vertex")]
CutOutput vertexCutSkinned(SkinnedCutInput input, uint id : SV_VulkanInstanceID) {
    BoneXform skin = vertexSkin(id, input.joints, input.weights);
    return cutOutput(instances[id], skinPoint(skin, input.position), input.uv);
}

[shader("vertex")]
CutOutput vertexCutSway(SwayCutInput input, uint id : SV_VulkanInstanceID) {
    return cutOutput(instances[id], swayed(input.position, input.sway), input.uv);
}

// Nothing to write: the depth is the result
[shader("fragment")]
void fragmentNone() {
}
