// shark_roll.hpp (26 Dec 2026): the giant shark -- when a haul gets one, and how it hangs. Pure maths (needs Vec, + * dot and
// catch_swing.hpp), so dc_work/fishing/shark_test.cpp compiles this very file.
#pragma once
// one roll per haul, by the authority, once HALF a net has been caught with a big arm's net deep enough over deep enough water.
// `deep` and `rolled` are reset only when the catch is released (or lost), so no lever play buys a second roll.
struct SharkRule { bool on = true, force = false; double chance = 0.03, netM = 45, waterM = 90; };
static bool sharkRoll(const SharkRule& R, bool bigCrane, double gain, double netM, double waterM, double& deep, bool& rolled, double (*rnd01)()) {
    if (!R.on || !bigCrane || rolled || gain <= 0) return false;
    if (R.force) return rolled = true;                             // [Fishing] SharkForce=1: the test switch
    if (netM + 1 < R.netM || waterM < R.waterM) return false;      // + 1 m: the net rides the waves round its set depth
    deep += gain;
    if (deep < 0.5) return false;
    rolled = true;
    return rnd01() < R.chance;
}
// SM_BT_GiantShark (dc_work/fishing/shark.json; pivot = under the belly at mid length, nose +X): the two lifting bands
static const double kSharkBand[2] = {-52, 66}, kSharkTop = 95.2, kSharkSling = 100, kSharkKg = 3000, kSharkLen = 412;
// where it is: level in the open net's cod end (o 1), level with its bands kSharkSling under the lift point np once the net is closed (o 0;
// that far, or the hook runs into the dorsal fin);
// w 0 .. 1 turns it from the net's axes to hanging plumb (GZ = the hook gear's up), nose to the bow: along the arm, which reaches
// astern, and the way it was towed (no half turn on the way up)
static void sharkPose(const Vec& np, const Vec& NX, const Vec& NZ, const Vec& bow, const Vec& GZ, const Vec& S3, double w, double o, Vec& at, double* r) {
    Vec X, Z; swingAxes(NZ, NX, GZ, unitOf(bow + GZ * -dot(bow, GZ), NX), w, X, Z);
    const Vec net = np + NX * (-700 * S3.x) + NZ * (-30 * S3.z - 60);
    at = net * o + (np + Z * -(kSharkTop + kSharkSling) + X * (-(kSharkBand[0] + kSharkBand[1]) / 2)) * (1 - o);
    axesRot(X, Z, r[0], r[1], r[2]);
}
static Vec sharkBandAt(const Vec& at, const Vec& X, const Vec& Z, int i) { return at + X * kSharkBand[i] + Z * (kSharkTop - 4); }   // 4 cm in, on the band
