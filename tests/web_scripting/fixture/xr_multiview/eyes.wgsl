struct VertexOut {
    @builtin(position) position: vec4f,
    @location(0) tint: vec4f,
}

// Covers the view: red for the left eye, green for the right.
@vertex fn vs_main(@builtin(vertex_index) vertex: u32, @builtin(view_index) view: u32) -> VertexOut {
    var out: VertexOut;
    let corner = vec2f(f32((vertex << 1u) & 2u), f32(vertex & 2u));
    out.position = vec4f(corner * 2.0 - 1.0, 0.0, 1.0);
    out.tint = vec4f(f32(1u - view), f32(view), 0.0, 1.0);
    return out;
}

@fragment fn fs_main(in: VertexOut) -> @location(0) vec4f {
    return in.tint;
}
