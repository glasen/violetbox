// SPDX-License-Identifier: GPL-2.0-or-later
// OpenGL's vectors and matrices, for any board.
#pragma once

#include <array>
#include <cmath>
#include <utility>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace vb::gl {

using Vec3 = std::array<float, 3>;
using Vec4 = std::array<float, 4>;
using Matrix = std::array<float, 16>;  // by columns
inline constexpr Matrix kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

inline float dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline float dot(const Vec4& a, const Vec4& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; }

inline Vec3 unit(Vec3 v) {
    const float n = std::sqrt(dot(v, v));
    if (n > 0) for (float& x : v) x /= n;
    return v;
}

inline Vec4 times(const Matrix& m, const Vec4& v) {
    Vec4 r;
#if defined(__SSE2__)
    const auto part = [&](unsigned i) { return _mm_mul_ps(_mm_loadu_ps(m.data() + 4 * i), _mm_set1_ps(v[i])); };
    _mm_storeu_ps(r.data(), _mm_add_ps(_mm_add_ps(_mm_add_ps(part(0), part(1)), part(2)), part(3)));
#else
    for (unsigned i = 0; i < 4; ++i) r[i] = m[i] * v[0] + m[4 + i] * v[1] + m[8 + i] * v[2] + m[12 + i] * v[3];
#endif
    return r;
}

inline Matrix product(const Matrix& a, const Matrix& b) {
    Matrix r;
    for (unsigned c = 0; c < 4; ++c) {
        const Vec4 column = times(a, {b[4 * c], b[4 * c + 1], b[4 * c + 2], b[4 * c + 3]});
        for (unsigned i = 0; i < 4; ++i) r[4 * c + i] = column[i];
    }
    return r;
}

inline Matrix translation(float x, float y, float z) { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1}; }
inline Matrix scaling(float x, float y, float z) { return {x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, 1}; }

// By `degrees` around an axis; the identity if that has no direction.
inline Matrix rotation(float degrees, const Vec3& axis) {
    const auto [x, y, z] = unit(axis);
    if (x == 0 && y == 0 && z == 0) return kIdentity;
    const float angle = degrees * 3.14159265358979f / 180, c = std::cos(angle), s = std::sin(angle), k = 1 - c;
    return {x * x * k + c, y * x * k + z * s, x * z * k - y * s, 0, x * y * k - z * s, y * y * k + c, y * z * k + x * s, 0,
            x * z * k + y * s, y * z * k - x * s, z * z * k + c, 0, 0, 0, 0, 1};
}

// The identity for a matrix that has no inverse.
inline Matrix inverse(Matrix m) {
    Matrix r = kIdentity;
    for (unsigned c = 0; c < 4; ++c) {
        unsigned best = c;
        for (unsigned i = c; i < 4; ++i) if (std::abs(m[c * 4 + i]) > std::abs(m[c * 4 + best])) best = i;
        if (m[c * 4 + best] == 0) return kIdentity;
        for (unsigned k = 0; k < 4; ++k) std::swap(m[k * 4 + c], m[k * 4 + best]), std::swap(r[k * 4 + c], r[k * 4 + best]);
        const float d = m[c * 4 + c];
        for (unsigned k = 0; k < 4; ++k) m[k * 4 + c] /= d, r[k * 4 + c] /= d;
        for (unsigned i = 0; i < 4; ++i) {
            const float t = m[c * 4 + i];
            if (i != c) for (unsigned k = 0; k < 4; ++k) m[k * 4 + i] -= t * m[k * 4 + c], r[k * 4 + i] -= t * r[k * 4 + c];
        }
    }
    return r;
}

// A plane in object space (of clipping, of generated texture coordinates) in eye space.
inline Vec4 plane_to_eye(const Vec4& p, const Matrix& modelview) {
    const Matrix m = inverse(modelview);
    Vec4 r;
    for (unsigned c = 0; c < 4; ++c) r[c] = dot(p, {m[4 * c], m[4 * c + 1], m[4 * c + 2], m[4 * c + 3]});
    return r;
}

// For normals, by columns: the inverse transpose of the modelview matrix's upper left part.
inline std::array<float, 9> normal_matrix(const Matrix& m) {
    const auto minor = [&](unsigned a, unsigned b, unsigned c, unsigned d) { return m[a] * m[d] - m[b] * m[c]; };
    std::array<float, 9> r{minor(5, 6, 9, 10), minor(8, 10, 4, 6), minor(4, 5, 8, 9), minor(2, 1, 10, 9), minor(0, 2, 8, 10),
                           minor(1, 0, 9, 8), minor(1, 2, 5, 6), minor(2, 0, 6, 4), minor(0, 1, 4, 5)};
    const float det = m[0] * r[0] + m[1] * r[1] + m[2] * r[2];
    if (det != 0) for (float& x : r) x /= det;
    return r;
}

// `k`: as normal_matrix() gives it.
inline Vec3 normal_to_eye(const float* k, const Vec3& n) {
    return {k[0] * n[0] + k[3] * n[1] + k[6] * n[2], k[1] * n[0] + k[4] * n[1] + k[7] * n[2], k[2] * n[0] + k[5] * n[1] + k[8] * n[2]};
}

}  // namespace vb::gl
