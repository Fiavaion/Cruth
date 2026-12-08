#include <metal_stdlib>
using namespace metal;

// Vertex layout written by cruth_document_copy_vertices: position xyz, normal xyz, mask.
constant uint kFloatsPerVertex = 7;

struct Uniforms {
    float4x4 viewProjection;
    float4x4 view;
};

struct VertexOut {
    float4 position [[position]];
    float3 viewPosition;
    float3 viewNormal;
    float mask;
};

vertex VertexOut sculpt_vertex(uint vid [[vertex_id]],
                               const device float* vertices [[buffer(0)]],
                               constant Uniforms& u [[buffer(1)]]) {
    const device float* v = vertices + vid * kFloatsPerVertex;
    VertexOut out;
    out.position = u.viewProjection * float4(v[0], v[1], v[2], 1.0);
    out.viewPosition = (u.view * float4(v[0], v[1], v[2], 1.0)).xyz;
    out.viewNormal = (u.view * float4(v[3], v[4], v[5], 0.0)).xyz;
    out.mask = v[6];
    return out;
}

// Masked vertices darken toward a cool blue in every shading mode.
static float3 apply_mask(float3 color, float mask) {
    return mix(color, color * float3(0.25, 0.28, 0.4), saturate(mask) * 0.85);
}

// Studio clay look: key + fill + rim lights in view space, so the lighting
// follows the camera like a matcap. PBR and IBL arrive with PRD P-04.
static float3 clay(float3 n) {
    // Clay, sRGB (0.74, 0.60, 0.52), written in linear because the drawable is sRGB.
    const float3 base = float3(0.507, 0.319, 0.233);
    const float3 key = normalize(float3(0.45, 0.65, 0.6));
    const float3 fill = normalize(float3(-0.7, -0.1, 0.5));

    float diffuse = max(dot(n, key), 0.0);
    float fillLight = max(dot(n, fill), 0.0) * 0.25;
    float rim = pow(1.0 - saturate(n.z), 3.0) * 0.3;
    float3 h = normalize(key + float3(0, 0, 1));
    float specular = pow(max(dot(n, h), 0.0), 40.0) * 0.18;
    return base * (0.16 + 0.78 * diffuse + fillLight) + rim + specular;
}

static float3 smooth_normal(VertexOut in, bool frontFacing) {
    float3 n = normalize(in.viewNormal);
    return frontFacing ? n : -n;
}

// Lit: smooth vertex normals.
fragment float4 sculpt_fragment(VertexOut in [[stage_in]], bool frontFacing [[front_facing]]) {
    return float4(apply_mask(clay(smooth_normal(in, frontFacing)), in.mask), 1.0);
}

// Flat: one normal per triangle from screen-space derivatives of the view
// position, turned toward the camera (both sides are drawn).
fragment float4 flat_fragment(VertexOut in [[stage_in]]) {
    float3 n = normalize(cross(dfdx(in.viewPosition), dfdy(in.viewPosition)));
    if (dot(n, in.viewPosition) > 0.0) n = -n;
    return float4(apply_mask(clay(n), in.mask), 1.0);
}

// Normals: the view-space normal as colour. The drawable is sRGB, so the value
// is linearised first to land on screen as the familiar normal-map colours.
fragment float4 normals_fragment(VertexOut in [[stage_in]], bool frontFacing [[front_facing]]) {
    float3 c = smooth_normal(in, frontFacing) * 0.5 + 0.5;
    float3 linear = select(pow((c + 0.055) / 1.055, 2.4), c / 12.92, c <= 0.04045);
    return float4(apply_mask(linear, in.mask), 1.0);
}

// X-ray: blended without depth writes. Faces seen head-on are nearly clear and
// grazing ones (silhouettes, folds) nearly opaque, so on a dense mesh the
// layers build up outlines instead of washing out to white.
fragment float4 xray_fragment(VertexOut in [[stage_in]], bool frontFacing [[front_facing]]) {
    float3 n = smooth_normal(in, frontFacing);
    float fresnel = pow(1.0 - saturate(abs(n.z)), 2.0);
    float3 color = mix(float3(0.42, 0.52, 0.62), float3(0.85, 0.9, 1.0), fresnel);
    float mask = saturate(in.mask);
    color = mix(color, float3(0.25, 0.32, 0.85), mask * 0.85);
    float alpha = mix(0.04, 0.5, fresnel) + mask * 0.15;
    return float4(color, alpha);
}

struct WireOut {
    float4 position [[position]];
};

vertex WireOut wire_vertex(uint vid [[vertex_id]],
                           const device float* vertices [[buffer(0)]],
                           constant Uniforms& u [[buffer(1)]]) {
    const device float* v = vertices + vid * kFloatsPerVertex;
    return {u.viewProjection * float4(v[0], v[1], v[2], 1.0)};
}

fragment float4 wire_fragment(WireOut in [[stage_in]], constant float4& color [[buffer(0)]]) {
    return color;
}

// UV mode -------------------------------------------------------------------

// Corner layout written by cruth_uv_copy_corners (CRUTH_UV_CORNER_FLOATS), drawn
// without an index buffer: position xyz, normal xyz, uv, MikkTSpace tangent xyz,
// tangent sign, chart id.
constant uint kFloatsPerCorner = 13;

struct CornerOut {
    float4 position [[position]];
    float3 viewNormal;
    float3 viewTangent;
    float2 uv;
    float tangentSign [[flat]];
    float chart [[flat]];
};

// The view matrix is a rotation plus a translation, so normals and tangents
// rotate by it and cross products between them stay right-handed.
vertex CornerOut uv_vertex(uint vid [[vertex_id]],
                           const device float* corners [[buffer(0)]],
                           constant Uniforms& u [[buffer(1)]]) {
    const device float* c = corners + vid * kFloatsPerCorner;
    CornerOut out;
    out.position = u.viewProjection * float4(c[0], c[1], c[2], 1.0);
    out.viewNormal = (u.view * float4(c[3], c[4], c[5], 0.0)).xyz;
    out.uv = float2(c[6], c[7]);
    out.viewTangent = (u.view * float4(c[8], c[9], c[10], 0.0)).xyz;
    out.tangentSign = c[11];
    out.chart = c[12];
    return out;
}

// A steady, well-spread colour per chart (golden-ratio hue steps).
static float3 chart_tint(float chart) {
    float hue = fract(chart * 0.618034 + 0.13);
    return 0.5 + 0.5 * cos(6.283185 * (hue + float3(0.0, 0.333, 0.667)));
}

// UV checker: 16 x 16 squares per tile, lightly tinted per chart so chart
// borders read, lit by the key light so the form still shows.
fragment float4 checker_fragment(CornerOut in [[stage_in]], bool frontFacing [[front_facing]]) {
    float2 cell = floor(in.uv * 16.0);
    float odd = fract((cell.x + cell.y) * 0.5) * 2.0;  // 0 or 1, also for negative cells
    float3 base = mix(float3(0.88), float3(0.26), odd);
    base *= mix(float3(1.0), chart_tint(in.chart), 0.4);
    float3 n = normalize(in.viewNormal);
    if (!frontFacing) n = -n;
    const float3 key = normalize(float3(0.45, 0.65, 0.6));
    float light = 0.4 + 0.6 * max(dot(n, key), 0.0);
    return float4(base * light, 1.0);
}

struct BakedFlags {
    uint hasNormal;
    uint hasAO;
    uint tiles;
};

// Baked preview: the low-poly with its tangent-space normal map (OpenGL +Y,
// MikkTSpace) and AO, under the Lit mode clay rig. As MikkTSpace asks, the
// frame is built per pixel from the interpolated, unnormalised normal and
// tangent: bitangent = sign * cross(normal, tangent).
fragment float4 baked_fragment(CornerOut in [[stage_in]], bool frontFacing [[front_facing]],
                               texture2d_array<float> normalMap [[texture(0)]],
                               texture2d_array<float> aoMap [[texture(1)]],
                               sampler maps [[sampler(0)]],
                               constant BakedFlags& flags [[buffer(0)]]) {
    // UDIM tile t holds u in [t, t + 1), one array slice each. A chart never
    // spans tiles, so the slice is steady across a triangle and u - tile keeps
    // the derivatives smooth for mip selection. Texture rows run top-down with
    // v = 1 at the top.
    float tile = clamp(floor(in.uv.x), 0.0, float(max(flags.tiles, 1u) - 1));
    float2 st = float2(in.uv.x - tile, 1.0 - in.uv.y);
    uint slice = uint(tile);
    float3 vn = in.viewNormal;
    float3 n = normalize(vn);
    if (flags.hasNormal != 0) {
        float3 vt = in.viewTangent;
        float3 vb = (in.tangentSign < 0.0 ? -1.0 : 1.0) * cross(vn, vt);
        float3 t = normalMap.sample(maps, st, slice).rgb * 2.0 - 1.0;
        n = normalize(t.x * vt + t.y * vb + t.z * vn);
    }
    if (!frontFacing) n = -n;
    float3 color = clay(n);
    if (flags.hasAO != 0) color *= aoMap.sample(maps, st, slice).r;
    return float4(color, 1.0);
}
