#include "pixelzero/foundation/ui/navigator.hpp"
#include "pixelzero/testing/widget_tester.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace pixelzero;
using testing::WidgetTester;

namespace {
void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}

bool contains(const FrameSnapshot& frame, std::string_view text) {
    return std::any_of(frame.commands.begin(), frame.commands.end(),
                       [&](const auto& command) { return command.text == text; });
}

void check_layout(int width, bool dark) {
    const auto brand = Color::from_rgb(dark ? 0x72E2C5 : 0x007466);
    const auto theme = (dark ? ExpressiveTheme::dark() : ExpressiveTheme::light()).with_accent(brand);
    const auto palette = theme.controls();
    check(theme.colors.on_primary == Color::from_rgb(dark ? 0 : 0xFFFFFF), "accent contrast");
    PlatformInsets::set({.top = 24, .bottom = 22, .left = 4, .right = 6});
    MediaQuery::update(width, 760, 1);
    WidgetTester t(width, 760, theme);
    auto rect = [&](const char* key) { return t.pipeline().find_by_key(key).value()->layout_rect; };
    int taps = 0, segment = -1, tab = -1;
    auto screen = Column({.cross_axis = CrossAxisAlignment::Stretch, .children = {
        NavigationBar({.title = std::string(110, 'M'), .subtitle = "Playback", .is_dark = dark,
                       .trailing = IconButton({.key = "more", .icon = Icons.more_horizontal,
                                              .on_tap = [&] { ++taps; }}), .palette = palette}),
        SegmentedControl({.key = "segments", .segments = {"Audio", "Devices", "Lyrics"},
                          .is_dark = dark, .on_select = [&](size_t i) { segment = int(i); }, .palette = palette}),
        FormField({.label = "Name", .input = {.key = "name", .text = "Studio"},
                   .helper = "Unused", .error = "Choose another name", .is_dark = dark, .palette = palette}),
        Spacer(),
        BottomNavigationBar({.key = "tabs",
            .items = {{Icons.home, "Home"}, {Icons.search, "Search"}, {Icons.settings, "Settings"}},
            .on_select = [&](size_t i) { tab = int(i); }, .palette = palette})
    }});
    auto frame = t.pump(screen);
    for (auto text : {"Playback", "Audio", "Devices", "Lyrics", "Home", "Search", "Settings",
                      "Name", "Studio", "Choose another name"}) check(contains(frame, text), text);
    check(!contains(frame, "Unused"), "error must replace helper");
    const auto more = rect("more");
    check(more.right() <= width - 6 && more.y >= 24, "header insets");
    t.tap(more.x + 10, more.y + 10);
    check(taps == 1, "header action");
    const auto segments = rect("segments");
    t.tap(segments.x + segments.w / 2, segments.y + 20);
    check(segment == 1, "segment selection");
    const auto nav = rect("tabs");
    check(nav.bottom() <= 760 - 22 && nav.x >= 4 && nav.right() <= width - 6, "navigation insets");
    t.drag(nav.x + 30, nav.y + 20, nav.right() - 30, nav.y + 20);
    check(tab == 2, "navigation drag");
    const auto name = rect("name");
    t.tap(name.x + 12, name.y + 15);
    check(SoftKeyboard::is_focused("name"), "field focus");
    SoftKeyboard::unfocus();

    int dismissed = 0;
    auto sheet = BottomSheetOverlay({.title = "Output device", .is_dark = dark,
        .on_dismiss = [&] { ++dismissed; },
        .children = {TextField({.key = "query", .placeholder = "Find a device"})}, .palette = palette});
    t.pump(Stack({screen, sheet}));
    auto content = rect("sheet_content");
    check(content.w <= 520 && content.x >= 16 && content.right() <= width - 18, "sheet bounds");
    check(content.h < 260 && content.bottom() <= 760 - 22, "short sheet and bottom inset");
    auto close = rect("sheet_dismiss");
    check(close.w >= 44 && close.h >= 44 && close.right() <= content.right(), "close target");
    t.tap(close.x + 20, close.y + 20);
    check(dismissed == 1, "close action");
    t.tap(more.x + 10, more.y + 10);
    check(dismissed == 2 && taps == 1, "scrim blocks underlying actions");

    t.pump(BottomSheetOverlay({.title = "Details", .is_dark = dark,
        .children = std::vector<Widget>(30, SizedBox({.height = 48}))}));
    auto* scroll = t.pipeline().find_by_key("sheet_content").value();
    check(scroll->max_scroll_extent > 0 && scroll->layout_rect.y >= 24, "tall sheet scrolls");
    t.drag(width / 2, 540, width / 2, 340);
    check(scroll->live_scroll_offset > 0, "sheet drag");
}

void check_inputs() {
    const Color accent = Color::from_rgb(0x006960);
    auto theme = ExpressiveTheme::light().with_accent(accent);
    theme.accessibility.reduce_motion = true;
    WidgetTester t(320, 360, theme);
    float wave = -1;
    const auto frame = t.pump(Column({.cross_axis = CrossAxisAlignment::Stretch, .children = {
        FormField({.label = "Label", .input = {.key = "static", .text = "Evening", .focused = true},
                   .helper = "Optional", .is_dark = false, .palette = theme.controls()}),
        Slider({.key = "wave", .wavy = true, .wave_active = true, .on_changed = [&](float v) { wave = v; }}),
        Slider({.key = "compact", .height = 16, .thumb_size = 10}),
        SegmentedControl({.segments = {"Only"}, .selected_index = 40})
    }}));
    check(contains(frame, "Evening") && contains(frame, "Optional"), "focused value and helper");
    check(std::any_of(frame.commands.begin(), frame.commands.end(), [&](const auto& c) {
        return c.border_color == accent && c.border_width == 2.0f;
    }), "focus outline");
    check(!t.pipeline().has_active_animations(), "reduced wave must not request continuous frames");
    const auto r = t.pipeline().find_by_key("wave").value()->layout_rect;
    t.tap(r.x + 85, r.y + 18);
    check(std::abs(wave - 0.25f) < 0.001f, "wave drag must match painted geometry");
    check(SegmentedControl({.segments = {"A", "B"}, .selected_index = 4}).sliding_indicator_pos == 1,
          "selection clamped after removing items");
    check(BottomNavigationBar({}).height == 0, "empty navigation");
}

void check_motion(bool reduce) {
    auto theme = ExpressiveTheme::light();
    theme.motion.reduce_motion = reduce;
    WidgetTester t(320, 320, theme);
    int toggled = 0, selected = 0;
    float level = -1;
    t.pump(Column({.children = {
        Switch({.key = "toggle", .on_tap = [&] { ++toggled; }}),
        SegmentedControl({.key = "tabs", .segments = {"One", "Two"},
                          .on_select = [&](size_t) { ++selected; }}),
        Slider({.key = "level", .on_changed = [&](float v) { level = v; }})
    }}));
    auto& pipeline = t.pipeline();
    auto cancel = [&](float x, float y) {
        pipeline.dispatch_pointer({.type = PointerEventType::Down, .x = x, .y = y});
        pipeline.dispatch_pointer({.type = PointerEventType::Cancel, .x = x, .y = y});
    };
    cancel(20, 15);
    cancel(260, 50);
    check(toggled == 0 && selected == 0, "cancel must not commit");
    t.tap(20, 15);
    check(toggled == 1, "toggle tap");
    pipeline.step_animations(0.016f);
    auto* sw = pipeline.find_by_key("toggle").value();
    check(reduce ? sw->switch_spring.value == 1.0f :
          (sw->switch_spring.value > 0 && sw->switch_spring.value < 1), "toggle transition");
    for (int i = 0; i < 50; ++i) pipeline.step_animations(0.05f);
    check(!pipeline.has_active_animations(), "springs settle even at 20 FPS");
    const auto r = pipeline.find_by_key("level").value()->layout_rect;
    t.tap(r.x + r.w / 2, r.y + 12);
    check(std::abs(level - 0.5f) < 0.001f, "slider midpoint");
    t.drag(r.x + 10, r.y + 12, r.right() - 1, r.y + 12);
    check(level == 1, "slider maximum");
    check(Slider({.value = std::numeric_limits<float>::quiet_NaN()}).slider_value == 0, "invalid level");

    Navigator::set_reduced_motion(reduce);
    Navigator::set_routes({{"/", [](const RouteArgs&) { return Text("Home"); }}});
    Navigator::push_widget("next", [] { return Text("Next"); });
    check(Navigator::is_transitioning() != reduce, "route motion preference");
    for (int i = 0; i < 6; ++i) Navigator::tick(0.05f);
    check(!Navigator::is_transitioning(), "route settles");
    Navigator::push_modal("sheet", [] { return BottomSheetOverlay({.title = "Sheet"}); });
    check(Navigator::is_transitioning() != reduce, "sheet motion preference");
    Navigator::pop();
}
} // namespace

int main() {
    for (int width : {320, 390, 560, 900})
        for (bool dark : {false, true}) check_layout(width, dark);
    check_inputs();
    check_motion(false);
    check_motion(true);
    std::cout << "[PASS] Control themes, adaptive layout, interactions and motion\n";
}
