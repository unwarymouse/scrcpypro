#version 330 core
// YUV420P (three GL_R8 textures) -> RGB, BT.709 limited range.
in vec2 vTex;
out vec4 fragColor;
uniform sampler2D texY;
uniform sampler2D texU;
uniform sampler2D texV;

void main()
{
    float y = 1.1644 * (texture(texY, vTex).r - 0.0625);
    float u = texture(texU, vTex).r - 0.5;
    float v = texture(texV, vTex).r - 0.5;
    vec3 rgb = vec3(y + 1.7927 * v,
                    y - 0.2132 * u - 0.5329 * v,
                    y + 2.1124 * u);
    fragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
