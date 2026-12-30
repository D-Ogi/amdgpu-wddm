// Copyright (c) 2026 D-Ogi
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

// The two unit axes define both the plane and the outward normal.
static void AppendMetalRing(SceneGeometry& g, int32_t base, Float3 centre,
                            Float3 u, Float3 v, float inner, float outer,
                            uint32_t count, float material) {
    const uint32_t start = uint32_t(g.vertices.size() - base);
    const Float3 normal = Cross3(u, v);
    for (uint32_t j = 0; j < count; ++j) {
        const float a = (2.f * kPi / count) * j;
        const auto dir = Add3(Mul3(u, std::cos(a)), Mul3(v, std::sin(a)));
        for (float r : {inner, outer})
            g.vertices.push_back({Add3(centre, Mul3(dir, r)), normal, {r, material}});
        const uint32_t p = start + 2 * j, q = start + 2 * ((j + 1) % count);
        g.indices.insert(g.indices.end(), {p, p+1, q+1, p, q+1, q});
    }
}

static void AppendTailpipe(SceneGeometry& g, int32_t base, float x) {
    constexpr uint32_t count = 28;
    const Float3 rear{x,0.24f,2.38f}, recess{x,0.24f,2.325f};
    AppendSweptTube(g.vertices, g.indices, base, {{x,0.24f,2.26f},rear},
                    {0.052f,0.057f}, count, 0.66f);
    AppendMetalRing(g, base, rear, {1,0,0}, {0,1,0}, 0.049f, 0.057f, count, 0.675f);
    // Keep the dark insert in front of the solid diffuser, including at the centre.
    const uint32_t first = uint32_t(g.vertices.size() - base);
    g.vertices.push_back({recess, {0,0,1}, {0,0.56f}});
    for (uint32_t j = 0; j < count; ++j) {
        const float a = (2.f * kPi / count) * j;
        const Float3 dir{std::cos(a),std::sin(a),0};
        for (auto centre : {recess, rear})
            g.vertices.push_back({Add3(centre, Mul3(dir,0.049f)), Mul3(dir,-1.f), {0,0.56f}});
        const uint32_t p = first + 1 + 2*j, q = first + 1 + 2*((j+1)%count);
        g.indices.insert(g.indices.end(), {first,p,q, p,p+1,q+1, p,q+1,q});
    }
}
