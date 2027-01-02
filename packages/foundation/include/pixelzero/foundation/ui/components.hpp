#pragma once

// PixelZero Component Library — Flutter-named APIs with Apple iOS 26/27 UIKit & SwiftUI Design Principles
// (Apple HIG Dynamic Type Scale, Concentric Radii, 4pt Spacing Grid, Spring Physics, Localized Liquid Glass)

#include "pixelzero/foundation/debug/profiler.hpp"
#include "pixelzero/foundation/ui/icons.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"
#include "pixelzero/foundation/video/video_player.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace pixelzero {

// Apple iOS 26/27 HIG Spacing Grid (4pt base)
namespace Spacing {
inline constexpr float xs  = 4.0f;
inline constexpr float sm  = 8.0f;
inline constexpr float md  = 12.0f;
inline constexpr float lg  = 16.0f;
inline constexpr float xl  = 20.0f;
inline constexpr float xxl = 24.0f;
} // namespace Spacing

// Apple iOS 26/27 Concentric Geometry Helpers
namespace Radius {
inline constexpr float sm    = 10.0f;
inline constexpr float md    = 16.0f;
inline constexpr float card  = 22.0f;
inline constexpr float sheet = 28.0f;
inline constexpr float pill  = 999.0f;

[[nodiscard]] constexpr float concentric(float outer_radius, float inset) noexcept {
    return std::max(6.0f, outer_radius - inset);
}
} // namespace Radius

// Semantic surfaces and text for grouped light and dark interfaces
struct UiKitPalette {
    bool is_dark = true;
    Color bg{};
    Color surface{};
    Color surface_secondary{};
    Color label{};
    Color label_secondary{};
    Color label_tertiary{};
    Color separator{};
    Color border{};

    // System semantic accents
    Color blue{};
    Color green{};
    Color orange{};
    Color red{};
    Color purple{};
    Color pink{};
    Color teal{};
    Color indigo{};

    static constexpr UiKitPalette dark() noexcept {
        return UiKitPalette{
            .is_dark           = true,
            .bg                = Color::from_rgb(0x10141D),
            .surface           = Color::from_rgb(0x1B2230),
            .surface_secondary = Color::from_rgb(0x2B3546),
            .label             = Color::from_rgb(0xF5F8FF),
            .label_secondary   = Color::from_rgb(0xC1CBDA),
            .label_tertiary    = Color::from_rgb(0xA0AEC1),
            .separator         = Color{255, 255, 255, 28},
            .border            = Color{255, 255, 255, 24},
            .blue              = Color::from_rgb(0x0A84FF),
            .green             = Color::from_rgb(0x30D158),
            .orange            = Color::from_rgb(0xFF9F0A),
            .red               = Color::from_rgb(0xFF453A),
            .purple            = Color::from_rgb(0xBF5AF2),
            .pink              = Color::from_rgb(0xFF375F),
            .teal              = Color::from_rgb(0x64D2FF),
            .indigo            = Color::from_rgb(0x5E5CE6)
        };
    }

    static constexpr UiKitPalette light() noexcept {
        return UiKitPalette{
            .is_dark           = false,
            .bg                = Color::from_rgb(0xF3F6FA),
            .surface           = Color::from_rgb(0xFFFFFF),
            .surface_secondary = Color::from_rgb(0xE3E9F1),
            .label             = Color::from_rgb(0x142136),
            .label_secondary   = Color::from_rgb(0x485A70),
            .label_tertiary    = Color::from_rgb(0x57677C),
            .separator         = Color{0, 0, 0, 22},
            .border            = Color{0, 0, 0, 16},
            .blue              = Color::from_rgb(0x007AFF),
            .green             = Color::from_rgb(0x34C759),
            .orange            = Color::from_rgb(0xFF9500),
            .red               = Color::from_rgb(0xFF3B30),
            .purple            = Color::from_rgb(0xAF52DE),
            .pink              = Color::from_rgb(0xFF2D55),
            .teal              = Color::from_rgb(0x32ADE6),
            .indigo            = Color::from_rgb(0x5856D6)
        };
    }

    static constexpr UiKitPalette for_mode(bool dark_mode) noexcept {
        return dark_mode ? dark() : light();
    }
};

// Apple iOS 26/27 Dynamic Type Hierarchy (Google Sans Regular / Bold)
namespace IosText {
inline Widget large_title(std::string s, Color c = Color::from_rgb(0xFFFFFF)) {
    return Text(std::move(s), {.font_size = 34.0f, .weight = FontWeight::Bold, .color = c});
}
inline Widget title1(std::string s, Color c = Color::from_rgb(0xFFFFFF)) {
    return Text(std::move(s), {.font_size = 28.0f, .weight = FontWeight::Bold, .color = c});
}
inline Widget title2(std::string s, Color c = Color::from_rgb(0xFFFFFF)) {
    return Text(std::move(s), {.font_size = 22.0f, .weight = FontWeight::Bold, .color = c});
}
inline Widget title3(std::string s, Color c = Color::from_rgb(0xFFFFFF)) {
    return Text(std::move(s), {.font_size = 20.0f, .weight = FontWeight::SemiBold, .color = c});
}
inline Widget headline(std::string s, Color c = Color::from_rgb(0xFFFFFF)) {
    return Text(std::move(s), {.font_size = 17.0f, .weight = FontWeight::SemiBold, .color = c});
}
inline Widget body(std::string s, Color c = Color::from_rgb(0xFFFFFF)) {
    return Text(std::move(s), {.font_size = 17.0f, .weight = FontWeight::Regular, .color = c});
}
inline Widget callout(std::string s, Color c = Color::from_rgb(0xFFFFFF)) {
    return Text(std::move(s), {.font_size = 16.0f, .weight = FontWeight::Regular, .color = c});
}
inline Widget subheadline(std::string s, Color c = Color::from_rgb(0xAEAEB2)) {
    return Text(std::move(s), {.font_size = 15.0f, .weight = FontWeight::Regular, .color = c});
}
inline Widget footnote(std::string s, Color c = Color::from_rgb(0x8E8E93)) {
    return Text(std::move(s), {.font_size = 13.0f, .weight = FontWeight::Regular, .color = c});
}
inline Widget caption(std::string s, Color c = Color::from_rgb(0x8E8E93)) {
    return Text(std::move(s), {.font_size = 12.0f, .weight = FontWeight::Medium, .color = c});
}
} // namespace IosText

// Default Optical Liquid Glass Presets (Apple UIKit UIGlassEffect)
namespace LiquidGlassPresets {
inline GlassStyle clear(bool is_dark = true) noexcept {
    return GlassStyle::clear(is_dark);
}
inline GlassStyle regular(bool is_dark = true) noexcept {
    return GlassStyle::regular(is_dark);
}
inline GlassStyle regular_dark() noexcept {
    return GlassStyle::regular(true);
}
inline GlassStyle frosted(bool is_dark = true) noexcept {
    return GlassStyle::frosted(6.0f, is_dark);
}
inline GlassStyle tinted_accent(Color accent, float opacity = 0.28f, bool is_dark = true) noexcept {
    return GlassStyle::tinted(accent, opacity, 2.2f, is_dark);
}
} // namespace LiquidGlassPresets

// ============================================================================
// 1. BUTTONS (Apple UIKit Capsule Hierarchy + Localized Liquid Glass Pills)
// ============================================================================

struct ActionButtonProps {
    std::string key{};
    std::string label{};
    IconData icon{};
    std::optional<float> width{};
    float height = 46.0f;
    Color accent = Color::from_rgb(0x0A84FF);
    bool is_dark = true;
    std::function<void()> on_tap{};
};

namespace component_detail {
// For opaque sRGB accents choose whichever of black and white has higher contrast.
inline Color on_accent(Color color) {
    auto linear = [](uint8_t channel) {
        const float x = channel / 255.0f;
        return x <= 0.04045f ? x / 12.92f : std::pow((x + 0.055f) / 1.055f, 2.4f);
    };
    const float luminance = 0.2126f * linear(color.r) + 0.7152f * linear(color.g) + 0.0722f * linear(color.b);
    return Color::from_rgb(luminance > 0.17913f ? 0x000000 : 0xFFFFFF);
}

inline Widget line(std::string text, float size, Color ink, FontWeight weight = FontWeight::Regular) {
    return Text(std::move(text), {.font_size = size, .weight = weight, .color = ink,
                                  .overflow = TextOverflow::Ellipsis, .max_lines = 1});
}

inline Widget row_label(std::string title, std::string subtitle, const UiKitPalette& pal) {
    auto label = line(std::move(title), 17.0f, pal.label, FontWeight::SemiBold);
    if (subtitle.empty()) return Expanded({.flex = 1.0f, .children = {std::move(label)}});
    return Expanded({.flex = 1.0f, .children = {Column({
        .gap = 3.0f,
        .cross_axis = CrossAxisAlignment::Stretch,
        .children = {std::move(label), line(std::move(subtitle), 14.0f, pal.label_secondary)}
    })}});
}
} // namespace component_detail

inline Widget FilledButton(ActionButtonProps p) {
    return Button({
        .key = std::move(p.key),
        .label = std::move(p.label),
        .icon = p.icon,
        .width = p.width,
        .height = p.height,
        .corner_radius = std::min(14.0f, p.height * 0.5f),
        .font_size = 16.0f,
        .weight = FontWeight::SemiBold,
        .color = p.accent,
        .text_color = component_detail::on_accent(p.accent),
        .on_tap = std::move(p.on_tap)
    });
}

inline Widget TintedButton(ActionButtonProps p) {
    return Button({
        .key = std::move(p.key),
        .label = std::move(p.label),
        .icon = p.icon,
        .width = p.width,
        .height = p.height,
        .corner_radius = std::min(14.0f, p.height * 0.5f),
        .font_size = 16.0f,
        .weight = FontWeight::SemiBold,
        .color = p.accent.with_alpha(p.is_dark ? 48 : 34),
        .text_color = p.accent,
        .on_tap = std::move(p.on_tap)
    });
}

inline Widget GrayButton(ActionButtonProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    return Button({
        .key = std::move(p.key),
        .label = std::move(p.label),
        .icon = p.icon,
        .width = p.width,
        .height = p.height,
        .corner_radius = std::min(14.0f, p.height * 0.5f),
        .font_size = 16.0f,
        .weight = FontWeight::SemiBold,
        .color = pal.surface_secondary,
        .text_color = pal.label,
        .on_tap = std::move(p.on_tap)
    });
}

inline Widget OutlineButton(ActionButtonProps p) {
    return Button({
        .key = std::move(p.key),
        .label = std::move(p.label),
        .icon = p.icon,
        .width = p.width,
        .height = p.height,
        .corner_radius = std::min(14.0f, p.height * 0.5f),
        .font_size = 16.0f,
        .weight = FontWeight::SemiBold,
        .color = Color{0, 0, 0, 0},
        .text_color = p.accent,
        .border_color = p.accent.with_alpha(190),
        .border_width = 1.4f,
        .on_tap = std::move(p.on_tap)
    });
}

struct GlassPillButtonProps {
    std::string key{};
    std::string label{};
    IconData icon{};
    std::optional<float> width{};
    float height = 44.0f;
    std::optional<Color> tint{};
    bool is_dark = true;
    std::function<void()> on_tap{};
};

inline Widget GlassPillButton(GlassPillButtonProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    GlassStyle g = GlassStyle::clear(p.is_dark);
    Color fg = p.tint.has_value() ? *p.tint : pal.label;
    return Button({
        .key = std::move(p.key),
        .label = std::move(p.label),
        .icon = p.icon,
        .width = p.width,
        .height = p.height,
        .corner_radius = p.height * 0.5f,
        .font_size = 15.0f,
        .weight = FontWeight::SemiBold,
        .text_color = fg,
        .border_color = p.tint.has_value() ? p.tint->with_alpha(150) : (p.is_dark ? Color{255, 255, 255, 58} : Color{0, 0, 0, 26}),
        .border_width = 0.95f,
        .glass = g,
        .on_tap = std::move(p.on_tap)
    });
}

// ============================================================================
// 2. LISTS & GROUPED SECTIONS (Apple UIKit .insetGrouped — No Glass-on-Glass)
// ============================================================================

struct ListTileProps {
    std::string key{};
    std::optional<IconData> leading_icon{};
    Color icon_bg = Color::from_rgb(0x0A84FF);
    std::string title{};
    std::string subtitle{};
    std::string trailing_text{};
    bool show_chevron = false;
    bool is_dark = true;
    std::optional<Widget> trailing{};
    std::function<void()> on_tap{};
};

inline Widget ListTile(ListTileProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    std::vector<Widget> row_kids;
    if (p.leading_icon.has_value()) {
        row_kids.push_back(Container({
            .width = 34.0f,
            .height = 34.0f,
            .corner_radius = 10.0f,
            .color = p.icon_bg,
            .children = {Center(Icon(*p.leading_icon, {.size = 18.0f, .color = component_detail::on_accent(p.icon_bg)}))}
        }));
    }
    row_kids.push_back(component_detail::row_label(std::move(p.title), std::move(p.subtitle), pal));
    if (!p.trailing_text.empty()) {
        row_kids.push_back(IosText::subheadline(std::move(p.trailing_text), pal.label_secondary));
    }
    if (p.trailing.has_value()) {
        row_kids.push_back(std::move(*p.trailing));
    } else if (p.show_chevron) {
        row_kids.push_back(Icon(Icons.chevron_right, {.size = 16.0f, .color = pal.label_tertiary}));
    }

    Widget content = Padding({
        .padding = EdgeInsets::symmetric(Spacing::lg, Spacing::md),
        .children = {
            Row({
                .gap = Spacing::md,
                .cross_axis = CrossAxisAlignment::Center,
                .children = std::move(row_kids)
            })
        }
    });
    if (p.on_tap) {
        Widget gd = GestureDetector(GestureCallbacks{.on_tap = std::move(p.on_tap)}, std::move(content), std::move(p.key));
        gd.jelly_press = true;
        return gd;
    }
    return content;
}

struct GroupedSectionProps {
    std::string key{};
    std::string header{};
    std::string footer{};
    bool is_dark = true;
    float divider_inset = 16.0f;
    std::optional<Color> background{};
    std::vector<Widget> children{};
};

inline Widget GroupedSection(GroupedSectionProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    std::vector<Widget> interleaved;
    for (size_t i = 0; i < p.children.size(); ++i) {
        interleaved.push_back(std::move(p.children[i]));
        if (i + 1 < p.children.size()) {
            interleaved.push_back(Padding({
                .padding = EdgeInsets{.left = p.divider_inset},
                .children = {Divider(pal.separator, 0.75f)}
            }));
        }
    }
    std::vector<Widget> col;
    if (!p.header.empty()) {
        col.push_back(Padding({
            .padding = EdgeInsets{.left = Spacing::lg, .bottom = 6.0f},
            .children = {component_detail::line(std::move(p.header), 13.0f, pal.label_secondary, FontWeight::SemiBold)}
        }));
    }
    col.push_back(Container({
        .key = std::move(p.key),
        .corner_radius = Radius::card,
        .border_width = 0.75f,
        .color = p.background.value_or(pal.surface),
        .border_color = pal.border,
        .children = {
            Column({
                .cross_axis = CrossAxisAlignment::Stretch,
                .children = std::move(interleaved)
            })
        }
    }));
    if (!p.footer.empty()) {
        col.push_back(Padding({
            .padding = EdgeInsets{.left = Spacing::lg, .top = 6.0f, .right = Spacing::lg},
            .children = {IosText::footnote(std::move(p.footer), pal.label_tertiary)}
        }));
    }
    return Column({
        .cross_axis = CrossAxisAlignment::Stretch,
        .children = std::move(col)
    });
}

// ============================================================================
// 3. CONTROLS & INPUTS (ToggleRow, CheckboxRow, RadioGroup, Stepper, Chips, SearchBar)
// ============================================================================

struct ToggleRowProps {
    std::string key{};
    std::string title{};
    std::string subtitle{};
    bool value = false;
    bool is_dark = true;
    std::function<void()> on_toggle{};
};

inline Widget ToggleRow(ToggleRowProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    return Padding({
        .padding = EdgeInsets::symmetric(Spacing::lg, 11.0f),
        .children = {
            Row({
                .gap = Spacing::md,
                .cross_axis = CrossAxisAlignment::Center,
                .children = {
                    component_detail::row_label(std::move(p.title), std::move(p.subtitle), pal),
                    Switch({.key = p.key, .value = p.value, .on_tap = std::move(p.on_toggle)})
                }
            })
        }
    });
}

struct CheckboxRowProps {
    std::string key{};
    std::string label{};
    bool checked = false;
    bool is_dark = true;
    std::function<void()> on_toggle{};
};

inline Widget CheckboxRow(CheckboxRowProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    auto cb = p.on_toggle;
    Widget row = Padding({
        .padding = EdgeInsets::symmetric(Spacing::lg, 11.0f),
        .children = {
            Row({
                .gap = Spacing::md,
                .cross_axis = CrossAxisAlignment::Center,
                .children = {
                    Checkbox({.key = p.key, .value = p.checked, .on_tap = cb}),
                    IosText::body(std::move(p.label), pal.label)
                }
            })
        }
    });
    return GestureDetector(GestureCallbacks{.on_tap = std::move(p.on_toggle)}, std::move(row));
}

struct RadioGroupProps {
    std::string key{};
    std::vector<std::string> options{};
    size_t selected_index = 0;
    Color accent = Color::from_rgb(0x0A84FF);
    bool is_dark = true;
    std::function<void(size_t)> on_select{};
};

inline Widget RadioGroup(RadioGroupProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    std::vector<Widget> rows;
    for (size_t i = 0; i < p.options.size(); ++i) {
        const bool sel = (i == p.selected_index);
        auto cb = p.on_select;
        std::vector<Widget> ring_kids;
        if (sel) {
            ring_kids.push_back(Center(Container({
                .width = 10.0f,
                .height = 10.0f,
                .corner_radius = 5.0f,
                .color = p.accent
            })));
        }
        Widget row = Padding({
            .padding = EdgeInsets::symmetric(Spacing::lg, 11.0f),
            .children = {
                Row({
                    .gap = Spacing::md,
                    .cross_axis = CrossAxisAlignment::Center,
                    .children = {
                        Container({
                            .width = 22.0f,
                            .height = 22.0f,
                            .corner_radius = 11.0f,
                            .border_width = sel ? 2.0f : 1.5f,
                            .color = Color{0, 0, 0, 0},
                            .border_color = sel ? p.accent : pal.label_tertiary,
                            .children = std::move(ring_kids)
                        }),
                        IosText::body(p.options[i], pal.label)
                    }
                })
            }
        });
        rows.push_back(GestureDetector(
            GestureCallbacks{.on_tap = [cb, i]() { if (cb) cb(i); }},
            std::move(row)
        ));
        if (i + 1 < p.options.size()) {
            rows.push_back(Padding({
                .padding = EdgeInsets{.left = 50.0f},
                .children = {Divider(pal.separator, 0.75f)}
            }));
        }
    }
    return Column({
        .key = std::move(p.key),
        .cross_axis = CrossAxisAlignment::Stretch,
        .children = std::move(rows)
    });
}

struct StepperProps {
    std::string key{};
    std::string label{};
    int value = 0;
    std::string unit{};
    bool is_dark = true;
    std::function<void()> on_decrement{};
    std::function<void()> on_increment{};
};

inline Widget Stepper(StepperProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    std::string readout = std::to_string(p.value) + (p.unit.empty() ? "" : (" " + p.unit));
    return Padding({
        .padding = EdgeInsets::symmetric(Spacing::lg, 10.0f),
        .children = {
            Row({
                .gap = Spacing::md,
                .cross_axis = CrossAxisAlignment::Center,
                .children = {
                    Column({
                        .gap = 1.0f,
                        .children = {
                            IosText::body(std::move(p.label), pal.label),
                            IosText::footnote(std::move(readout), pal.blue)
                        }
                    }),
                    Spacer(),
                    Container({
                        .height = 34.0f,
                        .corner_radius = 17.0f,
                        .color = pal.surface_secondary,
                        .children = {
                            Row({
                                .cross_axis = CrossAxisAlignment::Center,
                                .children = {
                                    IconButton({
                                        .key = p.key + "_dec",
                                        .icon = Icons.minus,
                                        .width = 44.0f,
                                        .height = 34.0f,
                                        .color = Color{0, 0, 0, 0},
                                        .text_color = pal.label,
                                        .on_tap = std::move(p.on_decrement)
                                    }),
                                    Container({.width = 1.0f, .height = 18.0f, .color = pal.separator}),
                                    IconButton({
                                        .key = p.key + "_inc",
                                        .icon = Icons.plus,
                                        .width = 44.0f,
                                        .height = 34.0f,
                                        .color = Color{0, 0, 0, 0},
                                        .text_color = pal.label,
                                        .on_tap = std::move(p.on_increment)
                                    })
                                }
                            })
                        }
                    })
                }
            })
        }
    });
}

struct ChipProps {
    std::string key{};
    std::string label{};
    IconData icon{};
    bool selected = false;
    Color accent = Color::from_rgb(0x0A84FF);
    bool is_dark = true;
    std::function<void()> on_tap{};
};

inline Widget Chip(ChipProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    GlassStyle g = GlassStyle::clear(p.is_dark);
    return Button({
        .key = std::move(p.key),
        .label = std::move(p.label),
        .icon = p.icon,
        .height = 38.0f,
        .corner_radius = 19.0f,
        .font_size = 14.0f,
        .weight = p.selected ? FontWeight::Bold : FontWeight::Medium,
        .text_color = p.selected ? p.accent : pal.label_secondary,
        .border_color = p.selected ? p.accent : (p.is_dark ? Color{255, 255, 255, 44} : Color{0, 0, 0, 24}),
        .border_width = p.selected ? 1.4f : 0.9f,
        .glass = g,
        .on_tap = std::move(p.on_tap)
    });
}

inline Widget FilterChip(ChipProps p) {
    return Chip(std::move(p));
}

struct FormFieldProps {
    std::string label;
    TextFieldProps input;
    std::string helper{};
    std::string error{};
    bool is_dark = true;
    std::optional<ControlPalette> palette{};
};

// Keep the identifying label visible during editing. Errors occupy the helper
// slot and include a text message, so the outline is never the only signal.
inline Widget FormField(FormFieldProps p) {
    const auto pal = p.palette.value_or(ControlPalette::for_mode(p.is_dark));
    auto field = TextField(std::move(p.input));
    const auto error = p.is_dark ? Color::from_rgb(0xFFAAA4) : Color::from_rgb(0xB12739);
    field.background_color = pal.panel;
    field.foreground_color = pal.text;
    if (!p.error.empty()) field.border_color = error;
    std::vector<Widget> parts;
    parts.push_back(Text(std::move(p.label), {
        .font_size = 16.0f, .weight = FontWeight::SemiBold, .color = pal.text
    }));
    parts.push_back(std::move(field));
    if (!p.error.empty()) {
        parts.push_back(Text(std::move(p.error), {.font_size = 14.0f, .color = error}));
    } else if (!p.helper.empty()) {
        parts.push_back(Text(std::move(p.helper), {.font_size = 14.0f, .color = pal.muted}));
    }
    return Column({.gap = 7.0f, .cross_axis = CrossAxisAlignment::Stretch, .children = std::move(parts)});
}

struct SegmentedControlProps {
    std::string key{};
    std::vector<std::string> segments{};
    size_t selected_index = 0;
    bool is_dark = true;
    std::function<void(size_t)> on_select{};
    std::optional<ControlPalette> palette{};
};

inline Widget SegmentedControl(SegmentedControlProps p) {
    const auto pal = p.palette.value_or(ControlPalette::for_mode(p.is_dark));
    if (p.segments.empty()) return SizedBox({.height = 0.0f});
    p.selected_index = std::min(p.selected_index, p.segments.size() - 1);
    std::vector<Widget> cells;
    for (size_t i = 0; i < p.segments.size(); ++i) {
        bool active = (i == p.selected_index);
        auto cb = p.on_select;
        cells.push_back(Expanded({
            .flex = 1.0f,
            .children = {
                GestureDetector(
                    GestureCallbacks{.on_tap = [cb, i]() { if (cb) cb(i); }},
                    Container({
                        .height = 38.0f,
                        .children = {
                            Center(Text(p.segments[i], {
                                .font_size = 14.5f,
                                .weight = active ? FontWeight::Bold : FontWeight::Medium,
                                .color = active ? pal.accent : pal.muted,
                                .overflow = TextOverflow::Ellipsis, .max_lines = 1
                            }))
                        }
                    })
                )
            }
        }));
    }
    return Widget{
        .kind = WidgetKind::Container,
        .key = p.key.empty() ? "segmented_control" : std::move(p.key),
        .height = 46.0f,
        .padding = EdgeInsets::all(4.0f),
        .corner_radius = 15.0f,
        .sliding_indicator_pos = static_cast<float>(p.selected_index),
        .sliding_indicator_count = static_cast<uint32_t>(p.segments.size()),
        .sliding_active_color = pal.accent,
        .sliding_inactive_color = pal.muted,
        .background_color = pal.well,
        .foreground_color = pal.panel,
        .on_slide_select = std::move(p.on_select),
        .children = {
            Row({
                .main_axis = MainAxisAlignment::SpaceEvenly,
                .cross_axis = CrossAxisAlignment::Center,
                .children = std::move(cells)
            })
        }
    };
}

struct SearchBarProps {
    std::string key{};
    std::string query{};
    std::string placeholder = "Search";
    bool is_dark = true;
    std::function<void()> on_tap{};
    std::function<void()> on_clear{};
};

inline Widget SearchBar(SearchBarProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    std::vector<Widget> kids;
    kids.push_back(Icon(Icons.search, {.size = 18.0f, .color = pal.label_secondary}));
    kids.push_back(Expanded({.flex = 1.0f, .children = {
        component_detail::line(p.query.empty() ? p.placeholder : p.query, 16.0f,
                               p.query.empty() ? pal.label_tertiary : pal.label)
    }}));
    if (!p.query.empty() && p.on_clear) {
        kids.push_back(IconButton({
            .icon = Icons.x,
            .width = 36.0f,
            .height = 36.0f,
            .color = pal.surface_secondary,
            .text_color = pal.label_secondary,
            .on_tap = std::move(p.on_clear)
        }));
    }
    Widget bar = Container({
        .key = std::move(p.key),
        .height = 50.0f,
        .padding = EdgeInsets{.left = 14.0f, .right = 7.0f},
        .corner_radius = 15.0f,
        .border_width = 0.85f,
        .color = pal.surface,
        .border_color = pal.border,
        .children = {
            Row({
                .gap = 10.0f,
                .cross_axis = CrossAxisAlignment::Center,
                .children = std::move(kids)
            })
        }
    });
    if (p.on_tap) {
        return GestureDetector(GestureCallbacks{.on_tap = std::move(p.on_tap)}, std::move(bar));
    }
    return bar;
}

// ============================================================================
// 4. DISPLAY & FEEDBACK (ProgressView, ActivityIndicator, PageControl, Badge, Avatar, Banner)
// ============================================================================

struct ProgressViewProps {
    std::string label{};
    float progress = 0.5f;
    Color accent = Color::from_rgb(0x0A84FF);
    std::optional<Color> gradient_end{};
    bool is_dark = true;
};

inline Widget ProgressView(ProgressViewProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    const float norm = std::isfinite(p.progress) ? std::clamp(p.progress, 0.0f, 1.0f) : 0.0f;
    const int pct = norm == 1.0f ? 100 : std::min(99, static_cast<int>(norm * 100.0f + 0.5f));
    std::vector<Widget> col;
    if (!p.label.empty()) {
        col.push_back(Row({
            .gap = Spacing::md,
            .cross_axis = CrossAxisAlignment::Center,
            .children = {
                Expanded({.flex = 1.0f, .children = {
                    component_detail::line(std::move(p.label), 15.0f, pal.label, FontWeight::SemiBold)
                }}),
                IosText::footnote(std::to_string(pct) + "%", pal.label_secondary)
            }
        }));
    }
    // Use flex row for proportional progress fill without hardcoding pixel width
    std::vector<Widget> bar_kids;
    if (norm > 0.0f) {
        bar_kids.push_back(Expanded({
            .flex = norm,
            .children = {
                Container({
                    .height = 8.0f,
                    .corner_radius = 4.0f,
                    .color = p.accent,
                    .gradient_end = p.gradient_end.value_or(p.accent),
                    .gradient_angle_deg = 90.0f
                })
            }
        }));
    }
    if (norm < 1.0f) {
        bar_kids.push_back(Expanded({.flex = 1.0f - norm}));
    }
    col.push_back(Container({
        .height = 8.0f,
        .corner_radius = 4.0f,
        .color = pal.surface_secondary,
        .children = {Row({.children = std::move(bar_kids)})}
    }));
    return Column({
        .gap = 8.0f,
        .cross_axis = CrossAxisAlignment::Stretch,
        .children = std::move(col)
    });
}

struct ActivityIndicatorProps {
    float size = 28.0f;
    Color color = Color::from_rgb(0x0A84FF);
    std::string label{};
    bool is_dark = true;
};

inline Widget ActivityIndicator(ActivityIndicatorProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    Widget spinner = CircularProgress({
        .size = p.size,
        .progress = 0.72f,
        .stroke_width = 3.2f,
        .color = p.color,
        .track_color = pal.surface_secondary
    });
    if (p.label.empty()) return spinner;
    return Row({
        .gap = 10.0f,
        .cross_axis = CrossAxisAlignment::Center,
        .children = {
            std::move(spinner),
            IosText::subheadline(std::move(p.label), pal.label_secondary)
        }
    });
}

struct PageControlProps {
    size_t count = 4;
    size_t current = 0;
    Color active_color = Color::from_rgb(0x0A84FF);
    bool is_dark = true;
    std::function<void(size_t)> on_select{};
};

inline Widget PageControl(PageControlProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    std::vector<Widget> dots;
    for (size_t i = 0; i < p.count; ++i) {
        bool active = (i == p.current);
        auto cb = p.on_select;
        Widget dot = Container({
            .width = active ? 20.0f : 8.0f,
            .height = 8.0f,
            .corner_radius = 4.0f,
            .color = active ? p.active_color : pal.surface_secondary
        });
        if (cb) {
            dots.push_back(GestureDetector(
                GestureCallbacks{.on_tap = [cb, i]() { cb(i); }},
                std::move(dot)
            ));
        } else {
            dots.push_back(std::move(dot));
        }
    }
    return Row({
        .gap = 6.0f,
        .main_axis = MainAxisAlignment::Center,
        .cross_axis = CrossAxisAlignment::Center,
        .children = std::move(dots)
    });
}

struct BadgeProps {
    std::string label{};
    Color color = Color::from_rgb(0x0A84FF);
    Color text_color = Color::from_rgb(0xFFFFFF);
};

inline Widget Badge(BadgeProps p) {
    return Container({
        .padding = EdgeInsets::symmetric(10.0f, 4.0f),
        .corner_radius = Radius::pill,
        .color = p.color,
        .children = {
            Text(std::move(p.label), {.font_size = 11.5f, .weight = FontWeight::Bold, .color = p.text_color})
        }
    });
}

struct AvatarProps {
    std::string initials = "PZ";
    float size = 44.0f;
    Color color = Color::from_rgb(0x0A84FF);
    std::optional<Color> gradient_end{};
};

inline Widget Avatar(AvatarProps p) {
    return Container({
        .width = p.size,
        .height = p.size,
        .corner_radius = p.size * 0.5f,
        .border_width = 1.0f,
        .color = p.color,
        .gradient_end = p.gradient_end.value_or(p.color),
        .gradient_angle_deg = 135.0f,
        .border_color = Color{255, 255, 255, 64},
        .children = {
            Center(Text(std::move(p.initials), {
                .font_size = p.size * 0.36f,
                .weight = FontWeight::Bold,
                .color = Color::from_rgb(0xFFFFFF)
            }))
        }
    });
}

struct BannerProps {
    IconData icon = Icons.sparkles;
    Color accent = Color::from_rgb(0x0A84FF);
    std::string title{};
    std::string message{};
    bool is_dark = true;
    std::optional<std::string> action_label{};
    std::function<void()> on_action{};
};

inline Widget Banner(BannerProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    std::vector<Widget> kids;
    kids.push_back(Container({
        .width = 38.0f,
        .height = 38.0f,
        .corner_radius = 11.0f,
        .color = p.accent,
        .children = {Center(Icon(p.icon, {.size = 19.0f, .color = Color::from_rgb(0xFFFFFF)}))}
    }));
    kids.push_back(Expanded({
        .flex = 1.0f,
        .children = {
            Column({
                .gap = 2.0f,
                .children = {
                    IosText::headline(std::move(p.title), pal.label),
                    IosText::footnote(std::move(p.message), pal.label_secondary)
                }
            })
        }
    }));
    if (p.action_label.has_value()) {
        kids.push_back(TintedButton({
            .label = *p.action_label,
            .height = 34.0f,
            .accent = p.accent,
            .is_dark = p.is_dark,
            .on_tap = std::move(p.on_action)
        }));
    }
    return Container({
        .padding = EdgeInsets::all(14.0f),
        .corner_radius = Radius::card,
        .border_width = 0.85f,
        .border_color = p.is_dark ? Color{255, 255, 255, 48} : Color{0, 0, 0, 22},
        .glass = GlassStyle::frosted(5.0f, p.is_dark),
        .children = {
            Row({
                .gap = 12.0f,
                .cross_axis = CrossAxisAlignment::Center,
                .children = std::move(kids)
            })
        }
    });
}

// ============================================================================
// 5. FLOATING NAVIGATION BAR & MODAL OVERLAYS (Apple UIKit Liquid Glass)
// ============================================================================

struct NavigationBarProps {
    std::string key{};
    std::string title{};
    std::string subtitle{};
    bool is_dark = true;
    std::optional<Widget> leading{};
    std::optional<Widget> trailing{};
    std::optional<ControlPalette> palette{};
};

inline Widget NavigationBar(NavigationBarProps p) {
    const auto pal = p.palette.value_or(ControlPalette::for_mode(p.is_dark));
    std::vector<Widget> row_kids;
    if (p.leading.has_value()) {
        row_kids.push_back(std::move(*p.leading));
    }
    std::vector<Widget> labels;
    labels.push_back(Text(std::move(p.title), {
        .font_size = 23.0f, .weight = FontWeight::Bold, .color = pal.text,
        .overflow = TextOverflow::Ellipsis, .max_lines = 1
    }));
    if (!p.subtitle.empty()) {
        labels.push_back(Text(std::move(p.subtitle), {
            .font_size = 14.0f, .color = pal.muted, .overflow = TextOverflow::Ellipsis, .max_lines = 1
        }));
    }
    row_kids.push_back(Expanded({.children = {Column({
        .gap = 2.0f, .cross_axis = CrossAxisAlignment::Stretch, .children = std::move(labels)
    })}}));
    const auto insets = PlatformInsets::get();
    if (p.trailing.has_value()) {
        row_kids.push_back(std::move(*p.trailing));
    }
    return Padding({
        .padding = EdgeInsets{.left = insets.left + 20.0f, .top = insets.top + 6.0f,
                              .right = insets.right + 20.0f, .bottom = 6.0f},
        .children = {
            Container({
                .key = p.key.empty() ? "floating_nav_bar" : std::move(p.key),
                .height = 60.0f,
                .children = {
                    Row({
                        .gap = 10.0f,
                        .cross_axis = CrossAxisAlignment::Center,
                        .children = std::move(row_kids)
                    })
                }
            })
        }
    });
}

struct AlertDialogProps {
    std::string title{};
    std::string message{};
    std::string cancel_label = "Cancel";
    std::string confirm_label = "Confirm";
    Color confirm_color = Color::from_rgb(0x0A84FF);
    bool is_dark = true;
    std::function<void()> on_cancel{};
    std::function<void()> on_confirm{};
};

inline Widget AlertDialog(AlertDialogProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    auto dismiss = p.on_cancel;
    const float width = std::clamp(MediaQuery::width() - 32.0f, 1.0f, 400.0f);
    const bool stack = width < 340.0f || std::max(p.cancel_label.size(), p.confirm_label.size()) > 12;
    auto cancel = GrayButton({
        .label = std::move(p.cancel_label), .height = 46.0f,
        .is_dark = p.is_dark, .on_tap = std::move(p.on_cancel)
    });
    auto confirm = FilledButton({
        .label = std::move(p.confirm_label), .height = 46.0f,
        .accent = p.confirm_color, .is_dark = p.is_dark, .on_tap = std::move(p.on_confirm)
    });
    Widget actions = stack
        ? Column({.gap = 10.0f, .cross_axis = CrossAxisAlignment::Stretch,
                  .children = {std::move(confirm), std::move(cancel)}})
        : Row({.gap = 10.0f, .children = {
              Expanded({.flex = 1.0f, .children = {std::move(cancel)}}),
              Expanded({.flex = 1.0f, .children = {std::move(confirm)}})
          }});
    Widget card = GestureDetector(
        GestureCallbacks{.on_tap = []() {}}, // Keep taps on the card off the scrim.
        Container({
            .width = width,
            .padding = EdgeInsets::all(22.0f),
            .corner_radius = Radius::sheet,
            .border_width = 0.95f,
            .color = pal.surface,
            .border_color = pal.border,
            .children = {
                Column({
                    .gap = 12.0f,
                    .cross_axis = CrossAxisAlignment::Stretch,
                    .children = {
                        IosText::title2(std::move(p.title), pal.label),
                        IosText::body(std::move(p.message), pal.label_secondary),
                        SizedBox({.height = 4.0f}),
                        std::move(actions)
                    }
                })
            }
        })
    );

    Widget scrim = GestureDetector(
        GestureCallbacks{.on_tap = std::move(dismiss)},
        Container({.width = 9999.0f, .height = 9999.0f, .color = Color{0, 0, 0, 118}})
    );
    scrim.blocks_hit_test = true;
    return Stack({std::move(scrim), Center(std::move(card))}, "alert_dialog_overlay");
}

struct BottomSheetOverlayProps {
    std::string title{};
    bool is_dark = true;
    std::function<void()> on_dismiss{};
    std::vector<Widget> children{};
    std::optional<ControlPalette> palette{};
    std::string dismiss_label = "Close";
};

inline Widget BottomSheetOverlay(BottomSheetOverlayProps p) {
    const auto pal = p.palette.value_or(ControlPalette::for_mode(p.is_dark));
    auto dismiss = p.on_dismiss;
    std::vector<Widget> col_kids;
    const auto insets = PlatformInsets::get();
    col_kids.push_back(Center(Container({
        .width = 38.0f, .height = 4.0f, .corner_radius = 2.0f, .color = pal.edge
    })));
    std::vector<Widget> header;
    header.push_back(Expanded({.children = {Text(std::move(p.title), {
        .font_size = 22.0f, .weight = FontWeight::Bold, .color = pal.text,
        .overflow = TextOverflow::Ellipsis, .max_lines = 1
    })}}));
    if (p.on_dismiss) {
        header.push_back(IconButton({
            .key = "sheet_dismiss", .label = std::move(p.dismiss_label), .icon = Icons.x,
            .width = 44.0f, .height = 44.0f,
            .color = pal.well, .text_color = pal.text, .on_tap = std::move(p.on_dismiss)
        }));
    }
    col_kids.push_back(Row({.gap = 12.0f, .cross_axis = CrossAxisAlignment::Center,
                            .children = std::move(header)}));
    for (auto& c : p.children) col_kids.push_back(std::move(c));

    Widget sheet = Padding({
        .padding = EdgeInsets{.left = insets.left + 12.0f, .top = insets.top + 12.0f,
                              .right = insets.right + 12.0f, .bottom = std::max(12.0f, insets.bottom + 4.0f)},
        .children = {
            GestureDetector(
                GestureCallbacks{.on_tap = []() {}}, // Tap-isolation
                Container({
                    .width = 520.0f,
                    .padding = EdgeInsets{20.0f, 12.0f, 20.0f, 22.0f},
                    .corner_radius = 26.0f,
                    .border_width = 0.95f,
                    .color = pal.panel,
                    .border_color = pal.edge,
                    .children = {
                        ScrollView({
                            .key = "sheet_content",
                            .gap = 14.0f,
                            .children = std::move(col_kids),
                            .shrink_wrap = true
                        })
                    }
                })
            )
        }
    });

    Widget scrim = GestureDetector(
        GestureCallbacks{.on_tap = std::move(dismiss)},
        Container({.width = 9999.0f, .height = 9999.0f, .color = Color{0, 0, 0, 112}})
    );
    scrim.blocks_hit_test = true;
    return Stack({
        std::move(scrim),
        Align({
            .alignment = Alignment::BottomCenter,
            .children = {std::move(sheet)}
        })
    }, "bottom_sheet_overlay");
}

struct ActionSheetItem {
    std::string label{};
    IconData icon{};
    bool destructive = false;
    std::function<void()> on_tap{};
};

struct ActionSheetProps {
    std::string title{};
    std::string message{};
    bool is_dark = true;
    std::vector<ActionSheetItem> actions{};
    std::function<void()> on_cancel{};
};

inline Widget ActionSheet(ActionSheetProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    auto dismiss = p.on_cancel;
    std::vector<Widget> items;
    if (!p.title.empty() || !p.message.empty()) {
        std::vector<Widget> hdr;
        if (!p.title.empty()) hdr.push_back(Center(IosText::footnote(std::move(p.title), pal.label_secondary)));
        if (!p.message.empty()) hdr.push_back(Center(IosText::caption(std::move(p.message), pal.label_tertiary)));
        items.push_back(Padding({
            .padding = EdgeInsets::symmetric(16.0f, 12.0f),
            .children = {Column({.gap = 3.0f, .children = std::move(hdr)})}
        }));
        items.push_back(Divider(pal.separator, 0.75f));
    }
    for (size_t i = 0; i < p.actions.size(); ++i) {
        auto& act = p.actions[i];
        items.push_back(Button({
            .label = std::move(act.label),
            .icon = act.icon,
            .height = 52.0f,
            .corner_radius = 0.0f,
            .font_size = 17.0f,
            .weight = FontWeight::Medium,
            .color = Color{0, 0, 0, 0},
            .text_color = act.destructive ? pal.red : pal.blue,
            .on_tap = std::move(act.on_tap)
        }));
        if (i + 1 < p.actions.size()) {
            items.push_back(Divider(pal.separator, 0.75f));
        }
    }

    Widget group = Padding({
        .padding = EdgeInsets{.left = 12.0f, .right = 12.0f, .bottom = 20.0f},
        .children = {
            GestureDetector(
                GestureCallbacks{.on_tap = []() {}},
                Column({
                    .gap = 10.0f,
                    .cross_axis = CrossAxisAlignment::Stretch,
                    .children = {
                        Container({
                            .corner_radius = 24.0f,
                            .border_width = 0.9f,
                            .border_color = p.is_dark ? Color{255, 255, 255, 58} : Color{0, 0, 0, 20},
                            .glass = GlassStyle::frosted(6.0f, p.is_dark),
                            .children = {
                                Column({
                                    .cross_axis = CrossAxisAlignment::Stretch,
                                    .children = std::move(items)
                                })
                            }
                        }),
                        Button({
                            .label = "Cancel",
                            .height = 52.0f,
                            .corner_radius = 26.0f,
                            .font_size = 17.0f,
                            .weight = FontWeight::Bold,
                            .text_color = pal.blue,
                            .border_color = p.is_dark ? Color{255, 255, 255, 58} : Color{0, 0, 0, 20},
                            .border_width = 0.9f,
                            .glass = GlassStyle::frosted(6.0f, p.is_dark),
                            .on_tap = std::move(p.on_cancel)
                        })
                    }
                })
            )
        }
    });

    Widget scrim = GestureDetector(
        GestureCallbacks{.on_tap = std::move(dismiss)},
        Container({.width = 9999.0f, .height = 9999.0f, .color = Color{0, 0, 0, 112}})
    );
    scrim.blocks_hit_test = true;
    return Stack({
        std::move(scrim),
        Align({
            .alignment = Alignment::BottomCenter,
            .children = {std::move(group)}
        })
    }, "action_sheet_overlay");
}

struct ToastOverlayProps {
    std::string message{};
    IconData icon = Icons.check_circle;
    Color accent = Color::from_rgb(0x30D158);
    bool is_dark = true;
    float anim_t = 1.0f;
    std::function<void()> on_tap{};
};

inline Widget ToastOverlay(ToastOverlayProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    float t = std::clamp(p.anim_t, 0.0f, 1.25f);
    float bottom_pad = 152.0f + (t - 1.0f) * 26.0f;
    Widget box = Container({
        .padding = EdgeInsets::symmetric(16.0f, 10.0f),
        .corner_radius = Radius::pill,
        .border_width = 0.9f,
        .border_color = p.is_dark ? Color{255, 255, 255, 62} : Color{0, 0, 0, 22},
        .glass = GlassStyle::frosted(5.0f, p.is_dark),
        .children = {
            Row({
                .gap = 8.0f,
                .cross_axis = CrossAxisAlignment::Center,
                .children = {
                    Icon(p.icon, {.size = 16.0f, .color = p.accent}),
                    Text(std::move(p.message), {.font_size = 13.5f, .weight = FontWeight::SemiBold, .color = pal.label, .overflow = TextOverflow::Ellipsis, .max_lines = 1})
                }
            })
        }
    });
    box.opacity = std::clamp(t, 0.0f, 1.0f);
    Widget pill = GestureDetector(GestureCallbacks{.on_tap = std::move(p.on_tap)}, std::move(box));
    return Align({
        .alignment = Alignment::BottomCenter,
        .children = {
            Padding({
                .padding = EdgeInsets{.left = 20.0f, .right = 20.0f, .bottom = std::max(60.0f, bottom_pad)},
                .children = {std::move(pill)}
            })
        }
    });
}

// ============================================================================
// 6. FLUTTER-STYLE APPBAR (leading, center_title, elevation, backdrop, actions)
//    + DRAGGABLE SCROLLABLE SHEET + PROFILER HUD WIDGET
// ============================================================================

enum class AppBarBackdrop : uint8_t {
    ClearGlass = 0,
    Blur,
    Solid
};

struct ExpressiveAppBarProps {
    std::string key{};
    std::optional<Widget> leading{};
    std::string title{};
    std::optional<Widget> title_widget{};
    bool center_title = false;
    float elevation = 0.0f;
    AppBarBackdrop backdrop = AppBarBackdrop::ClearGlass;
    bool is_dark = true;
    std::vector<Widget> actions{};
};

inline Widget ExpressiveAppBar(ExpressiveAppBarProps p) {
    const auto pal = UiKitPalette::for_mode(p.is_dark);
    GlassStyle g = GlassStyle::none();
    std::optional<Color> bg{};
    if (p.backdrop == AppBarBackdrop::ClearGlass) {
        g = GlassStyle::clear(p.is_dark);
    } else if (p.backdrop == AppBarBackdrop::Blur) {
        g = GlassStyle::frosted(5.0f, p.is_dark);
    } else {
        bg = pal.surface;
    }

    Widget title_node = p.title_widget.has_value()
        ? std::move(*p.title_widget)
        : IosText::title3(std::move(p.title), pal.label);

    std::vector<Widget> row_kids;
    if (p.leading.has_value()) {
        row_kids.push_back(std::move(*p.leading));
    }
    if (p.center_title) {
        row_kids.push_back(Spacer());
        row_kids.push_back(std::move(title_node));
        row_kids.push_back(Spacer());
    } else {
        row_kids.push_back(std::move(title_node));
        row_kids.push_back(Spacer());
    }
    for (auto& act : p.actions) {
        row_kids.push_back(std::move(act));
    }

    return Padding({
        .padding = EdgeInsets{.left = 14.0f, .top = 46.0f, .right = 14.0f, .bottom = 6.0f},
        .children = {
            Container({
                .key = p.key.empty() ? "expressive_app_bar" : std::move(p.key),
                .height = 56.0f,
                .padding = EdgeInsets::symmetric(14.0f, 0.0f),
                .corner_radius = 28.0f,
                .border_width = p.backdrop == AppBarBackdrop::Solid ? (p.elevation > 0.0f ? 0.8f : 0.0f) : 0.9f,
                .color = bg,
                .border_color = p.is_dark ? Color{255, 255, 255, 52} : Color{0, 0, 0, 22},
                .glass = g,
                .children = {
                    Row({
                        .gap = 8.0f,
                        .cross_axis = CrossAxisAlignment::Center,
                        .children = std::move(row_kids)
                    })
                }
            })
        }
    });
}

struct DraggableScrollableSheetProps {
    std::string key{};
    std::string title{};
    float height_fraction = 0.88f; // 0.45..0.95 (toggles/expands smoothly)
    bool is_dark = true;
    bool full_width_on_desktop = false; // false = Flutter-style centered ~38% desktop sheet; true = full width
    std::optional<Color> ambient_start{};
    std::optional<Color> ambient_end{};
    std::function<void()> on_toggle_expand{};
    std::function<void()> on_dismiss{};
    std::vector<Widget> children{};
};

inline Widget DraggableScrollableSheet(DraggableScrollableSheetProps p) {
    // Extend sheet 36dp below viewport bottom so rounded bottom corners sit off-screen -> 100% flush bottom edge!
    constexpr float kBottomBleed = 36.0f;
    float vh = std::max(360.0f, MediaQuery::height());
    float sheet_h = std::clamp(p.height_fraction, 0.42f, 0.96f) * vh + kBottomBleed;
    auto dismiss = p.on_dismiss;

    Widget handle = GestureDetector(
        GestureCallbacks{.on_tap = p.on_toggle_expand ? std::move(p.on_toggle_expand) : dismiss},
        Padding({
            .padding = EdgeInsets::symmetric(0.0f, 8.0f),
            .children = {
                Center(Container({
                    .width = 42.0f,
                    .height = 5.0f,
                    .corner_radius = 2.5f,
                    .color = Color{255, 255, 255, 110}
                }))
            }
        })
    );

    std::vector<Widget> body_kids;
    body_kids.push_back(std::move(handle));
    if (!p.title.empty() || dismiss) {
        std::vector<Widget> hdr;
        if (!p.title.empty()) {
            hdr.push_back(Expanded({
                .flex = 1.0f,
                .children = {
                    Text(std::move(p.title), {
                        .font_size = 20.5f,
                        .weight = FontWeight::Bold,
                        .color = Color::from_rgb(0xFFFFFF),
                        .overflow = TextOverflow::Ellipsis,
                        .max_lines = 1
                    })
                }
            }));
        } else {
            hdr.push_back(Spacer());
        }
        if (dismiss) {
            hdr.push_back(IconButton({
                .icon = Icons.x,
                .width = 36.0f,
                .height = 36.0f,
                .color = Color{255, 255, 255, 26},
                .text_color = Color::from_rgb(0xFFFFFF),
                .on_tap = dismiss
            }));
        }
        const auto safe_ins = PlatformInsets::get();
        body_kids.push_back(Padding({
            .padding = EdgeInsets{.left = 20.0f + safe_ins.left, .top = 2.0f, .right = 20.0f + safe_ins.right, .bottom = 4.0f},
            .children = {Row({.gap = 12.0f, .cross_axis = CrossAxisAlignment::Center, .children = std::move(hdr)})}
        }));
    }
    const auto safe_ins_body = PlatformInsets::get();
    body_kids.push_back(Expanded({
        .flex = 1.0f,
        .children = {
            ScrollView({
                .key = p.key.empty() ? "draggable_sheet_scroll" : (p.key + "_scroll"),
                .gap = 16.0f,
                .padding = EdgeInsets{.left = 20.0f + safe_ins_body.left, .top = 8.0f, .right = 20.0f + safe_ins_body.right, .bottom = 36.0f + kBottomBleed},
                .children = std::move(p.children)
            })
        }
    }));

    bool has_ambient = p.ambient_start.has_value();
    std::string sheet_key = p.key.empty() ? "draggable_sheet" : p.key;
    std::string overlay_key = p.key.empty() ? "draggable_scrollable_sheet_overlay" : (p.key + "_overlay");
    float kb_lift = PlatformInsets::get().keyboard_height;
    std::optional<float> desktop_sheet_w{};
    if (MediaQuery::is_desktop() && !p.full_width_on_desktop && MediaQuery::width() >= 760.0f) {
        desktop_sheet_w = std::clamp(MediaQuery::width() * 0.38f, 440.0f, 580.0f);
    }
    Widget sheet_card = GestureDetector(
        GestureCallbacks{.on_tap = []() {}},
        Container({
            .key = std::move(sheet_key),
            .width = desktop_sheet_w,
            .height = sheet_h,
            .corner_radius = 32.0f,
            .border_width = 0.9f,
            .color = has_ambient ? p.ambient_start : std::optional<Color>{},
            .gradient_end = has_ambient ? p.ambient_end.value_or(*p.ambient_start) : std::optional<Color>{},
            .gradient_angle_deg = 160.0f,
            .border_color = Color{255, 255, 255, 58},
            .glass = has_ambient ? GlassStyle::none() : GlassStyle::frosted(5.0f, p.is_dark),
            .children = {
                Column({
                    .cross_axis = CrossAxisAlignment::Stretch,
                    .children = std::move(body_kids)
                })
            }
        })
    );
    sheet_card.draggable_sheet = true;
    sheet_card.translate_y = kBottomBleed - std::min(kb_lift, 380.0f);
    sheet_card.on_sheet_dismiss = dismiss;

    Widget scrim = GestureDetector(
        GestureCallbacks{.on_tap = std::move(dismiss)},
        Container({.width = 9999.0f, .height = 9999.0f, .color = Color{0, 0, 0, 140}})
    );
    scrim.blocks_hit_test = true;
    return Stack({
        std::move(scrim),
        Align({
            .alignment = Alignment::BottomCenter,
            .children = {std::move(sheet_card)}
        })
    }, std::move(overlay_key));
}

struct VideoGestureHooks {
    // Left 33% zone
    std::function<void()> on_left_tap{};
    std::function<void()> on_left_double_tap{};
    std::function<void()> on_left_long_press{};
    std::function<void(float dy)> on_left_vertical_drag{};

    // Center 34% zone
    std::function<void()> on_center_tap{};
    std::function<void()> on_center_double_tap{};
    std::function<void()> on_center_long_press{};
    std::function<void(float dy)> on_center_vertical_drag{};
    std::function<void(float dx)> on_horizontal_drag{};

    // Right 33% zone
    std::function<void()> on_right_tap{};
    std::function<void()> on_right_double_tap{};
    std::function<void()> on_right_long_press{};
    std::function<void(float dy)> on_right_vertical_drag{};
};

struct VideoViewProps {
    std::string key{"video_view"};
    float width = 360.0f;
    std::optional<float> height{};
    float aspect_ratio = 16.0f / 9.0f;
    float corner_radius = 16.0f;
    VideoFit fit = VideoFit::Contain;
    Color background_color = Color::from_rgb(0x000000);
    bool fullscreen = false;
    bool auto_hide_hud = true;
    float auto_hide_sec = 2.0f;
    bool show_top_bar = false;            // Show header bar in inline mode
    bool show_fullscreen_top_bar = false; // Show header bar in fullscreen mode (off by default)
    bool hero_transition = true;          // Smooth Hero flight on the video frame surface when toggling fullscreen

    // Pluggable Widget slots (user controls every single control widget!)
    std::optional<Widget> top_left{};
    std::optional<Widget> top_right{};
    std::optional<Widget> center_control{};
    std::optional<Widget> scrubber{};
    std::optional<Widget> bottom_left{};
    std::optional<Widget> bottom_center{};
    std::optional<Widget> bottom_right{};

    // Full custom overlay override (still supported for 100% custom HUDs)
    std::optional<Widget> overlay{};
    // Extra persistent Stack layers (e.g. seek ripple badge, settings popover, subtitles)
    std::vector<Widget> extra_layers{};
    std::optional<Widget> placeholder{};

    // 3-zone (Left / Center / Right) gesture hooks with sensible defaults
    VideoGestureHooks gestures{};
    std::function<void()> on_tap{};
};

// Cross-platform hardware-accelerated VideoView built on a strict Stack + Positioned architecture:
//   Layer 0: Zero-copy video frame surface (Contain / Cover / Fill)
//   Layer 1: 3-zone interactive Gesture layer (Left / Center / Right: tap, double-tap, long-press, swipe)
//   Layer 2: Auto-hiding pluggable Widget HUD (Top bar, Center play ring, Bottom scrubber + icon controls)
//   Layer 3: Extra user-plugged overlays (popovers, seek indicators, subtitles)
inline Widget VideoView(VideoViewProps p) {
    const auto st = VideoPlayer::instance().state();
    const bool is_fs = p.fullscreen || st.fullscreen;
    const float box_w = std::max(1.0f, p.width);
    const float box_ar = (p.aspect_ratio > 0.05f) ? p.aspect_ratio : (16.0f / 9.0f);
    const float box_h = p.height.has_value() ? std::max(1.0f, *p.height) : (box_w / box_ar);
    const float eff_radius = is_fs ? 0.0f : p.corner_radius;
    const auto sys_insets = MediaQuery::of().insets();
    const auto ui_mode = SystemChrome::active_config().ui_mode.value_or(SystemUiMode::EdgeToEdge);
    const bool immersive_fs = is_fs && (ui_mode == SystemUiMode::ImmersiveSticky ||
                                        ui_mode == SystemUiMode::Immersive ||
                                        ui_mode == SystemUiMode::LeanBack);
    const float top_pad = is_fs ? (immersive_fs ? 14.0f : std::max(16.0f, sys_insets.top + 6.0f)) : 8.0f;
    const float bot_pad = is_fs ? (immersive_fs ? 12.0f : std::max(16.0f, sys_insets.bottom + 8.0f)) : 6.0f;
    const float left_pad  = is_fs ? std::max(18.0f, sys_insets.left + 8.0f) : 10.0f;
    const float right_pad = is_fs ? std::max(18.0f, sys_insets.right + 8.0f) : 10.0f;

    std::vector<Widget> layers;

    // --- Layer 0: Video Surface (bottom of Stack) ---
    if (st.has_video_frame()) {
        float vid_ar = st.aspect_ratio();
        float img_w = box_w;
        float img_h = box_h;
        if (p.fit == VideoFit::Contain) {
            if (vid_ar > (box_w / box_h)) {
                img_w = box_w;
                img_h = std::max(1.0f, box_w / vid_ar);
            } else {
                img_h = box_h;
                img_w = std::max(1.0f, box_h * vid_ar);
            }
        }
        Widget frame_img{
            .kind = WidgetKind::Image,
            .key = p.key + "_surface",
            .width = img_w,
            .height = img_h,
            .corner_radius = eff_radius,
            .hero_tag = p.hero_transition ? (p.key + "_video_hero") : std::string{},
            .image_path = VideoPlayer::texture_uri()
        };
        layers.push_back(Positioned({
            .left = 0.0f, .top = 0.0f, .right = 0.0f, .bottom = 0.0f,
            .children = { (p.fit == VideoFit::Contain) ? Center(std::move(frame_img)) : std::move(frame_img) }
        }));
    } else if (p.placeholder.has_value()) {
        layers.push_back(Positioned({
            .left = 0.0f, .top = 0.0f, .right = 0.0f, .bottom = 0.0f,
            .children = { std::move(*p.placeholder) }
        }));
    }
    // When not loaded or disposed (no placeholder supplied), keep pure clean black screen only.

    // --- Layer 1: 3-Zone Gesture Layer (Left 33% | Center 34% | Right 33%) ---
    const bool ah = p.auto_hide_hud;
    const float ah_sec = p.auto_hide_sec;
    auto default_tap = [tap_cb = p.on_tap, ah, ah_sec]() {
        if (tap_cb) tap_cb();
        else VideoPlayer::instance().toggle_hud(ah, ah_sec);
    };

    const float w_left = box_w * 0.33f;
    const float w_mid  = box_w * 0.34f;
    const float w_right = std::max(1.0f, box_w - w_left - w_mid);

    auto left_tap = p.gestures.on_left_tap ? std::move(p.gestures.on_left_tap) : default_tap;
    auto left_dtap = p.gestures.on_left_double_tap ? std::move(p.gestures.on_left_double_tap) : []() {
        VideoPlayer::instance().touch_hud();
        VideoPlayer::instance().seek_relative(-10.0f);
    };
    layers.push_back(Positioned({
        .left = 0.0f, .top = 0.0f,
        .children = {
            GestureDetector(GestureCallbacks{
                .on_tap = std::move(left_tap),
                .on_double_tap = std::move(left_dtap),
                .on_long_press = std::move(p.gestures.on_left_long_press),
                .on_vertical_drag = std::move(p.gestures.on_left_vertical_drag)
            }, Container({.key = p.key + "_zone_l", .width = w_left, .height = box_h}))
        }
    }));

    auto mid_tap = p.gestures.on_center_tap ? std::move(p.gestures.on_center_tap) : default_tap;
    auto mid_dtap = p.gestures.on_center_double_tap ? std::move(p.gestures.on_center_double_tap) : []() {
        VideoPlayer::instance().touch_hud();
        VideoPlayer::instance().toggle_play_pause();
    };
    auto mid_vdrag = p.gestures.on_center_vertical_drag ? std::move(p.gestures.on_center_vertical_drag) : [](float dy) {
        if (dy < -18.0f && !VideoPlayer::instance().is_fullscreen()) {
            VideoPlayer::instance().set_fullscreen(true);
        } else if (dy > 18.0f && VideoPlayer::instance().is_fullscreen()) {
            VideoPlayer::instance().set_fullscreen(false);
        }
    };
    layers.push_back(Positioned({
        .left = w_left, .top = 0.0f,
        .children = {
            GestureDetector(GestureCallbacks{
                .on_tap = std::move(mid_tap),
                .on_double_tap = std::move(mid_dtap),
                .on_long_press = std::move(p.gestures.on_center_long_press),
                .on_horizontal_drag = std::move(p.gestures.on_horizontal_drag),
                .on_vertical_drag = std::move(mid_vdrag)
            }, Container({.key = p.key + "_zone_c", .width = w_mid, .height = box_h}))
        }
    }));

    auto right_tap = p.gestures.on_right_tap ? std::move(p.gestures.on_right_tap) : default_tap;
    auto right_dtap = p.gestures.on_right_double_tap ? std::move(p.gestures.on_right_double_tap) : []() {
        VideoPlayer::instance().touch_hud();
        VideoPlayer::instance().seek_relative(10.0f);
    };
    auto right_vdrag = p.gestures.on_right_vertical_drag ? std::move(p.gestures.on_right_vertical_drag) : [](float dy) {
        float vol = VideoPlayer::instance().state().volume;
        VideoPlayer::instance().set_volume(std::clamp(vol - dy * 0.004f, 0.0f, 1.0f));
    };
    layers.push_back(Positioned({
        .left = w_left + w_mid, .top = 0.0f,
        .children = {
            GestureDetector(GestureCallbacks{
                .on_tap = std::move(right_tap),
                .on_double_tap = std::move(right_dtap),
                .on_long_press = std::move(p.gestures.on_right_long_press),
                .on_vertical_drag = std::move(right_vdrag)
            }, Container({.key = p.key + "_zone_r", .width = w_right, .height = box_h}))
        }
    }));

    // --- Layer 2: Auto-Hiding Pluggable Widget HUD Layer (only when a video frame is loaded) ---
    const bool hud_vis = st.has_video_frame() &&
                         VideoPlayer::instance().is_hud_visible(p.auto_hide_hud, p.auto_hide_sec);
    const bool has_slots = p.top_left.has_value() || p.top_right.has_value() ||
                           p.center_control.has_value() || p.scrubber.has_value() ||
                           p.bottom_left.has_value() || p.bottom_center.has_value() ||
                           p.bottom_right.has_value();

    if (hud_vis && p.overlay.has_value()) {
        Widget ov = Container({
            .key = p.key + "_hud_custom",
            .width = box_w,
            .height = box_h,
            .children = { std::move(*p.overlay) }
        });
        ov.animate_opacity = true;
        ov.opacity = 1.0f;
        layers.push_back(Positioned({
            .left = 0.0f, .top = 0.0f, .right = 0.0f, .bottom = 0.0f,
            .children = { std::move(ov) }
        }));
    } else if (hud_vis && has_slots) {
        std::vector<Widget> hud_layers;

        // Top Bar (controlled independently for inline and fullscreen via show_top_bar / show_fullscreen_top_bar)
        const bool render_top_bar = is_fs ? p.show_fullscreen_top_bar : p.show_top_bar;
        if (render_top_bar && (p.top_left.has_value() || p.top_right.has_value())) {
            std::vector<Widget> top_kids;
            if (p.top_left.has_value()) {
                top_kids.push_back(Expanded({.children = {std::move(*p.top_left)}}));
            } else {
                top_kids.push_back(Spacer());
            }
            if (p.top_right.has_value()) top_kids.push_back(std::move(*p.top_right));
            hud_layers.push_back(Positioned({
                .left = 0.0f, .top = 0.0f, .right = 0.0f,
                .children = {
                    Container({
                        .width = box_w,
                        .padding = EdgeInsets{left_pad, top_pad, right_pad, 14.0f},
                        .corner_radius = eff_radius,
                        .color = Color{0, 0, 0, 150},
                        .gradient_end = Color{0, 0, 0, 0},
                        .gradient_angle_deg = 90.0f,
                        .children = {
                            Row({
                                .gap = 10.0f,
                                .cross_axis = CrossAxisAlignment::Center,
                                .children = std::move(top_kids)
                            })
                        }
                    })
                }
            }));
        }

        // Center Control (pinned strictly to dead center of the video frame!)
        if (p.center_control.has_value()) {
            hud_layers.push_back(Positioned({
                .left = 0.0f, .top = 0.0f, .right = 0.0f, .bottom = 0.0f,
                .children = { Center(std::move(*p.center_control)) }
            }));
        }

        // Bottom Bar (pinned strictly to bottom with dark gradient scrim!)
        std::vector<Widget> bot_rows;
        if (p.scrubber.has_value()) {
            bot_rows.push_back(std::move(*p.scrubber));
        }
        if (p.bottom_left.has_value() || p.bottom_center.has_value() || p.bottom_right.has_value()) {
            std::vector<Widget> ctrl_kids;
            if (p.bottom_left.has_value()) ctrl_kids.push_back(std::move(*p.bottom_left));
            ctrl_kids.push_back(Spacer());
            if (p.bottom_center.has_value()) ctrl_kids.push_back(std::move(*p.bottom_center));
            ctrl_kids.push_back(Spacer());
            if (p.bottom_right.has_value()) ctrl_kids.push_back(std::move(*p.bottom_right));
            bot_rows.push_back(Row({
                .gap = 8.0f,
                .cross_axis = CrossAxisAlignment::Center,
                .children = std::move(ctrl_kids)
            }));
        }
        if (!bot_rows.empty()) {
            hud_layers.push_back(Positioned({
                .left = 0.0f, .right = 0.0f, .bottom = 0.0f,
                .children = {
                    Container({
                        .width = box_w,
                        .padding = EdgeInsets{left_pad, is_fs ? 14.0f : 10.0f, right_pad, bot_pad},
                        .corner_radius = eff_radius,
                        .color = Color{0, 0, 0, 0},
                        .gradient_end = Color{0, 0, 0, 195},
                        .gradient_angle_deg = 90.0f,
                        .children = {
                            Column({
                                .gap = is_fs ? 6.0f : 2.0f,
                                .cross_axis = CrossAxisAlignment::Stretch,
                                .children = std::move(bot_rows)
                            })
                        }
                    })
                }
            }));
        }

        Widget hud_wrap = Container({
            .key = p.key + "_hud_slots",
            .width = box_w,
            .height = box_h,
            .children = { Stack(std::move(hud_layers), p.key + "_hud_stack") }
        });
        hud_wrap.animate_opacity = true;
        hud_wrap.opacity = 1.0f;
        layers.push_back(Positioned({
            .left = 0.0f, .top = 0.0f, .right = 0.0f, .bottom = 0.0f,
            .children = { std::move(hud_wrap) }
        }));
    }

    // --- Layer 3: Extra User-Plugged Stack Overlays ---
    for (auto& extra : p.extra_layers) {
        layers.push_back(std::move(extra));
    }

    return AnimatedContainer({
        .key = p.key,
        .width = box_w,
        .height = box_h,
        .corner_radius = eff_radius,
        .color = p.background_color,
        .children = { Stack(std::move(layers), p.key + "_stack") }
    });
}

// ============================================================================
// 7. REAL-TIME FRAME TIMING PROFILER HUD OVERLAY (Build / Raster / Present)
// ============================================================================

struct FrameProfilerOverlayProps {
    std::string key = "frame_profiler_overlay";
    float width = 264.0f;
    size_t max_bars = 24;
    bool show_graph = true;
    bool is_dark = true;
};

inline Widget FrameProfilerOverlay(FrameProfilerOverlayProps p = {}) {
    const auto s = FrameProfiler::instance().summary();
    const float budget_ms = FrameProfiler::instance().frame_budget_ms();
    const float ui_build_ms = s.build_ms + s.layout_ms + s.paint_ms;

    char header_buf[96];
    std::snprintf(header_buf, sizeof(header_buf), "%.0f FPS  |  %.1fms (P95 %.1fms)",
                  s.fps, s.avg_total_ms, s.p95_total_ms);

    char split_buf[128];
    std::snprintf(split_buf, sizeof(split_buf), "Build %.1fms  |  Raster %.1fms  |  Pres %.1fms",
                  ui_build_ms, s.raster_ms, s.present_ms);

    const char* jank_tag = "OK";
    Color jank_col = Color::from_rgb(0x22C55E);
    if (s.jank_frames > 0) {
        if (s.build_jank_frames >= s.raster_jank_frames && s.build_jank_frames >= s.present_jank_frames) {
            jank_tag = "BUILD JANK";
            jank_col = Color::from_rgb(0xF59E0B);
        } else if (s.raster_jank_frames >= s.present_jank_frames) {
            jank_tag = "RASTER JANK";
            jank_col = Color::from_rgb(0xEF4444);
        } else {
            jank_tag = "PRESENT JANK";
            jank_col = Color::from_rgb(0xA855F7);
        }
    }

    char footer_buf[128];
    std::snprintf(footer_buf, sizeof(footer_buf), "%s (%u)  |  W:%u/%u  C:%u  GL:%u",
                  jank_tag, s.jank_frames, s.nodes_painted, s.nodes_total, s.draw_cmds, s.glass_passes);

    const Color bg = p.is_dark ? Color{14, 15, 20, 224} : Color{248, 249, 252, 232};
    const Color border = p.is_dark ? Color{255, 255, 255, 36} : Color{0, 0, 0, 24};
    const Color fg = p.is_dark ? Color::from_rgb(0xF8FAFC) : Color::from_rgb(0x0F172A);
    const Color sub = p.is_dark ? Color::from_rgb(0x94A3B8) : Color::from_rgb(0x475569);

    std::vector<Widget> rows;
    rows.push_back(Text(header_buf, {.font_size = 11.5f, .weight = FontWeight::Bold, .color = fg}));
    rows.push_back(Text(split_buf, {.font_size = 10.5f, .color = sub}));
    rows.push_back(Text(footer_buf, {.font_size = 10.0f, .weight = FontWeight::Bold, .color = jank_col}));

    if (p.show_graph) {
        const auto bars = FrameProfiler::instance().recent_frame_ms(p.max_bars);
        std::vector<Widget> bar_widgets;
        bar_widgets.reserve(bars.size());
        const float max_h = 22.0f;
        const float bar_w = std::max(3.0f, (p.width - 24.0f - static_cast<float>(p.max_bars) * 2.0f) /
                                               static_cast<float>(std::max<size_t>(1, p.max_bars)));
        for (size_t i = 0; i < bars.size(); ++i) {
            const float ratio = std::clamp(bars[i] / std::max(1.0f, budget_ms * 2.0f), 0.12f, 1.0f);
            const Color bcol = (bars[i] > budget_ms * 1.5f)
                ? Color::from_rgb(0xEF4444)
                : ((bars[i] > budget_ms) ? Color::from_rgb(0xF59E0B) : Color::from_rgb(0x22C55E));
            bar_widgets.push_back(Container({
                .key = p.key + "_bar_" + std::to_string(i),
                .width = bar_w,
                .height = std::max(2.0f, max_h * ratio),
                .corner_radius = 1.5f,
                .color = bcol
            }));
        }
        rows.push_back(Container({
            .key = p.key + "_graph",
            .height = max_h + 4.0f,
            .padding = EdgeInsets{.left = 0.0f, .top = 4.0f, .right = 0.0f, .bottom = 0.0f},
            .children = {
                Row({
                    .key = p.key + "_bars",
                    .gap = 2.0f,
                    .cross_axis = CrossAxisAlignment::End,
                    .children = std::move(bar_widgets)
                })
            }
        }));
    }

    return Container({
        .key = p.key,
        .width = p.width,
        .padding = EdgeInsets::symmetric(10.0f, 8.0f),
        .corner_radius = 12.0f,
        .border_width = 1.0f,
        .color = bg,
        .border_color = border,
        .children = {
            Column({
                .key = p.key + "_col",
                .gap = 3.0f,
                .children = std::move(rows)
            })
        }
    });
}

// ============================================================================
// 8. SLIVER COMPOSITE WIDGETS (SliverAppBar & SliverTree)
// ============================================================================

struct SliverAppBarProps {
    std::string key = "sliver_app_bar";
    std::string title{};
    std::string subtitle{};
    float collapsed_height = 56.0f;
    float expanded_height = 148.0f;
    bool pinned = true;
    bool floating = false;
    bool is_dark = true;
    AppBarBackdrop backdrop = AppBarBackdrop::Solid;
    std::optional<Color> background_color{};
    std::optional<Widget> leading{};
    std::vector<Widget> actions{};
};

inline Widget SliverAppBar(SliverAppBarProps p) {
    const float min_h = std::max(36.0f, p.collapsed_height);
    const float max_h = std::max(min_h, p.expanded_height);
    const float span = std::max(1.0f, max_h - min_h);
    const auto pal = UiKitPalette::for_mode(p.is_dark);

    const std::string key = p.key;
    const std::string title = p.title;
    const std::string subtitle = p.subtitle;
    const bool is_dark = p.is_dark;
    const AppBarBackdrop backdrop = p.backdrop;
    const std::optional<Color> custom_bg = p.background_color;

    return SliverPersistentHeader({
        .key = key,
        .min_extent = min_h,
        .max_extent = max_h,
        .pinned = p.pinned,
        .floating = p.floating,
        .builder = [=](float shrink_offset, bool overlaps_content) -> Widget {
            const float t = std::clamp(shrink_offset / span, 0.0f, 1.0f);
            const float cur_h = max_h - (max_h - min_h) * t;
            const float title_sz = 26.0f - 8.0f * t;

            GlassStyle g = GlassStyle::none();
            std::optional<Color> bg = custom_bg;
            if (!bg.has_value()) {
                if (backdrop == AppBarBackdrop::ClearGlass) {
                    g = GlassStyle::clear(is_dark);
                } else if (backdrop == AppBarBackdrop::Blur) {
                    g = GlassStyle::frosted(8.0f, is_dark);
                } else {
                    bg = pal.surface;
                }
            }

            std::vector<Widget> col_kids;
            col_kids.push_back(Text(title, {
                .key = key + "_title",
                .font_size = title_sz,
                .weight = FontWeight::Bold,
                .color = pal.label
            }));
            if (!subtitle.empty() && t < 0.75f) {
                Widget sub = Text(subtitle, {
                    .key = key + "_subtitle",
                    .font_size = 13.0f,
                    .color = pal.label_secondary
                });
                sub.opacity = std::clamp(1.0f - t * 1.4f, 0.0f, 1.0f);
                col_kids.push_back(std::move(sub));
            }

            return Container({
                .key = key + "_surface",
                .height = cur_h,
                .padding = EdgeInsets::symmetric(16.0f, 10.0f),
                .border_width = overlaps_content ? 0.75f : 0.0f,
                .color = bg,
                .border_color = is_dark ? Color{255, 255, 255, 28} : Color{0, 0, 0, 18},
                .glass = g,
                .children = {
                    Column({
                        .key = key + "_content",
                        .gap = 4.0f,
                        .main_axis = MainAxisAlignment::End,
                        .children = std::move(col_kids)
                    })
                }
            });
        }
    });
}

struct SliverTreeNode {
    std::string id{};
    std::string label{};
    bool expanded = false;
    std::vector<SliverTreeNode> children{};
};

struct SliverTreeProps {
    std::string key = "sliver_tree";
    std::vector<SliverTreeNode> roots{};
    float row_height = 44.0f;
    float indent_per_level = 18.0f;
    bool is_dark = true;
    std::function<void(const std::string& node_id)> on_toggle{};
    std::function<Widget(const SliverTreeNode& node, uint32_t depth)> row_builder{};
};

inline Widget SliverTree(SliverTreeProps p) {
    struct FlatEntry {
        SliverTreeNode node;
        uint32_t depth = 0;
        bool has_children = false;
    };
    auto flat = std::make_shared<std::vector<FlatEntry>>();
    std::function<void(const std::vector<SliverTreeNode>&, uint32_t)> flatten =
        [&](const std::vector<SliverTreeNode>& nodes, uint32_t depth) {
            for (const auto& n : nodes) {
                const bool has_kids = !n.children.empty();
                flat->push_back(FlatEntry{
                    .node = SliverTreeNode{.id = n.id, .label = n.label, .expanded = n.expanded},
                    .depth = depth,
                    .has_children = has_kids
                });
                if (has_kids && n.expanded) {
                    flatten(n.children, depth + 1);
                }
            }
        };
    flatten(p.roots, 0);

    const float row_h = std::max(28.0f, p.row_height);
    const float indent = p.indent_per_level;
    const bool is_dark = p.is_dark;
    const auto pal = UiKitPalette::for_mode(is_dark);
    const auto on_toggle = std::move(p.on_toggle);
    const auto custom_builder = std::move(p.row_builder);
    const std::string base_key = p.key;

    return SliverList({
        .key = base_key,
        .item_extent = row_h,
        .item_count = flat->size(),
        .item_builder = [=](size_t idx) -> Widget {
            const auto& e = (*flat)[idx];
            if (custom_builder) {
                return custom_builder(e.node, e.depth);
            }
            const std::string nid = e.node.id;
            std::vector<Widget> row_kids;
            if (e.has_children) {
                row_kids.push_back(Icon(
                    e.node.expanded ? Icons.chevron_down : Icons.chevron_right,
                    {.size = 14.0f, .color = pal.label_secondary}));
            } else {
                row_kids.push_back(SizedBox({.width = 14.0f, .height = 14.0f}));
            }
            row_kids.push_back(Text(e.node.label, {
                .font_size = 14.0f,
                .color = pal.label
            }));
            Widget row_box = Container({
                .key = base_key + "_row_" + nid,
                .height = row_h,
                .padding = EdgeInsets{.left = 12.0f + static_cast<float>(e.depth) * indent, .top = 0.0f, .right = 12.0f, .bottom = 0.0f},
                .children = {
                    Row({
                        .gap = 8.0f,
                        .cross_axis = CrossAxisAlignment::Center,
                        .children = std::move(row_kids)
                    })
                }
            });
            if (on_toggle) {
                row_box.gestures.on_tap = [on_toggle, nid]() { on_toggle(nid); };
            }
            return row_box;
        }
    });
}

} // namespace pixelzero
