// Bewegung zwischen zwei Einzelbildern einer Bildfolge, gemeinsam fuer
// bildfolge.ps.hlsl und feuerball.ps.hlsl. Vorher krom_particle.hlsl einbinden und
// float Deckkraft(float a) schreiben: was aus der Deckkraft im Bild wird.
// ecke, groesse: Lage des Einzelbildes in der Textur; rand: ein halbes Pixel;
// p: Stelle darin, 0..1.
static const float kKnoten    = 24.0f;   // Gitter der Bewegung je Einzelbild
static const float kDaempfung = 0.1f;    // hoeher = vorsichtigere Bewegung
static const float kWeitester = 0.06f;   // laengster Weg, Anteil eines Einzelbildes

// Farbe mal Deckkraft an der Stelle p (0..1) eines Einzelbildes, nie aus dem Nachbarbild.
float4 Bild(float2 ecke, float2 groesse, float2 rand, float2 p)
{
    const float4 c = tParticleImage.SampleLevel(sClamp, ecke + clamp(p * groesse, rand, groesse - rand), 0.0f);
    const float a = Deckkraft(c.a);
    return float4(c.rgb * a, a);
}

float Helligkeit(float4 c) { return dot(c, float4(0.4f, 0.4f, 0.2f, 0.3f)); }

// deckung: mittlere Deckkraft rund um die Stelle, je Bild; faellt zum Rand des Inhalts hin ab.
// Weg des Inhalts vom ersten zum zweiten Bild (Lucas-Kanade). Gerechnet an den vier
// Knoten eines Gitters um die Stelle, dazwischen gemittelt: So bleibt er glatt.
float2 Bewegung(float2 ecke0, float2 ecke1, float2 groesse, float2 rand, float2 p, out float2 deckung)
{
    const float2 knoten = clamp(floor(p * kKnoten), 0.0f, kKnoten - 1.0f);
    float A[36], B[36], Aa[36], Ba[36];
    [unroll] for (int k = 0; k < 36; ++k)
    {
        const float2 q = (knoten + float2(k % 6 - 2, k / 6 - 2)) / kKnoten;
        const float4 a = Bild(ecke0, groesse, rand, q), b = Bild(ecke1, groesse, rand, q);
        const float innen = all(q >= 0.0f) && all(q <= 1.0f) ? 1.0f : 0.0f;
        A[k] = Helligkeit(a);
        B[k] = Helligkeit(b);
        Aa[k] = a.a * innen;
        Ba[k] = b.a * innen;
    }
    const float2 anteil = saturate(p * kKnoten - knoten);
    float2 weg = float2(0.0f, 0.0f);
    deckung = float2(0.0f, 0.0f);
    [unroll] for (int n = 0; n < 4; ++n)
    {
        const int nx = n % 2, ny = n / 2;
        float xx = kDaempfung, yy = kDaempfung, xy = 0.0f, xt = 0.0f, yt = 0.0f;
        [unroll] for (int y = -1; y < 2; ++y)
            [unroll] for (int x = -1; x < 2; ++x)
            {
                const int i = (ny + 2 + y) * 6 + nx + 2 + x;
                const float w = exp(-0.25f * float(x * x + y * y));
                const float gx = 0.25f * (A[i + 1] - A[i - 1] + B[i + 1] - B[i - 1]);
                const float gy = 0.25f * (A[i + 6] - A[i - 6] + B[i + 6] - B[i - 6]);
                const float t = B[i] - A[i];
                xx += w * gx * gx;
                yy += w * gy * gy;
                xy += w * gx * gy;
                xt += w * gx * t;
                yt += w * gy * t;
            }
        float2 v = -float2(yy * xt - xy * yt, xx * yt - xy * xt) / (xx * yy - xy * xy) / kKnoten;
        v *= kWeitester / max(length(v), kWeitester);
        const float gewicht = (nx == 1 ? anteil.x : 1.0f - anteil.x) * (ny == 1 ? anteil.y : 1.0f - anteil.y);
        weg += v * gewicht;
        float2 summe = float2(0.0f, 0.0f);
        float alle = 0.0f;
        [unroll] for (int j = 0; j < 25; ++j)
        {
            const int dx = j % 5 - 2, dy = j / 5 - 2, i = (ny + 2 + dy) * 6 + nx + 2 + dx;
            const float w = exp(-0.25f * float(dx * dx + dy * dy));
            summe += float2(Aa[i], Ba[i]) * w;
            alle += w;
        }
        deckung += summe / alle * gewicht;
    }
    // Zum Rand hin auslaufen, damit nichts von ausserhalb geholt wird.
    const float2 platz = min(p, 1.0f - p);
    return weg * saturate(max(min(platz.x, platz.y), 0.0f) * 2.0f / max(length(weg), 1e-5f));
}

