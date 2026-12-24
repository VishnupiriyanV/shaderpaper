// Slow bands of colour. Replace this with any code from shadertoy.com.
void mainImage(out vec4 fragColor, in vec2 fragCoord)
{
    vec2 p = (2.0 * fragCoord - iResolution.xy) / iResolution.y;
    float t = iTime * 0.15;
    for (float i = 1.0; i < 5.0; i++) {
        p.x += 0.6 / i * sin(i * 1.7 * p.y + t + i);
        p.y += 0.5 / i * cos(i * 1.3 * p.x - t * 1.3);
    }
    vec3 col = 0.5 + 0.5 * cos(vec3(0.2, 1.1, 2.0) + p.x + p.y + t);
    fragColor = vec4(col * col * 0.8, 1.0);
}
