// catch_swing.hpp (26 Dec 2026): the catch sack's pose between lying in the towed net and hanging under the hook.
// Pure maths (needs only Vec, + * dot), so dc_work/fishing/swing_test.cpp compiles this very file.
#pragma once
static Vec crossOf(const Vec& a, const Vec& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static Vec unitOf(const Vec& v, const Vec& def) { const double n = sqrt(dot(v, v)); return n > 1e-6 ? v * (1 / n) : def; }
static Vec turnAbout(const Vec& v, const Vec& k, double a) {   // v turned by a (rad) about the unit axis k
    return v * cos(a) + crossOf(k, v) * sin(a) + k * (dot(k, v) * (1 - cos(a)));
}
// a pose's up (Z) and forward (X) axes from A to B: the up axis swings straight across, the spin about it follows
static void swingAxes(const Vec& Za, const Vec& Xa, const Vec& Zb, const Vec& Xb, double w, Vec& X, Vec& Z) {
    const Vec c = crossOf(Za, Zb);
    const double a = atan2(sqrt(dot(c, c)), dot(Za, Zb));
    const Vec k = unitOf(c, Xa);                                   // (anti)parallel: any axis across Za, e.g. its own X
    const Vec X1 = turnAbout(Xa, k, a);                            // where the swing alone leaves X, square to Zb
    const double tw = atan2(dot(crossOf(X1, Xb), Zb), dot(X1, Xb));
    Z = turnAbout(Za, k, a * w);
    X = turnAbout(turnAbout(Xa, k, a * w), Z, tw * w);
}
// UE rotator (degrees) of the axes X, Z (Y = Z x X), the inverse of rotAxes
static void axesRot(const Vec& X, const Vec& Z, double& P, double& Y, double& R) {
    const double dg = 180 / 3.14159265358979;
    const Vec y = crossOf(Z, X);
    P = atan2(X.z, sqrt(X.x * X.x + X.y * X.y)) * dg; Y = atan2(X.y, X.x) * dg; R = atan2(-y.z, Z.z) * dg;
}
// where the catch is (at = the sack mesh's pivot, its bottom; r = pitch, yaw, roll; sc = scale). np: the lift point; N: the
// net's axes; G: the hook gear's; S3 / size: the net's morph scale and size; w: 0 lying .. 1 hanging; o: 0 closed .. 1 open
static void catchPose(const Vec& np, const Vec& NX, const Vec& NZ, const Vec& GX, const Vec& GZ, const Vec& S3, double size, double fill,
                      double sack, double w, double o, Vec& at, double* r, Vec& sc) {
    const double kH = 137.5, g = 0.25 + 0.95 * fill, P = -80 * 3.14159265358979 / 180;   // kH: the sack mesh's height
    const Vec Xa = NX * cos(P) + NZ * sin(P), Za = NX * -sin(P) + NZ * cos(P);       // lying in the cod end, mouth forward
    const Vec sa = Vec{g * 1.5, g * 1.5, g * 1.1} * size;
    sc = sa * (1 - w) + Vec{sack, sack, sack} * w;
    const Vec top = np + NX * (-700 * S3.x) + NZ * (-30 * S3.z - 60 * g * size) + Za * (kH * sa.z);   // its mouth in the open net
    Vec X, Z; swingAxes(Za, Xa, GZ, GX, w, X, Z);
    at = top * o + np * (1 - o) + Z * (-kH * sc.z);
    axesRot(X, Z, r[0], r[1], r[2]);
}
