#version 330 core
// YUV420P (three GL_R8 textures) -> RGB; matrix and range set by uniforms.
in vec2 vTex;
out vec4 fragColor;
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
    float y = yuvY.x * (texture(texY, vTex).r - yuvY.y);
    float u = texture(texU, vTex).r - 0.5;
    float v = texture(texV, vTex).r - 0.5;
    vec3 rgb = vec3(y + yuvC.x * v,
                    y - yuvC.y * u - yuvC.z * v,
                    y + yuvC.w * u);
    fragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
