#include "pixelzero/testing/widget_tester.hpp"
#include "ft2build.h"
#include "lucide_icons.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>

namespace pixelzero::testing {

SoftwareRenderer::SoftwareRenderer(uint32_t logical_width, uint32_t logical_height, float dpr)
    : logical_width_(logical_width),
      logical_height_(logical_height),
      dpr_(std::max(1.0f, dpr)),
      width_(std::max<uint32_t>(1, static_cast<uint32_t>(std::round(logical_width * std::max(1.0f, dpr))))),
      height_(std::max<uint32_t>(1, static_cast<uint32_t>(std::round(logical_height * std::max(1.0f, dpr))))),
      rgba_(static_cast<size_t>(width_) * height_ * 4, 255) {
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib) == 0) {
        ft_lib_ = lib;
        static const FT_Byte kStub[4] = {'C','H','F','T'};
        FT_Face reg = nullptr, bold = nullptr;
        if (FT_New_Memory_Face(lib, kStub, 4, 0, &reg) == 0) ft_regular_ = reg;
        if (FT_New_Memory_Face(lib, kStub, 4, 1, &bold) == 0) ft_bold_ = bold;
    }
}

SoftwareRenderer::~SoftwareRenderer() {
    if (ft_regular_) FT_Done_Face(static_cast<FT_Face>(ft_regular_));
    if (ft_bold_) FT_Done_Face(static_cast<FT_Face>(ft_bold_));
    if (ft_lib_) FT_Done_FreeType(static_cast<FT_Library>(ft_lib_));
}

void SoftwareRenderer::blend_pixel(int x, int y, Color src, float alpha_mul) {
    if (x < 0 || y < 0 || x >= static_cast<int>(width_) || y >= static_cast<int>(height_)) return;
    if (!active_clip_.empty()) {
        if (x < static_cast<int>(active_clip_.x) || y < static_cast<int>(active_clip_.y) ||
            x >= static_cast<int>(active_clip_.right()) || y >= static_cast<int>(active_clip_.bottom())) {
            return;
        }
    }
    float a = (static_cast<float>(src.a) / 255.0f) * std::clamp(alpha_mul, 0.0f, 1.0f);
    if (a <= 0.0f) return;
    size_t idx = (static_cast<size_t>(y) * width_ + static_cast<size_t>(x)) * 4;
    if (a >= 0.999f) {
        rgba_[idx + 0] = src.r;
        rgba_[idx + 1] = src.g;
        rgba_[idx + 2] = src.b;
        rgba_[idx + 3] = 255;
        return;
    }
    float inv = 1.0f - a;
    rgba_[idx + 0] = static_cast<uint8_t>(std::clamp(src.r * a + rgba_[idx + 0] * inv, 0.0f, 255.0f));
    rgba_[idx + 1] = static_cast<uint8_t>(std::clamp(src.g * a + rgba_[idx + 1] * inv, 0.0f, 255.0f));
    rgba_[idx + 2] = static_cast<uint8_t>(std::clamp(src.b * a + rgba_[idx + 2] * inv, 0.0f, 255.0f));
    rgba_[idx + 3] = 255;
}

// Exact Apple iOS 26/27 continuous squircle SDF (pill capsules stay circular; cards use l^3.2 curvature)
static float sd_rounded_box(float px, float py, float bx, float by, float r) {
    float radius = std::min(r, std::min(bx, by));
    if (radius <= 0.01f) {
        float dx = std::abs(px) - bx;
        float dy = std::abs(py) - by;
        return std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f);
    }
    float qx = std::abs(px) - bx + radius;
    float qy = std::abs(py) - by + radius;
    float mx = std::max(qx, 0.0f);
    float my = std::max(qy, 0.0f);
    bool is_pill = radius >= std::min(bx, by) * 0.96f;
    float corner_d = is_pill
        ? std::hypot(mx, my)
        : std::pow(std::pow(mx, 3.2f) + std::pow(my, 3.2f) + 1e-6f, 1.0f / 3.2f);
    return corner_d + std::min(std::max(qx, qy), 0.0f) - radius;
}

static void sd_rounded_normal(float px, float py, float bx, float by, float r, float& nx, float& ny) {
    float qx = std::abs(px) - bx + r;
    float qy = std::abs(py) - by + r;
    if (qx > 0.0f && qy > 0.0f) {
        float len = std::max(1e-5f, std::hypot(qx, qy));
        nx = qx / len;
        ny = qy / len;
    } else if (qx > qy) {
        nx = 1.0f; ny = 0.0f;
    } else {
        nx = 0.0f; ny = 1.0f;
    }
    if (px < 0.0f) nx = -nx;
    if (py < 0.0f) ny = -ny;
}

static float sd_segment(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay;
    float bax = bx - ax, bay = by - ay;
    float denom = bax * bax + bay * bay;
    float h = denom > 1e-6f ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    return std::hypot(pax - bax * h, pay - bay * h);
}

void SoftwareRenderer::draw_vector_icon(const Rect& r, uint16_t icon_id, float stroke_width, Color color, float opacity) {
    auto prims = vendor::lucide::get_primitives(static_cast<vendor::lucide::LucideId>(icon_id));
    if (prims.empty() || r.empty()) return;

    int x0 = std::max(0, static_cast<int>(std::floor(r.x - 2.0f)));
    int y0 = std::max(0, static_cast<int>(std::floor(r.y - 2.0f)));
    int x1 = std::min(static_cast<int>(width_), static_cast<int>(std::ceil(r.right() + 2.0f)));
    int y1 = std::min(static_cast<int>(height_), static_cast<int>(std::ceil(r.bottom() + 2.0f)));

    float sx = r.w / 24.0f;
    float sy = r.h / 24.0f;
    float half_stroke = std::max(0.5f, stroke_width * 0.5f * std::min(sx, sy));

    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            float px = static_cast<float>(x) + 0.5f;
            float py = static_cast<float>(y) + 0.5f;
            float min_d = 1e9f;

            for (const auto& p : prims) {
                float d = 1e9f;
                if (p.kind == vendor::lucide::PrimitiveKind::Line) {
                    d = sd_segment(px, py, r.x + p.x1 * sx, r.y + p.y1 * sy, r.x + p.x2 * sx, r.y + p.y2 * sy) - half_stroke;
                } else if (p.kind == vendor::lucide::PrimitiveKind::Circle) {
                    float cx = r.x + p.x1 * sx;
                    float cy = r.y + p.y1 * sy;
                    float rad = p.x2 * std::min(sx, sy);
                    d = std::abs(std::hypot(px - cx, py - cy) - rad) - half_stroke;
                } else if (p.kind == vendor::lucide::PrimitiveKind::RoundedRect) {
                    float cx = r.x + (p.x1 + p.x2 * 0.5f) * sx;
                    float cy = r.y + (p.y1 + p.y2 * 0.5f) * sy;
                    float bx = p.x2 * 0.5f * sx;
                    float by = p.y2 * 0.5f * sy;
                    float rad = p.r * std::min(sx, sy);
                    d = std::abs(sd_rounded_box(px - cx, py - cy, bx, by, rad)) - half_stroke;
                }
                min_d = std::min(min_d, d);
            }

            if (min_d <= 0.5f) {
                float cov = std::clamp(0.5f - min_d, 0.0f, 1.0f);
                blend_pixel(x, y, color, cov * opacity);
            }
        }
    }
}

void SoftwareRenderer::draw_rounded_rect(const Rect& r, float radius, Color fill, Color border, float border_w, float opacity,
                                         bool has_gradient, Color grad_end, float grad_angle_deg) {
    int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
    int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
    int x1 = std::min(static_cast<int>(width_), static_cast<int>(std::ceil(r.right())));
    int y1 = std::min(static_cast<int>(height_), static_cast<int>(std::ceil(r.bottom())));
    float cx = r.x + r.w * 0.5f;
    float cy = r.y + r.h * 0.5f;
    float rad = std::min(radius, std::min(r.w, r.h) * 0.5f);
    float ang = grad_angle_deg * (3.14159265f / 180.0f);
    float gx = std::cos(ang);
    float gy = std::sin(ang);

    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            float d = sd_rounded_box((x + 0.5f) - cx, (y + 0.5f) - cy, r.w * 0.5f, r.h * 0.5f, rad);
            if (d <= 0.5f) {
                float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (border_w > 0.0f && d > -border_w) {
                    blend_pixel(x, y, border, cov * opacity);
                } else {
                    Color c = fill;
                    if (has_gradient) {
                        float nx = ((x + 0.5f) - r.x) / std::max(1.0f, r.w) - 0.5f;
                        float ny = ((y + 0.5f) - r.y) / std::max(1.0f, r.h) - 0.5f;
                        float t = std::clamp(0.5f + nx * gx + ny * gy, 0.0f, 1.0f);
                        c = Color{
                            static_cast<uint8_t>(fill.r + (grad_end.r - fill.r) * t),
                            static_cast<uint8_t>(fill.g + (grad_end.g - fill.g) * t),
                            static_cast<uint8_t>(fill.b + (grad_end.b - fill.b) * t),
                            static_cast<uint8_t>(fill.a + (grad_end.a - fill.a) * t)
                        };
                    }
                    blend_pixel(x, y, c, cov * opacity);
                }
            }
        }
    }
}

void SoftwareRenderer::draw_liquid_glass(const Rect& r, float radius, const GlassStyle& glass, float opacity,
                                         Vec2 local_touch_pos, float local_touch_glow) {
    int x0 = std::max(0, static_cast<int>(std::floor(r.x)));
    int y0 = std::max(0, static_cast<int>(std::floor(r.y)));
    int x1 = std::min(static_cast<int>(width_), static_cast<int>(std::ceil(r.right())));
    int y1 = std::min(static_cast<int>(height_), static_cast<int>(std::ceil(r.bottom())));
    if (x0 >= x1 || y0 >= y1) return;

    // Copy backdrop for Liquid Glass optics (ported from liquid_glass.frag)
    std::vector<uint8_t> backdrop = rgba_;

    float cx = r.x + r.w * 0.5f;
    float cy = r.y + r.h * 0.5f;
    float half_w = std::max(1.0f, r.w * 0.5f);
    float half_h = std::max(1.0f, r.h * 0.5f);
    float rad = std::min(radius, std::min(half_w, half_h));
    float band = std::max(6.0f, glass.refraction.edge_refraction_width * dpr_);
    float bend = (glass.refraction.ior - 1.0f) * 14.0f * dpr_;
    float light_rad = glass.lighting.light_angle_deg * (3.14159265f / 180.0f);
    float ldx = std::cos(light_rad);
    float ldy = std::sin(light_rad);

    // 8-tap golden-angle Gaussian frost offsets (ported from liquid_glass.frag)
    static constexpr float kFrostOff[8][2] = {
        { 0.0645f,  0.3323f}, {-0.4516f, -0.1226f}, { 0.4507f, -0.1298f}, {-0.3146f,  0.7582f},
        {-0.3066f, -0.7990f}, { 0.7135f,  0.6439f}, {-0.9895f,  0.2453f}, { 0.5314f, -0.8933f}
    };
    float frost = (glass.mode == GlassMode::Clear) ? 0.0f : (glass.blur_radius * 0.25f * dpr_);

    auto sample_backdrop = [&](float sx, float sy, float& cr, float& cg, float& cb) {
        int ix = std::clamp(static_cast<int>(sx), 0, static_cast<int>(width_) - 1);
        int iy = std::clamp(static_cast<int>(sy), 0, static_cast<int>(height_) - 1);
        size_t si = (static_cast<size_t>(iy) * width_ + static_cast<size_t>(ix)) * 4;
        cr = backdrop[si]; cg = backdrop[si + 1]; cb = backdrop[si + 2];
    };

    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            float px = (x + 0.5f) - cx;
            float py = (y + 0.5f) - cy;
            float d = sd_rounded_box(px, py, half_w, half_h, rad);
            if (d > 0.75f) continue;

            float rim = std::clamp(1.0f + d / band, 0.0f, 1.0f);
            float sample_x = x + 0.5f;
            float sample_y = y + 0.5f;
            float nx = 0.0f, ny = 0.0f;
            if (rim > 0.0f) {
                sd_rounded_normal(px, py, half_w, half_h, rad, nx, ny);
                float slope = rim * rim * std::sqrt(rim);
                sample_x -= nx * bend * slope;
                sample_y -= ny * bend * slope;
            }

            float br = 0.0f, bg = 0.0f, bb = 0.0f;
            if (frost <= 0.25f) {
                sample_backdrop(sample_x, sample_y, br, bg, bb);
            } else {
                for (int k = 0; k < 8; ++k) {
                    float sr, sg, sb;
                    sample_backdrop(sample_x + kFrostOff[k][0] * frost, sample_y + kFrostOff[k][1] * frost, sr, sg, sb);
                    br += sr; bg += sg; bb += sb;
                }
                br *= 0.125f; bg *= 0.125f; bb *= 0.125f;
            }

            // Saturation boost
            float luma = 0.2126f * br + 0.7152f * bg + 0.0722f * bb;
            float sat = glass.backdrop_saturation;
            br = luma + (br - luma) * sat;
            bg = luma + (bg - luma) * sat;
            bb = luma + (bb - luma) * sat;

            // Directional + vertical Fresnel specular rim highlight (exact liquid_glass.frag formula)
            float spec = 0.0f;
            if (rim > 0.0f) {
                float directional = std::max(nx * ldx + ny * ldy, 0.0f);
                float opposite = std::max(-nx * ldx - ny * ldy, 0.0f) * 0.45f;
                float rim_catch = std::max(directional + opposite, ny * ny);
                auto smoothstep = [](float e0, float e1, float v) {
                    float tt = std::clamp((v - e0) / (e1 - e0), 0.0f, 1.0f);
                    return tt * tt * (3.0f - 2.0f * tt);
                };
                float edge_band = 0.72f * smoothstep(0.90f, 1.0f, rim) + 0.28f * smoothstep(0.65f, 1.0f, rim);
                spec = glass.lighting.specular_intensity * rim_catch * edge_band * 170.0f;
            }

            // Interactive press liquid bloom (STRICTLY localized to THIS glass element!)
            float t = std::clamp(glass.tint_opacity, 0.0f, 1.0f);
            float hairline = (d > -1.15f * dpr_) ? 36.0f : 0.0f;
            float bloom = 0.0f;
            if (local_touch_glow > 0.01f) {
                float tdx = (x + 0.5f) - local_touch_pos.x * dpr_;
                float tdy = (y + 0.5f) - local_touch_pos.y * dpr_;
                float span = std::max(1.0f, std::hypot(half_w, half_h));
                float nd = std::hypot(tdx, tdy) / span;
                bloom = local_touch_glow * (26.0f + 58.0f * std::exp(-nd * nd * 2.2f));
            }

            Color out{
                static_cast<uint8_t>(std::clamp((br * (1.0f - t) + glass.tint_color.r * t) * glass.lighting.brightness + spec + hairline + bloom, 0.0f, 255.0f)),
                static_cast<uint8_t>(std::clamp((bg * (1.0f - t) + glass.tint_color.g * t) * glass.lighting.brightness + spec + hairline + bloom, 0.0f, 255.0f)),
                static_cast<uint8_t>(std::clamp((bb * (1.0f - t) + glass.tint_color.b * t) * glass.lighting.brightness + spec + hairline + bloom, 0.0f, 255.0f)),
                255
            };
            float cov = std::clamp(0.75f - d, 0.0f, 1.0f);
            blend_pixel(x, y, out, cov * opacity);
        }
    }
}

void SoftwareRenderer::draw_circular_arc(const Rect& r, float progress, float stroke_width,
                                         Color active_color, Color track_color, float opacity) {
    if (r.empty()) return;
    int x0 = std::max(0, static_cast<int>(std::floor(r.x - 2.0f)));
    int y0 = std::max(0, static_cast<int>(std::floor(r.y - 2.0f)));
    int x1 = std::min(static_cast<int>(width_), static_cast<int>(std::ceil(r.right() + 2.0f)));
    int y1 = std::min(static_cast<int>(height_), static_cast<int>(std::ceil(r.bottom() + 2.0f)));

    float cx = r.x + r.w * 0.5f;
    float cy = r.y + r.h * 0.5f;
    float radius = std::min(r.w, r.h) * 0.5f - stroke_width * 0.5f - 1.0f;
    if (radius <= 1.0f) return;
    float half_w = stroke_width * 0.5f;
    float p = std::clamp(progress, 0.0f, 1.0f);
    constexpr float kTwoPi = 6.28318530718f;
    constexpr float kHalfPi = 1.57079632679f;

    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            float dx = (x + 0.5f) - cx;
            float dy = (y + 0.5f) - cy;
            float dist = std::hypot(dx, dy);
            float d_ring = std::abs(dist - radius) - half_w;
            if (d_ring > 0.75f) continue;
            float cov = std::clamp(0.75f - d_ring, 0.0f, 1.0f);

            // Angle starting from 12 o'clock (-pi/2) going clockwise in [0, 2*pi)
            float ang = std::atan2(dy, dx) + kHalfPi;
            if (ang < 0.0f) ang += kTwoPi;
            float frac = ang / kTwoPi;

            if (p > 0.0f && frac <= p) {
                blend_pixel(x, y, active_color, cov * opacity);
            } else {
                blend_pixel(x, y, track_color, cov * opacity);
            }
        }
    }
}

void SoftwareRenderer::render(const FrameSnapshot& snapshot) {
    clip_stack_.clear();
    active_clip_ = Rect{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_)};
    clip_stack_.push_back(active_clip_);
    // Clear framebuffer
    for (size_t i = 0; i < static_cast<size_t>(width_) * height_; ++i) {
        rgba_[i * 4 + 0] = snapshot.clear_color.r;
        rgba_[i * 4 + 1] = snapshot.clear_color.g;
        rgba_[i * 4 + 2] = snapshot.clear_color.b;
        rgba_[i * 4 + 3] = 255;
    }

    for (const auto& cmd : snapshot.commands) {
        Rect pr{cmd.bounds.x * dpr_, cmd.bounds.y * dpr_, cmd.bounds.w * dpr_, cmd.bounds.h * dpr_};
        switch (cmd.type) {
            case DrawCommandType::RoundedRect:
                draw_rounded_rect(pr, cmd.radii.tl * dpr_, cmd.fill_color, cmd.border_color, cmd.border_width * dpr_, cmd.opacity,
                                  cmd.has_gradient, cmd.gradient_end_color, cmd.gradient_angle_deg);
                break;
            case DrawCommandType::LiquidGlassPanel:
                draw_liquid_glass(pr, cmd.radii.tl * dpr_, cmd.glass, cmd.opacity, cmd.local_touch_pos, cmd.local_touch_glow);
                break;
            case DrawCommandType::GlyphRun: {
                FT_Face ft_face = static_cast<FT_Face>(cmd.font_bold && ft_bold_ ? ft_bold_ : ft_regular_);
                if (ft_face) {
                    uint32_t px_size = std::max<uint32_t>(8, static_cast<uint32_t>(std::round(cmd.font_size * dpr_)));
                    FT_Set_Pixel_Sizes(ft_face, 0, px_size);
                    float pen_x = pr.x;
                    float base_y = pr.y + static_cast<float>(ft_face->ascender);
                    for (const auto& g : cmd.glyphs) {
                        if (FT_Load_Char(ft_face, g.codepoint, FT_LOAD_RENDER) != 0) continue;
                        const auto& bm = ft_face->glyph->bitmap;
                        int gx0 = static_cast<int>(std::floor(pen_x + static_cast<float>(ft_face->glyph->bitmap_left)));
                        int gy0 = static_cast<int>(std::floor(base_y - static_cast<float>(ft_face->glyph->bitmap_top)));
                        for (unsigned int row = 0; row < bm.rows; ++row) {
                            for (unsigned int col = 0; col < bm.width; ++col) {
                                uint8_t a = bm.buffer[row * bm.width + col];
                                if (a > 0) {
                                    blend_pixel(gx0 + static_cast<int>(col),
                                                gy0 + static_cast<int>(row),
                                                cmd.fill_color,
                                                (static_cast<float>(a) / 255.0f) * cmd.opacity);
                                }
                            }
                        }
                        pen_x += static_cast<float>(ft_face->glyph->advance.x) / 64.0f;
                    }
                }
                break;
            }
            case DrawCommandType::VectorIcon:
                draw_vector_icon(pr, cmd.icon_id, cmd.stroke_width, cmd.fill_color, cmd.opacity);
                break;
            case DrawCommandType::CircularArc:
                draw_circular_arc(pr, cmd.progress, cmd.stroke_width * dpr_, cmd.fill_color, cmd.border_color, cmd.opacity);
                break;
            case DrawCommandType::PushClip:
                clip_stack_.push_back(active_clip_.intersect(pr));
                active_clip_ = clip_stack_.back();
                break;
            case DrawCommandType::PopClip:
                if (clip_stack_.size() > 1) clip_stack_.pop_back();
                active_clip_ = clip_stack_.back();
                break;
            default:
                break;
        }
    }
}

Color SoftwareRenderer::pixel_at(uint32_t x, uint32_t y) const noexcept {
    if (x >= width_ || y >= height_) return Color{};
    size_t i = (static_cast<size_t>(y) * width_ + x) * 4;
    return Color{rgba_[i], rgba_[i + 1], rgba_[i + 2], rgba_[i + 3]};
}

uint64_t SoftwareRenderer::framebuffer_hash() const noexcept {
    // FNV-1a 64-bit deterministic hash for golden screenshot assertions
    uint64_t h = 14695981039346656037ULL;
    for (uint8_t b : rgba_) {
        h ^= b;
        h *= 1099511628211ULL;
    }
    return h;
}

double SoftwareRenderer::diff_ratio(const SoftwareRenderer& other) const noexcept {
    if (width_ != other.width_ || height_ != other.height_) return 1.0;
    size_t total = static_cast<size_t>(width_) * height_;
    size_t diff = 0;
    for (size_t i = 0; i < total; ++i) {
        if (rgba_[i*4] != other.rgba_[i*4] || rgba_[i*4+1] != other.rgba_[i*4+1] || rgba_[i*4+2] != other.rgba_[i*4+2]) {
            ++diff;
        }
    }
    return total == 0 ? 0.0 : static_cast<double>(diff) / static_cast<double>(total);
}

Status SoftwareRenderer::write_ppm(const std::string& path) const {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return Status::Error(ErrorDomain::Internal, 1, "Failed to open PPM output path");
    out << "P6\n" << width_ << " " << height_ << "\n255\n";
    for (size_t i = 0; i < static_cast<size_t>(width_) * height_; ++i) {
        out.put(static_cast<char>(rgba_[i * 4 + 0]));
        out.put(static_cast<char>(rgba_[i * 4 + 1]));
        out.put(static_cast<char>(rgba_[i * 4 + 2]));
    }
    return Status::Ok();
}

} // namespace pixelzero::testing
