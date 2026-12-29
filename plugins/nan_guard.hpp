// NaN guard (21 Dec 2026): purple flicker = a NaN/Inf reaching a material parameter, a light, a transform or a force (it
// renders magenta and spreads through blur). Every engine write of the BoaterTown plugin goes through these checks: a
// value that is not finite (or absurd, > 1e11) skips the write and logs "NaN guard: <what> <value>" at most every 5 s per
// kind. Include after mt_plugin.hpp.
#pragma once
#include <cmath>
#include <string>
#include <unordered_map>
namespace nanguard {
static bool bad(const char* what, double v) {
    static std::unordered_map<std::string, std::pair<DWORD, int>> seen;
    auto& e = seen[what];
    e.second++;
    const DWORD t = GetTickCount();
    if (!e.first || t - e.first > 5000) { MT_LOG("NaN guard: %s %g -- write skipped (%d since the last line)", what, v, e.second); e.first = t | 1; e.second = 0; }
    return false;
}
static bool okD(const char* what, const double* v, int n, double lim = 1e11) {
    for (int i = 0; i < n; i++) if (!std::isfinite(v[i]) || std::fabs(v[i]) > lim) return bad(what, v[i]);
    return true;
}
static bool okF(const char* what, const float* v, int n, double lim = 1e11) {
    for (int i = 0; i < n; i++) if (!std::isfinite(v[i]) || std::fabs((double)v[i]) > lim) return bad(what, v[i]);
    return true;
}
// a MaterialInstanceDynamic Set*ParameterValue struct: {FName (8 bytes), float x n}
static bool okMid(const char* what, const void* parm, int n) { return okF(what, (const float*)((const char*)parm + 8), n); }
}  // namespace nanguard
