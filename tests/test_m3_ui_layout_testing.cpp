#include "pixelzero/foundation/ui/ime.hpp"
#include "pixelzero/foundation/ui/widgets.hpp"
#include "pixelzero/testing/widget_tester.hpp"
#include "pixelzero/foundation/ui/components.hpp"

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

    // 8) Sliver Protocol (CustomScrollView, SliverAppBar pinned collapse, lazy 10k SliverList, SliverGrid, SliverFillRemaining, SliverTree)
    {
        // 8a) Pinned collapsible SliverAppBar + SliverToBoxAdapter + lazy 10,000-item SliverList
        int list_builds = 0;
        auto make_sliver_page = [&](float scroll_off) {
            return CustomScrollView({
                .key = "main_slivers",
                .scroll_offset = scroll_off,
                .cache_extent = 100.0f,
                .slivers = {
                    SliverAppBar({
                        .key = "hero_bar",
                        .title = "Library",
                        .subtitle = "10,000 tracks",
                        .collapsed_height = 56.0f,
                        .expanded_height = 160.0f,
                        .pinned = true
                    }),
                    SliverToBoxAdapter(
                        Container({.key = "banner", .width = 400.0f, .height = 80.0f, .color = Color::from_rgb(0x1E293B)}),
                        "banner_sliver"
                    ),
                    SliverList({
                        .key = "big_list",
                        .item_extent = 50.0f,
                        .item_count = 10000,
                        .item_builder = [&](size_t idx) {
                            ++list_builds;
                            return Container({
                                .key = "row_" + std::to_string(idx),
                                .height = 50.0f,
                                .color = (idx % 2 == 0) ? Color::from_rgb(0x111827) : Color::from_rgb(0x1F2937),
                                .children = { Text("Item " + std::to_string(idx)) }
                            });
                        }
                    })
                }
            });
        };

        UiPipeline sliver_ui(ExpressiveTheme::dark());
        sliver_ui.mount_or_update(make_sliver_page(0.0f));
        auto s_top = sliver_ui.build_frame(400, 600);
        assert(!s_top.commands.empty());

        const auto* hdr0 = sliver_ui.find_by_key("hero_bar").value();
        assert(std::abs(hdr0->sliver_geometry.scroll_extent - 160.0f) < 0.5f);
        assert(std::abs(hdr0->sliver_geometry.paint_extent - 160.0f) < 0.5f);
        assert(hdr0->sliver_geometry.first_progress < 0.01f);
        assert(std::abs(hdr0->layout_rect.y - 0.0f) < 0.5f);

        const auto* list0 = sliver_ui.find_by_key("big_list").value();
        assert(std::abs(list0->sliver_geometry.scroll_extent - 500000.0f) < 1.0f);
        assert(list0->sliver_geometry.first_visible_index == 0);
        assert(list0->sliver_geometry.visible_count > 0 && list0->sliver_geometry.visible_count <= 10);
        assert(list0->children.size() < 25 && "10,000-item SliverList must only materialize visible + cache items!");

        // Scroll past the app bar & banner into the middle of the 10,000-item list
        int builds_before_scroll = list_builds;
        UiPipeline scrolled_ui(ExpressiveTheme::dark());
        scrolled_ui.mount_or_update(make_sliver_page(160.0f + 80.0f + 250000.0f));
        (void)scrolled_ui.build_frame(400, 600);

        const auto* hdr_pinned = scrolled_ui.find_by_key("hero_bar").value();
        assert(std::abs(hdr_pinned->sliver_geometry.paint_extent - 56.0f) < 0.5f);
        assert(hdr_pinned->sliver_geometry.first_progress > 0.99f);
        assert(std::abs(hdr_pinned->layout_rect.y - 0.0f) < 0.5f);

        const auto* list_mid = scrolled_ui.find_by_key("big_list").value();
        assert(list_mid->sliver_geometry.first_visible_index == 5000);
        assert(list_mid->children.size() < 25);
        assert(list_builds - builds_before_scroll < 25);

        // 8b) Lazy 1,000-item 3-column SliverGrid + SliverFillRemaining
        UiPipeline grid_ui(ExpressiveTheme::dark());
        grid_ui.mount_or_update(CustomScrollView({
            .key = "grid_sv",
            .cache_extent = 100.0f,
            .slivers = {
                SliverGrid({
                    .key = "album_grid",
                    .cross_axis_count = 3,
                    .main_axis_spacing = 10.0f,
                    .cross_axis_spacing = 8.0f,
                    .item_extent = 100.0f,
                    .item_count = 1000,
                    .item_builder = [](size_t idx) {
                        return Container({
                            .key = "cell_" + std::to_string(idx),
                            .color = Color::from_rgb(0x2563EB)
                        });
                    }
                })
            }
        }));
        (void)grid_ui.build_frame(400, 600);
        const auto* grid_node = grid_ui.find_by_key("album_grid").value();
        assert(grid_node->children.size() < 40 && "1,000-item SliverGrid must virtualize rows!");
        assert(grid_node->sliver_geometry.visible_count == 18); // 6 visible rows * 3 cols
        const auto* cell1 = grid_ui.find_by_key("cell_1").value();
        assert(std::abs(cell1->layout_rect.w - 128.0f) < 0.5f);
        assert(std::abs(cell1->layout_rect.x - 136.0f) < 0.5f); // 128 + 8 spacing

        // 8c) SliverFillRemaining fills remaining viewport height below short slivers
        UiPipeline fill_ui(ExpressiveTheme::dark());
        fill_ui.mount_or_update(CustomScrollView({
            .key = "fill_sv",
            .slivers = {
                SliverToBoxAdapter(Container({.key = "top_box", .width = 400.0f, .height = 120.0f}), "top_sliver"),
                SliverFillRemaining(Container({.key = "empty_state", .color = Color::from_rgb(0x0F172A)}), "fill_sliver")
            }
        }));
        (void)fill_ui.build_frame(400, 600);
        const auto* fill_node = fill_ui.find_by_key("fill_sliver").value();
        assert(std::abs(fill_node->sliver_geometry.paint_extent - 480.0f) < 0.5f);

        // 8d) SliverTree expand/collapse virtualization
        std::vector<SliverTreeNode> tree_roots = {
            SliverTreeNode{
                .id = "src", .label = "src", .expanded = true,
                .children = {
                    SliverTreeNode{.id = "main", .label = "main.cpp"},
                    SliverTreeNode{.id = "app", .label = "app.cpp"}
                }
            },
            SliverTreeNode{
                .id = "tests", .label = "tests", .expanded = false,
                .children = {
                    SliverTreeNode{.id = "t1", .label = "test1.cpp"},
                    SliverTreeNode{.id = "t2", .label = "test2.cpp"},
                    SliverTreeNode{.id = "t3", .label = "test3.cpp"}
                }
            }
        };
        UiPipeline tree_ui(ExpressiveTheme::dark());
        tree_ui.mount_or_update(CustomScrollView({
            .key = "tree_sv",
            .slivers = { SliverTree({.key = "file_tree", .roots = tree_roots, .row_height = 40.0f}) }
        }));
        (void)tree_ui.build_frame(320, 400);
        const auto* tree_n1 = tree_ui.find_by_key("file_tree").value();
        assert(std::abs(tree_n1->sliver_geometry.scroll_extent - 160.0f) < 0.5f); // 4 visible nodes * 40px

        tree_roots[1].expanded = true;
        tree_ui.mount_or_update(CustomScrollView({
            .key = "tree_sv",
            .slivers = { SliverTree({.key = "file_tree", .roots = tree_roots, .row_height = 40.0f}) }
        }));
        (void)tree_ui.build_frame(320, 400);
        const auto* tree_n2 = tree_ui.find_by_key("file_tree").value();
        assert(std::abs(tree_n2->sliver_geometry.scroll_extent - 280.0f) < 0.5f); // 7 visible nodes * 40px

        // 8e) Scroll wheel physics on CustomScrollView advances live_scroll_offset
        sliver_ui.dispatch_scroll(200.0f, 300.0f, 0.0f, -2.0f);
        for (int s = 0; s < 10; ++s) sliver_ui.step_animations(0.016f);
        (void)sliver_ui.build_frame(400, 600);
        assert(sliver_ui.find_by_key("main_slivers").value()->live_scroll_offset > 10.0f);
    }

    std::cout << "[PASS] M3 Retained UI, Sliver Protocol, Custom Layout, Gestures, IME, Lucide SystemIcons, Spring Physics & Software Renderer tests passed!\n";
    return 0;
}
