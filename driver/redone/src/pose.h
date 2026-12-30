// pose.h - the geometry: lens, position from three lights, and fine adjustment.
#pragma once
#include "vec.h"
#include <algorithm>
#include <cmath>
#include <vector>

struct Pose {
    V3 r[3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };   // rows
    V3 t;
    V3 Turn(V3 p) const { return { Dot(r[0], p), Dot(r[1], p), Dot(r[2], p) }; }
    V3 operator()(V3 p) const { return Turn(p) + t; }
};

struct P2 { double x = 0, y = 0; };
inline double Dist(P2 a, P2 b) { return std::hypot(a.x - b.x, a.y - b.y); }

// The sensor's wide lens: the angle from the middle decides how far out a light lands.
struct Lens {
    double f = 713, cx = 639, cy = 488, k[4]{ 0.0711, -0.0255, 0.0069, -0.0009 };
    P2 Project(V3 p) const {
        const double r = std::hypot(p.x, p.y);
        if (r < 1e-12) return { cx, cy };
        const double a = std::atan2(r, p.z), a2 = a * a;
        const double d = a * (1 + a2 * (k[0] + a2 * (k[1] + a2 * (k[2] + a2 * k[3]))));
        return { cx + f * d * p.x / r, cy + f * d * p.y / r };
    }
    V3 Ray(P2 q) const {
        const double x = (q.x - cx) / f, y = (q.y - cy) / f, d = std::hypot(x, y);
        if (d < 1e-12) return { 0, 0, 1 };
        double a = d;
        for (int i = 0; i < 12; ++i) {
            const double a2 = a * a;
            const double g = a * (1 + a2 * (k[0] + a2 * (k[1] + a2 * (k[2] + a2 * k[3])))) - d;
            const double s = 1 + a2 * (3 * k[0] + a2 * (5 * k[1] + a2 * (7 * k[2] + a2 * 9 * k[3])));
            a -= g / s;
        }
        return { std::sin(a) * x / d, std::sin(a) * y / d, std::cos(a) };
    }
};

// Real roots of a quartic: Ferrari's method, then polished.
inline int Quartic(const double c[5], double out[4]) {
    if (std::fabs(c[4]) < 1e-14) return 0;
    const double b = c[3] / c[4], d = c[2] / c[4], e = c[1] / c[4], g = c[0] / c[4];
    const double p = d - 3 * b * b / 8, q = b * b * b / 8 - b * d / 2 + e;
    const double r = -3 * b * b * b * b / 256 + b * b * d / 16 - b * e / 4 + g;
    // Largest root of the cubic m^3 + p m^2 + (p^2/4 - r) m - q^2/8 = 0
    const double A = p, B = p * p / 4 - r, C = -q * q / 8;
    const double Q = (A * A - 3 * B) / 9, R = (2 * A * A * A - 9 * A * B + 27 * C) / 54;
    double m;
    if (R * R < Q * Q * Q) {
        m = -2 * std::sqrt(Q) * std::cos((std::acos(std::clamp(R / std::sqrt(Q * Q * Q), -1.0, 1.0)) + 6.283185307179586) / 3) - A / 3;
    } else {
        const double s = -std::copysign(std::cbrt(std::fabs(R) + std::sqrt(R * R - Q * Q * Q)), R);
        m = s + (s != 0 ? Q / s : 0) - A / 3;
    }
    int n = 0;
    double y[4];
    if (m > 1e-13) {
        const double w = std::sqrt(2 * m);
        for (int i = 0; i < 2; ++i) {
            const double sg = i ? -1 : 1, disc = -(2 * p + 2 * m + sg * 2 * q / w);
            if (disc < 0) continue;
            const double h = std::sqrt(disc);
            y[n++] = (sg * w + h) / 2; y[n++] = (sg * w - h) / 2;
        }
    } else {
        const double disc = p * p - 4 * r;
        if (disc < 0) return 0;
        for (int i = 0; i < 2; ++i) {
            const double z = (-p + (i ? -1 : 1) * std::sqrt(disc)) / 2;
            if (z < 0) continue;
            y[n++] = std::sqrt(z); y[n++] = -std::sqrt(z);
        }
    }
    for (int i = 0; i < n; ++i) {
        double x = y[i] - b / 4;
        for (int j = 0; j < 3; ++j) {
            const double v = (((c[4] * x + c[3]) * x + c[2]) * x + c[1]) * x + c[0];
            const double s = ((4 * c[4] * x + 3 * c[3]) * x + 2 * c[2]) * x + c[1];
            if (s != 0) x -= v / s;
        }
        out[i] = x;
    }
    return n;
}

// Up to four positions from which three known lights appear along three rays (Grunert's method).
inline int ThreePoint(const V3 p[3], const V3 j[3], Pose out[4]) {
    const double a2 = Dot(p[1] - p[2], p[1] - p[2]), b2 = Dot(p[0] - p[2], p[0] - p[2]), c2 = Dot(p[0] - p[1], p[0] - p[1]);
    if (Len(Cross(p[1] - p[0], p[2] - p[0])) < 1e-6) return 0;   // in a line
    const double ca = Dot(j[1], j[2]), cb = Dot(j[0], j[2]), cg = Dot(j[0], j[1]);
    const double k = (a2 - c2) / b2, s = (a2 + c2) / b2;
    const double c[5] = {
        (1 + k) * (1 + k) - 4 * a2 / b2 * cg * cg,
        4 * (-k * (1 + k) * cb + 2 * a2 / b2 * cg * cg * cb - (1 - s) * ca * cg),
        2 * (k * k - 1 + 2 * k * k * cb * cb + 2 * (b2 - c2) / b2 * ca * ca - 4 * s * ca * cb * cg + 2 * (b2 - a2) / b2 * cg * cg),
        4 * (k * (1 - k) * cb - (1 - s) * ca * cg + 2 * c2 / b2 * ca * ca * cb),
        (k - 1) * (k - 1) - 4 * c2 / b2 * ca * ca };
    double roots[4];
    const int n = Quartic(c, roots);
    int found = 0;
    for (int i = 0; i < n; ++i) {
        const double v = roots[i], den = 2 * (cg - v * ca);
        if (v <= 0 || std::fabs(den) < 1e-9) continue;
        const double u = ((k - 1) * v * v - 2 * k * cb * v + 1 + k) / den;
        const double q = 1 + v * v - 2 * v * cb;
        if (u <= 0 || q <= 0) continue;
        const double s1 = std::sqrt(b2 / q);
        const V3 w[3] = { j[0] * s1, j[1] * (s1 * u), j[2] * (s1 * v) };
        const V3 m0 = Unit(p[1] - p[0]), m2 = Unit(Cross(m0, p[2] - p[0])), m1 = Cross(m2, m0);
        const V3 w0 = Unit(w[1] - w[0]), w2 = Unit(Cross(w0, w[2] - w[0])), w1 = Cross(w2, w0);
        Pose& o = out[found++];
        o.r[0] = m0 * w0.x + m1 * w1.x + m2 * w2.x;
        o.r[1] = m0 * w0.y + m1 * w1.y + m2 * w2.y;
        o.r[2] = m0 * w0.z + m1 * w1.z + m2 * w2.z;
        o.t = w[0] - o.Turn(p[0]);
    }
    return found;
}

struct Pair { V3 light; P2 dot; double weight = 1; };

// Turned by d[0..2] (radians, around that direction) and then shifted by d[3..5].
inline Pose Nudged(const Pose& at, const double d[6]) {
    const V3 w{ d[0], d[1], d[2] };
    const double a = Len(w);
    Pose o = at;
    if (a > 1e-12) {
        const V3 n = w * (1 / a);
        V3 col[3] = { { at.r[0].x, at.r[1].x, at.r[2].x }, { at.r[0].y, at.r[1].y, at.r[2].y }, { at.r[0].z, at.r[1].z, at.r[2].z } };
        for (V3& c : col) c = c * std::cos(a) + Cross(n, c) * std::sin(a) + n * (Dot(n, c) * (1 - std::cos(a)));
        o.r[0] = { col[0].x, col[1].x, col[2].x }; o.r[1] = { col[0].y, col[1].y, col[2].y }; o.r[2] = { col[0].z, col[1].z, col[2].z };
    }
    o.t = at.t + V3{ d[3], d[4], d[5] };
    return o;
}

// Solves A x = b for m right sides at once; b becomes x. A is n by n, both row after row. False if there is no answer.
inline bool Eliminate(std::vector<double>& A, int n, std::vector<double>& b, int m) {
    for (int i = 0; i < n; ++i) {
        int best = i;
        for (int j = i + 1; j < n; ++j) if (std::fabs(A[j * n + i]) > std::fabs(A[best * n + i])) best = j;
        if (std::fabs(A[best * n + i]) < 1e-12) return false;
        if (best != i) {
            for (int c = 0; c < n; ++c) std::swap(A[i * n + c], A[best * n + c]);
            for (int c = 0; c < m; ++c) std::swap(b[i * m + c], b[best * m + c]);
        }
        for (int j = 0; j < n; ++j) {
            const double w = A[j * n + i] / A[i * n + i];
            if (j == i || w == 0) continue;
            for (int c = i; c < n; ++c) A[j * n + c] -= w * A[i * n + c];
            for (int c = 0; c < m; ++c) b[j * m + c] -= w * b[i * m + c];
        }
    }
    for (int i = 0; i < n; ++i) for (int c = 0; c < m; ++c) b[i * m + c] /= A[i * n + i];
    return true;
}

// Nudges the position until the lights land on their dots. Returns the typical miss in pixels.
inline double Refine(Pose& pose, const std::vector<Pair>& pairs, const Lens& lens, int rounds = 8) {
    auto miss = [&](const Pose& at) {
        double e = 0;
        for (const Pair& p : pairs) { const double d = Dist(lens.Project(at(p.light)), p.dot); e += p.weight * d * d; }
        return e;
    };
    double err = miss(pose), damp = 1e-3;
    for (int it = 0; it < rounds; ++it) {
        double H[6][7]{};
        Pose step[6];
        const double eps = 1e-6;
        for (int i = 0; i < 6; ++i) { double d[6]{}; d[i] = eps; step[i] = Nudged(pose, d); }
        for (const Pair& p : pairs) {
            const P2 q = lens.Project(pose(p.light));
            double jx[6], jy[6];
            for (int i = 0; i < 6; ++i) { const P2 s = lens.Project(step[i](p.light)); jx[i] = (s.x - q.x) / eps; jy[i] = (s.y - q.y) / eps; }
            for (int i = 0; i < 6; ++i) {
                for (int j = 0; j < 6; ++j) H[i][j] += p.weight * (jx[i] * jx[j] + jy[i] * jy[j]);
                H[i][6] += p.weight * (jx[i] * (p.dot.x - q.x) + jy[i] * (p.dot.y - q.y));
            }
        }
        for (int i = 0; i < 6; ++i) H[i][i] *= 1 + damp;
        bool ok = true;
        for (int i = 0; i < 6 && ok; ++i) {   // solve
            int best = i;
            for (int j = i + 1; j < 6; ++j) if (std::fabs(H[j][i]) > std::fabs(H[best][i])) best = j;
            std::swap(H[i], H[best]);
            if (std::fabs(H[i][i]) < 1e-12) { ok = false; break; }
            for (int j = 0; j < 6; ++j) if (j != i) { const double m = H[j][i] / H[i][i]; for (int c = i; c < 7; ++c) H[j][c] -= m * H[i][c]; }
        }
        if (!ok) break;
        double d[6];
        for (int i = 0; i < 6; ++i) d[i] = H[i][6] / H[i][i];
        const Pose next = Nudged(pose, d);
        const double e = miss(next);
        if (e < err) { const bool done = err - e < 1e-6 * err; pose = next; err = e; damp *= 0.2; if (done) break; }
        else { damp *= 10; if (damp > 1e4) break; }
    }
    return std::sqrt(err / std::max<size_t>(1, pairs.size()));
}
