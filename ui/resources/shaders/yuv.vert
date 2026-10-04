#version 330 core
// Full-viewport quad; the viewport itself is the letterbox rect.
in vec2 aPos;
in vec2 aTex;
out vec2 vTex;

void main()
{
    gl_Position = vec4(aPos, 0.0, 1.0);
    vTex = aTex;
}
