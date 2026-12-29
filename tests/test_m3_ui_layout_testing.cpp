#include "pixelzero/foundation/ui/ime.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"
#include "pixelzero/testing/widget_tester.hpp"

#include <cassert>
#include <iostream>

using namespace pixelzero;
using namespace pixelzero::testing;

int main() {
    WidgetTester tester(390, 844, ExpressiveTheme::light());

    int button_taps = 0;
    float scroll_total = 0.0f;

    auto ui = Scaffold({
        .key = "root_scaffold",
        .app_bar = AppBar({.key = "app_bar", .title = "PixelZero Expressive"}),
        .body = ScrollView({
            .key = "scroll_body",
            .gap = 12.0f,
            .children = {
                Container({
                    .key = "bounded_card",
                    .width = 320.0f,
                    .height = 120.0f,
                    .padding = EdgeInsets::all(16.0f),
                    .corner_radius = 16.0f,
                    .color = Color::from_rgb(0xE2E8F0),
                    .relayout_boundary = true,
                    .children = {
                        Column({
                            .key = "card_col",
                            .gap = 8.0f,
                            .children = {
                                Text("Hello, World!", {.key = "leaf_title", .font_size = 20.0f}),
                                Button({
                                    .key = "cta_btn",
                                    .label = "Tap Me",
                                    .on_tap = [&]() { ++button_taps; }
                                })
                            }
                        })
                    }
                })
            },
            .on_scroll = [&](float dy) { scroll_total += dy; }
        })
    });

    // 1) Initial full layout & deterministic golden render
    auto snap1 = tester.pump(ui);
    assert(snap1.commands.size() >= 4);
    assert(!snap1.glass_regions.empty()); // Liquid Glass AppBar rendered
    uint64_t hash1 = tester.renderer().framebuffer_hash();

    auto root_node = tester.pipeline().find_by_key("root_scaffold");
    assert(root_node.has_value());
    uint64_t root_layouts_initial = root_node.value()->layout_count;
    assert(root_layouts_initial >= 1);

    // 2) Granular leaf paint update MUST trigger ZERO parent relayouts!
    assert(tester.pipeline().update_leaf_paint("bounded_card", Color::from_rgb(0x4F46E5)).ok());
    auto snap2 = tester.pump_existing();
    assert(tester.pipeline().last_metrics().nodes_laid_out == 0);
    assert(tester.pipeline().find_by_key("root_scaffold").value()->layout_count == root_layouts_initial);

    // Pixel output MUST reflect the color change deterministically
    uint64_t hash2 = tester.renderer().framebuffer_hash();
    assert(hash1 != hash2);

    // 3) Leaf text update inside relayout boundary MUST NOT relayout root_scaffold!
    assert(tester.pipeline().update_leaf_text("leaf_title", "Updated!").ok());
    auto snap3 = tester.pump_existing();
    assert(tester.pipeline().find_by_key("root_scaffold").value()->layout_count == root_layouts_initial);

    // 4) Gesture Arena: Tap inside ScrollView hits Button; Drag inside ScrollView scrolls instead of tapping
    auto btn_rect = tester.pipeline().find_by_key("cta_btn").value()->layout_rect;
    float bx = btn_rect.x + btn_rect.w * 0.5f;
    float by = btn_rect.y + btn_rect.h * 0.5f;
    tester.tap(bx, by);
    assert(button_taps == 1);

    tester.drag(bx, by, bx, by + 40.0f);
    assert(button_taps == 1); // Drag claimed arena, no spurious tap!
    assert(scroll_total > 0.0f);

    // 5) OS IME preedit + commit + selection + backspace
    TextInputController ime("Hi");
    ime.on_ime_preedit("!");
    assert(ime.display_text() == "Hi!");
    ime.on_ime_commit(" there");
    assert(ime.text() == "Hi there");
    ime.on_backspace();
    assert(ime.text() == "Hi ther");

    TextInputController unicode("क🙂");
    unicode.on_backspace();
    assert(unicode.text() == "क" && unicode.selection().base == 3);
    unicode.on_backspace();
    assert(unicode.text().empty());
    unicode.paste("aक🙂b");
    unicode.set_selection(7, 2); // Inside both code points, reversed
    assert(unicode.selected_text() == "क");
    unicode.on_ime_preedit("é🙂");
    unicode.on_backspace();
    assert(unicode.display_text() == "aé🙂b");
    unicode.on_ime_commit("न");
    assert(unicode.text() == "aन🙂b");
    unicode.on_backspace();
    assert(unicode.text() == "a🙂b");

    SoftKeyboard::focus("notes", "", {}, {}, {TextInputType::Multiline});
    SoftKeyboard::commit_text("a\r\nb\rc");
    SoftKeyboard::commit_text("\n");
    assert(SoftKeyboard::current_text() == "a\nb\nc\n");
    SoftKeyboard::unfocus();
    std::string submitted;
    SoftKeyboard::focus("name", "", {}, [&](const std::string& s) { submitted = s; });
    SoftKeyboard::commit_text("a\r\nb");
    SoftKeyboard::commit_text("\n");
    assert(submitted == "ab");

    WidgetTester field_tester(150, 60, ExpressiveTheme::light());
    auto masked = field_tester.pump(TextField({.key = "pin", .text = "क🙂", .secure = true}));
    assert(std::any_of(masked.commands.begin(), masked.commands.end(),
                       [](const auto& cmd) { return cmd.text == "**"; }));

    // 6) Lucide SystemIcons: `Icon(Icons.something)` + `IconButton({.icon = Icons.plus})` + vector rasterization
    assert(Icons.home.is_valid() && !Icons.home.primitives().empty());
    assert(SystemIcons::by_name("search").has_value() && *SystemIcons::by_name("search") == Icons.search);

    WidgetTester icon_tester(120, 120, ExpressiveTheme::light());
    auto icon_snap = icon_tester.pump(Center(
        Row({
            .gap = 12.0f,
            .children = {
                Icon(Icons.home, {.key = "home_icon", .size = 32.0f, .color = Color::from_rgb(0x4F46E5)}),
                IconButton({.key = "add_icon_btn", .icon = Icons.plus})
            }
        })
    ));
    int vector_cmds = 0;
    for (const auto& cmd : icon_snap.commands) {
        if (cmd.type == DrawCommandType::VectorIcon) ++vector_cmds;
    }
    assert(vector_cmds == 2);
    // Verify Lucide icon actually drew non-background pixels in SoftwareRenderer
    auto home_rect = icon_tester.pipeline().find_by_key("home_icon").value()->layout_rect;
    int drawn_px = 0;
    Color bg = ExpressiveTheme::light().colors.surface;
    for (uint32_t y = static_cast<uint32_t>(home_rect.y); y < static_cast<uint32_t>(home_rect.bottom()); ++y) {
        for (uint32_t x = static_cast<uint32_t>(home_rect.x); x < static_cast<uint32_t>(home_rect.right()); ++x) {
            if (!(icon_tester.renderer().pixel_at(x, y) == bg)) ++drawn_px;
        }
    }
    assert(drawn_px > 40);

    // 7) Localized Liquid Glass touch bloom & playful jelly spring (untouched glass MUST stay 0 glow!)
    WidgetTester glass_tester(300, 300, ExpressiveTheme::dark());
    glass_tester.pump(Center(Button({
        .key = "glass_cta",
        .label = "Glass",
        .width = 120.0f,
        .height = 48.0f,
        .glass = GlassStyle::frosted(16.0f)
    })));
    auto grect = glass_tester.pipeline().find_by_key("glass_cta").value()->layout_rect;
    // Touch OUTSIDE glass button (at 5, 5): glow MUST remain 0!
    glass_tester.pipeline().dispatch_pointer(PointerEvent{.type = PointerEventType::Down, .x = 5.0f, .y = 5.0f});
    glass_tester.pipeline().step_animations(0.05f);
    assert(glass_tester.pipeline().find_by_key("glass_cta").value()->glow_spring.value < 0.001f);
    // Touch INSIDE glass button: glow MUST rise and jelly press MUST compress!
    glass_tester.pipeline().dispatch_pointer(PointerEvent{.type = PointerEventType::Down, .x = grect.x + 20.0f, .y = grect.y + 20.0f});
    glass_tester.pipeline().step_animations(0.05f);
    assert(glass_tester.pipeline().find_by_key("glass_cta").value()->glow_spring.value > 0.1f);
    assert(glass_tester.pipeline().find_by_key("glass_cta").value()->scale_spring.value < 0.99f);

    std::cout << "[PASS] M3 Retained UI, Custom Layout, Gestures, IME, Lucide SystemIcons, Spring Physics & Software Renderer tests passed!\n";
    return 0;
}
