#version 120
// GL 2.1 / compatibility-profile variant of yuv.vert.
attribute vec2 aPos;
attribute vec2 aTex;
varying vec2 vTex;

void main()
{
    gl_Position = vec4(aPos, 0.0, 1.0);
    vTex = aTex;
}
