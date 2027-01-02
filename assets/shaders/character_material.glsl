// Material do personagem: id + cor + oclusão + desgaste -> Surface.
// Todo o relevo miúdo é procedural e ancorado na pose de repouso; some com a distância antes de
// virar ruído. Depende só de `Surface`: serve para qualquer função de iluminação.

const int MAT_FABRIC = 0, MAT_HARD = 1, MAT_METAL = 2, MAT_GLASS = 3, MAT_RUBBER = 4;
const int MAT_EMISSIVE = 5, MAT_CHITIN = 6, MAT_FLESH = 7, MAT_BONE = 8;

const vec3 dustColor = vec3(0.36, 0.170, 0.080);       // linear: a poeira de Marte


float hash13(vec3 p)
{
    p = fract(p*0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y)*p.z);
}

float value_noise(vec3 p)
{
    vec3 i = floor(p), f = fract(p);
    f = f*f*(3.0 - 2.0*f);
    return mix(mix(mix(hash13(i), hash13(i + vec3(1, 0, 0)), f.x),
                   mix(hash13(i + vec3(0, 1, 0)), hash13(i + vec3(1, 1, 0)), f.x), f.y),
               mix(mix(hash13(i + vec3(0, 0, 1)), hash13(i + vec3(1, 0, 1)), f.x),
                   mix(hash13(i + vec3(0, 1, 1)), hash13(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}

// Quanto de um padrão de período `period` ainda cabe no pixel (1 = nítido, 0 = sumiu).
float still_visible(float period, float footprint)
{
    return 1.0 - smoothstep(0.22, 0.6, footprint/period);
}

// Plano de projeção mais alinhado com a superfície (triplanar sem mistura).
vec2 dominant_plane(vec3 p, vec3 n)
{
    vec3 a = abs(n);
    return (a.x > a.y && a.x > a.z) ? p.zy : (a.y > a.z ? p.xz : p.xy);
}

// Tela: fio por cima, fio por baixo.
float weave(vec2 uv)
{
    vec2 c = floor(uv), f = fract(uv) - 0.5;
    vec2 yarn = sqrt(max(vec2(0.0), 0.25 - f*f))*2.0;
    return mod(c.x + c.y, 2.0) < 0.5 ? max(yarn.x, yarn.y*0.55) : max(yarn.y, yarn.x*0.55);
}

// Prega de pano: crista fina e comprida, atravessada no membro, inclinada e só em alguns trechos.
float fold(vec3 p, float seed)
{
    float y = p.y + 0.110*value_noise(p*5.5 + seed) + 0.016*value_noise(p*24.0 + seed);
    float crest = 1.0 - abs(2.0*value_noise(vec3(p.x*7.0, y*36.0, p.z*7.0) + seed) - 1.0);
    return crest*crest*crest*smoothstep(0.34, 0.72, value_noise(p*9.0 + seed*1.7));
}

// Altura do micro-relevo, em metros. `slack`: 1 = pano folgado, que amassa; 0 = lona esticada.
// Cada ruído são oito sorteios, e esta conta se repete três vezes por pixel: o que já sumiu na distância nem é feito.
float relief(int mat, vec3 p, vec3 n, float wear, float slack, float px)
{
    float h = 0.0;
    if (mat == MAT_FABRIC)
    {
        float small = still_visible(0.014, px), fibre = still_visible(0.0066, px), yarn = still_visible(0.0016, px);
        if (slack > 0.0) h += slack*0.0034*fold(p, 0.0);
        if (slack*small > 0.0) h += slack*0.0018*fold(p*1.9, 5.3)*small;
        if (fibre > 0.0) h += 0.00030*value_noise(p*150.0)*fibre;
        if (yarn > 0.0) h += 0.00013*weave(dominant_plane(p, n)*620.0)*yarn;
    }
    else if (mat == MAT_HARD)
    {
        float scratch = wear*still_visible(0.004, px);
        h += 0.00010*value_noise(p*95.0);
        if (scratch > 0.0) h -= 0.00016*scratch*smoothstep(0.62, 0.8, value_noise(p*vec3(520.0, 60.0, 520.0)));
    }
    else if (mat == MAT_METAL)
    {
        float brushed = still_visible(0.0011, px);
        h += 0.00012*value_noise(p*70.0);
        if (brushed > 0.0) h += 0.00006*value_noise(p*vec3(900.0, 45.0, 900.0))*brushed;
    }
    else if (mat == MAT_RUBBER)
    {
        float pore = still_visible(0.0024, px);
        h += 0.0003*value_noise(p*60.0);
        if (pore > 0.0) h += 0.00022*value_noise(p*420.0)*pore;
    }
    else if (mat == MAT_CHITIN)
    {
        float pore = still_visible(0.003, px);
        h += 0.0009*value_noise(p*vec3(60.0, 28.0, 60.0));
        if (pore > 0.0) h += 0.00025*value_noise(p*320.0)*pore;
    }
    else if (mat == MAT_FLESH)
    {
        float pore = still_visible(0.0042, px);
        h += 0.0012*value_noise(p*85.0);
        if (pore > 0.0) h += 0.0004*value_noise(p*240.0)*pore;
    }
    else if (mat == MAT_BONE)
    {
        h += 0.0007*value_noise(p*vec3(160.0, 22.0, 160.0));
    }
    return h;
}

// Quanto muda de um pixel ao vizinho. Chamar fora de qualquer desvio: dentro de um que separa dois pixels vizinhos a
// derivada é indefinida, cada placa devolve uma coisa, e a normal sairia inválida.
struct PixelStep { vec3 worldX, worldY, bindX, bindY; float size, turn; };      // size em metros; turn em radianos

PixelStep pixel_step(vec3 world, vec3 bind, vec3 bindNormal)
{
    vec3 bx = dFdx(bind), by = dFdy(bind);
    return PixelStep(dFdx(world), dFdy(world), bx, by, max(length(bx), length(by)), length(fwidth(bindNormal)));
}

// Relevo -> normal sem tangente (Mikkelsen 2010). As derivadas saem da posição no mundo, então
// funciona igual com o osso girado.
vec3 bump(vec3 n, vec3 dx, vec3 dy, float h0, float hx, float hy)
{
    vec3 r1 = cross(dy, n), r2 = cross(n, dx);
    float det = dot(dx, r1);
    vec3 grad = sign(det)*((hx - h0)*r1 + (hy - h0)*r2);
    return unit(abs(det)*n - grad, n);          // triângulo de perfil: det e grad são zero
}

// Chanfro é onde a tinta gasta primeiro. A normal interpolada gira depressa em quina: isso basta para
// achá-la, sem mapa de curvatura.
float edge_wear(vec3 bind, PixelStep pixel)
{
    float corner = smoothstep(120.0, 420.0, pixel.turn/max(pixel.size, 1e-5));          // radianos por metro
    if (corner <= 0.0) return 0.0;
    float chips = value_noise(bind*160.0)*0.6 + value_noise(bind*47.0)*0.6;
    return corner*smoothstep(0.42, 0.78, chips);
}

Surface character_surface(int mat, vec3 base, float ao, float wear, PixelStep pixel, vec3 n, vec3 bind, vec3 bindNormal)
{
    float px = pixel.size, h0 = 0.0;
    // Convenção de cor: pano claro é o do traje, folgado; pano escuro é lona de fole, cinto e bolsa.
    float slack = smoothstep(0.10, 0.34, dot(base, vec3(0.2126, 0.7152, 0.0722)));
    if (mat != MAT_GLASS && mat != MAT_EMISSIVE)
    {
        h0 = relief(mat, bind, bindNormal, wear, slack, px);
        n = bump(n, pixel.worldX, pixel.worldY, h0, relief(mat, bind + pixel.bindX, bindNormal, wear, slack, px),
                 relief(mat, bind + pixel.bindY, bindNormal, wear, slack, px));
    }

    Surface s;
    s.albedo = base;
    s.normal = n;
    s.ao = ao;
    s.metallic = 0.0;
    s.roughness = 0.6;
    s.emissive = vec3(0.0);
    float mottle = value_noise(bind*9.0)*0.6 + value_noise(bind*31.0)*0.4;

    if (mat == MAT_FABRIC)
    {
        s.albedo *= 0.90 + 0.16*mottle;
        s.roughness = 0.88;
    }
    else if (mat == MAT_HARD)
    {
        s.albedo *= 0.96 + 0.06*mottle;
        s.roughness = 0.36 + 0.14*mottle;
        // Tinta clara lasca até o fundo escuro; plástico que já é escuro só clareia um pouco.
        float worn = edge_wear(bind, pixel);
        s.albedo = mix(s.albedo, min(vec3(0.20, 0.19, 0.18), s.albedo*3.0 + 0.02), worn*0.8);
        s.roughness = mix(s.roughness, 0.55, worn);
    }
    else if (mat == MAT_METAL)
    {
        s.metallic = 1.0;
        s.roughness = 0.30 + 0.20*mottle - 0.14*edge_wear(bind, pixel);
    }
    else if (mat == MAT_GLASS)
    {
        s.metallic = 1.0;
        s.roughness = 0.06 + 0.05*mottle*wear;
    }
    else if (mat == MAT_RUBBER) s.roughness = 0.72;
    else if (mat == MAT_EMISSIVE)
    {
        s.roughness = 0.3;
        s.emissive = base;
        s.albedo *= 0.25;
    }
    else if (mat == MAT_CHITIN) s.roughness = 0.30 + 0.25*mottle;
    else if (mat == MAT_FLESH) s.roughness = 0.55;
    else if (mat == MAT_BONE) s.roughness = 0.6;

    // Poeira: primeiro tinge (o pó entra no pano), depois cobre. A borda é esfumada em três escalas;
    // assenta no que olha para cima e prende no fundo das dobras.
    float grain = value_noise(bind*8.0)*0.45 + value_noise(bind*37.0)*0.30 + value_noise(bind*210.0)*0.25;
    float film = clamp(wear*(0.55 + 0.9*grain) + 0.10*wear*max(n.y, 0.0), 0.0, 1.0);
    if (mat == MAT_GLASS) film *= 0.15;
    if (mat == MAT_EMISSIVE) film = 0.0;
    float cover = smoothstep(0.30, 1.0, film)*0.85;
    s.albedo *= mix(vec3(1.0), dustColor/max(dustColor.r, 1e-3)*0.95 + 0.05, smoothstep(0.0, 0.7, film)*0.75);
    s.albedo = mix(s.albedo, dustColor*(0.8 + 0.4*grain), cover);
    s.roughness = mix(s.roughness, 0.95, max(cover, film*0.6));
    s.metallic *= 1.0 - cover;
    if (mat == MAT_FABRIC) s.ao *= 0.84 + 0.16*clamp(h0*600.0, 0.0, 1.0);
    return s;
}
