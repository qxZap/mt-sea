// Exhaust follow (28 Dec 2026) -- smoke, flames and the after-fire sound leave by the pipes that are FITTED.
//
// The game makes its smoke at the body mesh's sockets named Exhaust* and never looks at a part. Our bumpers and side pipes
// carry sockets named ExhaustPart*; while such a part is on the car, this puts the game's own list of exhaust spots, its
// smoke emitters and its after-fire sounds on them, position and direction, and puts everything back when the part comes off.
// The list is the one ECU Tuning reads its flames from (MTEngineComponent, the TArray<FTransform> just before
// ExhaustBlackSmokes: see ecu_tuning.cpp readPipes), so its flames follow too; a list ECU Tuning has moved by the player's
// own offsets is left alone. Vanilla parts have no ExhaustPart* socket: nothing changes on them.
// boater_town.ini [ExhaustFollow] Disabled=1 turns it off.
#pragma once
#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>
#include "../include/mt_plugin.hpp"

namespace exfollow {
using namespace mt;
struct Vec { double x, y, z; };
struct Spot { double q[4]; Vec at; };            // the head of the game's 0x60-byte FTransform
struct State { int idx = -1; std::vector<Spot> orig, wrote; std::string sig; };
enum Act { NOTHING, PUT, BACK };

static bool same(const std::vector<Spot>& a, const std::vector<Spot>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); i++)
        if (fabs(a[i].at.x - b[i].at.x) + fabs(a[i].at.y - b[i].at.y) + fabs(a[i].at.z - b[i].at.z) > 0.5) return false;
    return true;
}
static void quat(double pitch, double yaw, double roll, double* q) {   // FRotator::Quaternion
    const double r = 3.14159265358979323846 / 360;
    double sp = sin(pitch * r), cp = cos(pitch * r), sy = sin(yaw * r), cy = cos(yaw * r), sr = sin(roll * r), cr = cos(roll * r);
    q[0] = cr * sp * sy - sr * cp * cy; q[1] = -cr * sp * cy - sr * cp * sy; q[2] = cr * cp * sy - sr * sp * cy; q[3] = cr * cp * cy + sr * sp * sy;
}
// What to do with a list that reads `cur` now, with the part spots `want` (empty: no such part fitted). Updates st.
static Act decide(State& st, const std::vector<Spot>& cur, const std::vector<Spot>& want, const std::string& sig) {
    if (want.empty()) {
        if (st.wrote.empty()) return NOTHING;
        bool ours = cur.size() == st.orig.size() && !same(cur, st.orig);   // ours, or ours with the player's offsets
        st.wrote.clear(); st.sig.clear();
        return ours ? BACK : NOTHING;
    }
    if (st.wrote.empty() || cur.size() != st.orig.size()) st.orig = cur;   // first time, or the game made another list
    else if (st.sig == sig && !same(cur, st.orig)) return NOTHING;         // in place already
    st.sig = sig; st.wrote.clear();
    for (size_t i = 0; i < cur.size(); i++) st.wrote.push_back(want[i % want.size()]);
    return PUT;
}

struct Move { uintptr_t o; int idx; Vec at; double rot[3]; bool turn; };
struct Job { uintptr_t eng; int idx; std::vector<Spot> to; std::vector<Move> moves; };
static std::vector<Job> jobs; static SRWLOCK lock = SRWLOCK_INIT;
static uintptr_t cEng, cVeh, cSM, fLoc, fLocRot;
static int oList, oArr[3], oRoot, oRel, oRot, oKids, oMesh, oSocks, oName, oSLoc, oSRot, pLoc, pLoc2, pRot2;

static void apply(void*) {   // game thread
    std::vector<Job> list; AcquireSRWLockExclusive(&lock); list.swap(jobs); ReleaseSRWLockExclusive(&lock);
    for (Job& j : list) {
        if (api->object(j.idx) != j.eng) continue;
        uintptr_t d = get<uintptr_t>(j.eng + oList);
        if (d && get<int>(j.eng + oList + 8) == (int)j.to.size())
            for (size_t i = 0; i < j.to.size(); i++) wr(d + i * 0x60, &j.to[i], sizeof(Spot));
        for (Move& m : j.moves) {
            if (api->object(m.idx) != m.o) continue;
            unsigned char p[0x180] = {0};
            memcpy(p + (m.turn ? pLoc2 : pLoc), &m.at, sizeof m.at);
            if (m.turn) memcpy(p + pRot2, m.rot, sizeof m.rot);
            api->process_event(m.o, m.turn ? fLocRot : fLoc, p);
        }
    }
}

struct Sock { std::string name; Vec at; double rot[3]; };
static void partSockets(uintptr_t c, Vec shift, int depth, std::vector<Sock>& out) {
    uintptr_t d = get<uintptr_t>(c + oKids); int n = get<int>(c + oKids + 8);
    for (int i = 0; d && i < n && i < 128; i++) {
        uintptr_t k = get<uintptr_t>(d + i * 8ull); if (!k) continue;
        Vec r = get<Vec>(k + oRel), at{shift.x + r.x, shift.y + r.y, shift.z + r.z};
        if (api->is_a(classOf(k), cSM))
            if (uintptr_t m = get<uintptr_t>(k + oMesh)) {
                uintptr_t s = get<uintptr_t>(m + oSocks); int ns = get<int>(m + oSocks + 8);
                for (int q = 0; s && q < ns && q < 32; q++) {
                    uintptr_t o = get<uintptr_t>(s + q * 8ull); std::string nm = o ? fname(o + oName) : "";
                    if (nm.rfind("ExhaustPart", 0) != 0) continue;
                    Vec a = get<Vec>(o + oSLoc); Sock x{nm, {at.x + a.x, at.y + a.y, at.z + a.z}, {0, 0, 0}};
                    rd(o + oSRot, x.rot, sizeof x.rot); out.push_back(x);
                }
            }
        if (depth < 2) partSockets(k, at, depth + 1, out);
    }
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    for (;; Sleep(2000)) {
        if (api->stopping()) return 0;
        cEng = api->find_object("Class", "MTEngineComponent", "/Script/MotorTown"); cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
        cSM = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
        fLoc = api->find_object("Function", "K2_SetRelativeLocation", "SceneComponent"); fLocRot = api->find_object("Function", "K2_SetRelativeLocationAndRotation", "SceneComponent");
        if (cEng && cVeh && cSM && fLoc && fLocRot && api->game_thread_ready()) break;
    }
    uintptr_t cScene = api->find_object("Class", "SceneComponent", "/Script/Engine"), cMesh = api->find_object("Class", "StaticMesh", "/Script/Engine"), cSock = api->find_object("Class", "StaticMeshSocket", "/Script/Engine");
    oArr[0] = off(cEng, "ExhaustBlackSmokes"); oArr[1] = off(cEng, "ExhaustWhiteSmokes"); oArr[2] = off(cEng, "AfterfireAudioComponents"); oList = oArr[0] - 0x10;
    oRoot = off(api->find_object("Class", "Actor", "/Script/Engine"), "RootComponent"); oRel = off(cScene, "RelativeLocation"); oRot = off(cScene, "RelativeRotation"); oKids = off(cScene, "AttachChildren");
    oMesh = off(cSM, "StaticMesh"); oSocks = cMesh ? off(cMesh, "Sockets") : -1; oName = cSock ? off(cSock, "SocketName") : -1; oSLoc = cSock ? off(cSock, "RelativeLocation") : -1; oSRot = cSock ? off(cSock, "RelativeRotation") : -1;
    pLoc = off(fLoc, "NewLocation"); pLoc2 = off(fLocRot, "NewLocation"); pRot2 = off(fLocRot, "NewRotation");
    for (int v : {oArr[0], oArr[1], oArr[2], oRoot, oRel, oRot, oKids, oMesh, oSocks, oName, oSLoc, oSRot, pLoc, pLoc2, pRot2})
        if (v < 0) { MT_LOG("exhaust follow: the game has changed (a field is missing) -- off"); return 0; }
    MT_LOG("exhaust follow: ready");
    std::map<uintptr_t, State> states; std::map<uintptr_t, std::pair<int, std::vector<Move>>> home;   // home: where the game put each emitter
    for (;; Sleep(2000)) {
        if (api->stopping()) return 0;
        std::vector<Job> now; std::map<uintptr_t, bool> isEng;   // one class test per class, not per object
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t e = api->object(i); if (!e) continue;
            uintptr_t k0 = classOf(e); auto known = isEng.find(k0); if (known == isEng.end()) known = isEng.emplace(k0, api->is_a(k0, cEng) != 0).first;
            if (!known->second || isCDO(e)) continue;
            uintptr_t v = outerOf(e); if (!v || !api->is_a(classOf(v), cVeh)) continue;
            uintptr_t root = get<uintptr_t>(v + oRoot), d = get<uintptr_t>(e + oList); int c = get<int>(e + oList + 8);
            if (!root || !d || c < 1 || c > 16) continue;
            std::vector<Sock> s; partSockets(root, {}, 0, s);
            State& st = states[e]; if (st.idx != i) { st = State{}; st.idx = i; home.erase(e); }
            if (s.empty() && st.wrote.empty()) continue;
            std::sort(s.begin(), s.end(), [](const Sock& a, const Sock& b) { return a.name < b.name; });
            std::vector<Spot> cur(c), want; bool ok = true; std::string sig;
            for (int k = 0; k < c; k++) { ok = ok && rd(d + k * 0x60ull, &cur[k], sizeof(Spot)); ok = ok && fabs(cur[k].at.x) < 3000 && fabs(cur[k].at.y) < 1000 && fabs(cur[k].at.z) < 1000; }
            if (!ok) continue;   // being set up, or not the list any more
            for (Sock& x : s) { Spot w{{0, 0, 0, 1}, x.at}; quat(x.rot[0], x.rot[1], x.rot[2], w.q); want.push_back(w); char b[96]; snprintf(b, sizeof b, "%.0f,%.0f,%.0f,%.0f;", x.at.x, x.at.y, x.at.z, x.rot[1]); sig += b; }
            Act a = decide(st, cur, want, sig);
            // the emitters: moved by what their spot moved, turned with it where they sit on it; one the game (or ECU Tuning) put back goes again
            Job j{e, i, a == BACK ? st.orig : a == PUT ? st.wrote : std::vector<Spot>{}, {}};
            auto& h = home[e]; if (a == PUT && h.first != c) { h.first = c; h.second.clear(); }
            for (int arr : oArr) {
                uintptr_t q = get<uintptr_t>(e + arr); int m = get<int>(e + arr + 8);
                for (int k = 0; q && k < m && k < c; k++) {
                    uintptr_t o = get<uintptr_t>(q + k * 8ull); if (!o) continue;
                    int oi = get<int>(o + L().obj_index); Vec at = get<Vec>(o + oRel); Move* was = nullptr;
                    for (Move& z : h.second) if (z.o == o && z.idx == oi) was = &z;
                    if (!was && !st.wrote.empty()) {
                        const Vec& f = st.orig[k].at; Move z{o, oi, at, {0, 0, 0}, arr != oArr[2] && fabs(at.x - f.x) + fabs(at.y - f.y) + fabs(at.z - f.z) < 1}; rd(o + oRot, z.rot, sizeof z.rot);
                        h.second.push_back(z); was = &h.second.back();
                    }
                    if (!was) continue;
                    if (a == BACK) { j.moves.push_back(*was); continue; }
                    if (st.wrote.empty() || (a != PUT && fabs(at.x - was->at.x) + fabs(at.y - was->at.y) + fabs(at.z - was->at.z) > 0.5)) continue;
                    const Vec &f = st.orig[k].at, &t = st.wrote[k].at; Move z = *was; z.at = {was->at.x + t.x - f.x, was->at.y + t.y - f.y, was->at.z + t.z - f.z};
                    if (fabs(t.x - f.x) + fabs(t.y - f.y) + fabs(t.z - f.z) < 0.5 && a != PUT) continue;   // the same place: nothing to repeat
                    if (z.turn) memcpy(z.rot, s[k % s.size()].rot, sizeof z.rot);
                    j.moves.push_back(z);
                }
            }
            static int said;
            if (a != NOTHING && said < 60) { said++; MT_LOG("exhaust follow: %s: %s, %d spot(s), %zu emitter(s) %s", objName(classOf(v)).c_str(), a == PUT ? "to the fitted part's pipes" : "back to the body's", c, j.moves.size(), sig.c_str()); }
            if (a != NOTHING || !j.moves.empty()) now.push_back(j);
        }
        for (auto it = states.begin(); it != states.end();) if (api->object(it->second.idx) != it->first) { home.erase(it->first); it = states.erase(it); } else ++it;
        if (now.empty()) continue;
        AcquireSRWLockExclusive(&lock); jobs.swap(now); ReleaseSRWLockExclusive(&lock);
        api->run_on_game_thread(apply, nullptr);
    }
}

static int start() {
    if (mt::iniNum(L"boater_town.ini", L"ExhaustFollow", L"Disabled", 0) != 0) return 0;
    HANDLE t = CreateThread(nullptr, 0, run, nullptr, 0, nullptr); if (!t) return 1;
    CloseHandle(t); return 0;
}
}  // namespace exfollow
