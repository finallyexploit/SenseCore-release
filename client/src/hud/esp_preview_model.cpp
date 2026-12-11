#include "skeet/hud/esp_preview_model.hpp"
#include "skeet/engine/interface_call.hpp"
#include <d3d9.h>
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace skeet::hud {
namespace {

struct Vertex3D {
    float x, y, z;
    float nx, ny, nz;
    std::uint32_t color;
    float u, v;
};
constexpr DWORD kFvf3D = D3DFVF_XYZ | D3DFVF_NORMAL | D3DFVF_DIFFUSE | D3DFVF_TEX1;

struct Vec3 {
    float x, y, z;
};

Vec3 normalize_v3(Vec3 v) noexcept {
    const float len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (len < 1e-6f)
        return {0.0f, 1.0f, 0.0f};
    const float inv = 1.0f / len;
    return {v.x * inv, v.y * inv, v.z * inv};
}

D3DMATRIX mat_identity() noexcept {
    D3DMATRIX m{};
    m._11 = m._22 = m._33 = m._44 = 1.0f;
    return m;
}

D3DMATRIX mat_mul(const D3DMATRIX& a, const D3DMATRIX& b) noexcept {
    D3DMATRIX r{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] +
                        a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
        }
    }
    return r;
}

D3DMATRIX mat_translation(float x, float y, float z) noexcept {
    D3DMATRIX m = mat_identity();
    m._41 = x;
    m._42 = y;
    m._43 = z;
    return m;
}

D3DMATRIX mat_rot_x(float a) noexcept {
    D3DMATRIX m = mat_identity();
    const float c = std::cos(a), s = std::sin(a);
    m._22 = c;
    m._23 = s;
    m._32 = -s;
    m._33 = c;
    return m;
}

D3DMATRIX mat_rot_y(float a) noexcept {
    D3DMATRIX m = mat_identity();
    const float c = std::cos(a), s = std::sin(a);
    m._11 = c;
    m._13 = -s;
    m._31 = s;
    m._33 = c;
    return m;
}

D3DMATRIX mat_rot_z(float a) noexcept {
    D3DMATRIX m = mat_identity();
    const float c = std::cos(a), s = std::sin(a);
    m._11 = c;
    m._12 = s;
    m._21 = -s;
    m._22 = c;
    return m;
}

D3DMATRIX mat_look_at_lh(Vec3 eye, Vec3 at, Vec3 up) noexcept {
    const Vec3 zaxis = normalize_v3({at.x - eye.x, at.y - eye.y, at.z - eye.z});
    const Vec3 xaxis = normalize_v3({up.y * zaxis.z - up.z * zaxis.y,
                                     up.z * zaxis.x - up.x * zaxis.z,
                                     up.x * zaxis.y - up.y * zaxis.x});
    const Vec3 yaxis = {zaxis.y * xaxis.z - zaxis.z * xaxis.y,
                        zaxis.z * xaxis.x - zaxis.x * xaxis.z,
                        zaxis.x * xaxis.y - zaxis.y * xaxis.x};
    D3DMATRIX m = mat_identity();
    m._11 = xaxis.x; m._12 = yaxis.x; m._13 = zaxis.x;
    m._21 = xaxis.y; m._22 = yaxis.y; m._23 = zaxis.y;
    m._31 = xaxis.z; m._32 = yaxis.z; m._33 = zaxis.z;
    m._41 = -(xaxis.x * eye.x + xaxis.y * eye.y + xaxis.z * eye.z);
    m._42 = -(yaxis.x * eye.x + yaxis.y * eye.y + yaxis.z * eye.z);
    m._43 = -(zaxis.x * eye.x + zaxis.y * eye.y + zaxis.z * eye.z);
    return m;
}

D3DMATRIX mat_perspective_fov_lh(float fovy, float aspect, float zn, float zf) noexcept {
    const float y_scale = 1.0f / std::tan(fovy * 0.5f);
    const float x_scale = y_scale / aspect;
    D3DMATRIX m{};
    m._11 = x_scale;
    m._22 = y_scale;
    m._33 = zf / (zf - zn);
    m._34 = 1.0f;
    m._43 = -zn * zf / (zf - zn);
    return m;
}

class MeshBuilder {
public:
    void clear() {
        verts_.clear();
        indices_.clear();
    }

    void add_tapered_cylinder(const D3DMATRIX& xf, float r_bottom, float r_top, float height,
                              int segs, std::uint32_t color) {
        const std::uint16_t base = static_cast<std::uint16_t>(verts_.size());
        const float half_h = height * 0.5f;
        const float slope = (r_bottom - r_top) / std::max(height, 0.001f);
        constexpr float kTwoPi = 6.28318530718f;

        for (int i = 0; i <= segs; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(segs)) * kTwoPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            const Vec3 n = normalize_v3({ca, slope, sa});
            push_vertex(xf, {ca * r_bottom, -half_h, sa * r_bottom}, n, color);
            push_vertex(xf, {ca * r_top, half_h, sa * r_top}, n, color);
        }
        for (int i = 0; i < segs; ++i) {
            const std::uint16_t i0 = base + static_cast<std::uint16_t>(i * 2);
            const std::uint16_t i1 = i0 + 1;
            const std::uint16_t i2 = i0 + 2;
            const std::uint16_t i3 = i0 + 3;
            indices_.push_back(i0); indices_.push_back(i1); indices_.push_back(i2);
            indices_.push_back(i2); indices_.push_back(i1); indices_.push_back(i3);
        }

        const std::uint16_t bot_center = static_cast<std::uint16_t>(verts_.size());
        push_vertex(xf, {0.0f, -half_h, 0.0f}, {0.0f, -1.0f, 0.0f}, color);
        for (int i = 0; i <= segs; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(segs)) * kTwoPi;
            push_vertex(xf, {std::cos(a) * r_bottom, -half_h, std::sin(a) * r_bottom},
                        {0.0f, -1.0f, 0.0f}, color);
        }
        for (int i = 0; i < segs; ++i) {
            indices_.push_back(bot_center);
            indices_.push_back(bot_center + 1 + static_cast<std::uint16_t>(i));
            indices_.push_back(bot_center + 2 + static_cast<std::uint16_t>(i));
        }

        const std::uint16_t top_center = static_cast<std::uint16_t>(verts_.size());
        push_vertex(xf, {0.0f, half_h, 0.0f}, {0.0f, 1.0f, 0.0f}, color);
        for (int i = 0; i <= segs; ++i) {
            const float a = (static_cast<float>(i) / static_cast<float>(segs)) * kTwoPi;
            push_vertex(xf, {std::cos(a) * r_top, half_h, std::sin(a) * r_top},
                        {0.0f, 1.0f, 0.0f}, color);
        }
        for (int i = 0; i < segs; ++i) {
            indices_.push_back(top_center);
            indices_.push_back(top_center + 2 + static_cast<std::uint16_t>(i));
            indices_.push_back(top_center + 1 + static_cast<std::uint16_t>(i));
        }
    }

    void add_ellipsoid(const D3DMATRIX& xf, float rx, float ry, float rz, int stacks, int slices,
                       std::uint32_t color) {
        const std::uint16_t base = static_cast<std::uint16_t>(verts_.size());
        constexpr float kPi = 3.14159265359f;
        constexpr float kTwoPi = 6.28318530718f;
        for (int i = 0; i <= stacks; ++i) {
            const float v = static_cast<float>(i) / static_cast<float>(stacks);
            const float phi = v * kPi;
            const float sp = std::sin(phi), cp = std::cos(phi);
            for (int j = 0; j <= slices; ++j) {
                const float u = static_cast<float>(j) / static_cast<float>(slices);
                const float theta = u * kTwoPi;
                const float st = std::sin(theta), ct = std::cos(theta);
                const Vec3 pos{sp * ct * rx, cp * ry, sp * st * rz};
                const Vec3 n = normalize_v3({sp * ct / rx, cp / ry, sp * st / rz});
                push_vertex(xf, pos, n, color);
            }
        }
        const int stride = slices + 1;
        for (int i = 0; i < stacks; ++i) {
            for (int j = 0; j < slices; ++j) {
                const std::uint16_t a = base + static_cast<std::uint16_t>(i * stride + j);
                const std::uint16_t b = a + static_cast<std::uint16_t>(stride);
                indices_.push_back(a); indices_.push_back(a + 1); indices_.push_back(b);
                indices_.push_back(b); indices_.push_back(a + 1); indices_.push_back(b + 1);
            }
        }
    }

    void add_box(const D3DMATRIX& xf, float sx, float sy, float sz, std::uint32_t color) {
        const float hx = sx * 0.5f, hy = sy * 0.5f, hz = sz * 0.5f;
        struct Face {
            Vec3 n;
            Vec3 p[4];
        };
        const Face faces[6] = {
            {{0, 0, -1}, {{-hx, -hy, -hz}, {-hx, hy, -hz}, {hx, hy, -hz}, {hx, -hy, -hz}}},
            {{0, 0, 1}, {{hx, -hy, hz}, {hx, hy, hz}, {-hx, hy, hz}, {-hx, -hy, hz}}},
            {{-1, 0, 0}, {{-hx, -hy, hz}, {-hx, hy, hz}, {-hx, hy, -hz}, {-hx, -hy, -hz}}},
            {{1, 0, 0}, {{hx, -hy, -hz}, {hx, hy, -hz}, {hx, hy, hz}, {hx, -hy, hz}}},
            {{0, 1, 0}, {{-hx, hy, -hz}, {-hx, hy, hz}, {hx, hy, hz}, {hx, hy, -hz}}},
            {{0, -1, 0}, {{-hx, -hy, hz}, {-hx, -hy, -hz}, {hx, -hy, -hz}, {hx, -hy, hz}}},
        };
        for (const auto& f : faces) {
            const std::uint16_t base = static_cast<std::uint16_t>(verts_.size());
            for (int k = 0; k < 4; ++k)
                push_vertex(xf, f.p[k], f.n, color);
            indices_.push_back(base); indices_.push_back(base + 1); indices_.push_back(base + 2);
            indices_.push_back(base); indices_.push_back(base + 2); indices_.push_back(base + 3);
        }
    }

    const std::vector<Vertex3D>& vertices() const noexcept { return verts_; }
    const std::vector<std::uint16_t>& indices() const noexcept { return indices_; }

private:
    void push_vertex(const D3DMATRIX& xf, Vec3 p, Vec3 n, std::uint32_t color) {
        const Vec3 wp{
            p.x * xf._11 + p.y * xf._21 + p.z * xf._31 + xf._41,
            p.x * xf._12 + p.y * xf._22 + p.z * xf._32 + xf._42,
            p.x * xf._13 + p.y * xf._23 + p.z * xf._33 + xf._43,
        };
        const Vec3 wn = normalize_v3({
            n.x * xf._11 + n.y * xf._21 + n.z * xf._31,
            n.x * xf._12 + n.y * xf._22 + n.z * xf._32,
            n.x * xf._13 + n.y * xf._23 + n.z * xf._33,
        });
        verts_.push_back({wp.x, wp.y, wp.z, wn.x, wn.y, wn.z, color, 0.0f, 0.0f});
    }

    std::vector<Vertex3D> verts_;
    std::vector<std::uint16_t> indices_;
};

std::uint32_t blend_color(std::uint32_t c, float mul) noexcept {
    const auto a = (c >> 24) & 0xffu;
    const auto r = static_cast<std::uint32_t>(std::clamp(float((c >> 16) & 0xffu) * mul, 0.0f, 255.0f));
    const auto g = static_cast<std::uint32_t>(std::clamp(float((c >> 8) & 0xffu) * mul, 0.0f, 255.0f));
    const auto b = static_cast<std::uint32_t>(std::clamp(float(c & 0xffu) * mul, 0.0f, 255.0f));
    return (a << 24) | (r << 16) | (g << 8) | b;
}

struct MeshStyle {
    bool chams_active = false;
    std::uint32_t primary = 0xff5a96ffu;
    std::uint32_t secondary = 0xffffffffu;
    bool glow_active = false;
    std::uint32_t glow_color = 0xffb446ffu;
    float dim_mul = 1.0f;
};

void build_ct_operator_mesh(MeshBuilder& mesh, float time_sec, const MeshStyle& style) {
    mesh.clear();

    const float breath = std::sin(time_sec * 2.1f) * 0.015f;
    const float head_turn = std::sin(time_sec * 1.15f) * 0.08f;
    const float sway = std::sin(time_sec * 1.4f) * 0.025f;

    const std::uint32_t uniform_col = style.chams_active
                                          ? (style.primary | 0xff000000u)
                                          : blend_color(0xff3b4c63u, style.dim_mul);
    const std::uint32_t pants_col = style.chams_active
                                        ? blend_color(uniform_col, 0.84f)
                                        : blend_color(0xff2b3747u, style.dim_mul);
    const std::uint32_t vest_col = style.chams_active
                                       ? blend_color(uniform_col, 0.75f)
                                       : blend_color(0xff232b36u, style.dim_mul);
    const std::uint32_t gear_col = style.chams_active
                                       ? (style.secondary | 0xff000000u)
                                       : blend_color(0xff191e24u, style.dim_mul);
    const std::uint32_t helmet_col = style.chams_active
                                         ? blend_color(uniform_col, 0.92f)
                                         : blend_color(0xff2b333eu, style.dim_mul);
    const std::uint32_t visor_col = style.glow_active
                                        ? (style.glow_color | 0xff000000u)
                                        : blend_color(0xff162432u, style.dim_mul);
    const std::uint32_t boot_col = style.chams_active
                                       ? blend_color(uniform_col, 0.65f)
                                       : blend_color(0xff14171cu, style.dim_mul);
    const std::uint32_t gun_body = style.chams_active
                                       ? blend_color(uniform_col, 0.60f)
                                       : blend_color(0xff20242au, style.dim_mul);
    const std::uint32_t gun_accent = style.chams_active
                                         ? blend_color(uniform_col, 0.72f)
                                         : blend_color(0xff323842u, style.dim_mul);

    const auto l_thigh = mat_mul(mat_rot_z(-0.06f), mat_translation(-0.115f, 0.66f, 0.0f));
    const auto r_thigh = mat_mul(mat_rot_z(0.06f), mat_translation(0.115f, 0.66f, 0.02f));
    mesh.add_tapered_cylinder(l_thigh, 0.072f, 0.088f, 0.42f, 12, pants_col);
    mesh.add_tapered_cylinder(r_thigh, 0.072f, 0.088f, 0.42f, 12, pants_col);

    mesh.add_ellipsoid(mat_translation(-0.125f, 0.46f, -0.055f), 0.058f, 0.065f, 0.045f, 8, 10, gear_col);
    mesh.add_ellipsoid(mat_translation(0.125f, 0.46f, -0.035f), 0.058f, 0.065f, 0.045f, 8, 10, gear_col);

    const auto l_shin = mat_mul(mat_rot_z(-0.02f), mat_translation(-0.13f, 0.27f, 0.01f));
    const auto r_shin = mat_mul(mat_rot_z(0.02f), mat_translation(0.13f, 0.27f, 0.03f));
    mesh.add_tapered_cylinder(l_shin, 0.055f, 0.070f, 0.38f, 12, pants_col);
    mesh.add_tapered_cylinder(r_shin, 0.055f, 0.070f, 0.38f, 12, pants_col);

    mesh.add_box(mat_translation(-0.132f, 0.055f, -0.035f), 0.105f, 0.11f, 0.21f, boot_col);
    mesh.add_box(mat_translation(0.132f, 0.055f, -0.015f), 0.105f, 0.11f, 0.21f, boot_col);

    mesh.add_tapered_cylinder(mat_translation(0.0f, 0.90f, 0.0f), 0.165f, 0.155f, 0.16f, 14, pants_col);
    mesh.add_tapered_cylinder(mat_translation(0.0f, 0.96f, 0.0f), 0.174f, 0.174f, 0.065f, 14, gear_col);
    mesh.add_box(mat_translation(0.195f, 0.72f, 0.0f), 0.055f, 0.15f, 0.11f, gear_col);

    const D3DMATRIX upper_xf = mat_mul(mat_rot_x(breath * 0.6f), mat_translation(0.0f, 1.21f + breath, 0.0f));
    mesh.add_tapered_cylinder(upper_xf, 0.155f, 0.195f, 0.46f, 14, uniform_col);
    mesh.add_box(mat_mul(mat_translation(0.0f, 0.02f, 0.0f), upper_xf), 0.34f, 0.35f, 0.24f, vest_col);
    for (int p = -1; p <= 1; ++p) {
        mesh.add_box(mat_mul(mat_translation(static_cast<float>(p) * 0.085f, -0.05f, -0.135f), upper_xf),
                     0.068f, 0.125f, 0.045f, gear_col);
    }
    mesh.add_ellipsoid(mat_mul(mat_translation(-0.22f, 0.18f, 0.0f), upper_xf), 0.085f, 0.085f, 0.085f, 8, 10, uniform_col);
    mesh.add_ellipsoid(mat_mul(mat_translation(0.22f, 0.18f, 0.0f), upper_xf), 0.085f, 0.085f, 0.085f, 8, 10, uniform_col);

    const D3DMATRIX head_base = mat_mul(mat_rot_y(head_turn),
                                        mat_translation(0.0f, 1.56f + breath * 1.1f, -0.01f));
    mesh.add_tapered_cylinder(mat_translation(0.0f, 1.46f + breath, 0.0f), 0.068f, 0.062f, 0.09f, 10, gear_col);
    mesh.add_ellipsoid(head_base, 0.098f, 0.118f, 0.108f, 10, 14, gear_col);
    mesh.add_ellipsoid(mat_mul(mat_translation(0.0f, 0.032f, 0.008f), head_base),
                       0.118f, 0.105f, 0.130f, 10, 14, helmet_col);
    mesh.add_box(mat_mul(mat_translation(0.0f, 0.008f, -0.098f), head_base), 0.145f, 0.048f, 0.045f, visor_col);
    mesh.add_box(mat_mul(mat_translation(0.0f, 0.065f, -0.112f), head_base), 0.048f, 0.052f, 0.035f, gear_col);

    const D3DMATRIX gun_xf = mat_mul(
        mat_mul(mat_rot_y(0.42f + sway), mat_rot_z(-0.14f)),
        mat_translation(-0.02f, 1.19f + breath * 1.3f, -0.22f));

    mesh.add_tapered_cylinder(
        mat_mul(mat_mul(mat_rot_x(-0.65f), mat_rot_z(0.28f)), mat_translation(-0.23f, 1.29f + breath, -0.08f)),
        0.055f, 0.065f, 0.25f, 10, uniform_col);
    mesh.add_tapered_cylinder(
        mat_mul(mat_mul(mat_rot_x(-1.15f), mat_rot_y(0.45f)), mat_translation(-0.14f, 1.20f + breath, -0.20f)),
        0.045f, 0.054f, 0.23f, 10, uniform_col);

    mesh.add_tapered_cylinder(
        mat_mul(mat_mul(mat_rot_x(-0.55f), mat_rot_z(-0.22f)), mat_translation(0.23f, 1.29f + breath, -0.07f)),
        0.055f, 0.065f, 0.25f, 10, uniform_col);
    mesh.add_tapered_cylinder(
        mat_mul(mat_mul(mat_rot_x(-1.10f), mat_rot_y(-0.48f)), mat_translation(0.14f, 1.19f + breath, -0.18f)),
        0.045f, 0.054f, 0.23f, 10, uniform_col);

    mesh.add_box(gun_xf, 0.28f, 0.062f, 0.042f, gun_body);
    mesh.add_box(mat_mul(mat_translation(0.21f, -0.01f, 0.0f), gun_xf), 0.17f, 0.075f, 0.036f, gun_accent);
    mesh.add_box(mat_mul(mat_translation(-0.22f, 0.008f, 0.0f), gun_xf), 0.20f, 0.048f, 0.038f, gun_accent);
    mesh.add_tapered_cylinder(
        mat_mul(mat_rot_z(1.5708f), mat_mul(mat_translation(-0.40f, 0.01f, 0.0f), gun_xf)),
        0.014f, 0.014f, 0.22f, 8, gun_body);
    mesh.add_box(mat_mul(mat_rot_z(0.18f), mat_mul(mat_translation(-0.04f, -0.09f, 0.0f), gun_xf)),
                 0.045f, 0.135f, 0.028f, gun_accent);
    mesh.add_box(mat_mul(mat_translation(0.02f, 0.055f, 0.0f), gun_xf), 0.085f, 0.038f, 0.030f, gun_accent);
}

struct RealMeshBatch {
    std::int32_t material_idx = 0;
    std::uint32_t start_index = 0;
    std::uint32_t prim_count = 0;
};

struct PreviewRenderContext {
    std::mutex mutex;
    EspPreviewModelInterfaces interfaces{};
    EspPreviewModelConfig config{};
    IDirect3DTexture9* rt_texture = nullptr;
    IDirect3DSurface9* rt_surface = nullptr;
    IDirect3DSurface9* depth_surface = nullptr;
    IDirect3DDevice9* last_device = nullptr;
    bool real_model_attempted = false;
    bool real_model_loaded = false;
    bool diffuse_attempted = false;
    std::vector<Vertex3D> real_vertices;
    std::vector<std::uint16_t> real_indices;
    std::vector<RealMeshBatch> real_batches;
    std::vector<std::string> mdl_cd_dirs;
    std::vector<std::string> mdl_tex_names;
    std::vector<IDirect3DTexture9*> material_textures;
    float real_min_z = 0.0f;
    float real_max_z = 72.0f;
    MeshBuilder mesh;
};

PreviewRenderContext& ctx() noexcept {
    static PreviewRenderContext instance;
    return instance;
}

std::atomic<std::int32_t> g_preview_texture_index{-1};

void release_surfaces(PreviewRenderContext& c) noexcept {
    for (auto*& tex : c.material_textures) {
        if (tex) {
            tex->Release();
            tex = nullptr;
        }
    }
    c.material_textures.clear();
    c.diffuse_attempted = false;
    if (c.depth_surface) {
        c.depth_surface->Release();
        c.depth_surface = nullptr;
    }
    if (c.rt_surface) {
        c.rt_surface->Release();
        c.rt_surface = nullptr;
    }
    if (c.rt_texture) {
        c.rt_texture->Release();
        c.rt_texture = nullptr;
    }
    c.last_device = nullptr;
}

bool ensure_surfaces(PreviewRenderContext& c, IDirect3DDevice9* device) noexcept {
    if (!device)
        return false;
    if (c.last_device != device)
        release_surfaces(c);
    if (c.rt_texture && c.rt_surface && c.depth_surface)
        return true;

    if (FAILED(device->CreateTexture(kEspPreviewModelTexWidth, kEspPreviewModelTexHeight, 1,
                                     D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
                                     &c.rt_texture, nullptr)) ||
        !c.rt_texture) {
        release_surfaces(c);
        return false;
    }
    if (FAILED(c.rt_texture->GetSurfaceLevel(0, &c.rt_surface)) || !c.rt_surface) {
        release_surfaces(c);
        return false;
    }
    if (FAILED(device->CreateDepthStencilSurface(kEspPreviewModelTexWidth, kEspPreviewModelTexHeight,
                                                 D3DFMT_D16, D3DMULTISAMPLE_NONE, 0, TRUE,
                                                 &c.depth_surface, nullptr)) ||
        !c.depth_surface) {
        release_surfaces(c);
        return false;
    }
    c.last_device = device;
    return true;
}

} // namespace

void bind_esp_preview_model_interfaces(const EspPreviewModelInterfaces& interfaces) noexcept {
    auto& c = ctx();
    std::lock_guard<std::mutex> lock(c.mutex);
    c.interfaces = interfaces;
}

void update_esp_preview_model_config(const EspPreviewModelConfig& cfg) noexcept {
    auto& c = ctx();
    std::lock_guard<std::mutex> lock(c.mutex);
    c.config = cfg;
}

std::int32_t esp_preview_texture_index() noexcept {
    return g_preview_texture_index.load(std::memory_order_acquire);
}

void set_esp_preview_texture_index(std::int32_t index) noexcept {
    g_preview_texture_index.store(index, std::memory_order_release);
}

void release_esp_preview_model_resources() noexcept {
    auto& c = ctx();
    std::lock_guard<std::mutex> lock(c.mutex);
    release_surfaces(c);
}

struct EngineMatrix3x4 {
    float m[3][4];
};

struct EngineVMatrix {
    float m[4][4];
};

struct EngineDrawModelInfo {
    void* studio_hdr;
    void* hardware_data;
    std::int32_t decals;
    std::int32_t skin;
    std::int32_t body;
    std::int32_t hitbox_set;
    void* client_entity;
    std::int32_t lod;
    void* color_meshes;
    bool static_lighting;
    std::byte lighting_state[440];
};

void* acquire_base_filesystem() noexcept {
    HMODULE mod = GetModuleHandleA("filesystem_stdio.dll");
    if (!mod)
        return nullptr;
    using CreateInterfaceFn = void*(__cdecl*)(const char*, int*);
    auto* fn = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(mod, "CreateInterface"));
    if (!fn)
        return nullptr;
    auto* fs = static_cast<std::byte*>(fn("VFileSystem017", nullptr));
    return fs ? static_cast<void*>(fs + 4) : nullptr; // IBaseFileSystem
}

bool read_game_file(void* base_fs, const char* path, std::vector<std::byte>& out) noexcept {
    out.clear();
    if (!base_fs || !path)
        return false;
    auto* file = engine::invoke<void*>(base_fs, 2, path, "rb", "GAME");
    if (!file)
        return false;
    const auto len = engine::invoke<std::uint32_t>(base_fs, 7, file);
    if (len == 0 || len > 32u * 1024u * 1024u) {
        engine::invoke<void>(base_fs, 3, file);
        return false;
    }
    out.resize(len);
    const auto read_ok = engine::invoke<std::int32_t>(base_fs, 0, out.data(), len, file);
    engine::invoke<void>(base_fs, 3, file);
    if (!read_ok) {
        out.clear();
        return false;
    }
    return true;
}

template <class T>
bool read_pod(const std::vector<std::byte>& buf, std::size_t offset, T& out) noexcept {
    if (offset + sizeof(T) > buf.size())
        return false;
    std::memcpy(&out, buf.data() + offset, sizeof(T));
    return true;
}

#pragma pack(push, 1)
struct VvdHeader {
    std::int32_t id;
    std::int32_t version;
    std::int32_t checksum;
    std::int32_t num_lods;
    std::int32_t num_lod_verts[8];
    std::int32_t num_fixups;
    std::int32_t fixup_table_start;
    std::int32_t vertex_data_start;
    std::int32_t tangent_data_start;
};
struct VvdFixup {
    std::int32_t lod;
    std::int32_t source_vertex_id;
    std::int32_t num_vertices;
};
struct VvdVertex {
    float weight[3];
    std::uint8_t bone[3];
    std::uint8_t num_bones;
    float pos[3];
    float norm[3];
    float uv[2];
};
static_assert(sizeof(VvdVertex) == 48);
struct VtxFileHeader {
    std::int32_t version;
    std::int32_t vert_cache_size;
    std::uint16_t max_bones_per_strip;
    std::uint16_t max_bones_per_tri;
    std::int32_t max_bones_per_vert;
    std::int32_t checksum;
    std::int32_t num_lods;
    std::int32_t material_replacement_offset;
    std::int32_t num_body_parts;
    std::int32_t body_part_offset;
};
struct VtxBodyPartHeader {
    std::int32_t num_models;
    std::int32_t model_offset;
};
struct VtxModelHeader {
    std::int32_t num_lods;
    std::int32_t lod_offset;
};
struct VtxModelLodHeader {
    std::int32_t num_meshes;
    std::int32_t mesh_offset;
    float switch_point;
};
struct VtxMeshHeader {
    std::int32_t num_strip_groups;
    std::int32_t strip_group_offset;
    std::uint8_t flags;
};
struct VtxStripGroupHeader {
    std::int32_t num_verts;
    std::int32_t vert_offset;
    std::int32_t num_indices;
    std::int32_t index_offset;
    std::int32_t num_strips;
    std::int32_t strip_offset;
    std::uint8_t flags;
};
struct VtxStripHeader {
    std::int32_t num_indices;
    std::int32_t index_offset;
    std::int32_t num_verts;
    std::int32_t vert_offset;
    std::int16_t num_bones;
    std::uint8_t flags;
    std::int32_t num_bone_state_changes;
    std::int32_t bone_state_change_offset;
};
struct VtxVertex {
    std::uint8_t bone_weight_index[3];
    std::uint8_t num_bones;
    std::uint16_t orig_mesh_vert_id;
    std::int8_t bone_id[3];
};
#pragma pack(pop)

bool load_real_csgo_ct_model(PreviewRenderContext& c) noexcept {
    if (c.real_model_attempted)
        return c.real_model_loaded;
    c.real_model_attempted = true;

    void* base_fs = acquire_base_filesystem();
    if (!base_fs)
        return false;

    static constexpr std::array<const char*, 4> kBases{
        "models/player/custom_player/legacy/ctm_sas",
        "models/player/custom_player/legacy/ctm_fbi",
        "models/player/custom_player/legacy/ctm_idf",
        "models/player/custom_player/legacy/ctm_st6",
    };

    std::vector<std::byte> mdl_bytes;
    std::vector<std::byte> vvd_bytes;
    std::vector<std::byte> vtx_bytes;
    for (const char* base : kBases) {
        const std::string mdl_path = std::string(base) + ".mdl";
        const std::string vvd_path = std::string(base) + ".vvd";
        const std::string vtx_path = std::string(base) + ".dx90.vtx";
        if (read_game_file(base_fs, mdl_path.c_str(), mdl_bytes) &&
            read_game_file(base_fs, vvd_path.c_str(), vvd_bytes) &&
            read_game_file(base_fs, vtx_path.c_str(), vtx_bytes)) {
            break;
        }
        mdl_bytes.clear();
        vvd_bytes.clear();
        vtx_bytes.clear();
    }
    if (mdl_bytes.empty() || vvd_bytes.empty() || vtx_bytes.empty())
        return false;

    VvdHeader vvd_hdr{};
    if (!read_pod(vvd_bytes, 0, vvd_hdr) || vvd_hdr.id != 0x56534449) // "IDSV"
        return false;

    std::vector<VvdVertex> vvd_verts;
    if (vvd_hdr.num_fixups > 0) {
        for (std::int32_t i = 0; i < vvd_hdr.num_fixups; ++i) {
            VvdFixup fx{};
            if (!read_pod(vvd_bytes, static_cast<std::size_t>(vvd_hdr.fixup_table_start) +
                                         static_cast<std::size_t>(i) * sizeof(VvdFixup),
                          fx))
                break;
            if (fx.lod >= 0) {
                const std::size_t base_off = static_cast<std::size_t>(vvd_hdr.vertex_data_start) +
                                             static_cast<std::size_t>(fx.source_vertex_id) * sizeof(VvdVertex);
                for (std::int32_t k = 0; k < fx.num_vertices; ++k) {
                    VvdVertex v{};
                    if (read_pod(vvd_bytes, base_off + static_cast<std::size_t>(k) * sizeof(VvdVertex), v))
                        vvd_verts.push_back(v);
                }
            }
        }
    } else {
        const std::int32_t count = vvd_hdr.num_lod_verts[0];
        vvd_verts.reserve(static_cast<std::size_t>(std::max<std::int32_t>(0, count)));
        for (std::int32_t k = 0; k < count; ++k) {
            VvdVertex v{};
            if (read_pod(vvd_bytes, static_cast<std::size_t>(vvd_hdr.vertex_data_start) +
                                        static_cast<std::size_t>(k) * sizeof(VvdVertex),
                         v))
                vvd_verts.push_back(v);
        }
    }
    if (vvd_verts.empty())
        return false;

    VtxFileHeader vtx_hdr{};
    if (!read_pod(vtx_bytes, 0, vtx_hdr) || vtx_hdr.num_body_parts <= 0)
        return false;

    std::int32_t mdl_num_bp = 0;
    std::int32_t mdl_bp_idx = 0;
    if (!read_pod(mdl_bytes, 0xE8, mdl_num_bp) || !read_pod(mdl_bytes, 0xEC, mdl_bp_idx))
        return false;

    const std::int32_t bp_count = std::min(mdl_num_bp, vtx_hdr.num_body_parts);
    float min_z = 1e9f;
    float max_z = -1e9f;

    for (std::int32_t bp = 0; bp < bp_count; ++bp) {
        const std::size_t vtx_bp_off = static_cast<std::size_t>(vtx_hdr.body_part_offset) +
                                       static_cast<std::size_t>(bp) * sizeof(VtxBodyPartHeader);
        VtxBodyPartHeader vtx_bp{};
        if (!read_pod(vtx_bytes, vtx_bp_off, vtx_bp))
            continue;

        const std::size_t mdl_bp_off = static_cast<std::size_t>(mdl_bp_idx) +
                                       static_cast<std::size_t>(bp) * 16u;
        std::int32_t mdl_num_models = 0;
        std::int32_t mdl_model_idx = 0;
        if (!read_pod(mdl_bytes, mdl_bp_off + 4, mdl_num_models) ||
            !read_pod(mdl_bytes, mdl_bp_off + 12, mdl_model_idx))
            continue;

        const std::int32_t m_count = std::min(mdl_num_models, vtx_bp.num_models);
        if (m_count <= 0)
            continue;

        // Use primary model variant (index 0) per bodypart
        for (std::int32_t m = 0; m < 1; ++m) {
            const std::size_t vtx_m_off = vtx_bp_off + static_cast<std::size_t>(vtx_bp.model_offset) +
                                          static_cast<std::size_t>(m) * sizeof(VtxModelHeader);
            VtxModelHeader vtx_m{};
            if (!read_pod(vtx_bytes, vtx_m_off, vtx_m) || vtx_m.num_lods <= 0)
                continue;

            const std::size_t mdl_m_off = mdl_bp_off + static_cast<std::size_t>(mdl_model_idx) +
                                          static_cast<std::size_t>(m) * 148u;
            std::int32_t mdl_num_meshes = 0;
            std::int32_t mdl_mesh_idx = 0;
            std::int32_t mdl_vert_idx = 0;
            if (!read_pod(mdl_bytes, mdl_m_off + 0x48, mdl_num_meshes) ||
                !read_pod(mdl_bytes, mdl_m_off + 0x4C, mdl_mesh_idx) ||
                !read_pod(mdl_bytes, mdl_m_off + 0x54, mdl_vert_idx))
                continue;
            const std::int32_t model_vert_base = mdl_vert_idx / static_cast<std::int32_t>(sizeof(VvdVertex));

            const std::size_t vtx_lod_off = vtx_m_off + static_cast<std::size_t>(vtx_m.lod_offset);
            VtxModelLodHeader vtx_lod{};
            if (!read_pod(vtx_bytes, vtx_lod_off, vtx_lod))
                continue;

            const std::int32_t mesh_count = std::min(mdl_num_meshes, vtx_lod.num_meshes);
            for (std::int32_t me = 0; me < mesh_count; ++me) {
                const std::size_t vtx_mesh_off = vtx_lod_off +
                                                 static_cast<std::size_t>(vtx_lod.mesh_offset) +
                                                 static_cast<std::size_t>(me) * sizeof(VtxMeshHeader);
                VtxMeshHeader vtx_mesh{};
                if (!read_pod(vtx_bytes, vtx_mesh_off, vtx_mesh))
                    continue;

                const std::size_t mdl_mesh_off = mdl_m_off + static_cast<std::size_t>(mdl_mesh_idx) +
                                                 static_cast<std::size_t>(me) * 116u;
                std::int32_t mesh_material = 0;
                std::int32_t mesh_vert_offset = 0;
                if (!read_pod(mdl_bytes, mdl_mesh_off + 0x00, mesh_material) ||
                    !read_pod(mdl_bytes, mdl_mesh_off + 0x0C, mesh_vert_offset))
                    continue;

                const std::uint32_t batch_start_index =
                    static_cast<std::uint32_t>(c.real_indices.size());

                const std::size_t sg_base = vtx_mesh_off +
                                            static_cast<std::size_t>(vtx_mesh.strip_group_offset);
                // Detect CS:GO StripGroupHeader_t stride (25 or 33 bytes)
                VtxStripGroupHeader first_sg{};
                std::size_t sg_stride = sizeof(VtxStripGroupHeader);
                if (vtx_mesh.num_strip_groups > 0 && read_pod(vtx_bytes, sg_base, first_sg)) {
                    if (first_sg.vert_offset >= 33 &&
                        (first_sg.vert_offset - vtx_mesh.num_strip_groups * 33) >= 0) {
                        sg_stride = 33;
                    }
                }

                for (std::int32_t sg = 0; sg < vtx_mesh.num_strip_groups; ++sg) {
                    const std::size_t sg_off = sg_base + static_cast<std::size_t>(sg) * sg_stride;
                    VtxStripGroupHeader sg_hdr{};
                    if (!read_pod(vtx_bytes, sg_off, sg_hdr) || sg_hdr.num_verts <= 0 ||
                        sg_hdr.num_indices <= 0)
                        continue;

                    const std::uint32_t base_out_vert =
                        static_cast<std::uint32_t>(c.real_vertices.size());
                    if (base_out_vert + static_cast<std::uint32_t>(sg_hdr.num_verts) > 65500u)
                        break;

                    for (std::int32_t vi = 0; vi < sg_hdr.num_verts; ++vi) {
                        VtxVertex vv{};
                        const std::size_t vv_off = sg_off + static_cast<std::size_t>(sg_hdr.vert_offset) +
                                                   static_cast<std::size_t>(vi) * sizeof(VtxVertex);
                        if (!read_pod(vtx_bytes, vv_off, vv))
                            break;
                        const std::int32_t vvd_idx =
                            model_vert_base + mesh_vert_offset + static_cast<std::int32_t>(vv.orig_mesh_vert_id);
                        Vertex3D out_v{};
                        if (vvd_idx >= 0 && static_cast<std::size_t>(vvd_idx) < vvd_verts.size()) {
                            const auto& src = vvd_verts[static_cast<std::size_t>(vvd_idx)];
                            // CS:GO .vvd bind pose: Y = up (feet->head), Z = forward, X = side
                            out_v.x = src.pos[0];
                            out_v.y = src.pos[1];
                            out_v.z = -src.pos[2];
                            out_v.nx = src.norm[0];
                            out_v.ny = src.norm[1];
                            out_v.nz = -src.norm[2];
                            out_v.u = src.uv[0];
                            out_v.v = src.uv[1];
                            min_z = std::min(min_z, out_v.y);
                            max_z = std::max(max_z, out_v.y);
                        }
                        out_v.color = 0xffffffffu;
                        c.real_vertices.push_back(out_v);
                    }

                    const std::size_t idx_base = sg_off + static_cast<std::size_t>(sg_hdr.index_offset);
                    for (std::int32_t ii = 0; ii + 2 < sg_hdr.num_indices; ii += 3) {
                        std::uint16_t i0 = 0, i1 = 0, i2 = 0;
                        if (read_pod(vtx_bytes, idx_base + static_cast<std::size_t>(ii) * 2u, i0) &&
                            read_pod(vtx_bytes, idx_base + static_cast<std::size_t>(ii + 1) * 2u, i1) &&
                            read_pod(vtx_bytes, idx_base + static_cast<std::size_t>(ii + 2) * 2u, i2)) {
                            c.real_indices.push_back(static_cast<std::uint16_t>(base_out_vert + i0));
                            c.real_indices.push_back(static_cast<std::uint16_t>(base_out_vert + i1));
                            c.real_indices.push_back(static_cast<std::uint16_t>(base_out_vert + i2));
                        }
                    }
                }
                const std::uint32_t added_indices =
                    static_cast<std::uint32_t>(c.real_indices.size()) - batch_start_index;
                if (added_indices >= 3) {
                    c.real_batches.push_back({mesh_material, batch_start_index, added_indices / 3u});
                }
            }
        }
    }

    if (c.real_vertices.empty() || c.real_indices.empty() || max_z <= min_z) {
        c.real_vertices.clear();
        c.real_indices.clear();
        return false;
    }

    // Normalize real CS:GO model height to [0.0 .. 1.68] and center X/Z in preview space
    float min_x = 1e9f, max_x = -1e9f;
    float min_pz = 1e9f, max_pz = -1e9f;
    for (const auto& v : c.real_vertices) {
        min_x = std::min(min_x, v.x);
        max_x = std::max(max_x, v.x);
        min_pz = std::min(min_pz, v.z);
        max_pz = std::max(max_pz, v.z);
    }
    const float cx_off = (min_x + max_x) * 0.5f;
    const float cz_off = (min_pz + max_pz) * 0.5f;
    const float inv_h = 1.68f / (max_z - min_z);
    for (auto& v : c.real_vertices) {
        v.x = (v.x - cx_off) * inv_h;
        v.y = (v.y - min_z) * inv_h;
        v.z = (v.z - cz_off) * inv_h;
    }
    // Collect per-material texture names & cdtexture dirs from .mdl
    c.mdl_cd_dirs.clear();
    c.mdl_tex_names.clear();
    std::int32_t num_tex = 0, tex_idx = 0, num_cd = 0, cd_idx = 0;
    if (read_pod(mdl_bytes, 0xCC, num_tex) && read_pod(mdl_bytes, 0xD0, tex_idx) &&
        read_pod(mdl_bytes, 0xD4, num_cd) && read_pod(mdl_bytes, 0xD8, cd_idx)) {
        auto read_cstr = [&](std::size_t off) -> std::string {
            std::string s;
            while (off < mdl_bytes.size()) {
                const char ch = static_cast<char>(mdl_bytes[off++]);
                if (ch == '\0')
                    break;
                s.push_back(ch == '\\' ? '/' : ch);
            }
            return s;
        };
        for (std::int32_t i = 0; i < std::min<std::int32_t>(num_cd, 8); ++i) {
            std::int32_t dir_off = 0;
            if (read_pod(mdl_bytes, static_cast<std::size_t>(cd_idx) + static_cast<std::size_t>(i) * 4u,
                         dir_off) &&
                dir_off > 0) {
                std::string d = read_cstr(static_cast<std::size_t>(dir_off));
                if (!d.empty() && d.back() != '/')
                    d.push_back('/');
                c.mdl_cd_dirs.push_back(std::move(d));
            }
        }
        for (std::int32_t i = 0; i < std::min<std::int32_t>(num_tex, 32); ++i) {
            const std::size_t t_off = static_cast<std::size_t>(tex_idx) + static_cast<std::size_t>(i) * 64u;
            std::int32_t name_off = 0;
            std::string name;
            if (read_pod(mdl_bytes, t_off, name_off))
                name = read_cstr(t_off + static_cast<std::size_t>(name_off));
            c.mdl_tex_names.push_back(std::move(name));
        }
    }

    c.real_min_z = 0.0f;
    c.real_max_z = 1.68f;
    c.real_model_loaded = true;
    return true;
}

IDirect3DTexture9* load_vtf_by_material_name(void* base_fs, IDirect3DDevice9* device,
                                             const std::vector<std::string>& dirs,
                                             const std::string& mat_name) noexcept {
    if (!base_fs || !device || mat_name.empty())
        return nullptr;

    std::vector<std::byte> vtf;
    auto try_load_vtf = [&](const std::string& p) -> bool {
        vtf.clear();
        return read_game_file(base_fs, p.c_str(), vtf) && vtf.size() > 64;
    };

    for (const auto& d : dirs) {
        const std::string vmt_path = "materials/" + d + mat_name + ".vmt";
        std::vector<std::byte> vmt_bytes;
        if (read_game_file(base_fs, vmt_path.c_str(), vmt_bytes) && !vmt_bytes.empty()) {
            std::string vmt(reinterpret_cast<const char*>(vmt_bytes.data()), vmt_bytes.size());
            std::string lower = vmt;
            for (char& ch : lower)
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            const auto pos = lower.find("$basetexture");
            if (pos != std::string::npos) {
                std::size_t p = pos + 12;
                while (p < vmt.size() && (vmt[p] == ' ' || vmt[p] == '\t' || vmt[p] == '"'))
                    ++p;
                std::size_t end = p;
                while (end < vmt.size() && vmt[end] != '"' && vmt[end] != '\r' &&
                       vmt[end] != '\n' && vmt[end] != ' ' && vmt[end] != '\t') {
                    ++end;
                }
                if (end > p) {
                    std::string tex_rel = vmt.substr(p, end - p);
                    for (char& ch : tex_rel)
                        if (ch == '\\')
                            ch = '/';
                    if (try_load_vtf("materials/" + tex_rel + ".vtf"))
                        break;
                }
            }
        }
        if (try_load_vtf("materials/" + d + mat_name + ".vtf"))
            break;
        vtf.clear();
    }
    if (vtf.size() <= 64)
        return nullptr;

    std::uint32_t sig = 0;
    std::uint16_t w = 0, h = 0;
    std::int32_t fmt = -1;
    if (!read_pod(vtf, 0, sig) || sig != 0x00465456u ||
        !read_pod(vtf, 0x10, w) || !read_pod(vtf, 0x12, h) || !read_pod(vtf, 0x34, fmt) ||
        w == 0 || h == 0 || w > 4096 || h > 4096) {
        return nullptr;
    }

    D3DFORMAT d3d_fmt = D3DFMT_UNKNOWN;
    std::size_t mip0_bytes = 0;
    if (fmt == 13 || fmt == 20) {
        d3d_fmt = D3DFMT_DXT1;
        mip0_bytes = static_cast<std::size_t>(std::max(1, (w + 3) / 4)) *
                     static_cast<std::size_t>(std::max(1, (h + 3) / 4)) * 8u;
    } else if (fmt == 14 || fmt == 15) {
        d3d_fmt = (fmt == 14) ? D3DFMT_DXT3 : D3DFMT_DXT5;
        mip0_bytes = static_cast<std::size_t>(std::max(1, (w + 3) / 4)) *
                     static_cast<std::size_t>(std::max(1, (h + 3) / 4)) * 16u;
    } else if (fmt == 0 || fmt == 12) {
        d3d_fmt = D3DFMT_A8R8G8B8;
        mip0_bytes = static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u;
    } else {
        return nullptr;
    }
    if (mip0_bytes == 0 || mip0_bytes > vtf.size())
        return nullptr;
    const std::size_t src_off = vtf.size() - mip0_bytes;

    IDirect3DTexture9* sys_tex = nullptr;
    if (FAILED(device->CreateTexture(w, h, 1, 0, d3d_fmt, D3DPOOL_SYSTEMMEM, &sys_tex, nullptr)) ||
        !sys_tex) {
        return nullptr;
    }

    IDirect3DTexture9* result = nullptr;
    D3DLOCKED_RECT lr{};
    if (SUCCEEDED(sys_tex->LockRect(0, &lr, nullptr, 0)) && lr.pBits) {
        const auto* src = vtf.data() + src_off;
        auto* dst = static_cast<std::byte*>(lr.pBits);
        if (d3d_fmt == D3DFMT_DXT1 || d3d_fmt == D3DFMT_DXT3 || d3d_fmt == D3DFMT_DXT5) {
            const std::size_t blocks_y = static_cast<std::size_t>(std::max(1, (h + 3) / 4));
            const std::size_t row_bytes = mip0_bytes / blocks_y;
            for (std::size_t y = 0; y < blocks_y; ++y) {
                std::memcpy(dst + y * static_cast<std::size_t>(lr.Pitch), src + y * row_bytes,
                            std::min(row_bytes, static_cast<std::size_t>(lr.Pitch)));
            }
        } else {
            const std::size_t row_bytes = static_cast<std::size_t>(w) * 4u;
            for (std::size_t y = 0; y < static_cast<std::size_t>(h); ++y) {
                auto* out_row = dst + y * static_cast<std::size_t>(lr.Pitch);
                const auto* in_row = src + y * row_bytes;
                if (fmt == 0) {
                    for (std::size_t x = 0; x < static_cast<std::size_t>(w); ++x) {
                        out_row[x * 4 + 0] = in_row[x * 4 + 2];
                        out_row[x * 4 + 1] = in_row[x * 4 + 1];
                        out_row[x * 4 + 2] = in_row[x * 4 + 0];
                        out_row[x * 4 + 3] = in_row[x * 4 + 3];
                    }
                } else {
                    std::memcpy(out_row, in_row, row_bytes);
                }
            }
        }
        sys_tex->UnlockRect(0);

        IDirect3DTexture9* gpu_tex = nullptr;
        if (SUCCEEDED(device->CreateTexture(w, h, 1, 0, d3d_fmt, D3DPOOL_DEFAULT, &gpu_tex,
                                            nullptr)) &&
            gpu_tex) {
            if (SUCCEEDED(device->UpdateTexture(sys_tex, gpu_tex))) {
                result = gpu_tex;
            } else {
                gpu_tex->Release();
            }
        }
    }
    sys_tex->Release();
    return result;
}

void ensure_real_vtf_texture(PreviewRenderContext& c, IDirect3DDevice9* device) noexcept {
    if (c.diffuse_attempted || !device)
        return;
    c.diffuse_attempted = true;

    void* base_fs = acquire_base_filesystem();
    if (!base_fs)
        return;

    c.material_textures.resize(c.mdl_tex_names.size(), nullptr);
    for (std::size_t i = 0; i < c.mdl_tex_names.size(); ++i) {
        c.material_textures[i] =
            load_vtf_by_material_name(base_fs, device, c.mdl_cd_dirs, c.mdl_tex_names[i]);
    }
}

IDirect3DTexture9* render_esp_preview_model(IDirect3DDevice9* device) noexcept {
    auto& c = ctx();
    std::lock_guard<std::mutex> lock(c.mutex);
    if (!c.config.active)
        return c.rt_texture;
    if (!ensure_surfaces(c, device))
        return nullptr;

    IDirect3DStateBlock9* prev_state = nullptr;
    if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &prev_state)) || !prev_state)
        return c.rt_texture;

    const bool use_real_model = load_real_csgo_ct_model(c);
    if (use_real_model)
        ensure_real_vtf_texture(c, device);

    IDirect3DSurface9* prev_rt = nullptr;
    IDirect3DSurface9* prev_ds = nullptr;
    device->GetRenderTarget(0, &prev_rt);
    device->GetDepthStencilSurface(&prev_ds);

    if (SUCCEEDED(device->SetRenderTarget(0, c.rt_surface)) &&
        SUCCEEDED(device->SetDepthStencilSurface(c.depth_surface))) {
        const D3DVIEWPORT9 vp{0, 0, static_cast<DWORD>(kEspPreviewModelTexWidth),
                              static_cast<DWORD>(kEspPreviewModelTexHeight), 0.0f, 1.0f};
        device->SetViewport(&vp);
        device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, 0x00000000u, 1.0f, 0);

        const float t = static_cast<float>(GetTickCount64() % 3600000ULL) * 0.001f;
        const float yaw = std::sin(t * 0.65f) * 0.25f + c.config.yaw_offset;
        const D3DMATRIX world = mat_rot_y(yaw);
        const D3DMATRIX view = mat_look_at_lh({0.0f, 0.84f, -2.32f}, {0.0f, 0.84f, 0.0f}, {0.0f, 1.0f, 0.0f});
        const float aspect = static_cast<float>(kEspPreviewModelTexWidth) /
                             static_cast<float>(kEspPreviewModelTexHeight);
        const D3DMATRIX proj = mat_perspective_fov_lh(0.72f, aspect, 0.1f, 20.0f);

        device->SetTransform(D3DTS_WORLD, &world);
        device->SetTransform(D3DTS_VIEW, &view);
        device->SetTransform(D3DTS_PROJECTION, &proj);

        device->SetVertexShader(nullptr);
        device->SetPixelShader(nullptr);
        device->SetTexture(0, nullptr);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        device->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE);
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        device->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
        device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE,
                               D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN |
                                   D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA);
        device->SetRenderState(D3DRS_CLIPPING, TRUE);
        device->SetRenderState(D3DRS_COLORVERTEX, TRUE);
        device->SetRenderState(D3DRS_NORMALIZENORMALS, TRUE);
        device->SetFVF(kFvf3D);

        auto abgr_to_argb = [](std::uint32_t abgr) noexcept -> std::uint32_t {
            return (abgr & 0xff00ff00u) | ((abgr & 0xffu) << 16) | ((abgr >> 16) & 0xffu);
        };

        const auto setup_lighting = [&](bool chams_on, std::int32_t material_id,
                                        std::uint32_t secondary_abgr, bool glow_active,
                                        std::uint32_t glow_abgr) {
            if (chams_on && material_id == 1) {
                // Solid (flat unlit)
                device->SetRenderState(D3DRS_LIGHTING, FALSE);
                device->SetRenderState(D3DRS_SPECULARENABLE, FALSE);
                return;
            }

            device->SetRenderState(D3DRS_LIGHTING, TRUE);
            device->SetRenderState(D3DRS_DIFFUSEMATERIALSOURCE, D3DMCS_COLOR1);
            device->SetRenderState(D3DRS_AMBIENTMATERIALSOURCE, D3DMCS_COLOR1);

            const bool is_shaded = chams_on && material_id == 2;
            const bool is_metallic = chams_on && material_id == 3;
            const bool is_glow_mat = chams_on && (material_id == 4 || material_id == 5);

            device->SetRenderState(D3DRS_SPECULARENABLE, is_metallic ? TRUE : FALSE);
            device->SetRenderState(D3DRS_AMBIENT,
                                   is_shaded ? 0xff222428u
                                             : (is_metallic ? 0xff36383eu
                                                            : (chams_on ? 0xff46484eu : 0xff8c9096u)));

            D3DMATERIAL9 mat{};
            mat.Diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
            mat.Ambient = {1.0f, 1.0f, 1.0f, 1.0f};
            if (is_metallic) {
                mat.Specular = {0.85f, 0.85f, 0.90f, 1.0f};
                mat.Power = 24.0f;
            }
            device->SetMaterial(&mat);

            D3DLIGHT9 key_light{};
            key_light.Type = D3DLIGHT_DIRECTIONAL;
            key_light.Diffuse = is_shaded ? D3DCOLORVALUE{1.25f, 1.25f, 1.25f, 1.0f}
                                          : (chams_on ? D3DCOLORVALUE{1.0f, 1.0f, 1.0f, 1.0f}
                                                      : D3DCOLORVALUE{1.35f, 1.35f, 1.35f, 1.0f});
            if (is_metallic)
                key_light.Specular = {0.9f, 0.9f, 0.9f, 1.0f};
            key_light.Direction = {0.42f, -0.45f, 0.78f};
            device->SetLight(0, &key_light);
            device->LightEnable(0, TRUE);

            D3DLIGHT9 rim_light{};
            rim_light.Type = D3DLIGHT_DIRECTIONAL;
            if (is_glow_mat || is_metallic) {
                const auto sec = abgr_to_argb(secondary_abgr);
                rim_light.Diffuse = {
                    float((sec >> 16) & 0xffu) / 255.0f * 1.15f,
                    float((sec >> 8) & 0xffu) / 255.0f * 1.15f,
                    float(sec & 0xffu) / 255.0f * 1.15f,
                    1.0f};
            } else if (glow_active) {
                const auto gc = abgr_to_argb(glow_abgr);
                rim_light.Diffuse = {
                    float((gc >> 16) & 0xffu) / 255.0f,
                    float((gc >> 8) & 0xffu) / 255.0f,
                    float(gc & 0xffu) / 255.0f,
                    1.0f};
            } else {
                rim_light.Diffuse = {0.50f, 0.52f, 0.55f, 1.0f};
            }
            rim_light.Direction = {-0.7f, 0.25f, -0.65f};
            device->SetLight(1, &rim_light);
            device->LightEnable(1, TRUE);
        };

        const std::vector<Vertex3D>* draw_verts = nullptr;
        const std::vector<std::uint16_t>* draw_indices = nullptr;
        std::vector<Vertex3D> colored_real;

        auto prepare_real = [&](std::uint32_t argb_col, std::uint32_t alpha_override = 0xffu) {
            colored_real = c.real_vertices;
            const std::uint32_t solid = (argb_col & 0x00ffffffu) | ((alpha_override & 0xffu) << 24);
            for (auto& v : colored_real)
                v.color = solid;
            draw_verts = &colored_real;
            draw_indices = &c.real_indices;
        };

        const bool has_any_tex = std::any_of(c.material_textures.begin(), c.material_textures.end(),
                                             [](IDirect3DTexture9* t) { return t != nullptr; });
        const bool top_chams = c.config.chams_active && c.config.chams_material != 6;
        const bool top_textured = use_real_model && !top_chams && has_any_tex && !c.real_batches.empty();
        const std::uint32_t top_argb =
            top_chams ? abgr_to_argb(c.config.chams_primary)
                      : (top_textured ? 0xffffffffu : 0xff52555au);

        if (use_real_model) {
            prepare_real(top_argb,
                         (top_chams && c.config.chams_material == 5) ? 0x99u : 0xffu);
        } else {
            const MeshStyle top_style{
                top_chams,
                top_argb,
                abgr_to_argb(c.config.chams_secondary),
                c.config.glow_active,
                abgr_to_argb(c.config.glow_color),
                1.0f,
            };
            build_ct_operator_mesh(c.mesh, t, top_style);
            draw_verts = &c.mesh.vertices();
            draw_indices = &c.mesh.indices();
        }

        // Soft 3D glow silhouette pass when Glow is active or Glow/Bubble material is selected
        const bool want_glow_pass =
            c.config.glow_active || (top_chams && (c.config.chams_material == 4 || c.config.chams_material == 5));
        if (want_glow_pass && !draw_verts->empty() && !draw_indices->empty()) {
            std::vector<Vertex3D> glow_verts = *draw_verts;
            const std::uint32_t raw_glow =
                c.config.glow_active ? c.config.glow_color : c.config.chams_secondary;
            const std::uint32_t gcol = (abgr_to_argb(raw_glow) & 0x00ffffffu) | 0x88000000u;
            for (auto& v : glow_verts) {
                v.x += v.nx * 0.022f;
                v.y += v.ny * 0.022f;
                v.z += v.nz * 0.022f;
                v.color = gcol;
            }
            device->SetRenderState(D3DRS_LIGHTING, FALSE);
            device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
            device->DrawIndexedPrimitiveUP(
                D3DPT_TRIANGLELIST, 0,
                static_cast<UINT>(glow_verts.size()),
                static_cast<UINT>(draw_indices->size() / 3),
                draw_indices->data(), D3DFMT_INDEX16,
                glow_verts.data(), sizeof(Vertex3D));
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
            device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        }

        // Upper half (visible player chams)
        const int wall_y = kEspPreviewModelTexHeight / 2;
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
        const RECT top_rect{0, 0, kEspPreviewModelTexWidth, wall_y};
        device->SetScissorRect(&top_rect);
        if (top_chams && c.config.chams_material == 5) {
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        }
        auto draw_model_geometry = [&](bool textured) {
            if (textured) {
                device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
                device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
                device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
                device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
                device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
                for (const auto& batch : c.real_batches) {
                    IDirect3DTexture9* tex =
                        (batch.material_idx >= 0 &&
                         static_cast<std::size_t>(batch.material_idx) < c.material_textures.size())
                            ? c.material_textures[static_cast<std::size_t>(batch.material_idx)]
                            : nullptr;
                    device->SetTexture(0, tex);
                    if (!tex) {
                        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
                        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
                    } else {
                        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE2X);
                        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
                        device->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE);
                    }
                    device->DrawIndexedPrimitiveUP(
                        D3DPT_TRIANGLELIST, 0,
                        static_cast<UINT>(draw_verts->size()),
                        static_cast<UINT>(batch.prim_count),
                        draw_indices->data() + batch.start_index, D3DFMT_INDEX16,
                        draw_verts->data(), sizeof(Vertex3D));
                }
            } else {
                device->SetTexture(0, nullptr);
                device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
                device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
                device->DrawIndexedPrimitiveUP(
                    D3DPT_TRIANGLELIST, 0,
                    static_cast<UINT>(draw_verts->size()),
                    static_cast<UINT>(draw_indices->size() / 3),
                    draw_indices->data(), D3DFMT_INDEX16,
                    draw_verts->data(), sizeof(Vertex3D));
            }
        };

        setup_lighting(top_chams, c.config.chams_material, c.config.chams_secondary,
                       c.config.glow_active, c.config.glow_color);
        draw_model_geometry(top_textured);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);

        // Lower half (behind wall / XQZ chams or occluded dark neutral silhouette)
        const bool bot_chams = c.config.xqz_active && c.config.xqz_material != 6;
        const bool bot_textured = use_real_model && !bot_chams && has_any_tex && !c.real_batches.empty();
        const std::uint32_t bot_argb =
            bot_chams ? abgr_to_argb(c.config.xqz_color)
                      : (bot_textured ? 0xff707070u : 0xff1c1e21u);
        if (use_real_model) {
            prepare_real(bot_argb,
                         (bot_chams && c.config.xqz_material == 5) ? 0x99u : 0xffu);
        } else {
            const MeshStyle bottom_style{
                bot_chams,
                bot_argb,
                abgr_to_argb(c.config.chams_secondary),
                c.config.glow_active,
                abgr_to_argb(c.config.glow_color),
                0.35f,
            };
            build_ct_operator_mesh(c.mesh, t, bottom_style);
        }
        device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
        const RECT bottom_rect{0, wall_y, kEspPreviewModelTexWidth, kEspPreviewModelTexHeight};
        device->SetScissorRect(&bottom_rect);
        if (bot_chams && c.config.xqz_material == 5) {
            device->SetRenderState(D3DRS_ALPHABLENDENABLE, TRUE);
            device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
            device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
        }
        setup_lighting(bot_chams, c.config.xqz_material, c.config.chams_secondary,
                       c.config.glow_active, c.config.glow_color);
        draw_model_geometry(bot_textured);
        device->SetTexture(0, nullptr);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    }

    if (prev_rt) {
        device->SetRenderTarget(0, prev_rt);
        prev_rt->Release();
    }
    if (prev_ds) {
        device->SetDepthStencilSurface(prev_ds);
        prev_ds->Release();
    }
    prev_state->Apply();
    prev_state->Release();
    return c.rt_texture;
}

} // namespace skeet::hud
