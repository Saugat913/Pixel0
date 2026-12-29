#include "pixelzero/foundation/ui/components.hpp"
#include "pixelzero/testing/widget_tester.hpp"

#include <cassert>
#include <iostream>
#include <limits>

using namespace pixelzero;

int main() {
    assert(FilledButton({.accent = Color::from_rgb(0x7ADFC8)}).foreground_color == Color::from_rgb(0));
    assert(FilledButton({.accent = Color::from_rgb(0x006B61)}).foreground_color == Color::from_rgb(0xFFFFFF));

    for (float value : {-1.0f, 0.0f, 0.005f, 0.99f, 0.999f, 1.0f, 2.0f,
                        std::numeric_limits<float>::quiet_NaN()}) {
        const auto view = ProgressView({.label = "Transfer", .progress = value});
        const auto& parts = view.children.back().children.front().children;
        assert(parts.size() == (value > 0 && value < 1 ? 2u : 1u));
        assert((view.children.front().children.back().text == "100%") == (value >= 1));
        for (const auto& part : parts) assert(part.flex > 0 && part.flex <= 1);
    }

    for (bool dark : {false, true}) {
        for (int width : {320, 390, 560}) {
            MediaQuery::update(width, 630, 1, TargetPlatform::Android);
            testing::WidgetTester tester(width, 630, dark ? ExpressiveTheme::dark() : ExpressiveTheme::light());
            int opens = 0, clears = 0;
            auto search = tester.pump(Column({.cross_axis = CrossAxisAlignment::Stretch, .children = {
                SearchBar({.query = std::string(120, 'W'), .is_dark = dark,
                           .on_tap = [&] { ++opens; }, .on_clear = [&] { ++clears; }}),
                ToggleRow({.key = "toggle", .title = std::string(120, 'W'), .is_dark = dark})
            }}));
            int truncated = 0;
            for (const auto& cmd : search.commands) {
                if (cmd.text.starts_with("W") && cmd.text.ends_with("...")) ++truncated;
            }
            assert(truncated == 2);
            assert(tester.pipeline().find_by_key("toggle").value()->layout_rect.right() <= width);
            tester.tap(width - 25, 25);
            assert(clears == 1 && opens == 0);
            tester.tap(50, 25);
            assert(opens == 1 && clears == 1);

            int confirmed = 0, canceled = 0;
            const std::string action = width == 390 ? "Save" : "Cancel transfer";
            auto dialog = AlertDialog({
                .title = "Transfers", .message = "Saved files will stay on this device.",
                .cancel_label = "Back", .confirm_label = action, .is_dark = dark,
                .on_cancel = [&] { ++canceled; }, .on_confirm = [&] { ++confirmed; }
            });
            auto mark_action = [&](auto& self, Widget& node) -> void {
                if (node.kind == WidgetKind::Button && node.text == action) node.key = "action";
                for (auto& child : node.children) self(self, child);
            };
            mark_action(mark_action, dialog);
            tester.pump(dialog);
            const auto r = tester.pipeline().find_by_key("action").value()->layout_rect;
            assert(r.x >= 16 && r.right() <= width - 16 && r.h >= 44);
            tester.tap(r.x + r.w / 2, r.y + r.h / 2);
            assert(confirmed == 1 && canceled == 0);
            tester.tap(4, 4);
            assert(confirmed == 1 && canceled == 1);
        }
    }
    std::cout << "[PASS] Adaptive component layout, contrast, progress and taps\n";
}
