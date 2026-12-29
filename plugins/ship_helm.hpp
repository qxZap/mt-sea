// ship_helm.hpp (29 Dec 2026) -- the throttle lever of every boat and the panel at its wheel (inside namespace boats, after anchor.hpp).
// The user: planes have a panel at the bottom; ships should too, with a lever on Shift / Ctrl that stays where it is put, "so you could
// have someone just flooring it and then going out for fishing".
//   Shift up, Ctrl down, through zero into astern (zero is a stop: press again to go on). W / S = full ahead / astern while held, then
//   back to the lever; pressed against the lever it puts the lever to zero. On a submarine Ctrl dives, so there W / S move the lever.
//   A / D the rudder. Left with the rudder over, the boat keeps turning; with it amidships it holds the course it had.
// The one at the wheel owns the lever: his machine sends it up (H, ship_helm_math.hpp), the host checks he is (or was a moment ago) at that
// wheel, keeps it and tells everybody. With nobody at the wheel the machine that simulates the boat (the host) drives it from there: sail()
// reads drive() / rudderNow(), and lets go of it by the rules in helmm::stop.
// The game parks an empty vehicle: brake, hand brake and clutch hold the propeller's "wheels" only; the push is sail()'s. The engine's
// throttle comes from here through our SetThrottle (govSetThrottle), its fuel is burnt here if the game does not burn it.
// Settings: boats.ini [Helm] Lever (1), Panel (1).
#include "ship_panel.hpp"

namespace helm {
struct St {
    Ref veh; helmm::Lever l; double rudder = 0, course = 0, out = 0;   // out: what the screw is asked for now, lever or pedal
    bool manned = false, padOk = true; uintptr_t drv = 0; double leftAt = -1e9, keyAt = -1e9;
    int64_t sentL = 0, sentR = 0; double sentAt = -1e9; bool mine = false;
    double stuck = 0, offS = 0, away = 0, fuelAt = 0, fuel = -1, perS = 0;
};
static std::unordered_map<uintptr_t, St> all;
static bool kLever = true, kPanel = true;

static St* find(uintptr_t v) { auto it = all.find(v); return it != all.end() && alive(it->second.veh) ? &it->second : nullptr; }
static St& of(uintptr_t v) { St& s = all[v]; if (!alive(s.veh)) { s = St{}; s.veh = {get<int>(v + L().obj_index, -1), v}; } return s; }
static bool manned(uintptr_t v) { return oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl); }
static bool alone(uintptr_t v) { if (manned(v)) return false; const St* s = find(v); return s && s->l.pos != 0; }
static double lever(uintptr_t v) { const St* s = find(v); return s ? s->l.pos : 0; }
static bool drive(uintptr_t v, double* out) {   // false: the game's own pedal counts (a pad, or no lever here)
    const St* s = find(v); if (!s || !kLever) return false;
    if (!manned(v)) { *out = s->l.pos; return s->l.pos != 0; }
    *out = s->out; return v == gLocalPawn && !(s->padOk && oThrottle >= 0 && fabsf(get<float>(v + oThrottle)) > 0.05f);
}
static double rudderNow(uintptr_t v, double yaw, double rate) {
    const St* s = find(v); if (!s) return 0;
    return fabs(s->rudder) >= 0.1 ? s->rudder : helmm::hold(s->course, yaw, rate, s->l.pos < 0 ? -1 : 1);
}
static void steered(uintptr_t v, double st) { if (St* s = find(v)) s->rudder = st; }
static double yawNow(uintptr_t v) { const Vec f = vec(v, fFwd); return atan2(f.y, f.x); }

static helmm::Msg msgOf(uintptr_t v, const St& s) {
    const Vec p = vec(v, fLoc); helmm::Msg m; m.vid = fishing::vehId(v); m.cls = objName(classOf(v)); m.x = llround(p.x); m.y = llround(p.y); m.z = llround(p.z);
    m.lever = llround(s.l.pos * 100); m.rudder = llround((std::max)(-1.0, (std::min)(1.0, s.rudder)) * 100); return m;
}
static void take(uintptr_t v, const helmm::Msg& m) { St& s = of(v); s.l.pos = m.lever / 100.0; s.rudder = m.rudder / 100.0; }
static void onClient(const std::vector<std::string>& w) {   // a guest: the host's word, but not about the boat he steers himself
    helmm::Msg m; if (fishing::authority() || !helmm::dec(w, &m)) return;
    if (const uintptr_t v = boatBy(m.vid, m.cls, Vec{(double)m.x, (double)m.y, (double)m.z})) if (v != gLocalPawn) take(v, m);
}
static void onServer(uintptr_t pc, const std::vector<std::string>& w) {   // the host: from a guest at the wheel, or the one who has just left it
    helmm::Msg m; if (!helmm::dec(w, &m)) return;
    const uintptr_t v = boatBy(m.vid, m.cls, Vec{(double)m.x, (double)m.y, (double)m.z}); if (!v) return;
    const uintptr_t at = oPawnCtrl >= 0 ? get<uintptr_t>(v + oPawnCtrl) : 0; const St& s = of(v);
    if (at == pc || (!at && s.drv == pc && now_s - s.leftAt < 5)) take(v, m);
}
static void letGo(uintptr_t v, St& s, const char* why) { s.l.pos = 0; s.out = 0; s.stuck = s.offS = s.away = 0; MT_LOG("helm: %s: nobody at the wheel and %s -- the lever goes to zero", objName(classOf(v)).c_str(), why); }

// the fuel of an engine nobody sits at: what it burnt at the wheel if that was seen, else 0.25 l a kWh; only while the game burns none itself
static void burn(uintptr_t v, St& s, bool man, bool on, double power) {
    if (oTankFuel < 0 || now_s - s.fuelAt < 5) return;
    const double span = now_s - s.fuelAt, f = get<float>(v + oTankFuel, -1.0f), used = s.fuel - f; const bool fresh = s.fuel < 0 || span > 8; s.fuelAt = now_s; s.fuel = f;
    if (fresh || !on || power < 0.1 || !(f > 0)) return;
    if (used > 1e-5) { if (man && used < 0.02 * f) { const double now = used / span / power; s.perS = s.perS > 0 ? 0.7 * s.perS + 0.3 * now : now; } return; }
    if (man || used < 0) return;
    if (s.perS <= 0) { std::string key; const double hp = enginePowerHp(v, key); s.perS = (hp > 1 ? hp : 100) * 0.7457 * 0.25 / 3600; MT_LOG("helm: %s burns %.2f l a minute at full power (%.0f hp), counted here", objName(classOf(v)).c_str(), s.perS * 60, hp); }
    const float to = (float)(std::max)(0.0, f - s.perS * power * span); if (nanguard::okF("helm fuel", &to, 1)) { wr(v + oTankFuel, &to, 4); s.fuel = to; }
}

static shippanel::View view; static bool atHelm = false; static double viewAt = -1e9;
static int __cdecl onDraw(uintptr_t hud, uintptr_t fn, void* parms, void*) {
    if (!atHelm || !kPanel) return 0;
    int W, H; if (!gpanel::begin(hud, fn, parms, &W, &H)) return 0;
    shippanel::draw(W, H, view); gpanel::drawnAt = GetTickCount64(); return 0;
}
static void look(uintptr_t v, const St& s) {   // what the panel shows; the needles every frame, the rest four times a second
    const uintptr_t cls = classOf(v); const Vec vel = vec(v, fVel), f = vec(v, fFwd); double lim = 0;
    view.knots = fabs(dot(vel, f)) * 0.036 / 1.852; view.rpm = (std::max)(0.0, rpmNow(v, &lim)); if (lim > 0) view.maxRpm = lim;
    view.lever = s.l.pos; view.rudder = s.rudder; view.heading = atan2(f.x, -f.y) * 57.2957795;   // north is -Y
    if (now_s - viewAt < 0.25 && now_s >= viewAt) return;
    viewAt = now_s;
    static uintptr_t was = 0; const double top = classNum(cls, L"TopKmh", 0) / 1.852;
    if (was != v) { was = v; view = shippanel::View{}; view.topKn = top > 0 ? 1.25 * top : 30; }
    if (view.knots > view.topKn) view.topKn = 1.4 * view.knots;
    view.r = gpanel::readings(btnet::localController());
    const anchor::A* a = anchor::find(v); view.hasAnchor = a != nullptr; view.anchor = a && a->ph != anchor::UP;
    const Tune T = tuneFor(cls); const BoatRun& br = runs[v]; const Vec at = vec(v, fLoc); const double keel = at.z + (T.hull ? T.lo.z : -100);
    if (sea::base) {
        const double sz = sea::surface(at.x, at.y, sea::base); double z;
        const bool sub = classNum(cls, L"Submarine", 0) > 0; view.deepM = sub ? (std::max)(0.0, sz - at.z) / 100 : -1;
        view.underM = lifeTraceReady() && floorUnder(Vec{at.x, at.y, (std::min)(keel, sz) - 30}, 150000, z) ? (std::max)(0.0, keel - z) / 100 : -1;
        view.draughtM = T.hull && !sub ? br.lastSub * (T.hi.z - T.lo.z) / 100 : -1;
    }
    uintptr_t root = 0; api->process_event(v, fRoot, &root); struct { float ret; } m = {0}; if (root && api->is_a(classOf(root), cPrim)) api->process_event(root, fMass, &m);
    view.cargoT = m.ret > 0 ? (std::max)(0.0, m.ret - ownWeight(v, m.ret)) / 1000 : 0;
}

static void tick() {
    static bool first = true, wDraw = false; static double watchAt = -1e9;
    if (first) { first = false; kLever = iniNum(INI, L"Helm", L"Lever", 1) != 0; kPanel = iniNum(INI, L"Helm", L"Panel", 1) != 0; }
    const bool ded = dedicatedServer(), auth = fishing::authority();
    if (!ded && kPanel && !wDraw && now_s - watchAt > 10) { watchAt = now_s; static const char* d[] = {"ReceiveDrawHUD"}; wDraw = api->watch_functions(d, 1, onDraw, nullptr) != 0; if (wDraw) MT_LOG("helm: watching the HUD's draw"); }
    const LONG lk = leverKeys, fk = subDrive & 3;
    for (const Ref& r : listed) {
        if (!alive(r)) continue;
        const uintptr_t v = r.o, at = oPawnCtrl >= 0 ? get<uintptr_t>(v + oPawnCtrl) : 0; const bool mine = !ded && v == gLocalPawn;
        St* p = find(v); if (!p && !at && !mine) continue;
        St& s = p ? *p : of(v);
        const bool man = at || mine;
        if (man) { s.drv = at; s.stuck = s.offS = s.away = 0; }
        else if (s.manned) { s.leftAt = now_s; s.course = yawNow(v); if (s.l.pos != 0) MT_LOG("helm: %s left with the lever at %.0f%%, the rudder at %.0f%%", objName(classOf(v)).c_str(), 100 * s.l.pos, 100 * s.rudder); }
        s.manned = man;
        if (mine && kLever) {
            const bool sub = classNum(classOf(v), L"Submarine", 0) > 0; const int foot = fk == 1 ? 1 : fk == 2 ? -1 : 0;
            if (fk) s.keyAt = now_s;
            s.padOk = now_s - s.keyAt > 1;   // the game's pedal still runs down after W is let go: not a pad
            helmm::move(s.l, sub ? (lk == 1 ? 1 : foot) : lk == 1 ? 1 : lk == 2 ? -1 : 0, dt);
            s.out = sub ? s.l.pos : helmm::pedal(s.l, foot);
        }
        const bool here = simulatesHere(v);
        if (here && !man && s.l.pos != 0) {
            const Vec loc = vec(v, fLoc), vel = vec(v, fVel); const Tune T = tuneFor(classOf(v)); const BoatRun& br = runs[v]; const bool sub = classNum(classOf(v), L"Submarine", 0) > 0;
            helmm::Watch w; w.halfLenM = T.hull ? (T.hi.x - T.lo.x) / 200 : 10; w.nearM = nearestPlayerM(loc);
            s.away = w.nearM > helmm::reachM(w.halfLenM) ? s.away + dt : 0; s.stuck = fabs(s.l.pos) > 0.2 && dot(vel, vel) < 30.0 * 30.0 ? s.stuck + dt : 0;
            s.offS = !sub && !engineRunning(v) ? s.offS + dt : 0;
            w.awayS = s.away; w.stuckS = s.stuck; w.offS = s.offS; w.sunk = br.flood > 0 || (!sub && br.lastSub > 0.98); w.dealer = onDisplay(v);
            w.noFuel = oTankFuel >= 0 && get<float>(v + oTankFuel, 1.0f) == 0; const anchor::A* a = anchor::find(v); w.anchored = a && (a->ph == anchor::HOLDING || a->ph == anchor::DROPPING);
            if (const char* why = helmm::stop(w)) letGo(v, s, why);
        }
        if (!here && oEngComp >= 0) leverThrottle(get<uintptr_t>(v + oEngComp), 0);   // another machine drives it now
        if (here && classNum(classOf(v), L"Submarine", 0) <= 0) {
            const double t = man ? (mine ? fabs(s.out) : 0) : fabs(s.l.pos);
            if (oEngComp >= 0) if (const uintptr_t e = get<uintptr_t>(v + oEngComp)) {
                leverThrottle(e, (float)t);
                if (!man && t > 0 && fSetThr) { float x = (float)t; api->process_event(e, fSetThr, &x); }   // the game sets none for an empty seat
            }
            burn(v, s, man, engineRunning(v), man ? (oThrottle >= 0 ? (std::max)(t, (double)fabsf(get<float>(v + oThrottle))) : t) : t);
        }
        // to the others: on a change (5 a second at most), and every 3 s while it is not at zero, for who has just come
        const bool send = auth || mine || (s.mine && !man);
        if (send) {
            const int64_t a = llround(s.l.pos * 100), b = llround(s.rudder * 100); const bool ch = a != s.sentL || b != s.sentR;
            if ((ch && now_s - s.sentAt > 0.2) || (!mine && s.mine) || (auth && a && now_s - s.sentAt > 3)) { s.sentL = a; s.sentR = b; s.sentAt = now_s; const std::string t = helmm::enc(msgOf(v, s)); if (auth) bnet.all(t); else bnet.up(t); }
        }
        s.mine = mine;
    }
    for (auto it = all.begin(); it != all.end();) if (!alive(it->second.veh)) it = all.erase(it); else ++it;
    if (ded) return;
    const uintptr_t v = gLocalPawn; const St* s = v ? find(v) : nullptr;
    atHelm = s && s->manned && s->mine; if (atHelm) look(v, *s);
    if (kPanel) gpanel::gameGauges(btnet::localController(), atHelm);
}
}  // namespace helm

// ---- 29 Dec 2026: a player standing on a boat that is taken away stays where he stood ----
// A character's place is sent and kept in the frame of what he stands on (Character.BasedMovement). When the boat goes (a rental over, a
// dealer's boat taken), moves still under way have no base any more and the game reads the deck place as a place on the map: the trawler of
// 29 Dec, 14:09:54, its guest at -1060 250 -3916, 10.6 m aft and 2.5 m aside of the map's origin. Every machine watches the players it
// has: the dead base is cleared at once (he falls into the water there) and for 5 s a jump to that deck place is put back.
namespace aboard {
struct P { Ref ch, base; double pos[3] = {}, rel[3] = {}, goneAt = -1e9; int fixed = 0; };
static std::vector<P> ps;
static void tick() {
    static double at = -1e9; if (now_s - at < 0.05 && now_s >= at) return; at = now_s;
    static uintptr_t cC = api->find_object("Class", "Character", "/Script/Engine"), sB = api->find_object("ScriptStruct", "BasedMovementInfo", "/Script/Engine");
    static const int oB = cC ? off(cC, "BasedMovement") : -1, oM = sB ? off(sB, "MovementBase") : -1, oL = sB ? off(sB, "Location") : -1;
    static bool said = false; if (!said) { said = true; MT_LOG("aboard: %s", oB >= 0 && oM >= 0 && oL >= 0 ? "a player on a boat that is taken away stays where he stood" : "OFF, the character's base was not found"); }
    if (oB < 0 || oM < 0 || oL < 0 || !alive(ctxVeh) || !fGetPC || oCtrlPawn < 0 || !fTeleport || !fRot) return;
    for (size_t i = 0; i < ps.size();) if (!alive(ps[i].ch)) ps.erase(ps.begin() + i); else i++;
    for (int i = 0; i < 64; i++) {
        struct { uintptr_t ctx; int i; uintptr_t ret; } q = {ctxVeh.o, i, 0}; api->process_event(gameplayCDO, fGetPC, &q); if (!q.ret) break;
        const uintptr_t c = get<uintptr_t>(q.ret + oCtrlPawn); if (!c || !api->is_a(classOf(c), cC)) continue;
        P* p = nullptr; for (P& x : ps) if (x.ch.o == c) p = &x;
        if (!p) { ps.push_back({}); p = &ps.back(); p->ch = {get<int>(c + L().obj_index, -1), c}; }
        const uintptr_t b = get<uintptr_t>(c + oB + oM); const Vec now = vec(c, fLoc); const Ref br{b ? get<int>(b + L().obj_index, -1) : -1, b};
        const uintptr_t owner = alive(br) ? outerOf(b) : 0;
        if (now_s - p->goneAt >= 5 && owner && inWorld(Ref{get<int>(owner + L().obj_index, -1), owner})) {   // he stands on something: remember where
            p->base = br; memcpy(p->pos, &now, 24); rd(c + oB + oL, p->rel, 24); p->goneAt = -1e9; p->fixed = 0; continue;
        }
        if (p->base.o && p->goneAt < 0) {
            const uintptr_t o = alive(p->base) ? outerOf(p->base.o) : 0;
            if (o && inWorld(Ref{get<int>(o + L().obj_index, -1), o})) { if (!b) p->base = {}; continue; }   // he jumped or stepped off
            p->goneAt = now_s;
            if (b) { uintptr_t none = 0; wr(c + oB + oM, &none, 8); }
            MT_LOG("aboard: what a player stood on is gone; he stood at %.0f %.0f %.0f (%.0f %.0f %.0f on it)", p->pos[0], p->pos[1], p->pos[2], p->rel[0], p->rel[1], p->rel[2]);
        }
        if (now_s - p->goneAt > 5) { p->base = {}; p->goneAt = -1e9; continue; }
        if (p->fixed < 20 && helmm::misread(&now.x, p->pos, p->rel)) {
            unsigned char t[0x40] = {0}; const Vec rot = vec(c, fRot); memcpy(t, p->pos, 24); memcpy(t + 24, &rot, 24);
            if (nanguard::okD("aboard", (const double*)t, 6)) api->process_event(c, fTeleport, t);
            if (!p->fixed++) MT_LOG("aboard: the game put him at %.0f %.0f %.0f, his place on the deck read as a place on the map: put back", now.x, now.y, now.z);
        }
    }
}
}  // namespace aboard
