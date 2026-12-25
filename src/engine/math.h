#pragma once
// Small math library. Conventions follow Godot 4: right-handed, Y up, -Z forward, column vectors,
// node local transform = T * R(euler YXZ) * S.
#include <cmath>
#include <cstring>

namespace br {

constexpr float kPi = 3.14159265358979f;

struct Vec2 { float x = 0, y = 0; };

struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3() = default;
    constexpr Vec3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
    Vec3 operator+(const Vec3& o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(const Vec3& o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    float operator[](int i) const { return (&x)[i]; }
    float& operator[](int i) { return (&x)[i]; }
};
inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(const Vec3& a) { return std::sqrt(dot(a, a)); }
inline Vec3 normalize(const Vec3& a) { float l = length(a); return l > 1e-12f ? a * (1.f / l) : Vec3{0, 0, 0}; }
inline Vec3 lerp(const Vec3& a, const Vec3& b, float t) { return a + (b - a) * t; }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct Vec4 { float x = 0, y = 0, z = 0, w = 0; };
using Color = Vec4;  // r g b a

struct Quat {
    float x = 0, y = 0, z = 0, w = 1;
};
inline Quat qnormalize(Quat q) {
    float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (l < 1e-12f) return {};
    float s = 1.f / l;
    return {q.x * s, q.y * s, q.z * s, q.w * s};
}
inline Quat slerp(Quat a, Quat b, float t) {
    float d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (d < 0) { b = {-b.x, -b.y, -b.z, -b.w}; d = -d; }
    if (d > 0.9995f) {
        return qnormalize({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
    }
    float th = std::acos(d), s = std::sin(th);
    float wa = std::sin((1 - t) * th) / s, wb = std::sin(t * th) / s;
    return {a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb};
}

// 3x4 affine matrix, row-major: m[r][c], column 3 = translation.
struct Mat34 {
    float m[3][4];
    static Mat34 identity() {
        Mat34 r;
        std::memset(r.m, 0, sizeof r.m);
        r.m[0][0] = r.m[1][1] = r.m[2][2] = 1;
        return r;
    }
    Vec3 col(int c) const { return {m[0][c], m[1][c], m[2][c]}; }
    Vec3 origin() const { return col(3); }
    Vec3 xform(const Vec3& v) const {
        return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z + m[0][3],
                m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z + m[1][3],
                m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z + m[2][3]};
    }
    Vec3 basis(const Vec3& v) const {
        return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
                m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
    }
};

inline Mat34 operator*(const Mat34& a, const Mat34& b) {
    Mat34 r;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) {
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + (j == 3 ? a.m[i][3] : 0.f);
        }
    }
    return r;
}

// Rigid/affine inverse (general 3x3 inverse, handles scale).
inline Mat34 inverse(const Mat34& a) {
    const float(*m)[4] = a.m;
    float c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
    float c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2];
    float c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
    float det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    float id = std::fabs(det) > 1e-20f ? 1.f / det : 0.f;
    Mat34 r;
    r.m[0][0] = c00 * id;
    r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * id;
    r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * id;
    r.m[1][0] = c01 * id;
    r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * id;
    r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * id;
    r.m[2][0] = c02 * id;
    r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * id;
    r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * id;
    Vec3 t = a.origin();
    for (int i = 0; i < 3; i++) r.m[i][3] = -(r.m[i][0] * t.x + r.m[i][1] * t.y + r.m[i][2] * t.z);
    return r;
}

// Godot Basis::from_euler(EULER_ORDER_YXZ): R = Ry * Rx * Rz
inline void eulerYXZToBasis(const Vec3& e, float out[3][3]) {
    float cx = std::cos(e.x), sx = std::sin(e.x);
    float cy = std::cos(e.y), sy = std::sin(e.y);
    float cz = std::cos(e.z), sz = std::sin(e.z);
    // Ry*Rx
    float a[3][3] = {{cy, sy * sx, sy * cx}, {0, cx, -sx}, {-sy, cy * sx, cy * cx}};
    float rz[3][3] = {{cz, -sz, 0}, {sz, cz, 0}, {0, 0, 1}};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) out[i][j] = a[i][0] * rz[0][j] + a[i][1] * rz[1][j] + a[i][2] * rz[2][j];
}

inline void quatToBasis(const Quat& q, float out[3][3]) {
    float x = q.x, y = q.y, z = q.z, w = q.w;
    out[0][0] = 1 - 2 * (y * y + z * z); out[0][1] = 2 * (x * y - z * w);     out[0][2] = 2 * (x * z + y * w);
    out[1][0] = 2 * (x * y + z * w);     out[1][1] = 1 - 2 * (x * x + z * z); out[1][2] = 2 * (y * z - x * w);
    out[2][0] = 2 * (x * z - y * w);     out[2][1] = 2 * (y * z + x * w);     out[2][2] = 1 - 2 * (x * x + y * y);
}

inline Mat34 composeTRS(const Vec3& t, const float R[3][3], const Vec3& s) {
    Mat34 r;
    for (int i = 0; i < 3; i++) {
        r.m[i][0] = R[i][0] * s.x;
        r.m[i][1] = R[i][1] * s.y;
        r.m[i][2] = R[i][2] * s.z;
        r.m[i][3] = t[i];
    }
    return r;
}

// Godot's ease(): the per-key transition curve of animation tracks.
inline float godotEase(float x, float c) {
    if (x < 0) x = 0;
    else if (x > 1) x = 1;
    if (c > 0) {
        if (c < 1.f) return 1.f - std::pow(1.f - x, 1.f / c);
        return std::pow(x, c);
    } else if (c < 0) {
        if (x < 0.5f) return std::pow(x * 2.f, -c) * 0.5f;
        return (1.f - std::pow(1.f - (x - 0.5f) * 2.f, -c)) * 0.5f + 0.5f;
    }
    return 0.f;
}

inline float deg2rad(float d) { return d * (kPi / 180.f); }

}  // namespace br
