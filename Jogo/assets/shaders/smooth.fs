#version 330
// Antisserrilhado (FXAA 3.11, de Timothy Lottes), na resolução da cena.

in vec2 uv;
out vec4 finalColor;
uniform sampler2D imageMap;     // luminância no alfa

const int STEPS = 9;
const float STEP[9] = float[9](1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 4.0, 8.0);

vec3 picture(vec2 at) { return textureLod(imageMap, at, 0.0).rgb; }

float luma(vec2 at) { return textureLod(imageMap, at, 0.0).a; }

vec3 smooth_edges()
{
    vec2 t = 1.0/vec2(textureSize(imageMap, 0));
    vec4 here = textureLod(imageMap, uv, 0.0);
    float c = here.a;
    float d = luma(uv - vec2(0.0, t.y)), u = luma(uv + vec2(0.0, t.y));
    float l = luma(uv - vec2(t.x, 0.0)), r = luma(uv + vec2(t.x, 0.0));
    float low = min(c, min(min(d, u), min(l, r))), high = max(c, max(max(d, u), max(l, r)));
    float range = high - low;
    if (range < max(0.03, high*0.125)) return picture(uv);

    float dl = luma(uv - t), ur = luma(uv + t);
    float ul = luma(uv + vec2(-t.x, t.y)), dr = luma(uv + vec2(t.x, -t.y));
    float across = abs(dl + ul - 2.0*l) + 2.0*abs(d + u - 2.0*c) + abs(dr + ur - 2.0*r);
    float along = abs(ul + ur - 2.0*u) + 2.0*abs(l + r - 2.0*c) + abs(dl + dr - 2.0*d);
    bool horizontal = across >= along;

    float n1 = horizontal ? d : l, n2 = horizontal ? u : r;
    float g1 = abs(n1 - c), g2 = abs(n2 - c);
    float jump = 0.25*max(g1, g2);
    float side = g1 >= g2 ? -1.0 : 1.0;
    float edge = 0.5*(c + (g1 >= g2 ? n1 : n2));
    vec2 normal = horizontal ? vec2(0.0, side*t.y) : vec2(side*t.x, 0.0);
    vec2 walk = horizontal ? vec2(t.x, 0.0) : vec2(0.0, t.y);

    // Anda pela borda para os dois lados até ela acabar; a distância ao fim diz quanto deslocar.
    vec2 a = uv + 0.5*normal - walk, b = uv + 0.5*normal + walk;
    float ea = luma(a) - edge, eb = luma(b) - edge;
    for (int i = 1; i < STEPS && (abs(ea) < jump || abs(eb) < jump); i++)
    {
        if (abs(ea) < jump) { a -= walk*STEP[i]; ea = luma(a) - edge; }
        if (abs(eb) < jump) { b += walk*STEP[i]; eb = luma(b) - edge; }
    }
    float da = horizontal ? uv.x - a.x : uv.y - a.y, db = horizontal ? b.x - uv.x : b.y - uv.y;
    bool turns = ((da < db ? ea : eb) < 0.0) != (c < edge);
    float shift = turns ? 0.5 - min(da, db)/(da + db) : 0.0;

    // Detalhe menor que um pixel não tem borda para seguir: mistura com a média dos vizinhos.
    float mean = (2.0*(d + u + l + r) + dl + ul + ur + dr)/12.0;
    float fine = smoothstep(0.0, 1.0, clamp(abs(mean - c)/range, 0.0, 1.0));
    return picture(uv + normal*max(shift, fine*fine*0.6));
}

void main()
{
    float grain = fract(52.9829189*fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    finalColor = vec4(smooth_edges() + (grain - 0.5)/255.0, 1.0);
}
