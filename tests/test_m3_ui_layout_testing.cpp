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

    // 9) Intrinsic Layout Protocol (intrinsic_size memoization, Wrap, Table, Baseline, Row Baseline, Stack intrinsic)
    {
        // 9a) Text min vs max intrinsic width & clean-subtree memoization
        UiPipeline iui(ExpressiveTheme::dark());
        iui.mount_or_update(Container({
            .key = "iroot",
            .children = { Text("Hello Supercalifragilistic", {.key = "itxt", .font_size = 16.0f}) }
        }));
        (void)iui.build_frame(400, 300);
        const ElementId txt_id = iui.find_by_key("itxt").value()->id;
        const float min_w = iui.intrinsic_size(txt_id, IntrinsicAxis::Width, IntrinsicMode::Min);
        const float max_w = iui.intrinsic_size(txt_id, IntrinsicAxis::Width, IntrinsicMode::Max);
        assert(min_w > 0.0f && max_w > min_w);
        const uint64_t c_before = iui.find_by_key("itxt").value()->intrinsic_compute_count;
        const float max_w_cached = iui.intrinsic_size(txt_id, IntrinsicAxis::Width, IntrinsicMode::Max);
        assert(std::abs(max_w_cached - max_w) < 0.01f);
        assert(iui.find_by_key("itxt").value()->intrinsic_compute_count == c_before && "Clean subtree must hit intrinsic memo cache!");

        // Mutating leaf text invalidates intrinsic memo cache
        assert(iui.update_leaf_text("itxt", "Hi").ok());
        const float short_w = iui.intrinsic_size(txt_id, IntrinsicAxis::Width, IntrinsicMode::Max);
        assert(short_w < max_w);
        assert(iui.find_by_key("itxt").value()->intrinsic_compute_count == c_before + 1);

        // 9b) Wrap flow layout + intrinsic width/height
        UiPipeline wui(ExpressiveTheme::dark());
        wui.mount_or_update(Align({
            .alignment = Alignment::TopLeft,
            .children = {
                Container({
                    .key = "wbox",
                    .width = 250.0f,
                    .children = {
                        Wrap({
                            .key = "chips",
                            .spacing = 10.0f,
                            .run_spacing = 12.0f,
                            .children = {
                                Container({.key = "c0", .width = 90.0f, .height = 32.0f}),
                                Container({.key = "c1", .width = 90.0f, .height = 32.0f}),
                                Container({.key = "c2", .width = 90.0f, .height = 32.0f}),
                                Container({.key = "c3", .width = 90.0f, .height = 32.0f}),
                                Container({.key = "c4", .width = 90.0f, .height = 32.0f})
                            }
                        })
                    }
                })
            }
        }));
        (void)wui.build_frame(400, 400);
        const auto* c0 = wui.find_by_key("c0").value();
        const auto* c1 = wui.find_by_key("c1").value();
        const auto* c2 = wui.find_by_key("c2").value();
        const auto* c4 = wui.find_by_key("c4").value();
        assert(std::abs(c0->layout_rect.x - 0.0f) < 0.5f && std::abs(c0->layout_rect.y - 0.0f) < 0.5f);
        assert(std::abs(c1->layout_rect.x - 100.0f) < 0.5f && std::abs(c1->layout_rect.y - 0.0f) < 0.5f);
        assert(std::abs(c2->layout_rect.x - 0.0f) < 0.5f && std::abs(c2->layout_rect.y - 44.0f) < 0.5f);
        assert(std::abs(c4->layout_rect.x - 0.0f) < 0.5f && std::abs(c4->layout_rect.y - 88.0f) < 0.5f);
        const ElementId wrap_id = wui.find_by_key("chips").value()->id;
        assert(std::abs(wui.intrinsic_size(wrap_id, IntrinsicAxis::Width, IntrinsicMode::Min) - 90.0f) < 0.5f);
        assert(std::abs(wui.intrinsic_size(wrap_id, IntrinsicAxis::Width, IntrinsicMode::Max) - 490.0f) < 0.5f);
        assert(std::abs(wui.intrinsic_size(wrap_id, IntrinsicAxis::Height, IntrinsicMode::Max, 250.0f) - 120.0f) < 0.5f);

        // 9c) Auto-sized Table layout using intrinsic column widths
        UiPipeline tui(ExpressiveTheme::dark());
        tui.mount_or_update(Table({
            .key = "grid_tbl",
            .column_spacing = 10.0f,
            .row_spacing = 8.0f,
            .rows = {
                {
                    Container({.key = "r0c0", .width = 60.0f,  .height = 24.0f}),
                    Container({.key = "r0c1", .width = 140.0f, .height = 24.0f}),
                    Container({.key = "r0c2", .width = 80.0f,  .height = 36.0f})
                },
                {
                    Container({.key = "r1c0", .width = 100.0f, .height = 20.0f}),
                    Container({.key = "r1c1", .width = 50.0f,  .height = 20.0f}),
                    Container({.key = "r1c2", .width = 80.0f,  .height = 20.0f})
                }
            }
        }));
        (void)tui.build_frame(500, 300);
        // Columns auto-size to max(60,100)=100, max(140,50)=140, max(80,80)=80
        const auto* r0c0 = tui.find_by_key("r0c0").value();
        const auto* r0c1 = tui.find_by_key("r0c1").value();
        const auto* r0c2 = tui.find_by_key("r0c2").value();
        const auto* r1c0 = tui.find_by_key("r1c0").value();
        const auto* r1c1 = tui.find_by_key("r1c1").value();
        assert(std::abs(r0c0->layout_rect.w - 100.0f) < 0.5f && std::abs(r0c0->layout_rect.h - 36.0f) < 0.5f);
        assert(std::abs(r0c1->layout_rect.x - 110.0f) < 0.5f && std::abs(r0c1->layout_rect.w - 140.0f) < 0.5f);
        assert(std::abs(r0c2->layout_rect.x - 260.0f) < 0.5f && std::abs(r0c2->layout_rect.w - 80.0f) < 0.5f);
        assert(std::abs(r1c0->layout_rect.y - 44.0f) < 0.5f && std::abs(r1c1->layout_rect.x - 110.0f) < 0.5f);

        // 9d) Baseline widget & Row(CrossAxisAlignment::Baseline)
        UiPipeline bui(ExpressiveTheme::dark());
        bui.mount_or_update(Column({
            .key = "bcol",
            .children = {
                Row({
                    .key = "brow",
                    .cross_axis = CrossAxisAlignment::Baseline,
                    .children = {
                        Text("Big", {.key = "big_t", .font_size = 32.0f}),
                        Text("Small", {.key = "small_t", .font_size = 14.0f})
                    }
                }),
                Baseline({
                    .key = "base_wrap",
                    .baseline = 40.0f,
                    .child = Text("Hi", {.key = "hi_t", .font_size = 20.0f})
                })
            }
        }));
        (void)bui.build_frame(400, 300);
        const auto* big_t = bui.find_by_key("big_t").value();
        const auto* small_t = bui.find_by_key("small_t").value();
        assert(std::abs((big_t->layout_rect.y + 32.0f * 0.8f) - (small_t->layout_rect.y + 14.0f * 0.8f)) < 0.5f);
        const auto* bw = bui.find_by_key("base_wrap").value();
        const auto* hi_t = bui.find_by_key("hi_t").value();
        assert(std::abs((hi_t->layout_rect.y - bw->layout_rect.y) - (40.0f - 20.0f * 0.8f)) < 0.5f);

        // 9e) Stack intrinsic sizing accounts for positioned children
        UiPipeline sui(ExpressiveTheme::dark());
        sui.mount_or_update(Stack({
            Positioned({.left = 30.0f, .top = 20.0f, .children = {SizedBox({.width = 100.0f, .height = 50.0f})}})
        }, "pos_stack"));
        (void)sui.build_frame(400, 300);
        const ElementId sid = sui.find_by_key("pos_stack").value()->id;
        assert(std::abs(sui.intrinsic_size(sid, IntrinsicAxis::Width) - 130.0f) < 0.5f);
        assert(std::abs(sui.intrinsic_size(sid, IntrinsicAxis::Height) - 70.0f) < 0.5f);
    }

    // 10) Two-Dimensional Scrolling (1,000 x 1,000 = 1,000,000-cell virtualized TwoDimensionalScrollView + pinned row/col)
    {
        int cell_builds = 0;
        auto make_sheet = [&](float sx, float sy) {
            return TwoDimensionalScrollView({
                .key = "sheet_2d",
                .row_count = 1000,
                .col_count = 1000,
                .cell_width = 100.0f,
                .cell_height = 40.0f,
                .pinned_rows = 1,
                .pinned_cols = 1,
                .scroll_offset_x = sx,
                .scroll_offset_y = sy,
                .cache_extent = 40.0f,
                .cell_builder = [&](ChildVicinity v) {
                    ++cell_builds;
                    return Container({
                        .key = "cell_" + std::to_string(v.y_index) + "_" + std::to_string(v.x_index),
                        .color = (v.y_index == 0 || v.x_index == 0)
                            ? Color::from_rgb(0x1E293B)
                            : Color::from_rgb(0x0F172A)
                    });
                }
            });
        };

        UiPipeline sheet_ui(ExpressiveTheme::dark());
        sheet_ui.mount_or_update(make_sheet(0.0f, 0.0f));
        auto s0 = sheet_ui.build_frame(400, 300);
        assert(!s0.commands.empty());

        const auto* sn0 = sheet_ui.find_by_key("sheet_2d").value();
        assert(std::abs(sn0->viewport_2d_geometry.horizontal.scroll_extent - 100000.0f) < 1.0f);
        assert(std::abs(sn0->viewport_2d_geometry.vertical.scroll_extent - 40000.0f) < 1.0f);
        assert(sn0->viewport_2d_geometry.materialized_cell_count > 0);
        assert(sn0->viewport_2d_geometry.materialized_cell_count < 120 && "1M-cell sheet must virtualize both axes!");

        // Jump to (x=5000, y=2000) -> col 50, row 50, while pinned row 0 & col 0 stay anchored at viewport edge!
        int builds_before = cell_builds;
        UiPipeline scrolled_sheet(ExpressiveTheme::dark());
        scrolled_sheet.mount_or_update(make_sheet(5000.0f, 2000.0f));
        (void)scrolled_sheet.build_frame(400, 300);

        const auto* sn1 = scrolled_sheet.find_by_key("sheet_2d").value();
        assert(sn1->viewport_2d_geometry.first_visible_col == 50);
        assert(sn1->viewport_2d_geometry.first_visible_row == 50);
        assert(sn1->viewport_2d_geometry.materialized_cell_count < 120);
        assert(cell_builds - builds_before < 120);

        const auto* corner = scrolled_sheet.find_by_key("cell_0_0").value();
        const auto* hdr_c50 = scrolled_sheet.find_by_key("cell_0_50").value();
        const auto* idx_r50 = scrolled_sheet.find_by_key("cell_50_0").value();
        assert(std::abs(corner->layout_rect.x - 0.0f) < 0.5f && std::abs(corner->layout_rect.y - 0.0f) < 0.5f);
        assert(std::abs(hdr_c50->layout_rect.y - 0.0f) < 0.5f);
        assert(std::abs(idx_r50->layout_rect.x - 0.0f) < 0.5f);

        // Independent X & Y scroll wheel + diagonal drag
        sheet_ui.dispatch_scroll(200.0f, 150.0f, -2.0f, -1.5f);
        for (int i = 0; i < 12; ++i) sheet_ui.step_animations(0.016f);
        (void)sheet_ui.build_frame(400, 300);
        const auto* sn_wheel = sheet_ui.find_by_key("sheet_2d").value();
        assert(sn_wheel->live_scroll_offset_x > 10.0f);
        assert(sn_wheel->live_scroll_offset > 10.0f);

        const float prev_x = sn_wheel->live_scroll_offset_x;
        const float prev_y = sn_wheel->live_scroll_offset;
        sheet_ui.dispatch_pointer(PointerEvent{.type = PointerEventType::Down, .x = 250.0f, .y = 200.0f, .timestamp_ms = 100});
        sheet_ui.dispatch_pointer(PointerEvent{.type = PointerEventType::Move, .x = 180.0f, .y = 140.0f, .timestamp_ms = 116});
        sheet_ui.dispatch_pointer(PointerEvent{.type = PointerEventType::Up,   .x = 180.0f, .y = 140.0f, .timestamp_ms = 132});
        (void)sheet_ui.build_frame(400, 300);
        const auto* sn_drag = sheet_ui.find_by_key("sheet_2d").value();
        assert(sn_drag->live_scroll_offset_x > prev_x + 20.0f);
        assert(sn_drag->live_scroll_offset > prev_y + 20.0f);
    }

    // 11) CustomPaint & CustomLayout Escape Hatches (Bar/Line Chart + Unbalanced Clip Guard + Radial Delegate)
    {
        WidgetTester chart_tester(300, 200, ExpressiveTheme::dark());
        const auto chart_snap = chart_tester.pump(CustomPaint({
            .key = "bar_chart",
            .width = 300.0f,
            .height = 200.0f,
            .clip_to_bounds = true,
            .on_paint = [](PaintContext& ctx) {
                ctx.rounded_rect(Rect{0, 0, ctx.size().width, ctx.size().height}, 12.0f, Color::from_rgb(0x111827));
                // Deliberately omit pop_clip() to verify PaintContext::finalize() auto-balances stacks!
                ctx.push_clip(Rect{10, 10, 280, 180});
                const float vals[4] = {40.0f, 95.0f, 65.0f, 130.0f};
                for (int i = 0; i < 4; ++i) {
                    ctx.rounded_rect(Rect{24.0f + i * 64.0f, 180.0f - vals[i], 40.0f, vals[i]},
                                     6.0f, Color::from_rgb(0x22C55E));
                }
                ctx.line(Vec2{20, 180}, Vec2{280, 40}, Color::from_rgb(0x38BDF8), 2.5f);
            },
            .on_foreground_paint = [](PaintContext& ctx) {
                ctx.circle(Vec2{260, 40}, 8.0f, Color::from_rgb(0xF59E0B));
            },
            .child = Center(Text("Chart", {.key = "chart_lbl", .font_size = 14.0f}))
        }));

        // Verify PushClip/PopClip and PushRotation/PopRotation are 100% balanced even with omitted pop_clip()!
        int clip_balance = 0;
        int rot_balance = 0;
        int rect_cmds = 0;
        for (const auto& cmd : chart_snap.commands) {
            if (cmd.type == DrawCommandType::PushClip) ++clip_balance;
            else if (cmd.type == DrawCommandType::PopClip) --clip_balance;
            else if (cmd.type == DrawCommandType::PushRotation) ++rot_balance;
            else if (cmd.type == DrawCommandType::PopRotation) --rot_balance;
            else if (cmd.type == DrawCommandType::RoundedRect) ++rect_cmds;
        }
        assert(clip_balance == 0 && "PaintContext::finalize() must auto-balance PushClip/PopClip!");
        assert(rot_balance == 0);
        assert(rect_cmds >= 7); // bg + 4 bars + line + foreground circle
        // Verify foreground circle actually painted orange pixels at (260, 40)
        Color px = chart_tester.renderer().pixel_at(260, 40);
        assert(px.r > 200 && px.g > 120 && px.b < 60);

        // CustomLayout delegate: diagonal staircase layout using layout_child + position_child + child_intrinsic_size
        UiPipeline cl_ui(ExpressiveTheme::dark());
        cl_ui.mount_or_update(CustomLayout({
            .key = "staircase",
            .on_layout = [](CustomLayoutContext& ctx) -> Size {
                float x = 0.0f;
                float y = 0.0f;
                for (size_t i = 0; i < ctx.child_count(); ++i) {
                    float iw = ctx.child_intrinsic_size(i, IntrinsicAxis::Width, IntrinsicMode::Max);
                    Size cs = ctx.layout_child(i, BoxConstraints::loose(iw, 100.0f));
                    ctx.position_child(i, Vec2{x, y});
                    x += cs.width + 10.0f;
                    y += cs.height + 5.0f;
                }
                return Size{x, y};
            },
            .children = {
                Container({.key = "step0", .width = 40.0f, .height = 20.0f}),
                Container({.key = "step1", .width = 60.0f, .height = 30.0f}),
                Container({.key = "step2", .width = 50.0f, .height = 25.0f})
            }
        }));
        (void)cl_ui.build_frame(400, 300);
        const auto* st0 = cl_ui.find_by_key("step0").value();
        const auto* st1 = cl_ui.find_by_key("step1").value();
        const auto* st2 = cl_ui.find_by_key("step2").value();
        assert(std::abs(st0->layout_rect.x - 0.0f) < 0.5f && std::abs(st0->layout_rect.y - 0.0f) < 0.5f);
        assert(std::abs(st1->layout_rect.x - 50.0f) < 0.5f && std::abs(st1->layout_rect.y - 25.0f) < 0.5f);
        assert(std::abs(st2->layout_rect.x - 120.0f) < 0.5f && std::abs(st2->layout_rect.y - 60.0f) < 0.5f);
    }

    std::cout << "[PASS] M3 Retained UI, Sliver Protocol, Intrinsic Layout, TwoDimensionalScrollView, CustomPaint/CustomLayout, Gestures, IME, Lucide SystemIcons, Spring Physics & Software Renderer tests passed!\n";
    return 0;
}
