#pragma once

#include "pixelzero/foundation/animation/curves.hpp"
#include "pixelzero/foundation/handle.hpp"
#include "pixelzero/foundation/render/frame_snapshot.hpp"
#include "pixelzero/foundation/platform/platform_capabilities.hpp"
#include "pixelzero/foundation/render/glass.hpp"
#include "pixelzero/foundation/render/text_engine.hpp"
#include "pixelzero/foundation/ui/gesture.hpp"
#include "pixelzero/foundation/ui/icons.hpp"
#include "pixelzero/foundation/ui/ime.hpp"
#include "pixelzero/foundation/ui/layout.hpp"
#include "pixelzero/foundation/ui/theme.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace pixelzero {

enum class WidgetKind : uint8_t {
    App = 0,
    Scaffold,
    SafeArea,
    AppBar,
    Text,
    RichText,
    Icon,
    Image,
    Container,
    Padding,
    Align,
    Center,
    Row,
    Column,
    Wrap,
    Table,
    Baseline,
    Stack,
    Positioned,
    Expanded,
    SizedBox,
    Button,
    IconButton,
    FloatingActionButton,
    Card,
    TextField,
    TextArea,
    Checkbox,
    Switch,
    Slider,
    ListView,
    ScrollView,
    CustomScrollView,
    TwoDimensionalScrollView,
    SliverToBoxAdapter,
    SliverList,
    SliverGrid,
    SliverPersistentHeader,
    SliverFillRemaining,
    TabBar,
    Dialog,
    BottomSheet,
    Snackbar,
    GestureDetector,
    AnimatedContainer,
    Semantics,
    Divider,
    CircularProgress,
    CustomPaint,
    CustomLayout
};

enum class FontWeight : uint8_t {
    Regular = 0,
    Medium,
    SemiBold,
    Bold
};

enum class TextOverflow : uint8_t {
    Wrap = 0,     // Default: break lines at word boundaries to stay strictly within bounds!
    Ellipsis,     // Truncate last line with "..." when exceeding max_lines / width
    Clip          // Clip cleanly at bounds
};

struct Widget;

// Direct DrawCommand canvas context for CustomPaint widgets (local 0..width x 0..height coordinates)
class PaintContext {
public:
    PaintContext(FrameSnapshot& snap,
                 Rect bounds,
                 float inherited_opacity,
                 TextEngine* text_engine = nullptr,
                 FontHandle default_font = {}) noexcept
        : snap_(snap),
          bounds_(bounds),
          inherited_opacity_(inherited_opacity),
          text_engine_(text_engine),
          default_font_(default_font) {}

    [[nodiscard]] Size size() const noexcept { return {bounds_.w, bounds_.h}; }
    [[nodiscard]] Rect bounds() const noexcept { return bounds_; }

    void rect(Rect local_r, Color fill, float opacity = 1.0f) {
        rounded_rect(local_r, 0.0f, fill, Color{0, 0, 0, 0}, 0.0f, opacity);
    }

    void rounded_rect(Rect local_r, float radius, Color fill,
                      Color border = Color{0, 0, 0, 0}, float border_width = 0.0f,
                      float opacity = 1.0f) {
        snap_.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = to_viewport(local_r),
            .radii = CornerRadii::all(radius),
            .fill_color = fill,
            .border_color = border,
            .border_width = border_width,
            .opacity = opacity * inherited_opacity_
        });
    }

    void gradient_rect(Rect local_r, float radius, Color start, Color end,
                       float angle_deg = 135.0f, float opacity = 1.0f) {
        snap_.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = to_viewport(local_r),
            .radii = CornerRadii::all(radius),
            .fill_color = start,
            .gradient_end_color = end,
            .has_gradient = true,
            .gradient_angle_deg = angle_deg,
            .opacity = opacity * inherited_opacity_
        });
    }

    void circle(Vec2 center, float radius, Color fill,
                Color border = Color{0, 0, 0, 0}, float border_width = 0.0f,
                float opacity = 1.0f) {
        rounded_rect(Rect{center.x - radius, center.y - radius, radius * 2.0f, radius * 2.0f},
                     radius, fill, border, border_width, opacity);
    }

    void arc(Rect local_r, float progress, Color active,
             Color track = Color{0, 0, 0, 0}, float stroke_width = 3.0f,
             float opacity = 1.0f) {
        snap_.commands.push_back(DrawCommand{
            .type = DrawCommandType::CircularArc,
            .bounds = to_viewport(local_r),
            .fill_color = active,
            .border_color = track,
            .opacity = opacity * inherited_opacity_,
            .stroke_width = stroke_width,
            .progress = std::clamp(progress, 0.0f, 1.0f)
        });
    }

    void line(Vec2 p0, Vec2 p1, Color color, float stroke_width = 2.0f, float opacity = 1.0f) {
        const float dx = p1.x - p0.x;
        const float dy = p1.y - p0.y;
        const float len = std::hypot(dx, dy);
        if (len <= 0.01f) return;
        const float angle = std::atan2(dy, dx);
        const float cx = (p0.x + p1.x) * 0.5f;
        const float cy = (p0.y + p1.y) * 0.5f;
        const float sw = std::max(1.0f, stroke_width);
        push_rotation(Vec2{cx, cy}, angle);
        rounded_rect(Rect{cx - len * 0.5f - sw * 0.5f, cy - sw * 0.5f, len + sw, sw},
                     sw * 0.5f, color, Color{0, 0, 0, 0}, 0.0f, opacity);
        pop_rotation();
    }

    void text(Vec2 pos, const std::string& content, Color color,
              float font_size = 14.0f, bool bold = false, float opacity = 1.0f) {
        if (content.empty()) return;
        DrawCommand cmd{
            .type = DrawCommandType::GlyphRun,
            .bounds = Rect{bounds_.x + pos.x, bounds_.y + pos.y, bounds_.w, font_size * 1.35f},
            .fill_color = color,
            .opacity = opacity * inherited_opacity_,
            .text = content,
            .font_size = font_size,
            .font_bold = bold
        };
        if (text_engine_ && default_font_.is_valid()) {
            const uint32_t px = static_cast<uint32_t>(std::max(8.0f, std::round(font_size)));
            if (auto sh = text_engine_->shape_and_rasterize_cached(default_font_, content, px); sh.has_value()) {
                cmd.bounds.w = sh.value()->total_width + 2.0f;
                cmd.bounds.h = sh.value()->line_height;
                cmd.glyphs = sh.value()->quads;
            }
        }
        snap_.commands.push_back(std::move(cmd));
    }

    void icon(Rect local_r, IconData ic, Color color,
              float stroke_width = 2.0f, float rotation_rad = 0.0f, float opacity = 1.0f) {
        snap_.commands.push_back(DrawCommand{
            .type = DrawCommandType::VectorIcon,
            .bounds = to_viewport(local_r),
            .fill_color = color,
            .opacity = opacity * inherited_opacity_,
            .icon_id = static_cast<uint16_t>(ic.id),
            .stroke_width = stroke_width,
            .icon_rotation = rotation_rad
        });
    }

    void push_clip(Rect local_r) {
        snap_.commands.push_back(DrawCommand{
            .type = DrawCommandType::PushClip,
            .bounds = to_viewport(local_r)
        });
        ++clip_depth_;
    }

    void pop_clip() {
        if (clip_depth_ == 0) return;
        snap_.commands.push_back(DrawCommand{.type = DrawCommandType::PopClip});
        --clip_depth_;
    }

    void push_opacity(float op) {
        snap_.commands.push_back(DrawCommand{
            .type = DrawCommandType::PushOpacity,
            .opacity = std::clamp(op, 0.0f, 1.0f)
        });
        ++opacity_depth_;
    }

    void pop_opacity() {
        if (opacity_depth_ == 0) return;
        snap_.commands.push_back(DrawCommand{.type = DrawCommandType::PopOpacity});
        --opacity_depth_;
    }

    void push_rotation(Vec2 local_pivot, float angle_rad) {
        snap_.commands.push_back(DrawCommand{
            .type = DrawCommandType::PushRotation,
            .bounds = Rect{bounds_.x + local_pivot.x, bounds_.y + local_pivot.y, 0.0f, 0.0f},
            .icon_rotation = angle_rad
        });
        ++rotation_depth_;
    }

    void pop_rotation() {
        if (rotation_depth_ == 0) return;
        snap_.commands.push_back(DrawCommand{.type = DrawCommandType::PopRotation});
        --rotation_depth_;
    }

    void emit(DrawCommand cmd) {
        snap_.commands.push_back(std::move(cmd));
    }

    // Automatically closes any unbalanced push_* calls made inside user callbacks
    void finalize() {
        while (rotation_depth_ > 0) pop_rotation();
        while (opacity_depth_ > 0) pop_opacity();
        while (clip_depth_ > 0) pop_clip();
    }

private:
    [[nodiscard]] Rect to_viewport(Rect local_r) const noexcept {
        return Rect{bounds_.x + local_r.x, bounds_.y + local_r.y, local_r.w, local_r.h};
    }

    FrameSnapshot& snap_;
    Rect bounds_{};
    float inherited_opacity_ = 1.0f;
    TextEngine* text_engine_ = nullptr;
    FontHandle default_font_{};
    uint32_t clip_depth_ = 0;
    uint32_t opacity_depth_ = 0;
    uint32_t rotation_depth_ = 0;
};

// Delegate context for CustomLayout widgets (measure & position children arbitrarily)
class CustomLayoutContext {
public:
    using LayoutFn = std::function<Size(size_t index, BoxConstraints cc)>;
    using PositionFn = std::function<void(size_t index, Vec2 local_offset)>;
    using IntrinsicFn = std::function<float(size_t index, IntrinsicAxis axis, IntrinsicMode mode)>;

    CustomLayoutContext(BoxConstraints constraints,
                        size_t child_count,
                        LayoutFn layout_fn,
                        PositionFn position_fn,
                        IntrinsicFn intrinsic_fn) noexcept
        : constraints_(constraints),
          child_count_(child_count),
          layout_fn_(std::move(layout_fn)),
          position_fn_(std::move(position_fn)),
          intrinsic_fn_(std::move(intrinsic_fn)) {}

    [[nodiscard]] BoxConstraints constraints() const noexcept { return constraints_; }
    [[nodiscard]] size_t child_count() const noexcept { return child_count_; }

    Size layout_child(size_t index, BoxConstraints cc) {
        return (layout_fn_ && index < child_count_) ? layout_fn_(index, cc) : Size{};
    }

    void position_child(size_t index, Vec2 local_offset) {
        if (position_fn_ && index < child_count_) position_fn_(index, local_offset);
    }

    [[nodiscard]] float child_intrinsic_size(size_t index, IntrinsicAxis axis, IntrinsicMode mode = IntrinsicMode::Max) {
        return (intrinsic_fn_ && index < child_count_) ? intrinsic_fn_(index, axis, mode) : 0.0f;
    }

private:
    BoxConstraints constraints_{};
    size_t child_count_ = 0;
    LayoutFn layout_fn_;
    PositionFn position_fn_;
    IntrinsicFn intrinsic_fn_;
};

struct CustomEscapeSpec {
    std::function<void(PaintContext&)> on_paint{};
    std::function<void(PaintContext&)> on_foreground_paint{};
    bool clip_to_bounds = false;
    std::function<Size(CustomLayoutContext&)> on_layout{};
};

struct SliverSpec {
    float item_extent = 0.0f;           // Fixed main-axis extent per item (0 = measure children)
    float min_extent = 0.0f;            // SliverPersistentHeader collapsed extent
    float max_extent = 0.0f;            // SliverPersistentHeader expanded extent
    bool pinned = false;                // Stays pinned at viewport leading edge
    bool floating = false;              // Reappears immediately on reverse scroll
    uint32_t cross_axis_count = 2;      // SliverGrid column/row count
    float main_axis_spacing = 8.0f;     // SliverGrid main-axis gap
    float cross_axis_spacing = 8.0f;    // SliverGrid cross-axis gap
    float child_aspect_ratio = 1.0f;    // SliverGrid width/height ratio when item_extent == 0
    float cache_extent = 250.0f;        // CustomScrollView pre-layout cache margin
    size_t item_count = 0;              // Lazy builder item count (SliverList / SliverGrid)
    std::function<Widget(size_t index)> item_builder{};
    std::function<Widget(float shrink_offset, bool overlaps_content)> header_builder{};

    // TwoDimensionalScrollView (2D sliver viewport over independent X & Y axes)
    size_t row_count = 0;
    size_t col_count = 0;
    float cell_width = 120.0f;
    float cell_height = 44.0f;
    uint32_t pinned_rows = 0;
    uint32_t pinned_cols = 0;
    float scroll_offset_x = 0.0f;
    float scroll_offset_y = 0.0f;
    std::function<Widget(ChildVicinity vicinity)> cell_builder{};
    std::function<void(float x, float y)> on_scroll_2d{};
};

struct Widget {
    WidgetKind kind = WidgetKind::Container;
    std::string key;                       // Explicit key for Element reconciliation
    std::string text;                      // Text, Button label, AppBar title, Semantics label
    std::optional<float> width;
    std::optional<float> height;
    EdgeInsets padding{};
    float gap = 0.0f;
    float run_spacing = 0.0f;              // Wrap cross-axis run spacing / Table row spacing
    float baseline_offset = 0.0f;          // Baseline widget target distance from top to alphabetic baseline
    uint32_t table_columns = 0;            // Table column count (0 => infer from children)
    float flex = 0.0f;
    float font_size = 0.0f;                // 0 => use ExpressiveTheme body size
    FontWeight font_weight = FontWeight::Regular;
    TextOverflow text_overflow = TextOverflow::Wrap;
    uint32_t max_lines = 0;                // 0 => unlimited lines when wrapping
    float corner_radius = 0.0f;
    float border_width = 0.0f;
    float opacity = 1.0f;
    float translate_x = 0.0f;
    float translate_y = 0.0f;
    float scale = 1.0f;
    float rotation_deg = 0.0f;             // 2D subtree rotation around widget center in degrees
    std::string hero_tag{};                // Flutter-style Hero shared-element tag (300ms EaseInOut morph!)
    float elevation = 0.0f;
    float scroll_offset = 0.0f;
    float auto_scroll_target = -1.0f;      // When >= 0, ScrollView smoothly glides to this offset
    int32_t scroll_to_child_index = -1;    // When >= 0, ScrollView glides to EXACT laid-out position of child[index] (zero drift!)
    float scroll_to_child_lead = 32.0f;    // Leading margin kept above the focused child in ScrollView
    bool scroll_to_child_center = false;   // When true, centers child[index] vertically inside ScrollView viewport
    bool animate_opacity = false;          // Smooth 400ms cubic-bezier opacity & scale transition on keyed widgets
    float slider_value = 0.0f;
    float slider_track_height = 0.0f;              // 0 = default 6dp track
    float slider_thumb_size = 0.0f;                // 0 = default 22dp circle; >0 = circular thumb diameter
    bool slider_wavy = false;              // Material 3 Expressive sine-wave progress bar
    bool slider_wave_active = false;       // Animates sine-wave amplitude when playing
    bool icon_spin = false;                // Smooth GPU-rotated VectorIcon (e.g. Lucide loader)
    float sliding_indicator_pos = -1.0f;   // For spring-sliding tab/segment pill in [0, N-1]
    uint32_t sliding_indicator_count = 0;
    Color sliding_active_color = Color::from_rgb(0xFA2D48);
    Color sliding_inactive_color = Color::from_rgb(0xAEAEB2);
    float karaoke_progress = -1.0f;        // [0..1] live karaoke sweep progress when >= 0
    bool blocks_hit_test = false;          // Z-index modal barrier: stops events reaching lower Stack siblings!
    bool draggable_sheet = false;          // Drag down to dismiss / up to expand sheet!
    bool reorder_handle = false;           // Tap = normal action, 260ms long-press = drag reorder!
    bool reorderable_list = false;         // DraggableList: enables live drag-and-drop reordering of DraggableListItems
    bool draggable_list_item = false;      // DraggableListItem: marks a child eligible for drag reordering
    bool scroll_horizontal = false;
    bool scroll_shrink_wrap = false;
    bool scroll_is_refreshing = false;     // Pull-to-refresh active fetch state
    std::function<void()> on_refresh{};    // Pull-to-refresh trigger callback
    bool checked = false;
    bool focused = false;
    bool secure = false;
    std::string placeholder{};
    bool relayout_boundary = false;        // Isolates leaf relayouts from parent
    bool jelly_press = false;              // Playful iOS 26/27 spring press scale + local glass bloom
    Alignment alignment = Alignment::TopLeft;
    MainAxisAlignment main_axis = MainAxisAlignment::Start;
    CrossAxisAlignment cross_axis = CrossAxisAlignment::Start;
    TextDirection direction = TextDirection::Ltr;
    std::optional<float> pos_left;
    std::optional<float> pos_top;
    std::optional<float> pos_right;
    std::optional<float> pos_bottom;
    std::optional<Color> background_color;
    std::optional<Color> gradient_end_color;
    float gradient_angle_deg = 135.0f;
    std::optional<Color> foreground_color;
    std::optional<Color> border_color;
    GlassStyle glass = GlassStyle::none();
    IconData icon{};
    IconData leading_icon{};
    float icon_stroke_width = 2.0f;
    TextureHandle image_texture{};
    std::string image_path{};
    std::string image_url{};               // Lazy network image URL: fetched ONLY when widget passes visibility culling!
    GestureCallbacks gestures{};
    std::function<void(size_t)> on_slide_select{};
    std::function<void()> on_sheet_dismiss{};
    std::shared_ptr<SliverSpec> sliver{};  // Present only on CustomScrollView & Sliver* widgets
    std::shared_ptr<CustomEscapeSpec> custom_escape{}; // Present only on CustomPaint & CustomLayout widgets
    std::function<void(size_t)> on_drag_start{};
    std::function<void(size_t, size_t)> on_drag_end{};
    std::function<void(size_t, size_t)> on_reorder{};
    std::function<void()> on_reorder_start{};
    std::function<void(float)> on_reorder_drag{};
    std::function<void()> on_reorder_end{};
    std::function<void(const std::string&)> on_text_changed{};
    std::function<void(const std::string&)> on_text_submit{};
    TextInputType keyboard_type = TextInputType::Text;
    TextInputAction text_input_action = TextInputAction::Done;
    std::function<void()> on_focus_enter{};
    std::function<void()> on_focus_exit{};
    std::vector<Widget> children;
};

// --- Plain Designated-Initializer Props Structs (Zero Raw Pointers in App Code) ---

struct TextProps {
    std::string key{};
    float font_size = 0.0f;
    FontWeight weight = FontWeight::Regular;
    std::optional<Color> color{};
    TextOverflow overflow = TextOverflow::Wrap;
    uint32_t max_lines = 0;
    float karaoke_progress = -1.0f;
};

struct IconProps {
    std::string key{};
    float size = 24.0f;
    float stroke_width = 2.0f;
    std::optional<Color> color{};
};

struct ContainerProps {
    std::string key{};
    std::optional<float> width{};
    std::optional<float> height{};
    EdgeInsets padding{};
    float corner_radius = 0.0f;
    float border_width = 0.0f;
    std::optional<Color> color{};
    std::optional<Color> gradient_end{};
    float gradient_angle_deg = 135.0f;
    std::optional<Color> border_color{};
    GlassStyle glass = GlassStyle::none();
    bool relayout_boundary = false;
    std::vector<Widget> children{};
};

struct FlexProps {
    std::string key{};
    float gap = 0.0f;
    MainAxisAlignment main_axis = MainAxisAlignment::Start;
    CrossAxisAlignment cross_axis = CrossAxisAlignment::Start;
    TextDirection direction = TextDirection::Ltr;
    std::vector<Widget> children{};
};

struct ButtonProps {
    std::string key{};
    std::string label{};
    IconData icon{};
    std::optional<float> width{};
    std::optional<float> height{};
    std::optional<float> corner_radius{};
    float font_size = 0.0f;
    FontWeight weight = FontWeight::Bold;
    std::optional<Color> color{};
    std::optional<Color> text_color{};
    std::optional<Color> border_color{};
    float border_width = 0.0f;
    GlassStyle glass = GlassStyle::none();
    std::function<void()> on_tap{};
};

struct BottomNavItem {
    IconData icon{};
    std::string label{};
};

struct BottomNavBarProps {
    std::string key{};
    std::vector<BottomNavItem> items{};
    size_t active_index = 0;
    // Alpha zero inherits the corresponding palette role.
    Color active_color{0, 0, 0, 0};
    Color inactive_color{0, 0, 0, 0};
    GlassStyle glass = GlassStyle::none();
    std::function<void(size_t)> on_select{};
    ControlPalette palette = ControlPalette::for_mode(true);
};

struct CircularProgressProps {
    std::string key{};
    float size = 220.0f;
    float progress = 1.0f;
    float stroke_width = 8.0f;
    Color color = Color::from_rgb(0xFF9F0A);
    Color track_color = Color::from_rgb(0x2C2C2E);
    std::vector<Widget> children{};
};

struct ScaffoldProps {
    std::string key{};
    std::optional<Widget> app_bar{};
    std::optional<Widget> body{};
    std::optional<Widget> bottom_bar{};
    std::optional<Widget> fab{};
    std::optional<Widget> overlay{};
    std::optional<Color> background_color{};
    bool extend_body_behind_app_bar = false;
    bool resize_to_avoid_bottom_inset = true;
};

struct AppBarProps {
    std::string key{};
    std::string title{};
    GlassStyle glass = GlassStyle::frosted(20.0f); // Liquid Glass floating chrome by default
};

struct SizedBoxProps {
    std::string key{};
    std::optional<float> width{};
    std::optional<float> height{};
    std::vector<Widget> children{};
};

struct PaddingProps {
    std::string key{};
    EdgeInsets padding{};
    std::vector<Widget> children{};
};

struct AlignProps {
    std::string key{};
    Alignment alignment = Alignment::Center;
    std::vector<Widget> children{};
};

struct PositionedProps {
    std::string key{};
    std::optional<float> left{};
    std::optional<float> top{};
    std::optional<float> right{};
    std::optional<float> bottom{};
    std::vector<Widget> children{};
};

struct ExpandedProps {
    std::string key{};
    float flex = 1.0f;
    std::vector<Widget> children{};
};

struct ToggleProps {
    std::string key{};
    std::string label{};
    bool value = false;
    std::function<void()> on_tap{};
};

struct SliderProps {
    std::string key{};
    float value = 0.5f;
    std::optional<float> width{};
    std::optional<float> height{};
    std::optional<float> track_height{};
    std::optional<float> thumb_size{};
    std::optional<Color> active_color{};
    bool wavy = false;
    bool wave_active = false;
    std::function<void(float)> on_changed{};
};

struct TextFieldProps {
    std::string key{};
    std::string text{};
    std::string placeholder{};
    IconData leading_icon{};
    std::optional<float> width{};
    bool multiline = false;
    bool secure = false;
    bool focused = false;
    TextInputType keyboard_type = TextInputType::Text;
    TextInputAction text_input_action = TextInputAction::Done;
    std::function<void()> on_tap{};
    std::function<void(const std::string&)> on_changed{};
    std::function<void(const std::string&)> on_submit{};
    std::function<void()> on_focus_enter{};
    std::function<void()> on_focus_exit{};
};

struct ScrollProps {
    std::string key{};
    float scroll_offset = 0.0f;
    float auto_scroll_target = -1.0f;
    int32_t scroll_to_child_index = -1;
    float scroll_to_child_lead = 32.0f;
    bool scroll_to_child_center = false;
    float gap = 0.0f;
    bool horizontal = false;
    bool is_refreshing = false;
    EdgeInsets padding{};
    std::vector<Widget> children{};
    std::function<void(float)> on_scroll{};
    std::function<void()> on_refresh{};
    bool shrink_wrap = false; // Size to content, up to the available scroll extent.
};

struct OverlayProps {
    std::string key{};
    std::string title{};
    GlassStyle glass = GlassStyle::frosted(24.0f);
    std::vector<Widget> children{};
};

// --- Expressive Core v1 Widget Builders ---

inline Widget Text(std::string content, TextProps p = {}) {
    return Widget{
        .kind = WidgetKind::Text,
        .key = std::move(p.key),
        .text = std::move(content),
        .font_size = p.font_size,
        .font_weight = p.weight,
        .text_overflow = p.overflow,
        .max_lines = p.max_lines,
        .karaoke_progress = p.karaoke_progress,
        .foreground_color = p.color
    };
}

inline Widget RichText(std::string content, TextProps p = {}) {
    Widget w = Text(std::move(content), std::move(p));
    w.kind = WidgetKind::RichText;
    return w;
}

inline Widget Icon(IconData icon, IconProps p = {}) {
    return Widget{
        .kind = WidgetKind::Icon,
        .key = std::move(p.key),
        .width = p.size,
        .height = p.size,
        .relayout_boundary = true,
        .foreground_color = p.color,
        .icon = icon,
        .icon_stroke_width = p.stroke_width
    };
}

inline Widget Icon(std::string glyph, TextProps p = {}) {
    Widget w = Text(std::move(glyph), std::move(p));
    w.kind = WidgetKind::Icon;
    return w;
}

inline Widget Image(TextureHandle tex, float w, float h, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::Image,
        .key = std::move(key),
        .width = w,
        .height = h,
        .image_texture = tex
    };
}

inline Widget Container(ContainerProps p) {
    return Widget{
        .kind = WidgetKind::Container,
        .key = std::move(p.key),
        .width = p.width,
        .height = p.height,
        .padding = p.padding,
        .corner_radius = p.corner_radius,
        .border_width = p.border_width,
        .relayout_boundary = p.relayout_boundary || (p.width.has_value() && p.height.has_value()),
        .background_color = p.color,
        .gradient_end_color = p.gradient_end,
        .gradient_angle_deg = p.gradient_angle_deg,
        .border_color = p.border_color,
        .glass = p.glass,
        .children = std::move(p.children)
    };
}

inline Widget AnimatedContainer(ContainerProps p) {
    Widget w = Container(std::move(p));
    w.kind = WidgetKind::AnimatedContainer;
    return w;
}

inline Widget Card(ContainerProps p) {
    if (p.corner_radius == 0.0f) p.corner_radius = 14.0f;
    Widget w = Container(std::move(p));
    w.kind = WidgetKind::Card;
    return w;
}

inline Widget Padding(PaddingProps p) {
    return Widget{
        .kind = WidgetKind::Padding,
        .key = std::move(p.key),
        .padding = p.padding,
        .children = std::move(p.children)
    };
}

inline Widget SafeArea(EdgeInsets insets, Widget child, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::SafeArea,
        .key = std::move(key),
        .padding = insets,
        .children = {std::move(child)}
    };
}

struct SystemInsets {
    float top = 44.0f;
    float bottom = 20.0f;
    float left = 0.0f;
    float right = 0.0f;
    float keyboard_height = 0.0f;
};

struct PlatformInsets {
    static SystemInsets& get() noexcept {
        static SystemInsets g_insets{};
        return g_insets;
    }
    static void set(SystemInsets v) noexcept {
        float kb = get().keyboard_height;
        if (v.keyboard_height <= 0.0f && kb > 0.0f) v.keyboard_height = kb;
        get() = v;
    }
    static void set_keyboard_height(float h) noexcept {
        get().keyboard_height = std::max(0.0f, h);
    }
};

enum class Orientation : uint8_t {
    Portrait = 0,
    Landscape
};

struct MediaQueryData {
    float width = 390.0f;
    float height = 844.0f;
    float framebuffer_width = 1170.0f;
    float framebuffer_height = 2532.0f;
    float device_pixel_ratio = 3.0f;
    Orientation orientation = Orientation::Portrait;
    TargetPlatform platform = compile_time_platform();
    DeviceFormFactor form_factor = is_desktop_platform(compile_time_platform())
        ? DeviceFormFactor::Desktop
        : DeviceFormFactor::Phone;

    [[nodiscard]] bool is_landscape() const noexcept { return orientation == Orientation::Landscape; }
    [[nodiscard]] bool is_portrait() const noexcept { return orientation == Orientation::Portrait; }
    [[nodiscard]] bool is_desktop() const noexcept { return is_desktop_platform(platform) || form_factor == DeviceFormFactor::Desktop; }
    [[nodiscard]] bool is_mobile() const noexcept { return is_mobile_platform(platform); }
    [[nodiscard]] bool is_tablet() const noexcept {
        return form_factor == DeviceFormFactor::Tablet ||
               (!is_desktop_platform(platform) && std::min(width, height) >= 600.0f);
    }
    // Material/Flutter adaptive width breakpoints
    [[nodiscard]] bool is_compact() const noexcept { return width < 600.0f; }
    [[nodiscard]] bool is_medium() const noexcept { return width >= 600.0f && width < 1024.0f; }
    [[nodiscard]] bool is_expanded() const noexcept { return width >= 1024.0f; }
    [[nodiscard]] int responsive_columns(int phone_cols = 2, int tablet_cols = 3, int desktop_cols = 4) const noexcept {
        if (width >= 1024.0f) return desktop_cols;
        if (width >= 600.0f) return tablet_cols;
        return phone_cols;
    }
    [[nodiscard]] SystemInsets insets() const noexcept { return PlatformInsets::get(); }
    [[nodiscard]] float keyboard_height() const noexcept { return PlatformInsets::get().keyboard_height; }
};

struct MediaQuery {
    static MediaQueryData& of() noexcept {
        static MediaQueryData g_mq{};
        return g_mq;
    }
    static void update(float logical_w, float logical_h, float dpr,
                       TargetPlatform plat = compile_time_platform(),
                       float fb_w = 0.0f, float fb_h = 0.0f) noexcept {
        auto& m = of();
        m.width = std::max(1.0f, logical_w);
        m.height = std::max(1.0f, logical_h);
        m.device_pixel_ratio = std::max(0.5f, dpr);
        m.framebuffer_width = (fb_w > 0.0f) ? fb_w : (m.width * m.device_pixel_ratio);
        m.framebuffer_height = (fb_h > 0.0f) ? fb_h : (m.height * m.device_pixel_ratio);
        m.orientation = (m.width > m.height * 1.05f) ? Orientation::Landscape : Orientation::Portrait;
        m.platform = plat;
        if (is_desktop_platform(plat)) {
            m.form_factor = DeviceFormFactor::Desktop;
        } else if (std::min(m.width, m.height) >= 600.0f) {
            m.form_factor = DeviceFormFactor::Tablet;
        } else {
            m.form_factor = DeviceFormFactor::Phone;
        }
    }
    [[nodiscard]] static bool is_landscape() noexcept { return of().is_landscape(); }
    [[nodiscard]] static bool is_portrait() noexcept { return of().is_portrait(); }
    [[nodiscard]] static bool is_tablet() noexcept { return of().is_tablet(); }
    [[nodiscard]] static bool is_desktop() noexcept { return of().is_desktop(); }
    [[nodiscard]] static bool is_mobile() noexcept { return of().is_mobile(); }
    [[nodiscard]] static bool is_compact() noexcept { return of().is_compact(); }
    [[nodiscard]] static bool is_medium() noexcept { return of().is_medium(); }
    [[nodiscard]] static bool is_expanded() noexcept { return of().is_expanded(); }
    [[nodiscard]] static DeviceFormFactor form_factor() noexcept { return of().form_factor; }
    [[nodiscard]] static TargetPlatform platform() noexcept { return of().platform; }
    [[nodiscard]] static float width() noexcept { return of().width; }
    [[nodiscard]] static float height() noexcept { return of().height; }
    [[nodiscard]] static float device_pixel_ratio() noexcept { return of().device_pixel_ratio; }
    [[nodiscard]] static int responsive_columns(int phone_cols = 2, int tablet_cols = 3, int desktop_cols = 4) noexcept {
        return of().responsive_columns(phone_cols, tablet_cols, desktop_cols);
    }
};

// Flutter-style SafeArea driven by real OS platform WindowInsets (status bar / cutout / nav bar!)
inline Widget SafeArea(Widget child, bool top = true, bool bottom = true, std::string key = {}) {
    if (MediaQuery::is_desktop()) {
        return SafeArea(EdgeInsets{0.0f, 0.0f, 0.0f, 0.0f}, std::move(child), std::move(key));
    }
    const auto ins = PlatformInsets::get();
    return SafeArea(EdgeInsets{
        .left = ins.left,
        .top = top ? ins.top : 0.0f,
        .right = ins.right,
        .bottom = bottom ? ins.bottom : 0.0f
    }, std::move(child), std::move(key));
}

inline Widget Align(AlignProps p) {
    return Widget{
        .kind = WidgetKind::Align,
        .key = std::move(p.key),
        .alignment = p.alignment,
        .children = std::move(p.children)
    };
}

inline Widget Center(Widget child, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::Center,
        .key = std::move(key),
        .alignment = Alignment::Center,
        .children = {std::move(child)}
    };
}

inline Widget Row(FlexProps p) {
    return Widget{
        .kind = WidgetKind::Row,
        .key = std::move(p.key),
        .gap = p.gap,
        .main_axis = p.main_axis,
        .cross_axis = p.cross_axis,
        .direction = p.direction,
        .children = std::move(p.children)
    };
}

inline Widget Column(FlexProps p) {
    return Widget{
        .kind = WidgetKind::Column,
        .key = std::move(p.key),
        .gap = p.gap,
        .main_axis = p.main_axis,
        .cross_axis = p.cross_axis,
        .direction = p.direction,
        .children = std::move(p.children)
    };
}

inline Widget Stack(std::vector<Widget> children, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::Stack,
        .key = std::move(key),
        .children = std::move(children)
    };
}

inline Widget Positioned(PositionedProps p) {
    return Widget{
        .kind = WidgetKind::Positioned,
        .key = std::move(p.key),
        .pos_left = p.left,
        .pos_top = p.top,
        .pos_right = p.right,
        .pos_bottom = p.bottom,
        .children = std::move(p.children)
    };
}

inline Widget Expanded(ExpandedProps p) {
    return Widget{
        .kind = WidgetKind::Expanded,
        .key = std::move(p.key),
        .flex = p.flex,
        .children = std::move(p.children)
    };
}

inline Widget SizedBox(SizedBoxProps p) {
    return Widget{
        .kind = WidgetKind::SizedBox,
        .key = std::move(p.key),
        .width = p.width,
        .height = p.height,
        .relayout_boundary = p.width.has_value() && p.height.has_value(),
        .children = std::move(p.children)
    };
}

inline Widget Button(ButtonProps p) {
    return Widget{
        .kind = WidgetKind::Button,
        .key = std::move(p.key),
        .text = std::move(p.label),
        .width = p.width,
        .height = p.height,
        .padding = EdgeInsets::symmetric(18.0f, 10.0f),
        .font_size = p.font_size,
        .font_weight = p.weight,
        .corner_radius = p.corner_radius.value_or(14.0f),
        .border_width = p.border_width,
        .jelly_press = true,
        .background_color = p.color,
        .foreground_color = p.text_color,
        .border_color = p.border_color,
        .glass = p.glass,
        .icon = p.icon,
        .gestures = GestureCallbacks{.on_tap = std::move(p.on_tap)}
    };
}

inline Widget Spacer(float flex = 1.0f) {
    return Expanded({.flex = flex});
}

inline Widget Divider(Color color = Color::from_rgb(0x2C2C2E), float thickness = 1.0f) {
    return Widget{
        .kind = WidgetKind::Divider,
        .height = thickness,
        .background_color = color
    };
}

inline Widget CircularProgress(CircularProgressProps p) {
    return Widget{
        .kind = WidgetKind::CircularProgress,
        .key = std::move(p.key),
        .width = p.size,
        .height = p.size,
        .border_width = p.stroke_width,
        .slider_value = std::clamp(p.progress, 0.0f, 1.0f),
        .relayout_boundary = true,
        .background_color = p.track_color,
        .foreground_color = p.color,
        .children = std::move(p.children)
    };
}

inline Widget GestureDetector(GestureCallbacks cbs, Widget child, std::string key = {});

// Equal tab slots keep drag selection, the indicator and labels aligned.
inline Widget BottomNavigationBar(BottomNavBarProps p) {
    if (p.items.empty()) return SizedBox({.height = 0.0f});
    p.active_index = std::min(p.active_index, p.items.size() - 1);
    if (!p.active_color.a) p.active_color = p.palette.accent;
    if (!p.inactive_color.a) p.inactive_color = p.palette.muted;
    std::vector<Widget> tabs;
    tabs.reserve(p.items.size());
    for (size_t i = 0; i < p.items.size(); ++i) {
        const bool active = (i == p.active_index);
        Color fg = active ? p.active_color : p.inactive_color;
        auto on_select = p.on_select;
        tabs.push_back(Expanded({
            .flex = 1.0f,
            .children = {
                GestureDetector(
                    GestureCallbacks{.on_tap = [on_select, i]() { if (on_select) on_select(i); }},
                    Container({
                        .key = "nav_tab_" + std::to_string(i),
                        .height = 56.0f,
                        .padding = EdgeInsets::symmetric(4.0f, 6.0f),
                        .corner_radius = 16.0f,
                        .children = {
                            Center(Column({
                                .gap = 3.0f,
                                .main_axis = MainAxisAlignment::Center,
                                .cross_axis = CrossAxisAlignment::Center,
                                .children = {
                                    Icon(p.items[i].icon, {.size = 21.0f, .stroke_width = active ? 2.2f : 1.8f, .color = fg}),
                                    Text(p.items[i].label, {.font_size = 12.5f, .weight = active ? FontWeight::Bold : FontWeight::Medium,
                                          .color = fg, .overflow = TextOverflow::Ellipsis, .max_lines = 1})
                                }
                            }))
                        }
                    })
                )
            }
        }));
    }

    const auto insets = PlatformInsets::get();
    return Padding({
        .padding = EdgeInsets{.left = insets.left + 12.0f, .top = 8.0f, .right = insets.right + 12.0f,
                              .bottom = std::max(12.0f, insets.bottom + 4.0f)},
        .children = {
            Widget{
                .kind = WidgetKind::Container,
                .key = p.key.empty() ? "bottom_nav_glass" : p.key,
                .height = 66.0f,
                .padding = EdgeInsets::symmetric(6.0f, 5.0f),
                .corner_radius = 22.0f,
                .border_width = 1.0f,
                .sliding_indicator_pos = static_cast<float>(p.active_index),
                .sliding_indicator_count = static_cast<uint32_t>(p.items.size()),
                .sliding_active_color = p.active_color,
                .sliding_inactive_color = p.inactive_color,
                .background_color = p.palette.panel,
                .foreground_color = p.active_color.with_alpha(32),
                .border_color = p.palette.edge,
                .glass = p.glass,
                .on_slide_select = std::move(p.on_select),
                .children = {
                    Row({
                        .main_axis = MainAxisAlignment::SpaceEvenly,
                        .cross_axis = CrossAxisAlignment::Center,
                        .children = std::move(tabs)
                    })
                }
            }
        }
    });
}

inline Widget IconButton(ButtonProps p) {
    Widget w = Button(std::move(p));
    w.kind = WidgetKind::IconButton;
    w.padding = EdgeInsets::all(10.0f);
    w.corner_radius = 9999.0f;
    return w;
}

inline Widget FloatingActionButton(ButtonProps p) {
    if (p.glass.mode == GlassMode::None) {
        p.glass = GlassStyle::tinted(Color::from_rgb(0x4F46E5), 0.35f, 18.0f);
    }
    Widget w = Button(std::move(p));
    w.kind = WidgetKind::FloatingActionButton;
    w.width = 56.0f;
    w.height = 56.0f;
    w.corner_radius = 18.0f;
    return w;
}

inline Widget AppBar(AppBarProps p) {
    return Widget{
        .kind = WidgetKind::AppBar,
        .key = std::move(p.key),
        .text = std::move(p.title),
        .height = 56.0f,
        .padding = EdgeInsets::symmetric(16.0f, 12.0f),
        .glass = p.glass
    };
}

inline Widget Scaffold(ScaffoldProps p) {
    // Automatically lift body above the active software keyboard (iOS / Android IME)
    if (p.resize_to_avoid_bottom_inset && p.body) {
        const float kb_h = PlatformInsets::get().keyboard_height;
        if (kb_h > 1.0f) {
            p.body = Padding({
                .padding = EdgeInsets{.bottom = kb_h},
                .children = {std::move(*p.body)}
            });
        }
    }
    // True iOS 26/27 Edge-to-Edge ZStack: floating bars & modal overlays sit optically OVER body content!
    if (!p.extend_body_behind_app_bar && !p.bottom_bar && !p.fab && !p.overlay) {
        std::vector<Widget> main_col;
        if (p.app_bar) main_col.push_back(std::move(*p.app_bar));
        if (p.body) main_col.push_back(Expanded({.flex = 1.0f, .children = {std::move(*p.body)}}));
        return Widget{
            .kind = WidgetKind::Scaffold,
            .key = std::move(p.key),
            .background_color = p.background_color,
            .children = std::move(main_col)
        };
    }

    std::vector<Widget> layers;
    if (p.extend_body_behind_app_bar) {
        if (p.body) layers.push_back(std::move(*p.body));
        if (p.app_bar) {
            layers.push_back(Align({
                .alignment = Alignment::TopCenter,
                .children = {std::move(*p.app_bar)}
            }));
        }
    } else {
        std::vector<Widget> main_col;
        if (p.app_bar) main_col.push_back(std::move(*p.app_bar));
        if (p.body) main_col.push_back(Expanded({.flex = 1.0f, .children = {std::move(*p.body)}}));
        layers.push_back(Column({
            .cross_axis = CrossAxisAlignment::Stretch,
            .children = std::move(main_col)
        }));
    }
    if (p.bottom_bar) {
        layers.push_back(Align({
            .alignment = Alignment::BottomCenter,
            .children = {std::move(*p.bottom_bar)}
        }));
    }
    if (p.fab) {
        layers.push_back(Align({
            .alignment = Alignment::BottomRight,
            .children = {std::move(*p.fab)}
        }));
    }
    if (p.overlay) {
        layers.push_back(std::move(*p.overlay));
    }
    return Widget{
        .kind = WidgetKind::Stack,
        .key = std::move(p.key),
        .background_color = p.background_color,
        .children = std::move(layers)
    };
}

inline Widget TextField(TextFieldProps p) {
    bool is_focused = p.focused || SoftKeyboard::is_focused(p.key);
    TextInputType resolved_type = p.keyboard_type;
    if (resolved_type == TextInputType::Text) {
        if (p.secure) resolved_type = TextInputType::Password;
        else if (p.multiline) resolved_type = TextInputType::Multiline;
    }
    return Widget{
        .kind = p.multiline ? WidgetKind::TextArea : WidgetKind::TextField,
        .key = std::move(p.key),
        .text = std::move(p.text),
        .width = p.width,
        .height = p.multiline ? 96.0f : 50.0f,
        .padding = EdgeInsets::symmetric(18.0f, 12.0f),
        .corner_radius = 15.0f,
        .border_width = is_focused ? 1.6f : 1.1f,
        .focused = is_focused,
        .secure = p.secure,
        .placeholder = std::move(p.placeholder),
        .relayout_boundary = true,
        .leading_icon = p.leading_icon,
        .gestures = GestureCallbacks{.on_tap = std::move(p.on_tap)},
        .on_text_changed = std::move(p.on_changed),
        .on_text_submit = std::move(p.on_submit),
        .keyboard_type = resolved_type,
        .text_input_action = p.text_input_action,
        .on_focus_enter = std::move(p.on_focus_enter),
        .on_focus_exit = std::move(p.on_focus_exit)
    };
}

inline Widget TextArea(TextFieldProps p) {
    p.multiline = true;
    return TextField(std::move(p));
}

inline Widget Checkbox(ToggleProps p) {
    return Widget{
        .kind = WidgetKind::Checkbox,
        .key = std::move(p.key),
        .text = std::move(p.label),
        .width = 24.0f,
        .height = 24.0f,
        .corner_radius = 12.0f,
        .checked = p.value,
        .relayout_boundary = true,
        .jelly_press = true,
        .gestures = GestureCallbacks{.on_tap = std::move(p.on_tap)}
    };
}

inline Widget Switch(ToggleProps p) {
    return Widget{
        .kind = WidgetKind::Switch,
        .key = std::move(p.key),
        .text = std::move(p.label),
        .width = 50.0f,
        .height = 30.0f,
        .corner_radius = 15.0f,
        .checked = p.value,
        .relayout_boundary = true,
        .gestures = GestureCallbacks{.on_tap = std::move(p.on_tap)}
    };
}

inline Widget Slider(SliderProps p) {
    auto cb = std::move(p.on_changed);
    return Widget{
        .kind = WidgetKind::Slider,
        .key = std::move(p.key),
        .width = p.width,
        .height = p.height.value_or(44.0f),
        .slider_value = std::isfinite(p.value) ? std::clamp(p.value, 0.0f, 1.0f) : 0.0f,
        .slider_track_height = p.track_height.value_or(0.0f),
        .slider_thumb_size = p.thumb_size.value_or(0.0f),
        .slider_wavy = p.wavy,
        .slider_wave_active = p.wave_active,
        .relayout_boundary = true,
        .foreground_color = p.active_color,
        .glass = GlassStyle::clear(true),
        .gestures = GestureCallbacks{
            .on_horizontal_drag = cb ? std::function<void(float)>([cb](float norm_v) { cb(norm_v); }) : nullptr
        }
    };
}

inline Widget ScrollView(ScrollProps p) {
    return Widget{
        .kind = WidgetKind::ScrollView,
        .key = p.key.empty() ? (p.horizontal ? "h_scroll_view" : "root_scroll_view") : std::move(p.key),
        .padding = p.padding,
        .gap = p.gap,
        .scroll_offset = p.scroll_offset,
        .auto_scroll_target = p.auto_scroll_target,
        .scroll_to_child_index = p.scroll_to_child_index,
        .scroll_to_child_lead = p.scroll_to_child_lead,
        .scroll_to_child_center = p.scroll_to_child_center,
        .scroll_horizontal = p.horizontal,
        .scroll_shrink_wrap = p.shrink_wrap,
        .scroll_is_refreshing = p.is_refreshing,
        .on_refresh = std::move(p.on_refresh),
        .cross_axis = p.horizontal ? CrossAxisAlignment::Start : CrossAxisAlignment::Stretch,
        .gestures = GestureCallbacks{.on_scroll = std::move(p.on_scroll)},
        .children = std::move(p.children)
    };
}

inline Widget ListView(ScrollProps p) {
    Widget w = ScrollView(std::move(p));
    w.kind = WidgetKind::ListView;
    return w;
}

// First-class Framework DraggableList & DraggableListItem with live spring neighbor shifting,
// floating elevated dragged row, drop-slot indicator, and commit-on-release!
struct DraggableListItemProps {
    std::string key{};
    bool can_drag = true;
    Widget child{};
};

inline Widget DraggableListItem(DraggableListItemProps p) {
    Widget w = std::move(p.child);
    if (!p.key.empty()) w.key = std::move(p.key);
    w.draggable_list_item = p.can_drag;
    return w;
}

struct DraggableListProps {
    std::string key{};
    bool reorderable = true;
    float gap = 0.0f;
    EdgeInsets padding{};
    std::vector<Widget> children{};
    std::function<void(size_t index)> on_drag_start{};
    std::function<void(size_t old_index, size_t new_index)> on_drag_end{};
    std::function<void(size_t from_index, size_t to_index)> on_reorder{};
    std::function<void(float)> on_scroll{};
    std::function<void()> on_refresh{};
    bool is_refreshing = false;
};

inline Widget DraggableList(DraggableListProps p) {
    Widget w = ListView({
        .key = std::move(p.key),
        .gap = p.gap,
        .is_refreshing = p.is_refreshing,
        .padding = p.padding,
        .children = std::move(p.children),
        .on_scroll = std::move(p.on_scroll),
        .on_refresh = std::move(p.on_refresh)
    });
    w.reorderable_list = p.reorderable;
    w.on_drag_start = std::move(p.on_drag_start);
    w.on_drag_end = std::move(p.on_drag_end);
    w.on_reorder = std::move(p.on_reorder);
    return w;
}

// Virtualized/lazy ListView::builder — materializes ONLY visible rows + overscan spacers!
struct ListViewBuilderProps {
    std::string key{};
    size_t item_count = 0;
    float item_extent = 64.0f;
    float viewport_extent = 844.0f;
    float scroll_offset = 0.0f;
    float gap = 0.0f;
    size_t overscan = 3;
    bool horizontal = false;
    bool is_refreshing = false;
    EdgeInsets padding{};
    std::function<Widget(size_t index)> item_builder{};
    std::function<void(float)> on_scroll{};
    std::function<void()> on_refresh{};
};

inline Widget ListViewBuilder(ListViewBuilderProps p) {
    std::vector<Widget> materialized;
    if (p.item_count > 0 && p.item_builder && p.item_extent > 1.0f) {
        const float stride = p.item_extent + p.gap;
        const float offset = std::max(0.0f, p.scroll_offset);
        const size_t first_vis = static_cast<size_t>(offset / stride);
        const size_t vis_count = static_cast<size_t>(std::ceil(p.viewport_extent / stride)) + 1;
        const size_t start_i = (first_vis > p.overscan) ? (first_vis - p.overscan) : 0;
        const size_t end_i = std::min(p.item_count, first_vis + vis_count + p.overscan);

        materialized.reserve((end_i - start_i) + 2);
        if (start_i > 0) {
            float lead_sp = static_cast<float>(start_i) * stride - p.gap;
            if (lead_sp > 0.0f) {
                materialized.push_back(SizedBox({
                    .key = p.key + "_lead_spacer",
                    .width = p.horizontal ? std::optional<float>(lead_sp) : std::nullopt,
                    .height = p.horizontal ? std::nullopt : std::optional<float>(lead_sp)
                }));
            }
        }
        for (size_t i = start_i; i < end_i; ++i) {
            Widget item = p.item_builder(i);
            if (item.key.empty() && !p.key.empty()) {
                item.key = p.key + "_item_" + std::to_string(i);
            }
            materialized.push_back(std::move(item));
        }
        if (end_i < p.item_count) {
            float trail_sp = static_cast<float>(p.item_count - end_i) * stride - p.gap;
            if (trail_sp > 0.0f) {
                materialized.push_back(SizedBox({
                    .key = p.key + "_trail_spacer",
                    .width = p.horizontal ? std::optional<float>(trail_sp) : std::nullopt,
                    .height = p.horizontal ? std::nullopt : std::optional<float>(trail_sp)
                }));
            }
        }
    }
    return ListView({
        .key = std::move(p.key),
        .scroll_offset = p.scroll_offset,
        .gap = p.gap,
        .horizontal = p.horizontal,
        .is_refreshing = p.is_refreshing,
        .padding = p.padding,
        .children = std::move(materialized),
        .on_scroll = std::move(p.on_scroll),
        .on_refresh = std::move(p.on_refresh)
    });
}

inline Widget TabBar(OverlayProps p) {
    return Widget{
        .kind = WidgetKind::TabBar,
        .key = std::move(p.key),
        .height = 56.0f,
        .padding = EdgeInsets::symmetric(12.0f, 8.0f),
        .glass = p.glass,
        .children = std::move(p.children)
    };
}

inline Widget Dialog(OverlayProps p) {
    return Widget{
        .kind = WidgetKind::Dialog,
        .key = std::move(p.key),
        .text = std::move(p.title),
        .padding = EdgeInsets::all(20.0f),
        .corner_radius = 20.0f,
        .glass = p.glass,
        .children = std::move(p.children)
    };
}

inline Widget BottomSheet(OverlayProps p) {
    Widget w = Dialog(std::move(p));
    w.kind = WidgetKind::BottomSheet;
    return w;
}

inline Widget Snackbar(std::string message, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::Snackbar,
        .key = std::move(key),
        .text = std::move(message),
        .padding = EdgeInsets::symmetric(16.0f, 12.0f),
        .corner_radius = 12.0f,
        .glass = GlassStyle::frosted(18.0f)
    };
}

inline Widget GestureDetector(GestureCallbacks cbs, Widget child, std::string key) {
    return Widget{
        .kind = WidgetKind::GestureDetector,
        .key = std::move(key),
        .gestures = std::move(cbs),
        .children = {std::move(child)}
    };
}

inline Widget Semantics(std::string label, Widget child, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::Semantics,
        .key = std::move(key),
        .text = std::move(label),
        .children = {std::move(child)}
    };
}

// Flutter-style Hero widget: tags a child so screen/modal transitions morph its exact rect & radius over 300ms EaseInOut!
inline Widget Hero(std::string tag, Widget child) {
    child.hero_tag = std::move(tag);
    return child;
}

// --- Sliver Protocol Widgets (CustomScrollView, SliverList, SliverGrid, SliverPersistentHeader, etc.) ---

struct CustomScrollViewProps {
    std::string key{};
    float scroll_offset = 0.0f;
    float cache_extent = 250.0f;
    bool horizontal = false;
    bool is_refreshing = false;
    EdgeInsets padding{};
    std::vector<Widget> slivers{};
    std::function<void(float)> on_scroll{};
    std::function<void()> on_refresh{};
};

inline Widget CustomScrollView(CustomScrollViewProps p) {
    auto spec = std::make_shared<SliverSpec>();
    spec->cache_extent = p.cache_extent;
    GestureCallbacks g{};
    g.on_scroll = std::move(p.on_scroll);
    return Widget{
        .kind = WidgetKind::CustomScrollView,
        .key = std::move(p.key),
        .padding = p.padding,
        .scroll_offset = p.scroll_offset,
        .scroll_horizontal = p.horizontal,
        .scroll_is_refreshing = p.is_refreshing,
        .on_refresh = std::move(p.on_refresh),
        .gestures = std::move(g),
        .sliver = std::move(spec),
        .children = std::move(p.slivers)
    };
}

inline Widget SliverToBoxAdapter(Widget child, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::SliverToBoxAdapter,
        .key = std::move(key),
        .sliver = std::make_shared<SliverSpec>(),
        .children = {std::move(child)}
    };
}

struct SliverListProps {
    std::string key{};
    float item_extent = 0.0f;        // Fixed main-axis extent (recommended for lazy item_builder)
    float gap = 0.0f;
    size_t item_count = 0;           // Lazy virtualization count (used when item_builder is set)
    std::function<Widget(size_t index)> item_builder{};
    std::vector<Widget> children{};  // Explicit children (used when item_builder is empty)
};

inline Widget SliverList(SliverListProps p) {
    auto spec = std::make_shared<SliverSpec>();
    spec->item_extent = p.item_extent;
    spec->item_count = p.item_count;
    spec->item_builder = std::move(p.item_builder);
    return Widget{
        .kind = WidgetKind::SliverList,
        .key = std::move(p.key),
        .gap = p.gap,
        .sliver = std::move(spec),
        .children = std::move(p.children)
    };
}

struct SliverGridProps {
    std::string key{};
    uint32_t cross_axis_count = 2;
    float main_axis_spacing = 8.0f;
    float cross_axis_spacing = 8.0f;
    float child_aspect_ratio = 1.0f;
    float item_extent = 0.0f;        // Optional fixed main-axis extent overriding child_aspect_ratio
    size_t item_count = 0;           // Lazy virtualization count (used when item_builder is set)
    std::function<Widget(size_t index)> item_builder{};
    std::vector<Widget> children{};  // Explicit children (used when item_builder is empty)
};

inline Widget SliverGrid(SliverGridProps p) {
    auto spec = std::make_shared<SliverSpec>();
    spec->cross_axis_count = std::max<uint32_t>(1, p.cross_axis_count);
    spec->main_axis_spacing = p.main_axis_spacing;
    spec->cross_axis_spacing = p.cross_axis_spacing;
    spec->child_aspect_ratio = p.child_aspect_ratio;
    spec->item_extent = p.item_extent;
    spec->item_count = p.item_count;
    spec->item_builder = std::move(p.item_builder);
    return Widget{
        .kind = WidgetKind::SliverGrid,
        .key = std::move(p.key),
        .sliver = std::move(spec),
        .children = std::move(p.children)
    };
}

struct SliverPersistentHeaderProps {
    std::string key{};
    float min_extent = 56.0f;
    float max_extent = 140.0f;
    bool pinned = true;
    bool floating = false;
    std::optional<Widget> child{};
    std::function<Widget(float shrink_offset, bool overlaps_content)> builder{};
};

inline Widget SliverPersistentHeader(SliverPersistentHeaderProps p) {
    auto spec = std::make_shared<SliverSpec>();
    spec->min_extent = p.min_extent;
    spec->max_extent = std::max(p.min_extent, p.max_extent);
    spec->pinned = p.pinned;
    spec->floating = p.floating;
    spec->header_builder = std::move(p.builder);
    std::vector<Widget> kids;
    if (p.child.has_value()) {
        kids.push_back(std::move(*p.child));
    }
    return Widget{
        .kind = WidgetKind::SliverPersistentHeader,
        .key = std::move(p.key),
        .sliver = std::move(spec),
        .children = std::move(kids)
    };
}

inline Widget SliverFillRemaining(Widget child, std::string key = {}) {
    return Widget{
        .kind = WidgetKind::SliverFillRemaining,
        .key = std::move(key),
        .sliver = std::make_shared<SliverSpec>(),
        .children = {std::move(child)}
    };
}

struct TwoDimensionalScrollViewProps {
    std::string key{};
    size_t row_count = 0;
    size_t col_count = 0;
    float cell_width = 120.0f;
    float cell_height = 44.0f;
    float column_spacing = 0.0f;
    float row_spacing = 0.0f;
    uint32_t pinned_rows = 0;
    uint32_t pinned_cols = 0;
    float scroll_offset_x = 0.0f;
    float scroll_offset_y = 0.0f;
    float cache_extent = 120.0f;
    EdgeInsets padding{};
    std::function<Widget(ChildVicinity vicinity)> cell_builder{};
    std::function<void(float x, float y)> on_scroll_2d{};
};

inline Widget TwoDimensionalScrollView(TwoDimensionalScrollViewProps p) {
    auto spec = std::make_shared<SliverSpec>();
    spec->row_count = p.row_count;
    spec->col_count = p.col_count;
    spec->cell_width = std::max(1.0f, p.cell_width);
    spec->cell_height = std::max(1.0f, p.cell_height);
    spec->cross_axis_spacing = p.column_spacing;
    spec->main_axis_spacing = p.row_spacing;
    spec->pinned_rows = p.pinned_rows;
    spec->pinned_cols = p.pinned_cols;
    spec->scroll_offset_x = p.scroll_offset_x;
    spec->scroll_offset_y = p.scroll_offset_y;
    spec->cache_extent = std::max(0.0f, p.cache_extent);
    spec->cell_builder = std::move(p.cell_builder);
    spec->on_scroll_2d = std::move(p.on_scroll_2d);
    return Widget{
        .kind = WidgetKind::TwoDimensionalScrollView,
        .key = std::move(p.key),
        .padding = p.padding,
        .scroll_offset = p.scroll_offset_y,
        .sliver = std::move(spec)
    };
}

// --- Intrinsic Layout Widgets (Wrap, Table, Baseline) ---

struct WrapProps {
    std::string key{};
    float spacing = 8.0f;
    float run_spacing = 8.0f;
    MainAxisAlignment alignment = MainAxisAlignment::Start;
    CrossAxisAlignment cross_axis = CrossAxisAlignment::Start;
    TextDirection direction = TextDirection::Ltr;
    EdgeInsets padding{};
    std::vector<Widget> children{};
};

inline Widget Wrap(WrapProps p) {
    return Widget{
        .kind = WidgetKind::Wrap,
        .key = std::move(p.key),
        .padding = p.padding,
        .gap = p.spacing,
        .run_spacing = p.run_spacing,
        .main_axis = p.alignment,
        .cross_axis = p.cross_axis,
        .direction = p.direction,
        .children = std::move(p.children)
    };
}

struct TableProps {
    std::string key{};
    uint32_t columns = 0;             // Explicit column count; if 0, inferred from rows[0].size() or children.size()
    float column_spacing = 8.0f;
    float row_spacing = 6.0f;
    EdgeInsets padding{};
    std::optional<Color> background_color{};
    std::optional<Color> border_color{};
    float border_width = 0.0f;
    float corner_radius = 0.0f;
    std::vector<std::vector<Widget>> rows{}; // Preferred 2D row/cell syntax
    std::vector<Widget> children{};          // Alternative flat row-major cell list
};

inline Widget Table(TableProps p) {
    uint32_t cols = p.columns;
    std::vector<Widget> flat;
    if (!p.rows.empty()) {
        if (cols == 0) {
            for (const auto& r : p.rows) {
                cols = std::max<uint32_t>(cols, static_cast<uint32_t>(r.size()));
            }
        }
        flat.reserve(p.rows.size() * std::max<uint32_t>(1, cols));
        for (auto& r : p.rows) {
            for (size_t c = 0; c < cols; ++c) {
                if (c < r.size()) flat.push_back(std::move(r[c]));
                else flat.push_back(SizedBox({.width = 0.0f, .height = 0.0f}));
            }
        }
    } else {
        flat = std::move(p.children);
        if (cols == 0 && !flat.empty()) cols = static_cast<uint32_t>(flat.size());
    }
    return Widget{
        .kind = WidgetKind::Table,
        .key = std::move(p.key),
        .padding = p.padding,
        .gap = p.column_spacing,
        .run_spacing = p.row_spacing,
        .table_columns = std::max<uint32_t>(1, cols),
        .corner_radius = p.corner_radius,
        .border_width = p.border_width,
        .background_color = p.background_color,
        .border_color = p.border_color,
        .children = std::move(flat)
    };
}

struct BaselineProps {
    std::string key{};
    float baseline = 0.0f;
    Widget child{};
};

inline Widget Baseline(BaselineProps p) {
    return Widget{
        .kind = WidgetKind::Baseline,
        .key = std::move(p.key),
        .baseline_offset = p.baseline,
        .children = {std::move(p.child)}
    };
}

// --- Custom Paint & Custom Layout Escape Hatches ---

struct CustomPaintProps {
    std::string key{};
    std::optional<float> width{};
    std::optional<float> height{};
    bool clip_to_bounds = false;
    std::function<void(PaintContext&)> on_paint{};
    std::function<void(PaintContext&)> on_foreground_paint{};
    std::optional<Widget> child{};
};

inline Widget CustomPaint(CustomPaintProps p) {
    auto spec = std::make_shared<CustomEscapeSpec>();
    spec->on_paint = std::move(p.on_paint);
    spec->on_foreground_paint = std::move(p.on_foreground_paint);
    spec->clip_to_bounds = p.clip_to_bounds;
    std::vector<Widget> kids;
    if (p.child.has_value()) kids.push_back(std::move(*p.child));
    return Widget{
        .kind = WidgetKind::CustomPaint,
        .key = std::move(p.key),
        .width = p.width,
        .height = p.height,
        .custom_escape = std::move(spec),
        .children = std::move(kids)
    };
}

struct CustomLayoutProps {
    std::string key{};
    std::optional<float> width{};
    std::optional<float> height{};
    std::function<Size(CustomLayoutContext&)> on_layout{};
    std::vector<Widget> children{};
};

inline Widget CustomLayout(CustomLayoutProps p) {
    auto spec = std::make_shared<CustomEscapeSpec>();
    spec->on_layout = std::move(p.on_layout);
    return Widget{
        .kind = WidgetKind::CustomLayout,
        .key = std::move(p.key),
        .width = p.width,
        .height = p.height,
        .custom_escape = std::move(spec),
        .children = std::move(p.children)
    };
}

// --- Persistent Element + Layout/Render Node + Granular Invalidation Pipeline ---

struct ElementNode {
    ElementId id{};
    ElementId parent{};
    Widget widget{};
    uint8_t dirty = DirtyAll;
    BoxConstraints last_constraints{};
    Rect layout_rect{};
    uint64_t layout_count = 0;
    uint64_t paint_count = 0;
    std::vector<ElementId> children;

    // Per-element playful iOS 26/27 spring physics & localized Liquid Glass touch state
    SpringSimulation scale_spring{1.0f, 1.0f, 0.0f, 420.0f, 20.0f};
    SpringSimulation glow_spring{0.0f, 0.0f, 0.0f, 340.0f, 22.0f};
    SpringSimulation switch_spring{0.0f, 0.0f, 0.0f, 460.0f, 26.0f};
    SpringSimulation slide_spring{0.0f, 0.0f, 0.0f, 360.0f, 24.0f};
    SpringSimulation knob_spring{1.0f, 1.0f, 0.0f, 320.0f, 19.0f};
    bool springs_initialized = false;
    Vec2 local_touch_pos{};

    // Persistent inertial ScrollView & DraggableSheet state (survives rebuilds!)
    float live_scroll_offset = 0.0f;
    float scroll_velocity = 0.0f;
    float max_scroll_extent = 0.0f;
    float wheel_target_scroll = 0.0f;
    bool has_wheel_target = false;
    // Independent horizontal axis state for TwoDimensionalScrollView
    float live_scroll_offset_x = 0.0f;
    float scroll_velocity_x = 0.0f;
    float max_scroll_extent_x = 0.0f;
    float wheel_target_scroll_x = 0.0f;
    bool has_wheel_target_x = false;
    bool scroll_dragging = false;
    float user_scroll_hold_sec = 0.0f;
    float last_auto_scroll_target = -1.0f;
    float resolved_auto_scroll_target = -1.0f;
    // Smooth 480ms cubic-bezier(0.22, 1, 0.36, 1) scroll & 400ms opacity/scale transition state
    float auto_scroll_start = 0.0f;
    float auto_scroll_elapsed = 1.0f;
    float anim_opacity = -1.0f;
    float anim_opacity_start = 1.0f;
    float anim_opacity_target = 1.0f;
    float anim_opacity_elapsed = 1.0f;
    float anim_scale = -1.0f;
    float anim_scale_start = 1.0f;
    float anim_scale_target = 1.0f;
    float anim_scale_elapsed = 1.0f;
    SpringSimulation sheet_drag_spring{0.0f, 0.0f, 0.0f, 380.0f, 28.0f};
    bool sheet_dragging = false;
    float wave_phase = 0.0f;
    float wave_amp = 0.0f;
    float icon_spin_rad = 0.0f;
    float ptr_spin_rad = 0.0f;
    float ptr_fade = 0.0f;
    bool ptr_armed = false;
    bool ptr_was_refreshing = false;
    uint64_t ptr_cooldown_until_ms = 0;
    bool hero_ever_painted = false;
    bool hero_flight_active = false;
    Rect hero_from_rect{};
    float hero_from_radius = 0.0f;
    Rect hero_last_rect{};
    float hero_last_radius = 0.0f;
    float hero_morph_t = 1.0f;
    bool hero_has_last = false;
    // Live DraggableList per-item smooth Y displacement spring
    SpringSimulation reorder_offset_spring{0.0f, 0.0f, 0.0f, 420.0f, 32.0f};
    // Sliver Protocol layout outputs (populated for Sliver* nodes inside CustomScrollView)
    SliverConstraints last_sliver_constraints{};
    SliverGeometry sliver_geometry{};
    size_t sliver_materialized_first = 0;
    size_t sliver_materialized_count = 0;
    TwoDimensionalViewportGeometry viewport_2d_geometry{};
    std::vector<ChildVicinity> materialized_2d_vicinities{};

    // Intrinsic Layout Protocol memoization cache (invalidated whenever DirtyNeedsLayout is set)
    struct IntrinsicMemo {
        bool has_min_w = false;
        bool has_max_w = false;
        bool has_min_h = false;
        bool has_max_h = false;
        float min_w = 0.0f;
        float max_w = 0.0f;
        float min_h = 0.0f;
        float max_h = 0.0f;
        float min_h_cross = -1.0f;
        float max_h_cross = -1.0f;
        float min_w_cross = -1.0f;
        float max_w_cross = -1.0f;
        void invalidate() noexcept {
            has_min_w = has_max_w = has_min_h = has_max_h = false;
        }
    } intrinsic_memo{};
    uint64_t intrinsic_compute_count = 0;
};

struct PipelineFrameMetrics {
    uint32_t nodes_laid_out = 0;
    uint32_t nodes_painted = 0;
    uint32_t nodes_culled = 0;
    uint32_t nodes_occluded = 0;
    uint32_t total_elements = 0;
    float layout_ms = 0.0f;
    float paint_ms = 0.0f;
};

class UiPipeline {
public:
    explicit UiPipeline(ExpressiveTheme theme = ExpressiveTheme::light());

    void set_theme(ExpressiveTheme theme);
    [[nodiscard]] const ExpressiveTheme& theme() const noexcept { return theme_; }

    // Mount or reconcile a new Widget tree against persistent Element slots
    void mount_or_update(const Widget& root_widget);

    // Granular leaf state update by key (sets only needed dirty bits, avoids parent relayout)
    Status update_leaf_paint(std::string_view key, Color new_bg);
    Status update_leaf_text(std::string_view key, std::string new_text);

    // Executes Layout -> Paint -> Damage Compositing -> FrameSnapshot
    FrameSnapshot build_frame(uint32_t viewport_w, uint32_t viewport_h);
    // Reuses caller-owned FrameSnapshot storage across frames (eliminates per-frame heap churn)
    void build_frame_into(uint32_t viewport_w, uint32_t viewport_h, FrameSnapshot& out_snap);

    // Hit-test and dispatch pointer events through GestureArena + localized Liquid Glass spring press
    void dispatch_pointer(const PointerEvent& ev);
    void dispatch_scroll(float x, float y, float dx, float dy);

    // Advances all active element springs; returns true if another frame is needed (Idle = 0 FPS when false!)
    bool step_animations(float dt_sec);
    [[nodiscard]] bool has_active_animations() const noexcept;

    [[nodiscard]] Result<const ElementNode*> find_by_key(std::string_view key) const;
    [[nodiscard]] const PipelineFrameMetrics& last_metrics() const noexcept { return last_metrics_; }
    [[nodiscard]] ElementId root_id() const noexcept { return root_; }

    // Intrinsic Layout Protocol: min/max intrinsic width/height measurement with clean-subtree memoization
    [[nodiscard]] float intrinsic_size(ElementId id,
                                       IntrinsicAxis axis,
                                       IntrinsicMode mode = IntrinsicMode::Max,
                                       float cross_extent = std::numeric_limits<float>::infinity());
    [[nodiscard]] float compute_baseline(ElementId id);

private:
    ElementId reconcile(ElementId existing, ElementId parent, const Widget& w);
    void shift_subtree(ElementId id, float dx, float dy);
    void mark_needs_layout(ElementId id);
    void update_reorder_drag_targets();
    void register_animated_candidate(ElementId id);
    Size layout_node(ElementId id, BoxConstraints constraints, Vec2 origin);
    SliverGeometry layout_sliver(ElementId id, const SliverConstraints& sc, Vec2 viewport_origin, float paint_cursor);
    void paint_node(ElementId id, FrameSnapshot& snap, uint32_t glass_depth, std::optional<Rect> active_clip, float inherited_opacity = 1.0f);
    void collect_hit_chain(ElementId id, float px, float py, std::vector<GestureArena::Competitor>& out);

    ExpressiveTheme theme_;
    TextEngine text_engine_;
    FontHandle default_font_{};
    SlotMap<ElementNode, ElementTag> elements_;
    ElementId root_{};
    uint64_t frame_counter_ = 0;
    uint32_t last_cmd_count_ = 256;
    std::vector<ElementId> animated_candidates_;
    std::unordered_set<uint64_t> animated_candidate_keys_;
    PipelineFrameMetrics last_metrics_{};
    GestureArena gesture_arena_;
    ElementId pressed_glass_id_{};
    ElementId active_slider_id_{};
    ElementId active_switch_id_{};
    ElementId active_slide_id_{};
    ElementId active_sheet_id_{};
    ElementId active_scroll_id_{};
    ElementId active_textfield_id_{};
    ElementId last_tf_tap_id_{};
    uint64_t last_tf_tap_ms_ = 0;
    Rect selection_menu_rect_{};
    bool selection_menu_visible_ = false;
    ElementId active_reorder_id_{};
    ElementId active_reorder_list_id_{};
    ElementId active_reorder_item_id_{};
    size_t reorder_from_idx_ = 0;
    size_t reorder_target_idx_ = 0;
    float reorder_drag_dy_ = 0.0f;
    float reorder_pointer_y_ = 0.0f;
    float reorder_start_scroll_ = 0.0f;
    float reorder_item_stride_ = 62.0f;
    bool reorder_active_ = false;
    float reorder_hold_sec_ = 0.0f;
    int last_slide_idx_ = -1;
    bool switch_dragged_ = false;
    float pointer_down_x_ = 0.0f;
    float pointer_down_y_ = 0.0f;
    float last_pointer_x_ = 0.0f;
    float last_pointer_y_ = 0.0f;
    uint64_t last_pointer_ms_ = 0;
    bool pointer_dragged_ = false;
    bool has_previous_frame_ = false;
    uint32_t last_viewport_w_ = 0;
    uint32_t last_viewport_h_ = 0;
    std::unordered_map<std::string, float> persisted_scroll_offsets_{};
};

} // namespace pixelzero
