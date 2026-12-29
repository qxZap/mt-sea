// far_sea.hpp (26 Dec 2026, the user, flying: "I can see the water chunk alone, but further out no water visible").
// Included by boats.cpp (namespace boats) after fishing.hpp; farsea::tick runs every frame with the camera.
//
// The ocean's WaterZone is 60 km wide with local-only tessellation (build.bat MTMI_OCEAN_*): UE draws the water only in a window
// round the camera (its quadtree reaches ~6 km), and its flat far mesh is a skirt that starts at the edge of the ZONE, not of the
// window (WaterQuadTreeBuilder.cpp: FarMeshBounds = WaterZoneBounds2D). UE expects a static-mesh water body in between;
// Jeju's ocean has none, so from ~6 km out to the zone's edge NOTHING is drawn and the sea floor shows. From a boat that gap is
// a few pixels under the horizon, from an aircraft it is most of the sea.
// So: four flat planes with the far mesh's own material (cooked for plain static meshes too: its shader map holds
// FLocalVertexFactory) round a hole that follows the camera. They lie under the drawn sea, which hides them wherever it is
// drawn (Single Layer Water writes depth); the hole keeps them out of the dry holds of ships nearby. No new tiles, no
// texture: 8 triangles. Local, never saved. [Boats] FarSea=0 = off.
namespace farsea {
static bool on = true;
static constexpr double kHole = 250000, kReach = 7000000, kDrop = 300, kSnap = 25000;   // cm: hole half, outer half, under the flat sea, grid
struct Rect { double x, y, sx, sy; };   // centre offset, scale of the 1 m plane
static Rect rect(int i, double h, double r) {
    const double m = (r + h) / 2, w = (r - h) / 100;
    return i < 2 ? Rect{0, i ? -m : m, r / 50, w} : Rect{i == 2 ? m : -m, 0, w, h / 50};
}
static Ref part[4];
static double cx, cy;
static bool shown;
static volatile LONG named; static uint32_t nRough, nAbs, nScat;
static void names() {   // the scan thread
    if (InterlockedCompareExchange(&named, 0, 0)) return;
    const uint32_t r = (uint32_t)api->name_index("Water Roughness"), a = (uint32_t)api->name_index("Absorption"), s = (uint32_t)api->name_index("Scattering");
    if (r && a && s) { nRough = r; nAbs = a; nScat = s; InterlockedExchange(&named, 1); }
}
// the far material with the drawn ocean's roughness and colour
static void dress(uintptr_t smc, uintptr_t mat) {
    static uintptr_t fMid = findFn("CreateDynamicMaterialInstance", "PrimitiveComponent"), fGS = findFn("K2_GetScalarParameterValue", "MaterialInstanceDynamic"),
                     fGV = findFn("K2_GetVectorParameterValue", "MaterialInstanceDynamic");
    if (!fMid || off(fMid, "SourceMaterial") < 0 || off(fMid, "ReturnValue") < 0) return;
    unsigned char q[0x40] = {0};
    memcpy(q + off(fMid, "SourceMaterial"), &mat, 8);
    api->process_event(smc, fMid, q);
    const uintptr_t mid = get<uintptr_t>((uintptr_t)q + off(fMid, "ReturnValue"));
    uintptr_t sea = 0;
    if (fWaterMid) api->process_event(waterBody.o, fWaterMid, &sea);
    if (!mid || !sea || !InterlockedCompareExchange(&named, 0, 0)) return;
    if (fGS && fMidScalar && off(fGS, "ReturnValue") == 8) {
        struct { uint32_t n, k; float v, pad; } g{nRough, 0, 0, 0};
        api->process_event(sea, fGS, &g);
        struct { uint32_t n, k; float v; } s{nRough, 0, g.v};
        if (g.v > 0 && nanguard::okMid("far sea roughness", &s, 1)) api->process_event(mid, fMidScalar, &s);
    }
    for (uint32_t n : {nAbs, nScat}) if (fGV && fMidVector && off(fGV, "ReturnValue") == 8) {
        struct { uint32_t n, k; float v[4]; } g{n, 0, {0, 0, 0, 0}};
        api->process_event(sea, fGV, &g);
        if (g.v[0] + g.v[1] + g.v[2] > 0 && nanguard::okMid("far sea colour", &g, 4)) api->process_event(mid, fMidVector, &g);
    }
}
static void show(bool v) {
    static uintptr_t f = findFn("SetActorHiddenInGame", "Actor");
    for (auto& p : part) if (alive(p) && f) { unsigned char q[0x10] = {0}; q[0] = !v; api->process_event(p.o, f, q); }
    shown = v;
}
static void tick(const Vec* eye) {
    if (!on || !eye || !alive(waterBody) || sea::base > -10000) return;   // the ocean lies at -22374
    const double up = eye->z - sea::base;
    if (swallow::inGut() || up < (shown ? 100 : 300)) { if (shown) show(false); return; }
    static const std::wstring kPlane = L"/Engine/BasicShapes/Plane.Plane", kMat = L"/Water/Materials/WaterSurface/Water_FarMesh.Water_FarMesh";
    static uintptr_t fSc = findFn("SetActorScale3D", "Actor"), fSh = findFn("SetCastShadow", "PrimitiveComponent"),
                     fDF = findFn("SetAffectDistanceFieldLighting", "PrimitiveComponent"), fGI = findFn("SetAffectDynamicIndirectLighting", "PrimitiveComponent");
    static double triedAt = -1e9;
    // the colour names are found by the scan thread a little after the world loads: wait for them, a minute at most
    static double firstAt = -1; if (firstAt < 0 || now_s < firstAt) firstAt = now_s;
    if (!InterlockedCompareExchange(&named, 0, 0) && now_s - firstAt < 60) return;
    bool made = false;
    for (int i = 0; i < 4; i++) {
        if (alive(part[i])) continue;
        if (now_s >= triedAt && now_s - triedAt < 5) return;          // a failed spawn is not retried every frame
        if (!softload::ready(lifeWorldActor(), {kPlane, kMat})) return;
        const uintptr_t mat = loadAsset(kMat);
        const int oSMC = off(loadClass(L"/Script/Engine.StaticMeshActor"), "StaticMeshComponent");
        const Rect r = rect(i, kHole, kReach);
        if (mat && oSMC >= 0 && fSc) part[i] = fishing::meshActor(kPlane, {eye->x + r.x, eye->y + r.y, sea::base - kDrop});
        const uintptr_t smc = alive(part[i]) ? get<uintptr_t>(part[i].o + oSMC) : 0;
        if (!smc) {
            triedAt = now_s;
            static bool said; if (!said) { said = true; MT_LOG("far sea: could not be made (material %s) -- no water beyond the ~6 km window from the air", mat ? "found" : "MISSING"); }
            return;
        }
        for (uintptr_t f : {fSh, fDF, fGI}) if (f) { unsigned char q[0x10] = {0}; api->process_event(smc, f, q); }   // no shadow, no distance field
        // Z not 1: the GPU packs the scale at 1/32768 of the largest axis, so 1 beside 140,000 became 0 and the normals infinite
        // (black or blinding line at the horizon). The plane has no thickness: its shape is the same.
        const double s[3] = {r.sx, r.sy, 1000};
        api->process_event(part[i].o, fSc, (void*)s);
        dress(smc, mat);
        made = true;
    }
    if (made) { shown = false; MT_LOG("far sea: made -- flat sea from %.1f to %.0f km round the camera, %.0f m under the flat level", kHole / 1e5, kReach / 1e5, kDrop / 100); }
    if (made || fabs(eye->x - cx) > kSnap || fabs(eye->y - cy) > kSnap) {
        cx = eye->x; cy = eye->y;
        for (int i = 0; i < 4; i++) { const Rect r = rect(i, kHole, kReach); fishing::actorXf(part[i].o, {cx + r.x, cy + r.y, sea::base - kDrop}, 0, 0, 0); }
    }
    if (!shown) show(true);
}
}  // namespace farsea
