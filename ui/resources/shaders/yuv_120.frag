#version 120
// GL 2.1 / compatibility-profile variant of yuv.frag (GL_LUMINANCE textures; .r = luminance).
varying vec2 vTex;
uniform sampler2D texY;
uniform sampler2D texU;
uniform sampler2D texV;

void main()
{
    float y = 1.1644 * (texture2D(texY, vTex).r - 0.0625);
    float u = texture2D(texU, vTex).r - 0.5;
    float v = texture2D(texV, vTex).r - 0.5;
    vec3 rgb = vec3(y + 1.7927 * v,
                    y - 0.2132 * u - 0.5329 * v,
                    y + 2.1124 * u);
    gl_FragColor = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
