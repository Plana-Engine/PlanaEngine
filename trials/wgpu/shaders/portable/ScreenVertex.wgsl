struct Screen_0
{
    @builtin(position) Position_0 : vec4<f32>,
    @location(0) Uv_0 : vec2<f32>,
};

@vertex
fn ScreenVertex(@builtin(vertex_index) Id_0 : u32) -> Screen_0
{
    var Out_0 : Screen_0;
    var _S1 : vec2<f32> = vec2<f32>(f32((((Id_0 << (u32(1)))) & (u32(2)))), f32((Id_0 & (u32(2)))));
    Out_0.Uv_0 = _S1;
    Out_0.Position_0 = vec4<f32>(_S1 * vec2<f32>(2.0f, -2.0f) + vec2<f32>(-1.0f, 1.0f), 0.0f, 1.0f);
    return Out_0;
}

