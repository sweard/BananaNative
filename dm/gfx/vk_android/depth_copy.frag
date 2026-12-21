#version 450
// A single depth sample, with the original sampler and viewport. On older
// Qualcomm drivers the interpolated UV can change discontinuously between
// tiles in a depth-only pass. The profiled screen triangle maps its top left
// to (0,0) and its bottom right to (1,1), even for odd-sized targets.
layout(set=0, binding=256, std140) uniform Support { vec4 rect; };
layout(set=0, binding=257) uniform sampler2D sourceDepth;
layout(location=0) in vec4 uv;
void main() {
    vec2 coord = rect.z != 0.0 ? (gl_FragCoord.xy - rect.xy) / rect.zw : uv.xy;
    gl_FragDepth = texture(sourceDepth, coord).r;
}
