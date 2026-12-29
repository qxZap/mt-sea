// Body diagnostic (23 Nov 2026, crash hunt): two game crashes seated in Sub_Explorer_Kd1_C on the seabed, both an access
// violation in Chaos's scene-query visitor (SQVisitor.h, Shape->GetGeometry() on a null shape: 20 shapes / index 18, 22
// shapes / index 21) inside the physics step. A shape list is rebuilt when parts are welded onto a body, unwelded, or
// their collision changes. This logs what each body near the player is made of, so the next crash names the body:
//   - on every seat entry and every 10 s while seated: the boarded vehicle in full;
//   - once a second: any actor within 100 m (the boarded vehicle, listed boats/ships, BP_TR_* treasure / wreck loot) whose
//     make-up changed: its root, every attached primitive with collision, and an ESTIMATED shape count.
// The count is from reflected data only (each mesh's BodySetup.AggGeom element counts, +1 trimesh unless the body is
// simple-as-complex); the engine's own shape array is not read (its layout is not reflected). A change in the welded list
// or in a child's collision is exactly what rebuilds the real array, so the log shows the moment and the body.
// Read-only: only pure getters (K2_GetRootComponent, IsSimulatingPhysics, GetCollisionEnabled) and memory reads through the
// loader's guarded read. Anything not found: one log line, and the diagnostic stays off.
// Included by boats.cpp inside namespace boats, after tick's helpers (Ref, alive, vec, fLoc, fRoot, fIsSim, oSimRet,
// fCollEnabled, fAttachParent, cPrim, cVeh, now_s). Game thread only (boats' tick).
#pragma once

namespace bodydiag {

static bool tried, ok;
static int oAttachChildren = -1, oStaticMesh = -1, oBodySetup = -1, oAggGeom = -1, oTraceFlag = -1, oCollRet = -1;
static int oElems[9];
static const char* kElemNames[9] = {"SphereElems", "BoxElems", "SphylElems", "ConvexElems", "TaperedCapsuleElems",
                                    "LevelSetElems", "SkinnedLevelSetElems", "MLLevelSetElems", "SkinnedTriangleMeshElems"};
static uintptr_t cSMC, cShape, cSkel;

static bool resolve() {
    if (tried) return ok;
    static int waits;   // boats resolves some of its functions late: wait up to a minute for them before deciding
    if ((!fRoot || !fIsSim || !fCollEnabled || !cPrim || oSimRet < 0) && ++waits < 60) return false;
    tried = true;
    uintptr_t cScene = api->find_object("Class", "SceneComponent", "/Script/Engine");
    cSMC = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
    cShape = api->find_object("Class", "ShapeComponent", "/Script/Engine");
    cSkel = api->find_object("Class", "SkeletalMeshComponent", "/Script/Engine");
    uintptr_t cSM = api->find_object("Class", "StaticMesh", "/Script/Engine");
    uintptr_t cBS = api->find_object("Class", "BodySetup", "/Script/Engine");
    uintptr_t sAgg = api->find_object("ScriptStruct", "KAggregateGeom", "/Script/Engine");
    if (cScene) oAttachChildren = off(cScene, "AttachChildren");
    if (cSMC) oStaticMesh = off(cSMC, "StaticMesh");
    if (cSM) oBodySetup = off(cSM, "BodySetup");
    if (cBS) { oAggGeom = off(cBS, "AggGeom"); oTraceFlag = off(cBS, "CollisionTraceFlag"); }
    int elems = 0;
    for (int i = 0; i < 9; i++) { oElems[i] = sAgg ? off(sAgg, kElemNames[i]) : -1; elems += oElems[i] >= 0; }
    if (fCollEnabled) oCollRet = off(fCollEnabled, "ReturnValue");
    ok = cScene && cSMC && cPrim && fRoot && fIsSim && fCollEnabled && oSimRet >= 0 && oCollRet >= 0 && oAttachChildren >= 0
         && oStaticMesh >= 0 && oBodySetup >= 0 && oAggGeom >= 0 && elems >= 4;
    if (!ok)
        MT_LOG("body diag: OFF -- not found: %s%s%s%s%s%s%s (elements %d of 9)", oAttachChildren < 0 ? "AttachChildren " : "",
               oStaticMesh < 0 ? "StaticMesh " : "", oBodySetup < 0 ? "StaticMesh.BodySetup " : "", oAggGeom < 0 ? "AggGeom " : "",
               oCollRet < 0 ? "GetCollisionEnabled " : "", !fRoot ? "K2_GetRootComponent " : "", !fIsSim ? "IsSimulatingPhysics " : "", elems);
    else MT_LOG("body diag: on (AttachChildren +%x, BodySetup +%x, AggGeom +%x, trace flag +%x)", oAttachChildren, oBodySetup, oAggGeom, oTraceFlag);
    return ok;
}

// a live UObject: the object array still holds it at its own index
static bool live(uintptr_t o) {
    if (!o || o < 0x10000) return false;
    int i = get<int>(o + L().obj_index, -1);
    return i >= 0 && api->object(i) == o && !(get<uint32_t>(o + L().obj_flags) & 0x40000000u);   // not RF_MirroredGarbage
}
// which level an actor lives in, and that level's world: a vehicle in a streaming cell's level goes when the cell does
static std::string levelOf(uintptr_t actor) {
    uintptr_t lvl = outerOf(actor), world = live(lvl) ? outerOf(lvl) : 0;
    std::string w = live(world) ? objName(world) : "?", pkg = "?";
    for (uintptr_t o = world, n = 0; live(o) && n < 8; o = outerOf(o), n++) pkg = objName(o);   // the outermost: the package
    return (live(lvl) ? objName(lvl) : std::string("?")) + " of world " + w + " (" + pkg + ")";
}
static bool sim(uintptr_t c) { unsigned char q[0x40] = {0}; api->process_event(c, fIsSim, q); return q[oSimRet] != 0; }
static int coll(uintptr_t c) { unsigned char q[0x20] = {0}; api->process_event(c, fCollEnabled, q); return q[oCollRet]; }

// estimated shapes of one primitive's own body: simple elements + 1 trimesh (complex) unless simple-as-complex
struct Est { int simple = 0, complex = 0; bool known = false; std::string mesh; };
static Est estimate(uintptr_t c) {
    Est e;
    uintptr_t cls = classOf(c);
    if (cShape && api->is_a(cls, cShape)) { e.simple = 1; e.known = true; e.mesh = "shape"; return e; }
    if (cSkel && api->is_a(cls, cSkel)) { e.mesh = "skeletal (own bodies)"; return e; }
    if (!api->is_a(cls, cSMC)) { e.mesh = "?"; return e; }
    uintptr_t sm = get<uintptr_t>(c + oStaticMesh);
    if (!live(sm)) { e.mesh = "no mesh"; e.known = true; return e; }
    e.mesh = objName(sm);
    uintptr_t bs = get<uintptr_t>(sm + oBodySetup);
    if (!live(bs)) { e.known = true; return e; }
    for (int i = 0; i < 9; i++) {
        if (oElems[i] < 0) continue;
        int n = get<int>(bs + oAggGeom + oElems[i] + 8, 0);   // TArray: data, Num, Max
        if (n > 0 && n < 4096) e.simple += n;
    }
    uint8_t flag = oTraceFlag >= 0 ? get<uint8_t>(bs + oTraceFlag) : 0;
    e.complex = flag == 2 ? 0 : 1;   // CTF_UseSimpleAsComplex: no trimesh. Otherwise a mesh carries its complex collision too
    e.known = true;
    return e;
}

struct Part { uintptr_t c; int coll; bool sim; Est est; int depth; };
// the attachment tree under the root, primitives only, depth and count bounded
static void walk(uintptr_t c, int depth, std::vector<Part>& out) {
    if (depth > 8 || out.size() > 256 || !live(c)) return;
    if (api->is_a(classOf(c), cPrim)) out.push_back({c, coll(c), sim(c), estimate(c), depth});
    uintptr_t data = get<uintptr_t>(c + oAttachChildren);
    int n = get<int>(c + oAttachChildren + 8, 0);
    if (!data || n <= 0 || n > 512) return;
    for (int i = 0; i < n; i++) walk(get<uintptr_t>(data + 8ull * i), depth + 1, out);
}

struct Body { std::string sig, text; int total = 0, welded = 0; };
// "welded": collision on, not simulating itself, under a simulating ancestor (its shapes then live in that ancestor's list)
static Body describe(uintptr_t actor) {
    Body b;
    uintptr_t root = 0;
    api->process_event(actor, fRoot, &root);
    if (!live(root)) { b.sig = "no root"; b.text = "no root component"; return b; }
    std::vector<Part> parts;
    walk(root, 0, parts);
    char line[512];
    std::vector<int> simDepth;   // depth of the nearest simulating ancestor, by part order (tree walk: parents first)
    for (size_t i = 0; i < parts.size(); i++) {
        const Part& p = parts[i];
        while (!simDepth.empty() && simDepth.back() >= p.depth) simDepth.pop_back();
        bool welded = !p.sim && p.coll != 0 && !simDepth.empty();
        int n = p.coll == 0 ? 0 : p.est.simple + p.est.complex;
        if (p.sim) simDepth.push_back(p.depth);
        if (p.coll != 0 && (i == 0 || welded || p.sim)) b.total += n;
        b.welded += welded;
        sprintf_s(line, "%s%s=%d/%d%s", i ? "," : "", objName(p.c).c_str(), p.coll, n, p.sim ? "S" : welded ? "W" : "");
        b.sig += line;
        if (i == 0 || p.coll != 0) {
            sprintf_s(line, "\n    %*s%s (%s, %s) collision %d, %s, ~%d shape(s) [%d simple + %d complex%s]", p.depth * 2, "",
                      objName(p.c).c_str(), objName(classOf(p.c)).c_str(), p.est.mesh.c_str(), p.coll,
                      p.sim ? "simulating" : welded ? "welded" : "own/kinematic", n, p.est.simple, p.est.complex, p.est.known ? "" : ", unknown");
            b.text += line;
        }
    }
    sprintf_s(line, " [%zu primitives]", parts.size());
    b.sig += line;
    return b;
}

static std::unordered_map<uintptr_t, std::pair<int, std::string>> seen;   // actor -> (object index, last signature)

static void report(uintptr_t actor, const char* why, const Body& b, double dist) {
    Vec at = vec(actor, fLoc);
    MT_LOG("body diag: %s %s #%d at %.0f %.0f %.0f (%.0f m), in %s: ~%d shape(s) on its simulating bodies, %d welded child(ren)%s",
           why, objName(classOf(actor)).c_str(), get<int>(actor + L().obj_index, -1), at.x, at.y, at.z, dist / 100, levelOf(actor).c_str(),
           b.total, b.welded, b.text.c_str());
}

// one actor: logged when its make-up differs from the last time (first sight: vehicles only, so 1,000 loot actors don't flood)
static void check(uintptr_t actor, double dist, bool firstToo) {
    if (!live(actor)) return;
    Body b = describe(actor);
    int idx = get<int>(actor + L().obj_index, -1);
    auto it = seen.find(actor);
    if (it == seen.end() || it->second.first != idx) {
        seen[actor] = {idx, b.sig};
        if (firstToo) report(actor, "first look at", b, dist);
        return;
    }
    if (it->second.second == b.sig) return;
    MT_LOG("body diag: CHANGED %s: was {%s} now {%s}", objName(classOf(actor)).c_str(), it->second.second.c_str(), b.sig.c_str());
    it->second.second = b.sig;
    // 25 Nov 2026 (the four crashes): a change like this is the game rebuilding the bodies -- the components flip between
    // welded and simulating and some are unregistered. Chaos is still solving with the old shapes, so the plugin writes to
    // that body nowhere near the rebuild.
    if (api->is_a(classOf(actor), cVeh)) quietBoat(actor);
    report(actor, "changed:", b, dist);
}

// BP_TR_* cargo appearing near the player (a spawner's spawn, or its cell streaming in), with where
static std::unordered_map<uintptr_t, int> trSeen;

// the vehicle the player is in or sits on (a passenger seat keeps the character as the pawn), or 0
static uintptr_t aboardOf(uintptr_t pawn) {
    if (api->is_a(classOf(pawn), cVeh)) return pawn;
    if (!fAttachParent) return 0;
    uintptr_t root = 0, par = 0;
    api->process_event(pawn, fRoot, &root);
    if (live(root)) api->process_event(root, fAttachParent, &par);
    uintptr_t v = live(par) ? outerOf(par) : 0;
    return live(v) && api->is_a(classOf(v), cVeh) ? v : 0;
}

// boats' tick, after its seat probe: the player's pawn and the scan's lists (boats' lock is held)
static void tick(uintptr_t pawn, const std::vector<Ref>& boatsList, const std::vector<Ref>& treasure) {
    static double last, lastSeated;
    static uintptr_t wasAboard;
    if (now_s - last < 1.0 && now_s >= last) return;
    last = now_s;
    if (!pawn || !live(pawn) || !resolve()) return;
    uintptr_t aboard = aboardOf(pawn);
    Vec me = vec(pawn, fLoc);
    auto distTo = [&](uintptr_t a) { Vec l = vec(a, fLoc); double dx = l.x - me.x, dy = l.y - me.y, dz = l.z - me.z; return sqrt(dx * dx + dy * dy + dz * dz); };
    const double R = 10000;   // 100 m
    if (aboard && live(aboard)) {
        if (aboard != wasAboard || now_s - lastSeated >= 10 || now_s < lastSeated) {
            Body b = describe(aboard);
            report(aboard, aboard != wasAboard ? "seat entry:" : "seated:", b, 0);
            seen[aboard] = {get<int>(aboard + L().obj_index, -1), b.sig};
            lastSeated = now_s;
        }
    }
    wasAboard = aboard;
    for (const Ref& r : boatsList) {
        if (!alive(r) || r.o == aboard) continue;
        double d = distTo(r.o);
        if (d < R) check(r.o, d, true);
    }
    for (const Ref& r : treasure) {
        if (!alive(r)) continue;
        double d = distTo(r.o);
        auto t = trSeen.find(r.o);
        if (d < R * 3 && (t == trSeen.end() || t->second != r.idx)) {
            trSeen[r.o] = r.idx;
            Vec l = vec(r.o, fLoc);
            MT_LOG("body diag: cargo %s #%d appeared at %.0f %.0f %.0f (%.0f m)", objName(classOf(r.o)).c_str(), r.idx, l.x, l.y, l.z, d / 100);
        }
        if (d < R) check(r.o, d, false);
    }
    // forget the gone (an index re-used by a new actor is caught by the index check above)
    if (seen.size() > 4096) seen.clear();
    if (trSeen.size() > 8192) trSeen.clear();
}

}  // namespace bodydiag
