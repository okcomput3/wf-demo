#version 300 es
@builtin_ext@
@builtin@
precision mediump float;
in mediump vec2 uvpos;
uniform float progress;
out vec4 out_color;

void main()
{
    vec4 pixel = get_pixel(uvpos);
    float grey = dot(pixel.rgb, vec3(0.2126, 0.7152, 0.0722));
    out_color = vec4(mix(pixel.rgb, vec3(grey), progress), pixel.a);
}
