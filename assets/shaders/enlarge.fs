#version 330
// A cena menor que a janela, já sem serrilhado, ampliada até ela: cúbica (Catmull-Rom) em 5 leituras, sem passar dos
// vizinhos. Nítida e sem halo.

in vec2 uv;
out vec4 finalColor;
uniform sampler2D imageMap;

void main()
{
    vec2 size = vec2(textureSize(imageMap, 0)), p = uv*size, c = floor(p - 0.5) + 0.5, f = p - c;
    vec2 w0 = f*(-0.5 + f*(1.0 - 0.5*f)), w1 = 1.0 + f*f*(-2.5 + 1.5*f);
    vec2 w2 = f*(0.5 + f*(2.0 - 1.5*f)), w3 = f*f*(-0.5 + 0.5*f), w12 = w1 + w2;
    vec2 mid = (c + w2/w12)/size, low = (c - 1.0)/size, high = (c + 2.0)/size;
    vec3 m = textureLod(imageMap, mid, 0.0).rgb;
    vec3 l = textureLod(imageMap, vec2(low.x, mid.y), 0.0).rgb, r = textureLod(imageMap, vec2(high.x, mid.y), 0.0).rgb;
    vec3 d = textureLod(imageMap, vec2(mid.x, low.y), 0.0).rgb, u = textureLod(imageMap, vec2(mid.x, high.y), 0.0).rgb;
    float wl = w0.x*w12.y, wr = w3.x*w12.y, wd = w12.x*w0.y, wu = w12.x*w3.y, wm = w12.x*w12.y;
    vec3 sharp = (m*wm + l*wl + r*wr + d*wd + u*wu)/(wm + wl + wr + wd + wu);
    sharp = clamp(sharp, min(m, min(min(l, r), min(d, u))), max(m, max(max(l, r), max(d, u))));
    // Ruído de um degrau antes de virar 8 bits: a ampliação de um degradê sairia em faixas.
    float grain = fract(52.9829189*fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    finalColor = vec4(sharp + (grain - 0.5)/255.0, 1.0);
}
