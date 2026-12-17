// Covers the view in blue and knows nothing of views.
@vertex fn vs_main(@builtin(vertex_index) vertex: u32) -> @builtin(position) vec4f {
    let corner = vec2f(f32((vertex << 1u) & 2u), f32(vertex & 2u));
    return vec4f(corner * 2.0 - 1.0, 0.0, 1.0);
}

@fragment fn fs_main() -> @location(0) vec4f {
    return vec4f(0.0, 0.0, 1.0, 1.0);
}

// Yellow for the left eye and cyan for the right, told apart only here.
@fragment fn fs_view(@builtin(view_index) view: u32) -> @location(0) vec4f {
    return vec4f(f32(1u - view), 1.0, f32(view), 1.0);
}
