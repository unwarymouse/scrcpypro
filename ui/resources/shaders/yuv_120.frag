#version 120
// GL 2.1 / compatibility-profile variant of yuv.frag (GL_LUMINANCE textures; .r = luminance).
varying vec2 vTex;
uniform sampler2D texY;
uniform sampler2D texU;
uniform sampler2D texV;
// yuvCoefficients() (YuvToRgb.h): y = yuvY.x * (Y - yuvY.y); chroma scale folded into yuvC =
// (R from V, G from U, G from V, B from U). BT.709 limited range: (1.1644, 0.0625), (1.7927,
// 0.2132, 0.5329, 2.1124).
uniform vec2 yuvY;
uniform vec4 yuvC;

void main()
{
    float y = yuvY.x * (texture2D(texY, vTex).r - yuvY.y);
    float u = texture2D(texU, vTex).r - 0.5;
    float v = texture2D(texV, vTex).r - 0.5;
    vec3 rgb = vec3(y + yuvC.x * v,
                    y - yuvC.y * u - yuvC.z * v,
                    y + yuvC.w * u);
    gl_FragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
