#version 450

layout(location = 0) in vec2 vPosition;

layout(location = 0) smooth out vec2 fTexcoord;

void main()
{
    fTexcoord = (vPosition + 1.0) * vec2(0.5, 0.375);
    gl_Position = vec4(vPosition, 0.0, 1.0);
}
