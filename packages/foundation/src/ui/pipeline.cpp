#include "pixelzero/foundation/ui/widgets.hpp"
#include "pixelzero/foundation/ui/navigator.hpp"
#include "pixelzero/foundation/assets/cache_manager.hpp"
#include "pixelzero/foundation/platform/native_modules.hpp"
#include "pixelzero/foundation/platform/platform_capabilities.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>

namespace pixelzero {

namespace {
std::string mask_text(std::string_view text) {
    const auto count = std::count_if(text.begin(), text.end(), [](unsigned char c) {
        return (c & 0xC0) != 0x80;
    });
    return std::string(count, '*');
}

template <class Fits>
std::string fit_ellipsis(std::string_view text, Fits fits) {
    if (!fits("...")) return {};
    // Search in bytes, snapping only the candidate so even a four-byte
    // character at the midpoint always makes progress.
    auto candidate = [&](size_t n) {
        return std::string(text.substr(0, utf8_edit::boundary(text, n))) + "...";
    };
    size_t lo = 0, hi = text.size();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo + 1) / 2;
        if (fits(candidate(mid))) lo = mid;
        else hi = mid - 1;
    }
    return candidate(lo);
}
} // namespace

UiPipeline::UiPipeline(ExpressiveTheme theme)
    : theme_(std::move(theme)) {
    auto f = text_engine_.load_default_font();
    if (f.has_value()) default_font_ = f.value();
}

void UiPipeline::set_theme(ExpressiveTheme theme) {
    theme_ = std::move(theme);
    if (root_.is_valid()) {
        if (auto n = elements_.get(root_); n.has_value()) {
            n.value()->dirty = DirtyAll;
        }
    }
}

void UiPipeline::mount_or_update(const Widget& root_widget) {
    root_ = reconcile(root_, ElementId{}, root_widget);
}

static inline bool is_scrollable_kind(WidgetKind k) noexcept {
    return k == WidgetKind::ScrollView ||
           k == WidgetKind::ListView ||
           k == WidgetKind::CustomScrollView ||
           k == WidgetKind::TwoDimensionalScrollView;
}

static inline bool is_sliver_kind(WidgetKind k) noexcept {
    return k == WidgetKind::SliverToBoxAdapter ||
           k == WidgetKind::SliverList ||
           k == WidgetKind::SliverGrid ||
           k == WidgetKind::SliverPersistentHeader ||
           k == WidgetKind::SliverFillRemaining;
}

ElementId UiPipeline::reconcile(ElementId existing, ElementId parent, const Widget& w) {
    auto remove_subtree = [&](ElementId root_id) {
        std::vector<ElementId> stack;
        if (root_id.is_valid()) stack.push_back(root_id);
        while (!stack.empty()) {
            ElementId cur = stack.back();
            stack.pop_back();
            if (auto res = elements_.get(cur); res.has_value()) {
                auto* n = res.value();
                if (is_scrollable_kind(n->widget.kind) && !n->widget.key.empty()) {
                    if (persisted_scroll_offsets_.size() >= 64 && !persisted_scroll_offsets_.count(n->widget.key)) {
                        persisted_scroll_offsets_.erase(persisted_scroll_offsets_.begin());
                    }
                    persisted_scroll_offsets_[n->widget.key] = n->live_scroll_offset;
                }
                for (ElementId c : n->children) {
                    if (c.is_valid()) stack.push_back(c);
                }
                elements_.remove(cur);
            }
        }
    };

    ElementId id = existing;
    bool created = false;
    if (id.is_valid()) {
        auto node_res = elements_.get(id);
        if (!node_res.has_value() || node_res.value()->widget.kind != w.kind || node_res.value()->widget.key != w.key) {
            remove_subtree(id);
            id = ElementId{};
        }
    }

    if (!id.is_valid()) {
        ElementNode node;
        node.parent = parent;
        node.widget = w;
        node.dirty = DirtyAll;
        if (is_scrollable_kind(w.kind) && !w.key.empty()) {
            if (auto it = persisted_scroll_offsets_.find(w.key); it != persisted_scroll_offsets_.end()) {
                node.live_scroll_offset = it->second;
            }
        }
        id = elements_.emplace(std::move(node));
        elements_.get(id).value()->id = id;
        created = true;
    }

    ElementNode* node = elements_.get(id).value();
    if (!node->springs_initialized) {
        node->switch_spring.value = node->switch_spring.target = w.checked ? 1.0f : 0.0f;
        node->slide_spring.value = node->slide_spring.target = (w.sliding_indicator_pos >= 0.0f) ? w.sliding_indicator_pos : 0.0f;
        node->springs_initialized = true;
    } else {
        if (id != active_switch_id_) {
            node->switch_spring.target = w.checked ? 1.0f : 0.0f;
        }
        if (w.sliding_indicator_pos >= 0.0f && id != active_slide_id_) {
            node->slide_spring.target = w.sliding_indicator_pos;
        }
    }
    if (theme_.reduced_motion()) {
        node->switch_spring.value = node->switch_spring.target;
        node->slide_spring.value = node->slide_spring.target;
        node->switch_spring.velocity = node->slide_spring.velocity = 0.0f;
    }
    if (w.animate_opacity || w.icon_spin || w.draggable_sheet || !w.hero_tag.empty() ||
        w.reorderable_list || w.draggable_list_item ||
        is_scrollable_kind(w.kind) ||
        w.kind == WidgetKind::Switch || w.sliding_indicator_count > 1 ||
        w.kind == WidgetKind::Slider ||
        w.jelly_press || w.kind == WidgetKind::Button || w.kind == WidgetKind::IconButton ||
        w.kind == WidgetKind::FloatingActionButton) {
        register_animated_candidate(id);
    }
    if (!created) {
        // Diff properties to set only minimal dirty flags
        bool layout_changed =
            node->widget.width != w.width ||
            node->widget.height != w.height ||
            node->widget.padding.left != w.padding.left ||
            node->widget.padding.top != w.padding.top ||
            node->widget.padding.right != w.padding.right ||
            node->widget.padding.bottom != w.padding.bottom ||
            node->widget.gap != w.gap ||
            node->widget.scroll_shrink_wrap != w.scroll_shrink_wrap ||
            node->widget.scroll_horizontal != w.scroll_horizontal ||
            node->widget.flex != w.flex ||
            node->widget.translate_x != w.translate_x ||
            node->widget.translate_y != w.translate_y ||
            node->widget.text != w.text ||
            node->widget.children.size() != w.children.size();

        bool paint_changed =
            node->widget.background_color != w.background_color ||
            node->widget.foreground_color != w.foreground_color ||
            node->widget.border_color != w.border_color ||
            node->widget.border_width != w.border_width ||
            node->widget.corner_radius != w.corner_radius ||
            node->widget.opacity != w.opacity ||
            node->widget.scale != w.scale ||
            node->widget.rotation_deg != w.rotation_deg ||
            node->widget.hero_tag != w.hero_tag ||
            node->widget.checked != w.checked ||
            node->widget.focused != w.focused ||
            node->widget.placeholder != w.placeholder ||
            node->widget.slider_value != w.slider_value ||
            node->widget.icon != w.icon ||
            node->widget.icon_stroke_width != w.icon_stroke_width ||
            node->widget.glass.mode != w.glass.mode;

        node->widget = w;
        if (layout_changed) {
            node->dirty |= (DirtyNeedsLayout | DirtyNeedsPaint | DirtyNeedsComposite);
            node->intrinsic_memo.invalidate();
        } else if (paint_changed) {
            node->dirty |= (DirtyNeedsPaint | DirtyNeedsComposite);
        }
    }

    // Lazy builder slivers (SliverList / SliverGrid / SliverPersistentHeader / TwoDimensionalScrollView)
    // defer child materialization to layout so only the visible + cached range is built!
    if (w.children.empty() && w.sliver && (w.sliver->item_builder || w.sliver->header_builder || w.sliver->cell_builder)) {
        node->dirty |= (DirtyNeedsLayout | DirtyNeedsPaint | DirtyNeedsComposite);
        return id;
    }

    // O(N) child reconciliation: fast unkeyed positional path (zero map/vector allocs),
    // and O(1) index-mapped keyed path when any child has an explicit key!
    std::vector<ElementId> old_children = std::move(node->children);
    std::vector<ElementId> new_children;
    new_children.reserve(w.children.size());

    bool has_any_key = false;
    for (const auto& cw : w.children) {
        if (!cw.key.empty()) { has_any_key = true; break; }
    }
    if (!has_any_key) {
        for (ElementId cid : old_children) {
            if (auto c = elements_.get(cid); c.has_value() && !c.value()->widget.key.empty()) {
                has_any_key = true;
                break;
            }
        }
    }

    if (!has_any_key) {
        const size_t n_new = w.children.size();
        const size_t n_old = old_children.size();
        for (size_t i = 0; i < n_new; ++i) {
            ElementId match = (i < n_old) ? old_children[i] : ElementId{};
            ElementId child_id = reconcile(match, id, w.children[i]);
            new_children.push_back(child_id);
            node = elements_.get(id).value();
        }
        if (n_old > n_new) {
            for (size_t j = n_new; j < n_old; ++j) {
                remove_subtree(old_children[j]);
            }
            node = elements_.get(id).value();
            node->dirty |= (DirtyNeedsLayout | DirtyNeedsPaint | DirtyNeedsComposite);
        }
    } else {
        std::unordered_map<std::string_view, size_t> keyed_old;
        keyed_old.reserve(old_children.size());
        for (size_t j = 0; j < old_children.size(); ++j) {
            if (auto c = elements_.get(old_children[j]); c.has_value() && !c.value()->widget.key.empty()) {
                keyed_old.emplace(c.value()->widget.key, j);
            }
        }

        std::vector<uint8_t> used(old_children.size(), 0);
        for (size_t i = 0; i < w.children.size(); ++i) {
            ElementId match{};
            if (!w.children[i].key.empty()) {
                auto kit = keyed_old.find(w.children[i].key);
                if (kit != keyed_old.end()) {
                    size_t idx = kit->second;
                    match = old_children[idx];
                    used[idx] = 1;
                    keyed_old.erase(kit);
                }
            } else if (i < old_children.size() && !used[i]) {
                match = old_children[i];
                used[i] = 1;
            }
            ElementId child_id = reconcile(match, id, w.children[i]);
            new_children.push_back(child_id);
            node = elements_.get(id).value();
        }

        for (size_t j = 0; j < old_children.size(); ++j) {
            if (!used[j]) {
                remove_subtree(old_children[j]);
                node = elements_.get(id).value();
                node->dirty |= (DirtyNeedsLayout | DirtyNeedsPaint | DirtyNeedsComposite);
            }
        }
    }
    node->children = std::move(new_children);

    // Bubble DirtyNeedsLayout from any dirty child up through non-boundary ancestors
    for (ElementId cid : node->children) {
        if (auto c = elements_.get(cid); c.has_value() && (c.value()->dirty & DirtyNeedsLayout)) {
            node->dirty |= DirtyNeedsLayout;
            break;
        }
    }
    return id;
}

Status UiPipeline::update_leaf_paint(std::string_view key, Color new_bg) {
    // Locate node by key and mark ONLY NeedsPaint | NeedsComposite (ZERO layout dirty!)
    ElementId found{};
    std::function<void(ElementId)> walk = [&](ElementId id) {
        if (found.is_valid() || !id.is_valid()) return;
        auto res = elements_.get(id);
        if (!res.has_value()) return;
        if (res.value()->widget.key == key) { found = id; return; }
        auto kids = res.value()->children;
        for (ElementId c : kids) walk(c);
    };
    walk(root_);
    if (!found.is_valid()) return Status::NotFound("Element key not found");
    auto* node = elements_.get(found).value();
    node->widget.background_color = new_bg;
    node->dirty |= (DirtyNeedsPaint | DirtyNeedsComposite);
    // Notice: parent is NOT marked NeedsLayout!
    return Status::Ok();
}

Status UiPipeline::update_leaf_text(std::string_view key, std::string new_text) {
    ElementId found{};
    std::function<void(ElementId)> walk = [&](ElementId id) {
        if (found.is_valid() || !id.is_valid()) return;
        auto res = elements_.get(id);
        if (!res.has_value()) return;
        if (res.value()->widget.key == key) { found = id; return; }
        auto kids = res.value()->children;
        for (ElementId c : kids) walk(c);
    };
    walk(root_);
    if (!found.is_valid()) return Status::NotFound("Element key not found");
    auto* node = elements_.get(found).value();
    node->widget.text = std::move(new_text);
    node->dirty |= (DirtyNeedsLayout | DirtyNeedsPaint | DirtyNeedsComposite);
    node->intrinsic_memo.invalidate();

    // Bubble NeedsLayout ONLY up to the nearest relayout boundary!
    ElementId cur = node->parent;
    while (cur.is_valid()) {
        auto pres = elements_.get(cur);
        if (!pres.has_value()) break;
        if (pres.value()->widget.relayout_boundary) {
            // Stop here! Relayout boundary absorbs child size changes.
            break;
        }
        pres.value()->dirty |= DirtyNeedsLayout;
        pres.value()->intrinsic_memo.invalidate();
        cur = pres.value()->parent;
    }
    return Status::Ok();
}

void UiPipeline::mark_needs_layout(ElementId id) {
    ElementId cur = id;
    bool first = true;
    while (cur.is_valid()) {
        auto r = elements_.get(cur);
        if (!r.has_value()) break;
        auto* n = r.value();
        if (first) {
            n->dirty |= (DirtyNeedsLayout | DirtyNeedsPaint);
            n->intrinsic_memo.invalidate();
            first = false;
        } else {
            if ((n->dirty & DirtyNeedsLayout) != 0) break;
            n->dirty |= DirtyNeedsLayout;
            n->intrinsic_memo.invalidate();
        }
        cur = n->parent;
    }
}

void UiPipeline::update_reorder_drag_targets() {
    if (!reorder_active_ || !active_reorder_list_id_.is_valid()) return;
    auto lr = elements_.get(active_reorder_list_id_);
    if (!lr.has_value()) return;
    auto* ln = lr.value();

    // Compensate for live auto-scroll so the floating item stays glued under the finger!
    reorder_drag_dy_ = (reorder_pointer_y_ - pointer_down_y_) + (ln->live_scroll_offset - reorder_start_scroll_);

    // Compute exact content-space Y under the finger for 100% drift-free slot indexing!
    size_t min_d = ln->children.size();
    size_t max_d = 0;
    for (size_t idx = 0; idx < ln->children.size(); ++idx) {
        if (auto cr = elements_.get(ln->children[idx]); cr.has_value() && cr.value()->widget.draggable_list_item) {
            if (idx < min_d) min_d = idx;
            if (idx > max_d) max_d = idx;
        }
    }
    if (min_d >= ln->children.size() || min_d > max_d) return;

    float content_y = (reorder_pointer_y_ - ln->layout_rect.y) + ln->live_scroll_offset - ln->widget.padding.top;
    // Walk exact cumulative un-shifted heights of children to find exact target slot!
    float accum_y = 0.0f;
    size_t resolved_tgt = max_d;
    for (size_t idx = 0; idx < ln->children.size(); ++idx) {
        float h = reorder_item_stride_;
        if (auto cr = elements_.get(ln->children[idx]); cr.has_value()) {
            h = std::max(1.0f, cr.value()->layout_rect.h) + ln->widget.gap;
        }
        if (idx >= min_d && idx <= max_d) {
            if (content_y < accum_y + h * 0.5f) {
                resolved_tgt = idx;
                break;
            }
        }
        accum_y += h;
    }
    reorder_target_idx_ = std::clamp(resolved_tgt, min_d, max_d);

    for (size_t idx = 0; idx < ln->children.size(); ++idx) {
        if (auto cr = elements_.get(ln->children[idx]); cr.has_value()) {
            float goal = 0.0f;
            if (idx != reorder_from_idx_) {
                if (reorder_from_idx_ < reorder_target_idx_ &&
                    idx > reorder_from_idx_ && idx <= reorder_target_idx_) {
                    goal = -reorder_item_stride_;
                } else if (reorder_from_idx_ > reorder_target_idx_ &&
                           idx >= reorder_target_idx_ && idx < reorder_from_idx_) {
                    goal = reorder_item_stride_;
                }
            }
            cr.value()->reorder_offset_spring.target = goal;
        }
    }
    mark_needs_layout(active_reorder_list_id_);
}

void UiPipeline::register_animated_candidate(ElementId id) {
    if (!id.is_valid()) return;
    uint64_t packed = (static_cast<uint64_t>(id.generation) << 32) | static_cast<uint64_t>(id.index);
    if (animated_candidate_keys_.insert(packed).second) {
        animated_candidates_.push_back(id);
    }
}

void UiPipeline::shift_subtree(ElementId id, float dx, float dy) {
    if (!id.is_valid() || (dx == 0.0f && dy == 0.0f)) return;
    // Iterative translation of cached layout rects (zero measurement, zero text shaping!)
    std::vector<ElementId> stack;
    stack.reserve(32);
    stack.push_back(id);
    while (!stack.empty()) {
        ElementId cur = stack.back();
        stack.pop_back();
        auto r = elements_.get(cur);
        if (!r.has_value()) continue;
        ElementNode* n = r.value();
        n->layout_rect.x += dx;
        n->layout_rect.y += dy;
        for (ElementId c : n->children) {
            if (c.is_valid()) stack.push_back(c);
        }
    }
}

Size UiPipeline::layout_node(ElementId id, BoxConstraints constraints, Vec2 origin) {
    auto res = elements_.get(id);
    if (!res.has_value()) return {};
    ElementNode* node = res.value();
    origin.x += node->widget.translate_x;
    origin.y += node->widget.translate_y;

    // Apply sheet vertical drag translation when dragging DraggableScrollableSheet!
    if (node->widget.draggable_sheet && std::abs(node->sheet_drag_spring.value) > 0.5f) {
        origin.y += std::max(0.0f, node->sheet_drag_spring.value);
    }

    // Origin-only layout fast path: when constraints are unchanged and node is layout-clean,
    // translate the cached subtree in O(subtree) without remeasuring or reshaping text!
    if ((node->dirty & DirtyNeedsLayout) == 0 && node->last_constraints == constraints) {
        float dx = origin.x - node->layout_rect.x;
        float dy = origin.y - node->layout_rect.y;
        if (dx != 0.0f || dy != 0.0f) {
            shift_subtree(id, dx, dy);
        }
        return Size{node->layout_rect.w, node->layout_rect.h};
    }

    ++last_metrics_.nodes_laid_out;
    ++node->layout_count;
    node->last_constraints = constraints;
    const Widget& w = node->widget;

    Size final_size{};

    switch (w.kind) {
        case WidgetKind::Text:
        case WidgetKind::RichText:
        case WidgetKind::Icon: {
            if (w.kind == WidgetKind::Icon && w.icon.is_valid()) {
                final_size = constraints.constrain({w.width.value_or(24.0f), w.height.value_or(24.0f)});
                break;
            }
            float base_fsize = w.font_size > 0.0f ? w.font_size : theme_.typography.scaled(theme_.typography.body);
            float text_scale = (w.animate_opacity && node->anim_scale > 0.0f) ? node->anim_scale : w.scale;
            float fsize = std::max(8.0f, base_fsize * text_scale);
            float max_w = std::isinf(constraints.max_width) ? 0.0f : constraints.max_width;
            float line_h = fsize * 1.24f;
            float tw = 0.0f;
            float th = line_h;

            if (default_font_.is_valid() && !w.text.empty()) {
                uint16_t base_px = static_cast<uint16_t>(std::max(8.0f, std::round(base_fsize)));
                const bool is_bold_lay = (w.font_weight == FontWeight::Bold || w.font_weight == FontWeight::SemiBold);
                const float width_scale = (fsize / static_cast<float>(base_px)) * (is_bold_lay ? 1.11f : 1.02f);
                auto measure_str = [&](std::string_view sv) -> float {
                    auto sh = text_engine_.shape_and_rasterize_cached(default_font_, sv, base_px);
                    if (sh.has_value()) {
                        line_h = std::max(line_h, sh.value()->line_height * text_scale * 1.14f);
                        bool has_non_ascii = false;
                        for (unsigned char ch : sv) { if (ch >= 0x80) { has_non_ascii = true; break; } }
                        return sh.value()->total_width * width_scale * (has_non_ascii ? 1.18f : 1.0f);
                    }
                    return static_cast<float>(sv.size()) * fsize * 0.58f;
                };

                float full_w = measure_str(w.text);
                if (max_w <= 1.0f || full_w <= max_w || w.text_overflow == TextOverflow::Clip ||
                    (w.text_overflow == TextOverflow::Ellipsis && w.max_lines == 1)) {
                    tw = (max_w > 1.0f) ? std::min(full_w, max_w) : full_w;
                    th = line_h;
                } else {
                    // Word-boundary wrapping strictly inside max_w!
                    std::vector<std::string> lines;
                    std::string cur;
                    size_t pos = 0;
                    while (pos < w.text.size()) {
                        size_t next_sp = w.text.find(' ', pos);
                        std::string word = (next_sp == std::string::npos)
                            ? w.text.substr(pos)
                            : w.text.substr(pos, next_sp - pos);
                        pos = (next_sp == std::string::npos) ? w.text.size() : (next_sp + 1);
                        std::string cand = cur.empty() ? word : (cur + " " + word);
                        if (!cur.empty() && measure_str(cand) > max_w) {
                            lines.push_back(cur);
                            cur = word;
                        } else {
                            cur = cand;
                        }
                    }
                    if (!cur.empty()) lines.push_back(cur);
                    if (w.max_lines > 0 && lines.size() > w.max_lines) {
                        lines.resize(w.max_lines);
                    }
                    for (const auto& ln : lines) {
                        tw = std::max(tw, std::min(max_w, measure_str(ln)));
                    }
                    th = line_h * static_cast<float>(std::max<size_t>(1, lines.size()));
                }
            }
            final_size = constraints.constrain({tw, th});
            break;
        }

        case WidgetKind::Button:
        case WidgetKind::IconButton:
        case WidgetKind::FloatingActionButton:
        case WidgetKind::AppBar:
        case WidgetKind::Snackbar: {
            float fsize = w.font_size > 0.0f ? w.font_size : theme_.typography.scaled(theme_.typography.label);
            float tw = 0.0f;
            float th = fsize * 1.2f;
            if (default_font_.is_valid() && !w.text.empty()) {
                auto shaped = text_engine_.shape_and_rasterize_cached(default_font_, w.text, static_cast<uint16_t>(fsize));
                if (shaped.has_value()) { tw = shaped.value()->total_width; th = shaped.value()->line_height; }
                if (w.icon.is_valid()) { tw += 26.0f; th = std::max(th, 20.0f); }
            } else if (w.icon.is_valid()) {
                tw = 24.0f;
                th = 24.0f;
            }
            float bw = w.width.value_or(w.kind == WidgetKind::AppBar ? constraints.max_width : tw + w.padding.horizontal());
            float bh = w.height.value_or(th + w.padding.vertical());
            final_size = constraints.constrain({bw, bh});
            break;
        }

        case WidgetKind::Row:
        case WidgetKind::Column:
        case WidgetKind::Scaffold:
        case WidgetKind::ScrollView:
        case WidgetKind::ListView:
        case WidgetKind::TabBar: {
            const bool is_scroll = (w.kind == WidgetKind::ScrollView || w.kind == WidgetKind::ListView);
            const bool is_row = (w.kind == WidgetKind::Row || w.kind == WidgetKind::TabBar || (is_scroll && w.scroll_horizontal));
            BoxConstraints inner = constraints.deflate(w.padding);
            float main_avail = is_row ? inner.max_width : inner.max_height;
            float cross_avail = is_row ? inner.max_height : inner.max_width;
            if (std::isinf(main_avail)) main_avail = 0.0f;

            // Pass 1: measure non-flex children and sum flex factors
            float fixed_main = 0.0f;
            float total_flex = 0.0f;
            float max_cross = 0.0f;
            std::vector<Size> child_sizes(node->children.size());

            for (size_t i = 0; i < node->children.size(); ++i) {
                auto cres = elements_.get(node->children[i]);
                if (!cres.has_value()) continue;
                auto* cnode = cres.value();
                if (!is_scroll && cnode->widget.kind == WidgetKind::Expanded && cnode->widget.flex > 0.0f) {
                    total_flex += cnode->widget.flex;
                } else {
                    BoxConstraints cc = is_row
                        ? BoxConstraints{0.0f, std::numeric_limits<float>::infinity(), 0.0f, cross_avail}
                        : BoxConstraints{0.0f, cross_avail, 0.0f, std::numeric_limits<float>::infinity()};
                    child_sizes[i] = layout_node(node->children[i], cc, origin);
                    fixed_main += is_row ? child_sizes[i].width : child_sizes[i].height;
                    max_cross = std::max(max_cross, is_row ? child_sizes[i].height : child_sizes[i].width);
                }
            }

            float total_gaps = node->children.size() > 1 ? w.gap * static_cast<float>(node->children.size() - 1) : 0.0f;
            float remaining_main = std::max(0.0f, main_avail - fixed_main - total_gaps);

            // Pass 2: layout flex children
            if (total_flex > 0.0f) {
                for (size_t i = 0; i < node->children.size(); ++i) {
                    auto cres = elements_.get(node->children[i]);
                    if (!cres.has_value()) continue;
                    auto* cnode = cres.value();
                    if (cnode->widget.kind == WidgetKind::Expanded && cnode->widget.flex > 0.0f) {
                        float share = remaining_main * (cnode->widget.flex / total_flex);
                        BoxConstraints cc = is_row
                            ? BoxConstraints{share, share, 0.0f, cross_avail}
                            : BoxConstraints{0.0f, cross_avail, share, share};
                        child_sizes[i] = layout_node(node->children[i], cc, origin);
                        max_cross = std::max(max_cross, is_row ? child_sizes[i].height : child_sizes[i].width);
                    }
                }
            }

            float total_main = fixed_main + total_gaps + (total_flex > 0.0f ? remaining_main : 0.0f);
            float w_out = is_row ? (total_main + w.padding.horizontal()) : (max_cross + w.padding.horizontal());
            float h_out = is_row ? (max_cross + w.padding.vertical()) : (total_main + w.padding.vertical());
            if (w.kind == WidgetKind::Scaffold || (is_scroll && !w.scroll_horizontal)) {
                if (!std::isinf(constraints.max_width)) w_out = constraints.max_width;
                if (!w.scroll_shrink_wrap && !std::isinf(constraints.max_height)) h_out = constraints.max_height;
            } else if (is_scroll && w.scroll_horizontal) {
                if (!w.scroll_shrink_wrap && !std::isinf(constraints.max_width)) w_out = constraints.max_width;
            } else if (is_row && !std::isinf(constraints.max_width) &&
                       (w.main_axis == MainAxisAlignment::SpaceBetween || w.main_axis == MainAxisAlignment::SpaceEvenly || total_flex > 0.0f)) {
                w_out = constraints.max_width;
            } else if (!is_row && !std::isinf(constraints.max_width) && w.cross_axis == CrossAxisAlignment::Stretch) {
                w_out = constraints.max_width;
            }
            final_size = constraints.constrain({w.width.value_or(w_out), w.height.value_or(h_out)});

            if (is_scroll) {
                float content_extent = is_row ? (total_main + w.padding.horizontal()) : (total_main + w.padding.vertical());
                float view_extent = is_row ? final_size.width : final_size.height;
                node->max_scroll_extent = std::max(0.0f, content_extent - view_extent);
                if (w.scroll_to_child_index >= 0 &&
                    static_cast<size_t>(w.scroll_to_child_index) < child_sizes.size()) {
                    float child_pos = is_row ? w.padding.left : w.padding.top;
                    for (int32_t k = 0; k < w.scroll_to_child_index; ++k) {
                        child_pos += (is_row ? child_sizes[static_cast<size_t>(k)].width
                                             : child_sizes[static_cast<size_t>(k)].height) + w.gap;
                    }
                    float child_sz_main = is_row
                        ? child_sizes[static_cast<size_t>(w.scroll_to_child_index)].width
                        : child_sizes[static_cast<size_t>(w.scroll_to_child_index)].height;
                    float offset = w.scroll_to_child_center
                        ? (child_pos + child_sz_main * 0.5f - view_extent * 0.5f)
                        : (child_pos - w.scroll_to_child_lead);
                    float next_goal = std::clamp(offset, 0.0f, node->max_scroll_extent);
                    node->resolved_auto_scroll_target = next_goal;
                    // Synchronize auto-scroll start on the EXACT same frame as active lyric scale/opacity!
                    if (std::abs(next_goal - node->last_auto_scroll_target) > 0.5f) {
                        node->auto_scroll_start = node->live_scroll_offset;
                        node->last_auto_scroll_target = next_goal;
                        node->auto_scroll_elapsed = theme_.reduced_motion() ? 0.48f : 0.0f;
                    }
                } else {
                    node->resolved_auto_scroll_target = w.auto_scroll_target;
                }
                if (!node->scroll_dragging && std::abs(node->scroll_velocity) < 1.0f && w.scroll_offset != 0.0f && node->live_scroll_offset == 0.0f) {
                    node->live_scroll_offset = w.scroll_offset;
                }
            }
            float eff_scroll = is_scroll ? node->live_scroll_offset : w.scroll_offset;

            // Pass 3: position children (with SpaceBetween/SpaceEvenly & RTL mirroring)
            float cursor = is_row ? (origin.x + w.padding.left - (is_scroll ? eff_scroll : 0.0f))
                                  : (origin.y + w.padding.top - eff_scroll);
            float inner_main = (is_row ? final_size.width - w.padding.horizontal() : final_size.height - w.padding.vertical());
            float inner_cross = (is_row ? final_size.height - w.padding.vertical() : final_size.width - w.padding.horizontal());
            float extra = is_scroll ? 0.0f : std::max(0.0f, inner_main - total_main);
            float dynamic_gap = w.gap;
            if (w.main_axis == MainAxisAlignment::Center) cursor += extra * 0.5f;
            else if (w.main_axis == MainAxisAlignment::End) cursor += extra;
            else if (w.main_axis == MainAxisAlignment::SpaceBetween && node->children.size() > 1) {
                dynamic_gap += extra / static_cast<float>(node->children.size() - 1);
            } else if (w.main_axis == MainAxisAlignment::SpaceEvenly && !node->children.empty()) {
                float step = extra / static_cast<float>(node->children.size() + 1);
                cursor += step;
                dynamic_gap += step;
            }

            const bool rtl_row = is_row && w.direction == TextDirection::Rtl;
            float max_row_baseline = 0.0f;
            std::vector<float> child_baselines;
            if (is_row && w.cross_axis == CrossAxisAlignment::Baseline) {
                child_baselines.resize(node->children.size(), 0.0f);
                for (size_t i = 0; i < node->children.size(); ++i) {
                    child_baselines[i] = compute_baseline(node->children[i]);
                    max_row_baseline = std::max(max_row_baseline, child_baselines[i]);
                }
            }
            for (size_t idx = 0; idx < node->children.size(); ++idx) {
                size_t i = rtl_row ? (node->children.size() - 1 - idx) : idx;
                float cw = child_sizes[i].width;
                float ch = child_sizes[i].height;
                if (w.cross_axis == CrossAxisAlignment::Stretch) {
                    if (is_row) ch = inner_cross;
                    else cw = inner_cross;
                }
                float cx = is_row ? cursor : (origin.x + w.padding.left);
                float cy = is_row ? (origin.y + w.padding.top) : cursor;
                if (w.cross_axis == CrossAxisAlignment::Baseline && is_row) {
                    cy += std::max(0.0f, max_row_baseline - child_baselines[i]);
                } else if (w.cross_axis == CrossAxisAlignment::Center) {
                    if (is_row) cy += (inner_cross - ch) * 0.5f;
                    else cx += (inner_cross - cw) * 0.5f;
                } else if (w.cross_axis == CrossAxisAlignment::End) {
                    if (is_row) cy += (inner_cross - ch);
                    else cx += (inner_cross - cw);
                }
                // Preserve child's Pass-1 measure constraints when size didn't change (enables O(1) scroll cache hits!)
                // AND respect child's translate_x/translate_y + live DraggableList displacement!
                auto cres_pos = elements_.get(node->children[i]);
                if (cres_pos.has_value() &&
                    std::abs(cw - child_sizes[i].width) < 0.01f &&
                    std::abs(ch - child_sizes[i].height) < 0.01f) {
                    auto* cn = cres_pos.value();
                    float extra_y = cn->widget.translate_y;
                    if (reorder_active_ && id == active_reorder_list_id_) {
                        if (node->children[i] == active_reorder_item_id_) {
                            extra_y += reorder_drag_dy_;
                        } else {
                            extra_y += cn->reorder_offset_spring.value;
                        }
                    } else if (std::abs(cn->reorder_offset_spring.value) > 0.1f) {
                        extra_y += cn->reorder_offset_spring.value;
                    }
                    float target_x = cx + cn->widget.translate_x;
                    float target_y = cy + extra_y;
                    float dx = target_x - cn->layout_rect.x;
                    float dy = target_y - cn->layout_rect.y;
                    if (dx != 0.0f || dy != 0.0f) {
                        shift_subtree(node->children[i], dx, dy);
                    }
                } else {
                    layout_node(node->children[i], BoxConstraints::tight(cw, ch), {cx, cy});
                }
                cursor += (is_row ? cw : ch) + dynamic_gap;
            }
            break;
        }

        case WidgetKind::CustomScrollView: {
            const bool is_horiz = w.scroll_horizontal;
            float view_w = std::isinf(constraints.max_width) ? w.width.value_or(0.0f) : constraints.max_width;
            float view_h = std::isinf(constraints.max_height) ? w.height.value_or(0.0f) : constraints.max_height;
            final_size = constraints.constrain({w.width.value_or(view_w), w.height.value_or(view_h)});

            const float inner_w = std::max(0.0f, final_size.width - w.padding.horizontal());
            const float inner_h = std::max(0.0f, final_size.height - w.padding.vertical());
            const float view_main = is_horiz ? inner_w : inner_h;
            const float cross_ext = is_horiz ? inner_h : inner_w;
            const float cache_ext = (w.sliver && w.sliver->cache_extent >= 0.0f) ? w.sliver->cache_extent : 250.0f;

            if (!node->scroll_dragging && std::abs(node->scroll_velocity) < 1.0f &&
                w.scroll_offset != 0.0f && node->live_scroll_offset == 0.0f) {
                node->live_scroll_offset = w.scroll_offset;
            }
            const float eff_scroll = node->live_scroll_offset;
            const float pad_main = is_horiz ? w.padding.horizontal() : w.padding.vertical();

            const Vec2 vp_origin{origin.x + w.padding.left, origin.y + w.padding.top};
            const float view_start = is_horiz ? vp_origin.x : vp_origin.y;
            float preceding_scroll = 0.0f;
            float paint_cursor = view_start;
            float max_pinned_overlap = 0.0f;

            // Snapshot children IDs before layout_sliver(), which may lazily reconcile new elements into SlotMap
            const std::vector<ElementId> sliver_children = node->children;
            for (size_t i = 0; i < sliver_children.size(); ++i) {
                ElementId cid = sliver_children[i];
                const float rem_paint = std::max(0.0f, view_main - (paint_cursor - view_start));
                SliverConstraints sc{};
                sc.axis = is_horiz ? ScrollAxis::Horizontal : ScrollAxis::Vertical;
                sc.scroll_offset = std::max(0.0f, eff_scroll - preceding_scroll);
                sc.preceding_scroll_extent = preceding_scroll;
                sc.overlap = max_pinned_overlap;
                sc.remaining_paint_extent = rem_paint;
                sc.cross_axis_extent = cross_ext;
                sc.viewport_main_axis_extent = view_main;
                sc.cache_extent = cache_ext;

                SliverGeometry geom = layout_sliver(cid, sc, vp_origin, paint_cursor);
                preceding_scroll += geom.scroll_extent;
                paint_cursor += geom.layout_extent;
                if (auto cres = elements_.get(cid); cres.has_value()) {
                    const auto& cw = cres.value()->widget;
                    if (cw.kind == WidgetKind::SliverPersistentHeader && cw.sliver && cw.sliver->pinned) {
                        max_pinned_overlap = std::max(max_pinned_overlap, geom.paint_extent);
                    }
                }
            }

            node = elements_.get(id).value();
            node->max_scroll_extent = std::max(0.0f, preceding_scroll + pad_main - (is_horiz ? final_size.width : final_size.height));
            break;
        }

        case WidgetKind::TwoDimensionalScrollView: {
            float view_w = std::isinf(constraints.max_width) ? w.width.value_or(0.0f) : constraints.max_width;
            float view_h = std::isinf(constraints.max_height) ? w.height.value_or(0.0f) : constraints.max_height;
            final_size = constraints.constrain({w.width.value_or(view_w), w.height.value_or(view_h)});

            const float inner_w = std::max(0.0f, final_size.width - w.padding.horizontal());
            const float inner_h = std::max(0.0f, final_size.height - w.padding.vertical());
            const auto spec = w.sliver;
            if (!spec || !spec->cell_builder || spec->row_count == 0 || spec->col_count == 0) {
                node->viewport_2d_geometry = TwoDimensionalViewportGeometry{};
                node->max_scroll_extent = 0.0f;
                node->max_scroll_extent_x = 0.0f;
                break;
            }

            const size_t rows = spec->row_count;
            const size_t cols = spec->col_count;
            const float cw = std::max(1.0f, spec->cell_width);
            const float ch = std::max(1.0f, spec->cell_height);
            const float col_sp = spec->cross_axis_spacing;
            const float row_sp = spec->main_axis_spacing;
            const float col_stride = cw + col_sp;
            const float row_stride = ch + row_sp;
            const float total_w = static_cast<float>(cols) * cw + static_cast<float>(cols > 1 ? cols - 1 : 0) * col_sp;
            const float total_h = static_cast<float>(rows) * ch + static_cast<float>(rows > 1 ? rows - 1 : 0) * row_sp;
            const float cache_ext = spec->cache_extent;
            const size_t pin_r = std::min<size_t>(spec->pinned_rows, rows);
            const size_t pin_c = std::min<size_t>(spec->pinned_cols, cols);

            if (!node->scroll_dragging && std::abs(node->scroll_velocity_x) < 1.0f &&
                spec->scroll_offset_x != 0.0f && node->live_scroll_offset_x == 0.0f) {
                node->live_scroll_offset_x = spec->scroll_offset_x;
            }
            if (!node->scroll_dragging && std::abs(node->scroll_velocity) < 1.0f &&
                spec->scroll_offset_y != 0.0f && node->live_scroll_offset == 0.0f) {
                node->live_scroll_offset = spec->scroll_offset_y;
            }

            const float max_x = std::max(0.0f, total_w + w.padding.horizontal() - final_size.width);
            const float max_y = std::max(0.0f, total_h + w.padding.vertical() - final_size.height);
            const float sx = std::clamp(node->live_scroll_offset_x, 0.0f, max_x);
            const float sy = std::clamp(node->live_scroll_offset, 0.0f, max_y);

            // Compute visible + cached ranges independently on both Sliver axes
            const float cx0 = std::max(0.0f, sx - cache_ext);
            const float cx1 = std::min(total_w, sx + inner_w + cache_ext);
            const float cy0 = std::max(0.0f, sy - cache_ext);
            const float cy1 = std::min(total_h, sy + inner_h + cache_ext);

            const size_t first_col = std::min(cols - 1, static_cast<size_t>(std::floor(cx0 / col_stride)));
            const size_t last_col  = std::min(cols - 1, static_cast<size_t>(std::floor(std::max(cx0, cx1 - 0.5f) / col_stride)));
            const size_t first_row = std::min(rows - 1, static_cast<size_t>(std::floor(cy0 / row_stride)));
            const size_t last_row  = std::min(rows - 1, static_cast<size_t>(std::floor(std::max(cy0, cy1 - 0.5f) / row_stride)));

            std::vector<size_t> mat_rows;
            for (size_t r = 0; r < pin_r; ++r) mat_rows.push_back(r);
            for (size_t r = std::max(pin_r, first_row); r <= last_row; ++r) mat_rows.push_back(r);

            std::vector<size_t> mat_cols;
            for (size_t c = 0; c < pin_c; ++c) mat_cols.push_back(c);
            for (size_t c = std::max(pin_c, first_col); c <= last_col; ++c) mat_cols.push_back(c);

            std::vector<ElementId> old_kids = std::move(node->children);
            std::vector<ElementId> new_kids;
            std::vector<ChildVicinity> vicinities;
            const size_t mat_total = mat_rows.size() * mat_cols.size();
            new_kids.reserve(mat_total);
            vicinities.reserve(mat_total);

            const std::string base_key = w.key.empty() ? "cell2d" : w.key;
            size_t slot = 0;
            for (size_t r : mat_rows) {
                for (size_t c : mat_cols) {
                    ChildVicinity vic{c, r};
                    Widget built = spec->cell_builder(vic);
                    if (built.key.empty()) {
                        built.key = base_key + "_" + std::to_string(r) + "_" + std::to_string(c);
                    }
                    ElementId match = (slot < old_kids.size()) ? old_kids[slot] : ElementId{};
                    ElementId cid = reconcile(match, id, built);
                    node = elements_.get(id).value();
                    new_kids.push_back(cid);
                    vicinities.push_back(vic);
                    ++slot;
                }
            }
            if (old_kids.size() > slot) {
                std::vector<ElementId> stack_del(old_kids.begin() + static_cast<std::ptrdiff_t>(slot), old_kids.end());
                while (!stack_del.empty()) {
                    ElementId cur = stack_del.back();
                    stack_del.pop_back();
                    if (auto rr = elements_.get(cur); rr.has_value()) {
                        for (ElementId ch_id : rr.value()->children) {
                            if (ch_id.is_valid()) stack_del.push_back(ch_id);
                        }
                        elements_.remove(cur);
                    }
                }
                node = elements_.get(id).value();
            }

            const Vec2 vp_orig{origin.x + w.padding.left, origin.y + w.padding.top};
            for (size_t i = 0; i < new_kids.size(); ++i) {
                const auto vic = vicinities[i];
                const float cell_x = (vic.x_index < pin_c)
                    ? (vp_orig.x + static_cast<float>(vic.x_index) * col_stride)
                    : (vp_orig.x + static_cast<float>(vic.x_index) * col_stride - sx);
                const float cell_y = (vic.y_index < pin_r)
                    ? (vp_orig.y + static_cast<float>(vic.y_index) * row_stride)
                    : (vp_orig.y + static_cast<float>(vic.y_index) * row_stride - sy);
                layout_node(new_kids[i], BoxConstraints::tight(cw, ch), {cell_x, cell_y});
                node = elements_.get(id).value();
            }

            const size_t fv_col = std::min(cols - 1, static_cast<size_t>(std::floor(sx / col_stride)));
            const size_t lv_col = std::min(cols - 1, static_cast<size_t>(std::floor(std::max(sx, sx + inner_w - 0.5f) / col_stride)));
            const size_t fv_row = std::min(rows - 1, static_cast<size_t>(std::floor(sy / row_stride)));
            const size_t lv_row = std::min(rows - 1, static_cast<size_t>(std::floor(std::max(sy, sy + inner_h - 0.5f) / row_stride)));

            TwoDimensionalViewportGeometry g2d{};
            g2d.horizontal.scroll_extent = total_w;
            g2d.horizontal.paint_extent = std::min(total_w, inner_w);
            g2d.horizontal.layout_extent = g2d.horizontal.paint_extent;
            g2d.horizontal.first_progress = (max_x > 0.0f) ? std::clamp(sx / max_x, 0.0f, 1.0f) : 0.0f;
            g2d.horizontal.first_visible_index = fv_col;
            g2d.horizontal.visible_count = (lv_col >= fv_col) ? (lv_col - fv_col + 1) : 0;
            g2d.horizontal.visible = g2d.horizontal.paint_extent > 0.0f;

            g2d.vertical.scroll_extent = total_h;
            g2d.vertical.paint_extent = std::min(total_h, inner_h);
            g2d.vertical.layout_extent = g2d.vertical.paint_extent;
            g2d.vertical.first_progress = (max_y > 0.0f) ? std::clamp(sy / max_y, 0.0f, 1.0f) : 0.0f;
            g2d.vertical.first_visible_index = fv_row;
            g2d.vertical.visible_count = (lv_row >= fv_row) ? (lv_row - fv_row + 1) : 0;
            g2d.vertical.visible = g2d.vertical.paint_extent > 0.0f;

            g2d.first_visible_row = fv_row;
            g2d.visible_row_count = g2d.vertical.visible_count;
            g2d.first_visible_col = fv_col;
            g2d.visible_col_count = g2d.horizontal.visible_count;
            g2d.materialized_cell_count = new_kids.size();

            node->children = std::move(new_kids);
            node->materialized_2d_vicinities = std::move(vicinities);
            node->viewport_2d_geometry = g2d;
            node->max_scroll_extent_x = max_x;
            node->max_scroll_extent = max_y;
            break;
        }

        case WidgetKind::Wrap: {
            BoxConstraints inner = constraints.deflate(w.padding);
            const float avail_w = inner.max_width;
            const float spacing = w.gap;
            const float run_sp = w.run_spacing;

            struct RunInfo {
                size_t start = 0;
                size_t count = 0;
                float width = 0.0f;
                float height = 0.0f;
            };
            std::vector<Size> child_sizes(node->children.size());
            std::vector<RunInfo> runs;
            RunInfo cur_run{};

            for (size_t i = 0; i < node->children.size(); ++i) {
                BoxConstraints cc = BoxConstraints::loose(avail_w, inner.max_height);
                Size cs = layout_node(node->children[i], cc, origin);
                child_sizes[i] = cs;
                const float next_w = (cur_run.count == 0) ? cs.width : (cur_run.width + spacing + cs.width);
                if (cur_run.count > 0 && !std::isinf(avail_w) && next_w > avail_w + 0.01f) {
                    runs.push_back(cur_run);
                    cur_run = RunInfo{.start = i, .count = 1, .width = cs.width, .height = cs.height};
                } else {
                    if (cur_run.count == 0) cur_run.start = i;
                    cur_run.width = next_w;
                    cur_run.height = std::max(cur_run.height, cs.height);
                    ++cur_run.count;
                }
            }
            if (cur_run.count > 0) runs.push_back(cur_run);

            float max_run_w = 0.0f;
            float total_h = 0.0f;
            for (size_t r = 0; r < runs.size(); ++r) {
                max_run_w = std::max(max_run_w, runs[r].width);
                total_h += runs[r].height;
                if (r > 0) total_h += run_sp;
            }

            float out_w = w.width.value_or(max_run_w + w.padding.horizontal());
            float out_h = w.height.value_or(total_h + w.padding.vertical());
            final_size = constraints.constrain({out_w, out_h});
            const float box_inner_w = std::max(0.0f, final_size.width - w.padding.horizontal());

            float run_y = origin.y + w.padding.top;
            const bool rtl = (w.direction == TextDirection::Rtl);
            for (const auto& run : runs) {
                float extra = std::max(0.0f, box_inner_w - run.width);
                float cur_x = origin.x + w.padding.left;
                float eff_sp = spacing;
                if (w.main_axis == MainAxisAlignment::Center) cur_x += extra * 0.5f;
                else if (w.main_axis == MainAxisAlignment::End) cur_x += extra;
                else if (w.main_axis == MainAxisAlignment::SpaceBetween && run.count > 1) {
                    eff_sp += extra / static_cast<float>(run.count - 1);
                } else if (w.main_axis == MainAxisAlignment::SpaceEvenly && run.count > 0) {
                    float step = extra / static_cast<float>(run.count + 1);
                    cur_x += step;
                    eff_sp += step;
                }

                for (size_t k = 0; k < run.count; ++k) {
                    const size_t i = rtl ? (run.start + run.count - 1 - k) : (run.start + k);
                    float cy = run_y;
                    if (w.cross_axis == CrossAxisAlignment::Center) {
                        cy += (run.height - child_sizes[i].height) * 0.5f;
                    } else if (w.cross_axis == CrossAxisAlignment::End) {
                        cy += (run.height - child_sizes[i].height);
                    }
                    if (auto cres = elements_.get(node->children[i]); cres.has_value()) {
                        float dx = cur_x - cres.value()->layout_rect.x;
                        float dy = cy - cres.value()->layout_rect.y;
                        if (dx != 0.0f || dy != 0.0f) {
                            shift_subtree(node->children[i], dx, dy);
                        }
                    }
                    cur_x += child_sizes[i].width + eff_sp;
                }
                run_y += run.height + run_sp;
            }
            break;
        }

        case WidgetKind::Table: {
            BoxConstraints inner = constraints.deflate(w.padding);
            const uint32_t cols = std::max<uint32_t>(1, w.table_columns);
            const size_t total_cells = node->children.size();
            const size_t num_rows = (total_cells + cols - 1) / cols;
            const float col_sp = w.gap;
            const float row_sp = w.run_spacing;

            // Pass 1: Auto-size columns via the Intrinsic Layout Protocol!
            std::vector<float> col_max_w(cols, 0.0f);
            std::vector<float> col_min_w(cols, 0.0f);
            for (size_t i = 0; i < total_cells; ++i) {
                const uint32_t c = static_cast<uint32_t>(i % cols);
                col_max_w[c] = std::max(col_max_w[c], intrinsic_size(node->children[i], IntrinsicAxis::Width, IntrinsicMode::Max));
                col_min_w[c] = std::max(col_min_w[c], intrinsic_size(node->children[i], IntrinsicAxis::Width, IntrinsicMode::Min));
            }

            float sum_col_w = 0.0f;
            for (float cw : col_max_w) sum_col_w += cw;
            const float total_col_gaps = (cols > 1) ? col_sp * static_cast<float>(cols - 1) : 0.0f;
            std::vector<float> col_w = col_max_w;

            // Shrink proportionally if wider than available width (clamping at min intrinsic width)
            if (!std::isinf(inner.max_width) && sum_col_w + total_col_gaps > inner.max_width && sum_col_w > 0.0f) {
                const float avail_cols = std::max(0.0f, inner.max_width - total_col_gaps);
                const float scale = avail_cols / sum_col_w;
                sum_col_w = 0.0f;
                for (uint32_t c = 0; c < cols; ++c) {
                    col_w[c] = std::max(col_min_w[c], col_max_w[c] * scale);
                    sum_col_w += col_w[c];
                }
            }

            // Pass 2: Measure each row's cells at resolved column widths
            std::vector<float> row_h(num_rows, 0.0f);
            for (size_t r = 0; r < num_rows; ++r) {
                for (uint32_t c = 0; c < cols; ++c) {
                    const size_t idx = r * cols + c;
                    if (idx >= total_cells) break;
                    Size cs = layout_node(node->children[idx],
                                          BoxConstraints{col_w[c], col_w[c], 0.0f, std::numeric_limits<float>::infinity()},
                                          origin);
                    row_h[r] = std::max(row_h[r], cs.height);
                }
            }

            // Pass 3: Position every cell into its exact (col_x, row_y, col_w, row_h) slot
            float cur_y = origin.y + w.padding.top;
            float total_rows_h = 0.0f;
            for (size_t r = 0; r < num_rows; ++r) {
                float cur_x = origin.x + w.padding.left;
                for (uint32_t c = 0; c < cols; ++c) {
                    const size_t idx = r * cols + c;
                    if (idx >= total_cells) break;
                    layout_node(node->children[idx], BoxConstraints::tight(col_w[c], row_h[r]), {cur_x, cur_y});
                    cur_x += col_w[c] + col_sp;
                }
                cur_y += row_h[r] + row_sp;
                total_rows_h += row_h[r] + (r > 0 ? row_sp : 0.0f);
            }

            float out_w = w.width.value_or(sum_col_w + total_col_gaps + w.padding.horizontal());
            float out_h = w.height.value_or(total_rows_h + w.padding.vertical());
            final_size = constraints.constrain({out_w, out_h});
            break;
        }

        case WidgetKind::Baseline: {
            Size child_sz{0.0f, 0.0f};
            float dy = 0.0f;
            if (!node->children.empty()) {
                child_sz = layout_node(node->children[0],
                                       BoxConstraints::loose(constraints.max_width, constraints.max_height),
                                       origin);
                const float child_base = compute_baseline(node->children[0]);
                dy = std::max(0.0f, w.baseline_offset - child_base);
                if (dy > 0.01f) {
                    shift_subtree(node->children[0], 0.0f, dy);
                }
            }
            final_size = constraints.constrain({
                w.width.value_or(child_sz.width),
                w.height.value_or(std::max(child_sz.height + dy, w.baseline_offset))
            });
            break;
        }

        case WidgetKind::CustomPaint: {
            Size child_sz{0.0f, 0.0f};
            if (!node->children.empty()) {
                BoxConstraints cc = BoxConstraints::loose(
                    w.width.value_or(constraints.max_width),
                    w.height.value_or(constraints.max_height));
                child_sz = layout_node(node->children[0], cc, origin);
            }
            final_size = constraints.constrain({
                w.width.value_or(child_sz.width),
                w.height.value_or(child_sz.height)
            });
            break;
        }

        case WidgetKind::CustomLayout: {
            const std::vector<ElementId> kids = node->children;
            BoxConstraints avail = constraints;
            if (w.width.has_value())  { avail.min_width = *w.width;   avail.max_width = *w.width; }
            if (w.height.has_value()) { avail.min_height = *w.height; avail.max_height = *w.height; }

            if (w.custom_escape && w.custom_escape->on_layout) {
                CustomLayoutContext ctx(
                    avail,
                    kids.size(),
                    [this, &kids, origin](size_t idx, BoxConstraints cc) -> Size {
                        return layout_node(kids[idx], cc, origin);
                    },
                    [this, &kids, origin](size_t idx, Vec2 local_off) {
                        if (auto cr = elements_.get(kids[idx]); cr.has_value()) {
                            const float dx = (origin.x + local_off.x) - cr.value()->layout_rect.x;
                            const float dy = (origin.y + local_off.y) - cr.value()->layout_rect.y;
                            if (dx != 0.0f || dy != 0.0f) {
                                shift_subtree(kids[idx], dx, dy);
                            }
                        }
                    },
                    [this, &kids](size_t idx, IntrinsicAxis ax, IntrinsicMode md) -> float {
                        return intrinsic_size(kids[idx], ax, md);
                    });
                Size chosen = w.custom_escape->on_layout(ctx);
                final_size = constraints.constrain({
                    w.width.value_or(chosen.width),
                    w.height.value_or(chosen.height)
                });
            } else {
                final_size = constraints.constrain({w.width.value_or(0.0f), w.height.value_or(0.0f)});
            }
            node = elements_.get(id).value();
            break;
        }

        case WidgetKind::Stack: {
            float max_w = std::isinf(constraints.max_width) ? 0.0f : constraints.max_width;
            float max_h = std::isinf(constraints.max_height) ? 0.0f : constraints.max_height;
            for (ElementId cid : node->children) {
                auto cres = elements_.get(cid);
                if (!cres.has_value()) continue;
                auto* cnode = cres.value();
                Vec2 corig = origin;
                BoxConstraints cc = BoxConstraints::loose(constraints.max_width, constraints.max_height);
                if (cnode->widget.kind == WidgetKind::Positioned) {
                    const bool finite_w = !std::isinf(constraints.max_width);
                    const bool finite_h = !std::isinf(constraints.max_height);
                    if (cnode->widget.pos_left) corig.x = origin.x + *cnode->widget.pos_left;
                    if (cnode->widget.pos_top)  corig.y = origin.y + *cnode->widget.pos_top;
                    if (cnode->widget.pos_left && cnode->widget.pos_right && finite_w) {
                        float tw = std::max(0.0f, constraints.max_width - *cnode->widget.pos_left - *cnode->widget.pos_right);
                        cc.min_width = tw;
                        cc.max_width = tw;
                    }
                    if (cnode->widget.pos_top && cnode->widget.pos_bottom && finite_h) {
                        float th = std::max(0.0f, constraints.max_height - *cnode->widget.pos_top - *cnode->widget.pos_bottom);
                        cc.min_height = th;
                        cc.max_height = th;
                    }
                } else if (cnode->widget.kind == WidgetKind::Align || cnode->widget.kind == WidgetKind::Center ||
                           cnode->widget.kind == WidgetKind::Column) {
                    if (!std::isinf(constraints.max_width) && !std::isinf(constraints.max_height)) {
                        cc = BoxConstraints::tight(constraints.max_width, constraints.max_height);
                    }
                }
                Size cs = layout_node(cid, cc, corig);
                if (cnode->widget.kind == WidgetKind::Positioned) {
                    float dx = 0.0f, dy = 0.0f;
                    if (!cnode->widget.pos_left && cnode->widget.pos_right && !std::isinf(constraints.max_width)) {
                        float target_x = origin.x + constraints.max_width - *cnode->widget.pos_right - cs.width;
                        dx = target_x - corig.x;
                    }
                    if (!cnode->widget.pos_top && cnode->widget.pos_bottom && !std::isinf(constraints.max_height)) {
                        float target_y = origin.y + constraints.max_height - *cnode->widget.pos_bottom - cs.height;
                        dy = target_y - corig.y;
                    }
                    if (std::abs(dx) > 0.01f || std::abs(dy) > 0.01f) {
                        shift_subtree(cid, dx, dy);
                        corig.x += dx;
                        corig.y += dy;
                    }
                }
                max_w = std::max(max_w, (corig.x - origin.x) + cs.width);
                max_h = std::max(max_h, (corig.y - origin.y) + cs.height);
            }
            final_size = constraints.constrain({max_w, max_h});
            break;
        }

        case WidgetKind::Center:
        case WidgetKind::Align: {
            Size cs{};
            if (!node->children.empty()) {
                cs = layout_node(node->children[0], BoxConstraints::loose(constraints.max_width, constraints.max_height), origin);
            }
            float aw = std::isinf(constraints.max_width) ? cs.width : constraints.max_width;
            float ah = std::isinf(constraints.max_height) ? cs.height : constraints.max_height;
            final_size = constraints.constrain({aw, ah});
            if (!node->children.empty()) {
                float dx = (final_size.width - cs.width) * 0.5f;
                float dy = (final_size.height - cs.height) * 0.5f;
                if (w.alignment == Alignment::TopLeft) { dx = 0.0f; dy = 0.0f; }
                else if (w.alignment == Alignment::TopCenter) { dy = 0.0f; }
                else if (w.alignment == Alignment::TopRight) { dx = final_size.width - cs.width; dy = 0.0f; }
                else if (w.alignment == Alignment::BottomLeft) { dx = 0.0f; dy = final_size.height - cs.height; }
                else if (w.alignment == Alignment::BottomCenter) { dy = final_size.height - cs.height; }
                else if (w.alignment == Alignment::BottomRight) { dx = final_size.width - cs.width; dy = final_size.height - cs.height; }
                layout_node(node->children[0], BoxConstraints::tight(cs.width, cs.height), {origin.x + dx, origin.y + dy});
            }
            break;
        }

        case WidgetKind::Divider: {
            float dw = std::isinf(constraints.max_width) ? 0.0f : constraints.max_width;
            final_size = constraints.constrain({w.width.value_or(dw), w.height.value_or(1.0f)});
            break;
        }

        case WidgetKind::CircularProgress: {
            float sz = w.width.value_or(200.0f);
            final_size = constraints.constrain({sz, sz});
            if (!node->children.empty()) {
                Size cs = layout_node(node->children[0], BoxConstraints::loose(final_size.width, final_size.height), origin);
                float dx = (final_size.width - cs.width) * 0.5f;
                float dy = (final_size.height - cs.height) * 0.5f;
                layout_node(node->children[0], BoxConstraints::tight(cs.width, cs.height), {origin.x + dx, origin.y + dy});
            }
            break;
        }

        default: {
            // Container, Padding, SafeArea, SizedBox, Expanded, Card, Dialog, TextField, Switch, Slider, etc.
            BoxConstraints c = constraints;
            if ((w.kind == WidgetKind::Slider || w.kind == WidgetKind::TextField || w.kind == WidgetKind::TextArea) &&
                !w.width.has_value() && !std::isinf(constraints.max_width)) {
                c.min_width = constraints.max_width;
                c.max_width = constraints.max_width;
            }
            // Lay out children at the width the parent will actually receive.
            if (w.width) c.min_width = c.max_width = std::clamp(*w.width, constraints.min_width, constraints.max_width);
            if (w.height) { c.min_height = *w.height; c.max_height = *w.height; }
            BoxConstraints inner = c.deflate(w.padding);

            Size child_sz{};
            if (!node->children.empty()) {
                child_sz = layout_node(node->children[0], inner, {origin.x + w.padding.left, origin.y + w.padding.top});
            }
            float default_w = (w.kind == WidgetKind::Slider || w.kind == WidgetKind::TextField || w.kind == WidgetKind::TextArea)
                ? (std::isinf(constraints.max_width) ? 240.0f : constraints.max_width)
                : (child_sz.width + w.padding.horizontal());
            float out_w = w.width.value_or(default_w);
            float out_h = w.height.value_or(child_sz.height + w.padding.vertical());
            final_size = constraints.constrain({out_w, out_h});
            break;
        }
    }

    node->layout_rect = Rect{origin.x, origin.y, final_size.width, final_size.height};
    node->dirty &= static_cast<uint8_t>(~DirtyNeedsLayout);
    return final_size;
}

float UiPipeline::compute_baseline(ElementId id) {
    auto res = elements_.get(id);
    if (!res.has_value()) return 0.0f;
    const ElementNode* node = res.value();
    const Widget& w = node->widget;
    switch (w.kind) {
        case WidgetKind::Text:
        case WidgetKind::RichText: {
            const float fsize = w.font_size > 0.0f ? w.font_size : theme_.typography.scaled(theme_.typography.body);
            return fsize * 0.8f;
        }
        case WidgetKind::Button: {
            const float fsize = w.font_size > 0.0f ? w.font_size : theme_.typography.scaled(theme_.typography.label);
            const float h = (node->layout_rect.h > 0.0f) ? node->layout_rect.h : w.height.value_or(40.0f);
            return (h - fsize) * 0.5f + fsize * 0.8f;
        }
        case WidgetKind::Baseline:
            return w.baseline_offset;
        case WidgetKind::Padding:
        case WidgetKind::Container:
        case WidgetKind::AnimatedContainer:
        case WidgetKind::Card:
            if (!node->children.empty()) {
                return w.padding.top + compute_baseline(node->children[0]);
            }
            return (node->layout_rect.h > 0.0f) ? node->layout_rect.h : w.height.value_or(0.0f);
        case WidgetKind::Row: {
            float max_b = 0.0f;
            for (ElementId c : node->children) max_b = std::max(max_b, compute_baseline(c));
            return w.padding.top + max_b;
        }
        default:
            if (!node->children.empty()) {
                return w.padding.top + compute_baseline(node->children[0]);
            }
            return (node->layout_rect.h > 0.0f) ? node->layout_rect.h : w.height.value_or(0.0f);
    }
}

float UiPipeline::intrinsic_size(ElementId id, IntrinsicAxis axis, IntrinsicMode mode, float cross_extent) {
    auto res = elements_.get(id);
    if (!res.has_value()) return 0.0f;
    ElementNode* node = res.value();
    const Widget& w = node->widget;

    const bool is_clean = ((node->dirty & DirtyNeedsLayout) == 0);
    const float norm_cross = std::isinf(cross_extent) ? -1.0f : cross_extent;
    if (is_clean) {
        if (axis == IntrinsicAxis::Width) {
            if (mode == IntrinsicMode::Min && node->intrinsic_memo.has_min_w &&
                std::abs(node->intrinsic_memo.min_w_cross - norm_cross) < 0.5f) {
                return node->intrinsic_memo.min_w;
            }
            if (mode == IntrinsicMode::Max && node->intrinsic_memo.has_max_w &&
                std::abs(node->intrinsic_memo.max_w_cross - norm_cross) < 0.5f) {
                return node->intrinsic_memo.max_w;
            }
        } else {
            if (mode == IntrinsicMode::Min && node->intrinsic_memo.has_min_h &&
                std::abs(node->intrinsic_memo.min_h_cross - norm_cross) < 0.5f) {
                return node->intrinsic_memo.min_h;
            }
            if (mode == IntrinsicMode::Max && node->intrinsic_memo.has_max_h &&
                std::abs(node->intrinsic_memo.max_h_cross - norm_cross) < 0.5f) {
                return node->intrinsic_memo.max_h;
            }
        }
    }

    ++node->intrinsic_compute_count;

    float result = 0.0f;
    if (axis == IntrinsicAxis::Width && w.width.has_value()) {
        result = *w.width;
    } else if (axis == IntrinsicAxis::Height && w.height.has_value()) {
        result = *w.height;
    } else {
        switch (w.kind) {
            case WidgetKind::Text:
            case WidgetKind::RichText: {
                const float fsize = w.font_size > 0.0f ? w.font_size : theme_.typography.scaled(theme_.typography.body);
                const uint32_t px = static_cast<uint32_t>(std::max(8.0f, std::round(fsize)));
                const float line_h = fsize * 1.32f;
                auto measure_str = [&](const std::string& str) -> float {
                    if (str.empty()) return 0.0f;
                    if (default_font_.is_valid()) {
                        auto sh = text_engine_.shape_and_rasterize_cached(default_font_, str, px);
                        if (sh.has_value()) return sh.value()->total_width;
                    }
                    return static_cast<float>(str.size()) * fsize * 0.55f;
                };
                if (axis == IntrinsicAxis::Width) {
                    if (mode == IntrinsicMode::Max) {
                        result = measure_str(w.text);
                    } else {
                        // Min intrinsic width = widest individual word
                        float max_word = 0.0f;
                        size_t pos = 0;
                        while (pos < w.text.size()) {
                            while (pos < w.text.size() && (w.text[pos] == ' ' || w.text[pos] == '\n' || w.text[pos] == '\t')) ++pos;
                            size_t end = pos;
                            while (end < w.text.size() && w.text[end] != ' ' && w.text[end] != '\n' && w.text[end] != '\t') ++end;
                            if (end > pos) {
                                max_word = std::max(max_word, measure_str(w.text.substr(pos, end - pos)));
                            }
                            pos = end;
                        }
                        result = max_word;
                    }
                } else {
                    const float full_w = measure_str(w.text);
                    if (std::isinf(cross_extent) || cross_extent <= 0.0f || full_w <= cross_extent) {
                        result = line_h;
                    } else {
                        const uint32_t est_lines = std::max<uint32_t>(1, static_cast<uint32_t>(std::ceil(full_w / cross_extent)));
                        const uint32_t capped = (w.max_lines > 0) ? std::min(est_lines, w.max_lines) : est_lines;
                        result = static_cast<float>(capped) * line_h;
                    }
                }
                break;
            }
            case WidgetKind::Button: {
                const float fsize = w.font_size > 0.0f ? w.font_size : theme_.typography.scaled(theme_.typography.label);
                const float tw = static_cast<float>(w.text.size()) * fsize * 0.56f;
                result = (axis == IntrinsicAxis::Width)
                    ? std::max(64.0f, tw + w.padding.horizontal() + 24.0f)
                    : std::max(36.0f, fsize * 1.4f + w.padding.vertical() + 14.0f);
                break;
            }
            case WidgetKind::Icon:
            case WidgetKind::IconButton:
                result = (w.kind == WidgetKind::IconButton) ? 40.0f : 24.0f;
                break;
            case WidgetKind::Checkbox:
                result = 24.0f;
                break;
            case WidgetKind::Switch:
                result = (axis == IntrinsicAxis::Width) ? 51.0f : 31.0f;
                break;
            case WidgetKind::Slider:
                result = (axis == IntrinsicAxis::Width) ? 160.0f : 32.0f;
                break;
            case WidgetKind::Divider:
                result = (axis == IntrinsicAxis::Width) ? 0.0f : 1.0f;
                break;
            case WidgetKind::CircularProgress:
                result = 32.0f;
                break;
            case WidgetKind::SizedBox:
                result = 0.0f;
                break;
            case WidgetKind::Row:
            case WidgetKind::TabBar: {
                const float inner_cross = std::isinf(cross_extent) ? cross_extent : std::max(0.0f, cross_extent - w.padding.vertical());
                if (axis == IntrinsicAxis::Width) {
                    float sum = 0.0f;
                    for (size_t i = 0; i < node->children.size(); ++i) {
                        if (i > 0) sum += w.gap;
                        sum += intrinsic_size(node->children[i], IntrinsicAxis::Width, mode, inner_cross);
                    }
                    result = sum + w.padding.horizontal();
                } else {
                    float mx = 0.0f;
                    for (ElementId c : node->children) {
                        mx = std::max(mx, intrinsic_size(c, IntrinsicAxis::Height, mode));
                    }
                    result = mx + w.padding.vertical();
                }
                break;
            }
            case WidgetKind::Column:
            case WidgetKind::Scaffold:
            case WidgetKind::ScrollView:
            case WidgetKind::ListView: {
                const float inner_cross = std::isinf(cross_extent) ? cross_extent : std::max(0.0f, cross_extent - w.padding.horizontal());
                if (axis == IntrinsicAxis::Width) {
                    float mx = 0.0f;
                    for (ElementId c : node->children) {
                        mx = std::max(mx, intrinsic_size(c, IntrinsicAxis::Width, mode));
                    }
                    result = mx + w.padding.horizontal();
                } else {
                    float sum = 0.0f;
                    for (size_t i = 0; i < node->children.size(); ++i) {
                        if (i > 0) sum += w.gap;
                        sum += intrinsic_size(node->children[i], IntrinsicAxis::Height, mode, inner_cross);
                    }
                    result = sum + w.padding.vertical();
                }
                break;
            }
            case WidgetKind::Wrap: {
                if (axis == IntrinsicAxis::Width) {
                    if (mode == IntrinsicMode::Min) {
                        float mx = 0.0f;
                        for (ElementId c : node->children) {
                            mx = std::max(mx, intrinsic_size(c, IntrinsicAxis::Width, IntrinsicMode::Min));
                        }
                        result = mx + w.padding.horizontal();
                    } else {
                        float sum = 0.0f;
                        for (size_t i = 0; i < node->children.size(); ++i) {
                            if (i > 0) sum += w.gap;
                            sum += intrinsic_size(node->children[i], IntrinsicAxis::Width, IntrinsicMode::Max);
                        }
                        result = sum + w.padding.horizontal();
                    }
                } else {
                    const float avail_w = std::isinf(cross_extent)
                        ? std::numeric_limits<float>::infinity()
                        : std::max(0.0f, cross_extent - w.padding.horizontal());
                    float run_w = 0.0f;
                    float run_h = 0.0f;
                    float total_h = 0.0f;
                    int run_cnt = 0;
                    for (ElementId c : node->children) {
                        const float cw = intrinsic_size(c, IntrinsicAxis::Width, IntrinsicMode::Max);
                        const float ch = intrinsic_size(c, IntrinsicAxis::Height, mode, cw);
                        const float next_w = (run_cnt == 0) ? cw : (run_w + w.gap + cw);
                        if (run_cnt > 0 && !std::isinf(avail_w) && next_w > avail_w + 0.01f) {
                            total_h += run_h + w.run_spacing;
                            run_w = cw;
                            run_h = ch;
                            run_cnt = 1;
                        } else {
                            run_w = next_w;
                            run_h = std::max(run_h, ch);
                            ++run_cnt;
                        }
                    }
                    if (run_cnt > 0) total_h += run_h;
                    result = total_h + w.padding.vertical();
                }
                break;
            }
            case WidgetKind::Table: {
                const uint32_t cols = std::max<uint32_t>(1, w.table_columns);
                const size_t total = node->children.size();
                const size_t num_rows = (total + cols - 1) / cols;
                std::vector<float> col_w(cols, 0.0f);
                for (size_t i = 0; i < total; ++i) {
                    const uint32_t c = static_cast<uint32_t>(i % cols);
                    col_w[c] = std::max(col_w[c], intrinsic_size(node->children[i], IntrinsicAxis::Width, mode));
                }
                if (axis == IntrinsicAxis::Width) {
                    float sum = 0.0f;
                    for (float cw : col_w) sum += cw;
                    const float gaps = (cols > 1) ? w.gap * static_cast<float>(cols - 1) : 0.0f;
                    result = sum + gaps + w.padding.horizontal();
                } else {
                    float sum_h = 0.0f;
                    for (size_t r = 0; r < num_rows; ++r) {
                        float rh = 0.0f;
                        for (uint32_t c = 0; c < cols; ++c) {
                            const size_t idx = r * cols + c;
                            if (idx >= total) break;
                            rh = std::max(rh, intrinsic_size(node->children[idx], IntrinsicAxis::Height, mode, col_w[c]));
                        }
                        sum_h += rh + (r > 0 ? w.run_spacing : 0.0f);
                    }
                    result = sum_h + w.padding.vertical();
                }
                break;
            }
            case WidgetKind::Baseline: {
                if (node->children.empty()) {
                    result = (axis == IntrinsicAxis::Height) ? w.baseline_offset : 0.0f;
                } else if (axis == IntrinsicAxis::Width) {
                    result = intrinsic_size(node->children[0], IntrinsicAxis::Width, mode, cross_extent);
                } else {
                    const float ch = intrinsic_size(node->children[0], IntrinsicAxis::Height, mode, cross_extent);
                    const float cb = compute_baseline(node->children[0]);
                    const float dy = std::max(0.0f, w.baseline_offset - cb);
                    result = std::max(ch + dy, w.baseline_offset);
                }
                break;
            }
            case WidgetKind::Stack: {
                float mx = 0.0f;
                for (ElementId c : node->children) {
                    float ext = intrinsic_size(c, axis, mode, cross_extent);
                    if (auto cr = elements_.get(c); cr.has_value() && cr.value()->widget.kind == WidgetKind::Positioned) {
                        const auto& pw = cr.value()->widget;
                        if (axis == IntrinsicAxis::Width && pw.pos_left) ext += *pw.pos_left;
                        if (axis == IntrinsicAxis::Height && pw.pos_top) ext += *pw.pos_top;
                    }
                    mx = std::max(mx, ext);
                }
                result = mx;
                break;
            }
            default: {
                const float pad_main = (axis == IntrinsicAxis::Width) ? w.padding.horizontal() : w.padding.vertical();
                const float pad_cross = (axis == IntrinsicAxis::Width) ? w.padding.vertical() : w.padding.horizontal();
                const float inner_cross = std::isinf(cross_extent) ? cross_extent : std::max(0.0f, cross_extent - pad_cross);
                float mx = 0.0f;
                for (ElementId c : node->children) {
                    mx = std::max(mx, intrinsic_size(c, axis, mode, inner_cross));
                }
                result = mx + pad_main;
                break;
            }
        }
    }

    // Store in clean-subtree memoization cache
    node = elements_.get(id).value();
    if (axis == IntrinsicAxis::Width) {
        if (mode == IntrinsicMode::Min) {
            node->intrinsic_memo.min_w = result;
            node->intrinsic_memo.min_w_cross = norm_cross;
            node->intrinsic_memo.has_min_w = true;
        } else {
            node->intrinsic_memo.max_w = result;
            node->intrinsic_memo.max_w_cross = norm_cross;
            node->intrinsic_memo.has_max_w = true;
        }
    } else {
        if (mode == IntrinsicMode::Min) {
            node->intrinsic_memo.min_h = result;
            node->intrinsic_memo.min_h_cross = norm_cross;
            node->intrinsic_memo.has_min_h = true;
        } else {
            node->intrinsic_memo.max_h = result;
            node->intrinsic_memo.max_h_cross = norm_cross;
            node->intrinsic_memo.has_max_h = true;
        }
    }
    return result;
}

SliverGeometry UiPipeline::layout_sliver(ElementId id,
                                         const SliverConstraints& sc,
                                         Vec2 viewport_origin,
                                         float paint_cursor) {
    SliverGeometry geom{};
    auto res = elements_.get(id);
    if (!res.has_value()) return geom;

    ElementNode* node = res.value();
    const bool is_horiz = (sc.axis == ScrollAxis::Horizontal);
    const float view_start = is_horiz ? viewport_origin.x : viewport_origin.y;
    const float cross_ext = std::max(0.0f, sc.cross_axis_extent);
    const WidgetKind kind = node->widget.kind;
    const auto spec = node->widget.sliver;
    const float gap = node->widget.gap;

    auto remove_subtree_ids = [&](const std::vector<ElementId>& ids) {
        std::vector<ElementId> st = ids;
        while (!st.empty()) {
            ElementId cur = st.back();
            st.pop_back();
            if (auto r = elements_.get(cur); r.has_value()) {
                for (ElementId c : r.value()->children) {
                    if (c.is_valid()) st.push_back(c);
                }
                elements_.remove(cur);
            }
        }
    };

    ++last_metrics_.nodes_laid_out;
    ++node->layout_count;
    node->last_sliver_constraints = sc;

    if (kind == WidgetKind::SliverToBoxAdapter || !is_sliver_kind(kind)) {
        ElementId target_cid = (kind == WidgetKind::SliverToBoxAdapter)
            ? (node->children.empty() ? ElementId{} : node->children[0])
            : id;
        if (target_cid.is_valid()) {
            BoxConstraints cc = is_horiz
                ? BoxConstraints{0.0f, std::numeric_limits<float>::infinity(), 0.0f, cross_ext}
                : BoxConstraints{0.0f, cross_ext, 0.0f, std::numeric_limits<float>::infinity()};
            const float main_pos = paint_cursor - sc.scroll_offset;
            Vec2 child_orig = is_horiz ? Vec2{main_pos, viewport_origin.y} : Vec2{viewport_origin.x, main_pos};
            Size cs = layout_node(target_cid, cc, child_orig);
            const float extent = is_horiz ? cs.width : cs.height;
            geom.scroll_extent = extent;
            geom.max_paint_extent = extent;
            geom.paint_extent = std::clamp(extent - sc.scroll_offset, 0.0f, sc.remaining_paint_extent);
            geom.layout_extent = geom.paint_extent;
            geom.cache_extent = std::clamp(extent - sc.scroll_offset, 0.0f, sc.remaining_paint_extent + sc.cache_extent);
            geom.first_progress = (extent > 0.0f) ? std::clamp(sc.scroll_offset / extent, 0.0f, 1.0f) : 0.0f;
            geom.visible = geom.paint_extent > 0.0f;
            geom.first_visible_index = 0;
            geom.visible_count = geom.visible ? 1 : 0;
        }
    } else if (kind == WidgetKind::SliverPersistentHeader) {
        const float max_ext = (spec && spec->max_extent > 0.0f) ? spec->max_extent : 120.0f;
        const float min_ext = (spec && spec->min_extent > 0.0f) ? std::min(spec->min_extent, max_ext) : std::min(56.0f, max_ext);
        const bool pinned = spec ? spec->pinned : true;
        const float shrink_offset = std::clamp(sc.scroll_offset, 0.0f, std::max(0.0f, max_ext - min_ext));
        const float cur_ext = std::max(min_ext, max_ext - sc.scroll_offset);
        const bool overlaps_content = (sc.scroll_offset > 0.5f) || (sc.overlap > 0.5f);

        if (spec && spec->header_builder) {
            Widget built = spec->header_builder(shrink_offset, overlaps_content);
            ElementId old_child = node->children.empty() ? ElementId{} : node->children[0];
            ElementId hdr_id = reconcile(old_child, id, built);
            node = elements_.get(id).value();
            if (node->children.size() > 1) {
                std::vector<ElementId> extras(node->children.begin() + 1, node->children.end());
                remove_subtree_ids(extras);
                node = elements_.get(id).value();
            }
            node->children = {hdr_id};
        }

        geom.scroll_extent = max_ext;
        geom.max_paint_extent = max_ext;
        geom.first_progress = (max_ext > min_ext)
            ? std::clamp(shrink_offset / (max_ext - min_ext), 0.0f, 1.0f)
            : (max_ext > 0.0f ? std::clamp(sc.scroll_offset / max_ext, 0.0f, 1.0f) : 0.0f);

        float main_pos = paint_cursor - sc.scroll_offset;
        if (pinned) {
            geom.paint_extent = std::min(cur_ext, sc.viewport_main_axis_extent);
            geom.layout_extent = std::clamp(max_ext - sc.scroll_offset, min_ext, geom.paint_extent);
            main_pos = std::max(view_start, paint_cursor - sc.scroll_offset);
        } else {
            geom.paint_extent = std::clamp(max_ext - sc.scroll_offset, 0.0f, sc.remaining_paint_extent);
            geom.layout_extent = geom.paint_extent;
        }
        geom.cache_extent = geom.paint_extent;
        geom.visible = geom.paint_extent > 0.0f;
        geom.first_visible_index = 0;
        geom.visible_count = geom.visible ? 1 : 0;

        if (!node->children.empty()) {
            const float lay_ext = pinned ? cur_ext : max_ext;
            BoxConstraints hc = is_horiz
                ? BoxConstraints::tight(lay_ext, cross_ext)
                : BoxConstraints::tight(cross_ext, lay_ext);
            Vec2 horig = is_horiz ? Vec2{main_pos, viewport_origin.y} : Vec2{viewport_origin.x, main_pos};
            layout_node(node->children[0], hc, horig);
            node = elements_.get(id).value();
        }
    } else if (kind == WidgetKind::SliverList) {
        if (spec && spec->item_builder && spec->item_count > 0) {
            const size_t total = spec->item_count;
            const float item_ext = (spec->item_extent > 0.0f) ? spec->item_extent : 56.0f;
            const float stride = item_ext + gap;
            const float total_ext = static_cast<float>(total) * item_ext +
                                    static_cast<float>(total > 1 ? total - 1 : 0) * gap;

            const float vis_start = sc.scroll_offset;
            const float vis_end = sc.scroll_offset + sc.remaining_paint_extent;
            const float cache_start = std::max(0.0f, vis_start - sc.cache_extent);
            const float cache_end = std::min(total_ext, vis_end + sc.cache_extent);

            size_t first_mat = 0;
            size_t last_mat = 0;
            bool any_mat = (cache_end > cache_start && stride > 0.0f);
            if (any_mat) {
                first_mat = static_cast<size_t>(std::floor(cache_start / stride));
                last_mat = std::min(total - 1, static_cast<size_t>(std::floor(cache_end / stride)));
                if (first_mat > last_mat) any_mat = false;
            }

            std::vector<ElementId> old_kids = std::move(node->children);
            std::vector<ElementId> new_kids;
            if (any_mat) {
                const size_t mat_count = last_mat - first_mat + 1;
                new_kids.reserve(mat_count);
                for (size_t i = 0; i < mat_count; ++i) {
                    const size_t item_idx = first_mat + i;
                    Widget built = spec->item_builder(item_idx);
                    if (built.key.empty()) {
                        built.key = (node->widget.key.empty() ? "sliver_item_" : (node->widget.key + "_")) + std::to_string(item_idx);
                    }
                    ElementId match = (i < old_kids.size()) ? old_kids[i] : ElementId{};
                    ElementId cid = reconcile(match, id, built);
                    node = elements_.get(id).value();
                    new_kids.push_back(cid);
                }
                if (old_kids.size() > mat_count) {
                    std::vector<ElementId> extras(old_kids.begin() + static_cast<std::ptrdiff_t>(mat_count), old_kids.end());
                    remove_subtree_ids(extras);
                    node = elements_.get(id).value();
                }
                node->sliver_materialized_first = first_mat;
                node->sliver_materialized_count = mat_count;

                for (size_t i = 0; i < mat_count; ++i) {
                    const size_t item_idx = first_mat + i;
                    const float item_main = paint_cursor + static_cast<float>(item_idx) * stride - sc.scroll_offset;
                    BoxConstraints ic = is_horiz
                        ? BoxConstraints::tight(item_ext, cross_ext)
                        : BoxConstraints::tight(cross_ext, item_ext);
                    Vec2 iorig = is_horiz ? Vec2{item_main, viewport_origin.y} : Vec2{viewport_origin.x, item_main};
                    layout_node(new_kids[i], ic, iorig);
                    node = elements_.get(id).value();
                }
            } else {
                remove_subtree_ids(old_kids);
                node = elements_.get(id).value();
                node->sliver_materialized_first = 0;
                node->sliver_materialized_count = 0;
            }
            node->children = std::move(new_kids);

            geom.scroll_extent = total_ext;
            geom.max_paint_extent = total_ext;
            geom.paint_extent = std::clamp(total_ext - sc.scroll_offset, 0.0f, sc.remaining_paint_extent);
            geom.layout_extent = geom.paint_extent;
            geom.cache_extent = std::clamp(total_ext - sc.scroll_offset, 0.0f, sc.remaining_paint_extent + sc.cache_extent);
            geom.first_progress = (total_ext > 0.0f) ? std::clamp(sc.scroll_offset / total_ext, 0.0f, 1.0f) : 0.0f;
            geom.visible = geom.paint_extent > 0.0f;
            if (geom.visible && stride > 0.0f) {
                const size_t fv = std::min(total - 1, static_cast<size_t>(std::floor(vis_start / stride)));
                const size_t lv = std::min(total - 1, static_cast<size_t>(std::floor(std::max(vis_start, vis_end - 0.5f) / stride)));
                geom.first_visible_index = fv;
                geom.visible_count = (lv >= fv) ? (lv - fv + 1) : 0;
            }
        } else {
            // Explicit children mode
            float accum = 0.0f;
            bool found_vis = false;
            size_t first_vis = 0;
            size_t vis_cnt = 0;
            for (size_t i = 0; i < node->children.size(); ++i) {
                if (i > 0) accum += gap;
                const float item_main = paint_cursor + accum - sc.scroll_offset;
                BoxConstraints ic = (spec && spec->item_extent > 0.0f)
                    ? (is_horiz ? BoxConstraints::tight(spec->item_extent, cross_ext)
                                : BoxConstraints::tight(cross_ext, spec->item_extent))
                    : (is_horiz ? BoxConstraints{0.0f, std::numeric_limits<float>::infinity(), 0.0f, cross_ext}
                                : BoxConstraints{0.0f, cross_ext, 0.0f, std::numeric_limits<float>::infinity()});
                Vec2 iorig = is_horiz ? Vec2{item_main, viewport_origin.y} : Vec2{viewport_origin.x, item_main};
                Size cs = layout_node(node->children[i], ic, iorig);
                node = elements_.get(id).value();
                const float ext = is_horiz ? cs.width : cs.height;
                const float item_end = accum + ext;
                if (item_end > sc.scroll_offset && accum < sc.scroll_offset + sc.remaining_paint_extent) {
                    if (!found_vis) { first_vis = i; found_vis = true; }
                    ++vis_cnt;
                }
                accum += ext;
            }
            geom.scroll_extent = accum;
            geom.max_paint_extent = accum;
            geom.paint_extent = std::clamp(accum - sc.scroll_offset, 0.0f, sc.remaining_paint_extent);
            geom.layout_extent = geom.paint_extent;
            geom.cache_extent = std::clamp(accum - sc.scroll_offset, 0.0f, sc.remaining_paint_extent + sc.cache_extent);
            geom.first_progress = (accum > 0.0f) ? std::clamp(sc.scroll_offset / accum, 0.0f, 1.0f) : 0.0f;
            geom.visible = geom.paint_extent > 0.0f;
            geom.first_visible_index = first_vis;
            geom.visible_count = vis_cnt;
        }
    } else if (kind == WidgetKind::SliverGrid) {
        const uint32_t cols = (spec && spec->cross_axis_count > 0) ? spec->cross_axis_count : 2;
        const float main_sp = spec ? spec->main_axis_spacing : 8.0f;
        const float cross_sp = spec ? spec->cross_axis_spacing : 8.0f;
        const float aspect = (spec && spec->child_aspect_ratio > 0.05f) ? spec->child_aspect_ratio : 1.0f;
        const float cell_cross = std::max(1.0f, (cross_ext - static_cast<float>(cols - 1) * cross_sp) / static_cast<float>(cols));
        const float cell_main = (spec && spec->item_extent > 0.0f)
            ? spec->item_extent
            : (is_horiz ? (cell_cross * aspect) : (cell_cross / aspect));
        const float row_stride = cell_main + main_sp;

        const bool lazy = (spec && spec->item_builder && spec->item_count > 0);
        const size_t total = lazy ? spec->item_count : node->children.size();
        const size_t num_rows = (total + cols - 1) / cols;
        const float total_ext = (num_rows > 0)
            ? (static_cast<float>(num_rows) * cell_main + static_cast<float>(num_rows > 1 ? num_rows - 1 : 0) * main_sp)
            : 0.0f;

        if (lazy) {
            const float vis_start = sc.scroll_offset;
            const float vis_end = sc.scroll_offset + sc.remaining_paint_extent;
            const float cache_start = std::max(0.0f, vis_start - sc.cache_extent);
            const float cache_end = std::min(total_ext, vis_end + sc.cache_extent);

            size_t first_row = 0;
            size_t last_row = 0;
            bool any_mat = (num_rows > 0 && cache_end > cache_start && row_stride > 0.0f);
            if (any_mat) {
                first_row = static_cast<size_t>(std::floor(cache_start / row_stride));
                last_row = std::min(num_rows - 1, static_cast<size_t>(std::floor(cache_end / row_stride)));
                if (first_row > last_row) any_mat = false;
            }

            std::vector<ElementId> old_kids = std::move(node->children);
            std::vector<ElementId> new_kids;
            if (any_mat) {
                const size_t first_idx = first_row * cols;
                const size_t last_idx = std::min(total - 1, (last_row + 1) * cols - 1);
                const size_t mat_count = last_idx - first_idx + 1;
                new_kids.reserve(mat_count);
                for (size_t i = 0; i < mat_count; ++i) {
                    const size_t item_idx = first_idx + i;
                    Widget built = spec->item_builder(item_idx);
                    if (built.key.empty()) {
                        built.key = (node->widget.key.empty() ? "sliver_grid_" : (node->widget.key + "_")) + std::to_string(item_idx);
                    }
                    ElementId match = (i < old_kids.size()) ? old_kids[i] : ElementId{};
                    ElementId cid = reconcile(match, id, built);
                    node = elements_.get(id).value();
                    new_kids.push_back(cid);
                }
                if (old_kids.size() > mat_count) {
                    std::vector<ElementId> extras(old_kids.begin() + static_cast<std::ptrdiff_t>(mat_count), old_kids.end());
                    remove_subtree_ids(extras);
                    node = elements_.get(id).value();
                }
                node->sliver_materialized_first = first_idx;
                node->sliver_materialized_count = mat_count;

                for (size_t i = 0; i < mat_count; ++i) {
                    const size_t item_idx = first_idx + i;
                    const size_t row = item_idx / cols;
                    const size_t col = item_idx % cols;
                    const float main_pos = paint_cursor + static_cast<float>(row) * row_stride - sc.scroll_offset;
                    const float cross_pos = static_cast<float>(col) * (cell_cross + cross_sp);
                    BoxConstraints ic = is_horiz
                        ? BoxConstraints::tight(cell_main, cell_cross)
                        : BoxConstraints::tight(cell_cross, cell_main);
                    Vec2 iorig = is_horiz
                        ? Vec2{main_pos, viewport_origin.y + cross_pos}
                        : Vec2{viewport_origin.x + cross_pos, main_pos};
                    layout_node(new_kids[i], ic, iorig);
                    node = elements_.get(id).value();
                }
            } else {
                remove_subtree_ids(old_kids);
                node = elements_.get(id).value();
                node->sliver_materialized_first = 0;
                node->sliver_materialized_count = 0;
            }
            node->children = std::move(new_kids);
        } else {
            for (size_t i = 0; i < node->children.size(); ++i) {
                const size_t row = i / cols;
                const size_t col = i % cols;
                const float main_pos = paint_cursor + static_cast<float>(row) * row_stride - sc.scroll_offset;
                const float cross_pos = static_cast<float>(col) * (cell_cross + cross_sp);
                BoxConstraints ic = is_horiz
                    ? BoxConstraints::tight(cell_main, cell_cross)
                    : BoxConstraints::tight(cell_cross, cell_main);
                Vec2 iorig = is_horiz
                    ? Vec2{main_pos, viewport_origin.y + cross_pos}
                    : Vec2{viewport_origin.x + cross_pos, main_pos};
                layout_node(node->children[i], ic, iorig);
                node = elements_.get(id).value();
            }
        }

        geom.scroll_extent = total_ext;
        geom.max_paint_extent = total_ext;
        geom.paint_extent = std::clamp(total_ext - sc.scroll_offset, 0.0f, sc.remaining_paint_extent);
        geom.layout_extent = geom.paint_extent;
        geom.cache_extent = std::clamp(total_ext - sc.scroll_offset, 0.0f, sc.remaining_paint_extent + sc.cache_extent);
        geom.first_progress = (total_ext > 0.0f) ? std::clamp(sc.scroll_offset / total_ext, 0.0f, 1.0f) : 0.0f;
        geom.visible = geom.paint_extent > 0.0f;
        if (geom.visible && total > 0 && row_stride > 0.0f) {
            const size_t fv_row = std::min(num_rows - 1, static_cast<size_t>(std::floor(sc.scroll_offset / row_stride)));
            const size_t lv_row = std::min(num_rows - 1, static_cast<size_t>(std::floor(std::max(sc.scroll_offset, sc.scroll_offset + sc.remaining_paint_extent - 0.5f) / row_stride)));
            geom.first_visible_index = fv_row * cols;
            const size_t last_vis_idx = std::min(total - 1, (lv_row + 1) * cols - 1);
            geom.visible_count = (last_vis_idx >= geom.first_visible_index) ? (last_vis_idx - geom.first_visible_index + 1) : 0;
        }
    } else if (kind == WidgetKind::SliverFillRemaining) {
        const float remaining = std::max(0.0f, sc.viewport_main_axis_extent - (paint_cursor - view_start));
        float extent = remaining;
        if (!node->children.empty()) {
            const float main_pos = paint_cursor - sc.scroll_offset;
            BoxConstraints fc = is_horiz
                ? BoxConstraints{remaining, std::max(remaining, sc.viewport_main_axis_extent), 0.0f, cross_ext}
                : BoxConstraints{0.0f, cross_ext, remaining, std::max(remaining, sc.viewport_main_axis_extent)};
            Vec2 forig = is_horiz ? Vec2{main_pos, viewport_origin.y} : Vec2{viewport_origin.x, main_pos};
            Size cs = layout_node(node->children[0], fc, forig);
            node = elements_.get(id).value();
            extent = std::max(remaining, is_horiz ? cs.width : cs.height);
        }
        geom.scroll_extent = extent;
        geom.max_paint_extent = extent;
        geom.paint_extent = std::clamp(extent - sc.scroll_offset, 0.0f, sc.remaining_paint_extent);
        geom.layout_extent = geom.paint_extent;
        geom.cache_extent = geom.paint_extent;
        geom.visible = geom.paint_extent > 0.0f;
        geom.first_visible_index = 0;
        geom.visible_count = geom.visible ? 1 : 0;
    }

    node = elements_.get(id).value();
    node->sliver_geometry = geom;
    if (geom.visible) {
        const float p_start = (kind == WidgetKind::SliverPersistentHeader && spec && spec->pinned)
            ? std::max(view_start, paint_cursor - sc.scroll_offset)
            : paint_cursor;
        node->layout_rect = is_horiz
            ? Rect{p_start, viewport_origin.y, geom.paint_extent, cross_ext}
            : Rect{viewport_origin.x, p_start, cross_ext, geom.paint_extent};
    } else {
        node->layout_rect = Rect{viewport_origin.x, viewport_origin.y - 10000.0f, 0.0f, 0.0f};
    }
    node->dirty &= static_cast<uint8_t>(~DirtyNeedsLayout);
    return geom;
}

void UiPipeline::paint_node(ElementId id, FrameSnapshot& snap, uint32_t glass_depth, std::optional<Rect> active_clip, float inherited_opacity) {
    auto res = elements_.get(id);
    if (!res.has_value()) return;
    ElementNode* node = res.value();
    const Widget& w = node->widget;
    float node_op = (w.animate_opacity && node->anim_opacity >= 0.0f) ? node->anim_opacity : w.opacity;
    const float eff_opacity = std::clamp(inherited_opacity * node_op, 0.0f, 1.0f);
    if (eff_opacity <= 0.005f) return;

    // Game-engine Frustum Culling: skip painting off-screen subtrees (while preserving ElementNode state!)
    if (active_clip.has_value()) {
        const Rect& r = node->layout_rect;
        if (r.bottom() < active_clip->y - 24.0f || r.y > active_clip->bottom() + 24.0f ||
            r.right() < active_clip->x - 24.0f || r.x > active_clip->right() + 24.0f) {
            ++last_metrics_.nodes_culled;
            return;
        }
    }

    ++last_metrics_.nodes_painted;
    ++node->paint_count;

    // Truly lazy visibility-driven image loading: ONLY fetch network images once the widget is on-screen!
    if (!w.image_url.empty() && w.image_path.empty()) {
        if (auto cached_local = CacheManager::instance().get_or_fetch(w.image_url); cached_local.has_value()) {
            node->widget.image_path = *cached_local;
        }
    }

    GlassStyle effective_glass = resolve_effective_glass(w.glass, theme_.accessibility, glass_depth);
    bool is_glass = effective_glass.mode != GlassMode::None;
    const auto controls = theme_.controls();
    const bool dark_ui = (static_cast<int>(theme_.colors.surface.r) + theme_.colors.surface.g + theme_.colors.surface.b) < 384;

    // Apply playful squash-and-stretch jelly spring + explicit scale + 300ms EaseInOut Hero morph!
    Rect draw_rect = node->layout_rect;
    float draw_radius = w.corner_radius;
    const bool push_rot = std::abs(w.rotation_deg) > 0.01f;
    if (push_rot) {
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::PushRotation,
            .bounds = Rect{draw_rect.x + draw_rect.w * 0.5f, draw_rect.y + draw_rect.h * 0.5f, 0.0f, 0.0f},
            .icon_rotation = w.rotation_deg * 0.01745329252f
        });
    }
    if (!w.hero_tag.empty()) {
        if (Navigator::is_transitioning()) {
            if (!node->hero_ever_painted) {
                if (auto src = HeroRegistry::source(w.hero_tag); src.has_value()) {
                    float dist = std::abs(src->bounds.x - draw_rect.x) + std::abs(src->bounds.y - draw_rect.y) +
                                 std::abs(src->bounds.w - draw_rect.w) + std::abs(src->bounds.h - draw_rect.h);
                    if (dist > 8.0f) {
                        node->hero_flight_active = true;
                    }
                }
            }
            if (node->hero_flight_active) {
                if (auto src = HeroRegistry::source(w.hero_tag); src.has_value()) {
                    float t = Navigator::transition_eased();
                    draw_rect.x = src->bounds.x + (draw_rect.x - src->bounds.x) * t;
                    draw_rect.y = src->bounds.y + (draw_rect.y - src->bounds.y) * t;
                    draw_rect.w = src->bounds.w + (draw_rect.w - src->bounds.w) * t;
                    draw_rect.h = src->bounds.h + (draw_rect.h - src->bounds.h) * t;
                    draw_radius = src->corner_radius + (draw_radius - src->corner_radius) * t;
                }
            }
        } else {
            node->hero_flight_active = false;
            const Rect target_rect = draw_rect;
            const float target_radius = draw_radius;
            if (!theme_.reduced_motion()) {
                if (!node->hero_ever_painted) {
                    if (auto src = HeroRegistry::source(w.hero_tag); src.has_value()) {
                        float dist = std::abs(src->bounds.x - target_rect.x) + std::abs(src->bounds.y - target_rect.y) +
                                     std::abs(src->bounds.w - target_rect.w) + std::abs(src->bounds.h - target_rect.h);
                        if (dist > 12.0f) {
                            node->hero_from_rect = src->bounds;
                            node->hero_from_radius = src->corner_radius;
                            node->hero_morph_t = 0.0f;
                        }
                    }
                } else if (node->hero_has_last) {
                    float dist = std::abs(node->hero_last_rect.x - target_rect.x) + std::abs(node->hero_last_rect.y - target_rect.y) +
                                 std::abs(node->hero_last_rect.w - target_rect.w) + std::abs(node->hero_last_rect.h - target_rect.h);
                    if (dist > 12.0f) {
                        node->hero_from_rect = node->hero_last_rect;
                        node->hero_from_radius = node->hero_last_radius;
                        node->hero_morph_t = 0.0f;
                    }
                }
            }
            if (node->hero_morph_t < 1.0f) {
                float t = std::clamp(node->hero_morph_t, 0.0f, 1.0f);
                // Smooth Apple-style cubic ease-in-out Hero flight curve
                float e = (t < 0.5f)
                    ? (4.0f * t * t * t)
                    : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
                draw_rect.x = node->hero_from_rect.x + (target_rect.x - node->hero_from_rect.x) * e;
                draw_rect.y = node->hero_from_rect.y + (target_rect.y - node->hero_from_rect.y) * e;
                draw_rect.w = node->hero_from_rect.w + (target_rect.w - node->hero_from_rect.w) * e;
                draw_rect.h = node->hero_from_rect.h + (target_rect.h - node->hero_from_rect.h) * e;
                draw_radius = node->hero_from_radius + (target_radius - node->hero_from_radius) * e;
            }
            HeroRegistry::record(w.hero_tag, draw_rect, draw_radius);
            node->hero_last_rect = target_rect;
            node->hero_last_radius = target_radius;
            node->hero_has_last = true;
        }
        node->hero_ever_painted = true;
    }
    float node_sc = (w.animate_opacity && node->anim_scale > 0.0f) ? node->anim_scale : w.scale;
    float s = (theme_.reduced_motion() ? 1.0f : node->scale_spring.value) * node_sc;
    if (std::abs(s - 1.0f) > 0.001f) {
        float compress = 1.0f - s; // > 0 when pressed down
        float sx = 1.0f + compress * 0.45f; // subtle horizontal widen on press
        float sy = 1.0f - compress * 0.85f; // vertical squash on press
        float cx = draw_rect.x + draw_rect.w * 0.5f;
        float cy = draw_rect.y + draw_rect.h * 0.5f;
        draw_rect.w *= sx;
        draw_rect.h *= sy;
        draw_rect.x = cx - draw_rect.w * 0.5f;
        draw_rect.y = cy - draw_rect.h * 0.5f;
    }

    if (w.kind == WidgetKind::CircularProgress) {
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::CircularArc,
            .bounds = draw_rect,
            .fill_color = w.foreground_color.value_or(theme_.colors.primary),
            .border_color = w.background_color.value_or(Color::from_rgb(0x2C2C2E)),
            .opacity = w.opacity,
            .stroke_width = w.border_width > 0.0f ? w.border_width : 8.0f,
            .progress = w.slider_value
        });
    } else if (w.kind == WidgetKind::Slider && w.slider_wavy) {
        // Exact AOSP Media Notification SquigglyProgress geometry:
        // wavelength = 22dp, half-amplitude = 1.75dp (~26 deg max bend angle), stroke = 3.0dp, vertical pill thumb!
        float thumb_pad = 10.0f;
        float cy = draw_rect.y + draw_rect.h * 0.5f;
        float usable_w = std::max(1.0f, draw_rect.w - thumb_pad * 2.0f);
        float norm = std::clamp(w.slider_value, 0.0f, 1.0f);
        float thumb_cx = draw_rect.x + thumb_pad + usable_w * norm;
        Color active_c = w.foreground_color.value_or(controls.accent);
        float ks = node->knob_spring.value;

        // 1. Unplayed right straight track (clean junction from thumb)
        float right_start = thumb_cx + 2.5f;
        float right_end = draw_rect.right() - 2.0f;
        if (right_end > right_start + 2.0f) {
            float rh = 2.6f;
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::RoundedRect,
                .bounds = Rect{right_start, cy - rh * 0.5f, right_end - right_start, rh},
                .radii = CornerRadii::all(rh * 0.5f),
                .fill_color = dark_ui ? Color{255, 255, 255, 76} : Color{0, 0, 0, 42},
                .opacity = eff_opacity
            });
        }

        // 2. Played left track: exact Android Media Notification SquigglyProgress curve
        float left_start = draw_rect.x + 2.0f;
        float left_end = thumb_cx - 2.5f;
        float left_len = left_end - left_start;
        if (left_len > 2.0f) {
            if (node->wave_amp > 0.02f && left_len > 8.0f) {
                constexpr float kLambda = 22.0f;
                constexpr float kTwoPi = 6.2831853f;
                constexpr float kDot = 3.0f;
                const float max_amp = 1.75f * node->wave_amp;
                const float step = 1.0f;
                for (float x = left_start; x <= left_end; x += step) {
                    float d_start = x - left_start;
                    float d_end = left_end - x;
                    // Smooth taper only right next to the thumb (just like AOSP SquigglyProgress transition)
                    float thumb_fade = std::clamp(d_end / 7.0f, 0.0f, 1.0f);
                    float y = cy + (max_amp * thumb_fade) * std::sin(kTwoPi * (d_start / kLambda) - node->wave_phase);
                    snap.commands.push_back(DrawCommand{
                        .type = DrawCommandType::RoundedRect,
                        .bounds = Rect{x - kDot * 0.5f, y - kDot * 0.5f, kDot, kDot},
                        .radii = CornerRadii::all(kDot * 0.5f),
                        .fill_color = active_c,
                        .opacity = eff_opacity
                    });
                }
            } else {
                float lh = 3.0f;
                snap.commands.push_back(DrawCommand{
                    .type = DrawCommandType::RoundedRect,
                    .bounds = Rect{left_start, cy - lh * 0.5f, left_len, lh},
                    .radii = CornerRadii::all(lh * 0.5f),
                    .fill_color = active_c,
                    .opacity = eff_opacity
                });
            }
        }

        // 3. AOSP vertical rounded pill thumb
        float tw = 4.0f * ks;
        float th = 16.0f * ks;
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = Rect{thumb_cx - tw * 0.5f, cy - th * 0.5f, tw, th},
            .radii = CornerRadii::all(tw * 0.5f),
            .fill_color = active_c,
            .opacity = eff_opacity
        });
    } else if (w.kind == WidgetKind::Slider) {
        const bool custom = w.slider_thumb_size > 0.0f;
        const float diameter = custom ? w.slider_thumb_size : 22.0f;
        const float pad = std::min(draw_rect.w * 0.5f, custom ? diameter * 0.5f + 2.0f : 14.0f);
        const float cx = draw_rect.x + pad + (draw_rect.w - 2.0f * pad) * w.slider_value;
        const float cy = draw_rect.y + draw_rect.h * 0.5f;
        const float track = std::min(draw_rect.h, w.slider_track_height > 0 ? w.slider_track_height : 6.0f);
        const Color accent = w.foreground_color.value_or(controls.accent);
        auto rail = [&](float width, Color color) {
            if (width <= 0.0f) return;
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::RoundedRect,
                .bounds = Rect{draw_rect.x + pad, cy - track * 0.5f, width, track},
                .radii = CornerRadii::all(track * 0.5f), .fill_color = color, .opacity = eff_opacity
            });
        };
        rail(draw_rect.w - pad * 2.0f, controls.edge);
        rail(cx - draw_rect.x - pad, accent);
        const float size = std::min({diameter * node->knob_spring.value, 2.0f * pad, draw_rect.h});
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = Rect{cx - size * 0.5f, cy - size * 0.5f, size, size},
            .radii = CornerRadii::all(size * 0.5f),
            .fill_color = custom ? Color::from_rgb(0xFFFFFF) : controls.panel,
            .border_color = accent, .border_width = custom ? 0.0f : size * 0.21f,
            .opacity = eff_opacity
        });
    } else if (w.kind == WidgetKind::Checkbox) {
        // Apple circular 24x24 checkmark control
        Color accent = controls.accent;
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = draw_rect,
            .radii = CornerRadii::all(draw_rect.h * 0.5f),
            .fill_color = w.checked ? accent : (dark_ui ? Color::from_rgb(0x2C2C2E) : Color::from_rgb(0xE5E5EA)),
            .border_color = w.checked ? accent : (dark_ui ? Color{255, 255, 255, 56} : Color{0, 0, 0, 42}),
            .border_width = 1.5f,
            .opacity = eff_opacity
        });
        if (w.checked) {
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::VectorIcon,
                .bounds = Rect{draw_rect.x + 4.5f, draw_rect.y + 4.5f, draw_rect.w - 9.0f, draw_rect.h - 9.0f},
                .fill_color = controls.on_accent,
                .opacity = eff_opacity,
                .icon_id = static_cast<uint16_t>(Icons.check.id),
                .stroke_width = 2.6f
            });
        }
    } else if (w.kind == WidgetKind::TextField || w.kind == WidgetKind::TextArea) {
        const bool is_focused = SoftKeyboard::is_focused(w.key);
        const bool highlight = w.focused || is_focused;
        const Color border_c = w.border_color.value_or(highlight ? controls.accent : controls.edge);
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = draw_rect,
            .radii = CornerRadii::all(w.corner_radius),
            .fill_color = w.background_color.value_or(controls.panel),
            .border_color = border_c,
            .border_width = highlight ? 2.0f : w.border_width,
            .opacity = eff_opacity
        });

        float text_left = draw_rect.x + w.padding.left;
        if (w.leading_icon.is_valid()) {
            float isz = 18.0f;
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::VectorIcon,
                .bounds = Rect{text_left, draw_rect.y + (draw_rect.h - isz) * 0.5f, isz, isz},
                .fill_color = highlight ? controls.accent : controls.muted,
                .opacity = eff_opacity,
                .icon_id = static_cast<uint16_t>(w.leading_icon.id),
                .stroke_width = 2.0f
            });
            text_left += isz + 10.0f;
        }

        std::string live_text = is_focused ? SoftKeyboard::current_text() : w.text;
        std::string shown = live_text.empty() ? w.placeholder : (w.secure ? mask_text(live_text) : live_text);
        Color txt_c = live_text.empty() ? Color::from_rgb(0x8E8E93) : (dark_ui ? Color::from_rgb(0xFFFFFF) : Color::from_rgb(0x1C1C1E));
        float max_text_w = std::max(0.0f, draw_rect.right() - w.padding.right - text_left);
        float text_adv = 0.0f;
        float line_h = 18.0f;
        float ty = (w.kind == WidgetKind::TextField)
            ? (draw_rect.y + (draw_rect.h - line_h) * 0.5f)
            : (draw_rect.y + w.padding.top);

        auto measure_prefix = [&](size_t byte_pos) -> float {
            if (byte_pos == 0 || live_text.empty() || !default_font_.is_valid()) return 0.0f;
            size_t clamped = std::min(byte_pos, live_text.size());
            if (clamped == live_text.size()) return text_adv;
            std::string prefix = w.secure ? mask_text(std::string_view(live_text).substr(0, clamped)) : live_text.substr(0, clamped);
            auto psh = text_engine_.shape_and_rasterize_cached(default_font_, prefix, 15);
            return psh.has_value() ? psh.value()->total_width : 0.0f;
        };

        // Ellipsize placeholder or unfocused text when wider than the input box
        if (!shown.empty() && default_font_.is_valid() && max_text_w > 12.0f && (live_text.empty() || !is_focused)) {
            auto full_sh = text_engine_.shape_and_rasterize_cached(default_font_, shown, 15);
            if (full_sh.has_value() && full_sh.value()->total_width > max_text_w) {
                shown = fit_ellipsis(shown, [&](const std::string& candidate) {
                    auto shaped = text_engine_.shape_and_rasterize_cached(default_font_, candidate, 15);
                    return shaped.has_value() && shaped.value()->total_width <= max_text_w;
                });
            }
        }

        // Clip inner text, selection, and caret strictly inside the TextField bounds
        Rect clip_rect{text_left - 1.0f, draw_rect.y + 2.0f, max_text_w + 3.0f, std::max(0.0f, draw_rect.h - 4.0f)};
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::PushClip,
            .bounds = clip_rect
        });

        float scroll_x = 0.0f;
        if (!shown.empty() && default_font_.is_valid()) {
            auto shaped = text_engine_.shape_and_rasterize_cached(default_font_, shown, 15);
            if (shaped.has_value()) {
                text_adv = shaped.value()->total_width;
                line_h = shaped.value()->line_height;
                ty = (w.kind == WidgetKind::TextField)
                    ? (draw_rect.y + (draw_rect.h - line_h) * 0.5f)
                    : (draw_rect.y + w.padding.top);

                if (is_focused && !live_text.empty() && max_text_w > 8.0f) {
                    float c_off = measure_prefix(SoftKeyboard::cursor_pos());
                    if (c_off > max_text_w - 4.0f) {
                        scroll_x = c_off - (max_text_w - 4.0f);
                    }
                }

                // Draw native text selection highlight behind glyphs when a range is selected
                if (is_focused && !live_text.empty() && SoftKeyboard::has_selection()) {
                    float sx0 = text_left - scroll_x + measure_prefix(SoftKeyboard::selection_start());
                    float sx1 = text_left - scroll_x + measure_prefix(SoftKeyboard::selection_end());
                    if (sx1 > sx0) {
                        snap.commands.push_back(DrawCommand{
                            .type = DrawCommandType::RoundedRect,
                            .bounds = Rect{sx0, ty, sx1 - sx0, line_h},
                            .radii = CornerRadii::all(4.0f),
                            .fill_color = controls.accent.with_alpha(60),
                            .opacity = eff_opacity
                        });
                    }
                }

                snap.commands.push_back(DrawCommand{
                    .type = DrawCommandType::GlyphRun,
                    .bounds = Rect{text_left - scroll_x, ty,
                                   std::max(max_text_w + scroll_x, text_adv + 4.0f), line_h},
                    .fill_color = live_text.empty() ? controls.muted : w.foreground_color.value_or(txt_c),
                    .opacity = eff_opacity,
                    .text = shown,
                    .font_size = 15.0f,
                    .glyphs = shaped.value()->quads
                });
            }
        }
        if (is_focused && (SoftKeyboard::has_selection() || SoftKeyboard::cursor_blink_visible())) {
            float caret_offset = measure_prefix(SoftKeyboard::cursor_pos());
            float cx = text_left - scroll_x + caret_offset;
            float ch = std::max(16.0f, line_h - 1.0f);
            float cy = (w.kind == WidgetKind::TextField)
                ? (ty + (line_h - ch) * 0.5f)
                : (draw_rect.y + w.padding.top + 1.0f);
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::RoundedRect,
                .bounds = Rect{cx, cy, 2.0f, ch},
                .radii = CornerRadii::all(1.0f),
                .fill_color = controls.accent,
                .opacity = eff_opacity
            });
        }
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::PopClip
        });
    } else if (w.kind == WidgetKind::Switch) {
        const float t = std::clamp(node->switch_spring.value, 0.0f, 1.0f);
        const Color off = dark_ui ? Color::from_rgb(0x516078) : Color::from_rgb(0x8391A8);
        const Color on = controls.accent;
        auto mix = [t](uint8_t a, uint8_t b) { return static_cast<uint8_t>(a + (b - a) * t); };
        const Color track{mix(off.r, on.r), mix(off.g, on.g), mix(off.b, on.b), 255};
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect, .bounds = draw_rect,
            .radii = CornerRadii::all(draw_rect.h * 0.5f), .fill_color = track, .opacity = eff_opacity
        });
        const float size = std::max(0.0f, std::min(draw_rect.w, draw_rect.h) - 6.0f);
        const float width = std::min(draw_rect.w, size * std::clamp(node->knob_spring.value, 1.0f, 1.18f));
        const float y = draw_rect.y + (draw_rect.h - size) * 0.5f;
        const float travel = std::max(0.0f, draw_rect.w - width - 6.0f);
        const float left = draw_rect.x + (draw_rect.w - width - travel) * 0.5f + travel * t;
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect, .bounds = Rect{left, y, width, size},
            .radii = CornerRadii::all(size * 0.5f), .fill_color = Color::from_rgb(0xFFFFFF),
            .opacity = eff_opacity
        });
        if (t > 0.5f && size >= 16.0f) {
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::VectorIcon,
                .bounds = Rect{left + width * 0.5f - 7, y + size * 0.5f - 7, 14, 14},
                .fill_color = dark_ui ? controls.panel : controls.accent,
                .opacity = eff_opacity * (2.0f * t - 1.0f),
                .icon_id = static_cast<uint16_t>(Icons.check.id), .stroke_width = 3.0f
            });
        }
    } else if (is_glass) {
        snap.glass_regions.push_back(GlassBackdropRegion{
            .capture_rect = draw_rect,
            .blur_radius = effective_glass.blur_radius,
            .morph_group_id = effective_glass.morph_group_id,
            .backdrop_dirty = true
        });
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::LiquidGlassPanel,
            .bounds = draw_rect,
            .radii = CornerRadii::all(draw_radius),
            .fill_color = w.background_color.value_or(effective_glass.tint_color),
            .border_color = w.border_color.value_or(theme_.colors.outline),
            .border_width = w.border_width,
            .opacity = eff_opacity,
            .glass = effective_glass,
            .local_touch_pos = node->local_touch_pos,
            .local_touch_glow = std::clamp(node->glow_spring.value, 0.0f, 1.0f)
        });
    } else if (w.glass.mode != GlassMode::None) {
        // Liquid Glass disabled system-wide: render ultra-fast single-pass elevated dark/light UIKit surface (ZERO backdrop copy!)
        Color surface_bg = w.background_color.value_or(
            dark_ui ? Color{22, 22, 26, 250} : Color{246, 246, 248, 250});
        Color surface_border = w.border_color.value_or(
            dark_ui ? Color{255, 255, 255, 34} : Color{0, 0, 0, 22});
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = draw_rect,
            .radii = CornerRadii::all(draw_radius),
            .fill_color = surface_bg,
            .gradient_end_color = w.gradient_end_color.value_or(surface_bg),
            .has_gradient = w.gradient_end_color.has_value(),
            .gradient_angle_deg = w.gradient_angle_deg,
            .border_color = surface_border,
            .border_width = w.border_width > 0.0f ? w.border_width : 0.85f,
            .opacity = eff_opacity
        });
    } else if (w.background_color.has_value() || w.kind == WidgetKind::Button ||
               w.kind == WidgetKind::Card || w.kind == WidgetKind::Divider) {
        Color bg = w.background_color.value_or(
            w.kind == WidgetKind::Button ? theme_.colors.primary :
            w.kind == WidgetKind::Checkbox && w.checked ? theme_.colors.primary :
            theme_.colors.surface_container);
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::RoundedRect,
            .bounds = draw_rect,
            .radii = CornerRadii::all(draw_radius),
            .fill_color = bg,
            .gradient_end_color = w.gradient_end_color.value_or(bg),
            .has_gradient = w.gradient_end_color.has_value(),
            .gradient_angle_deg = w.gradient_angle_deg,
            .border_color = w.border_color.value_or(theme_.colors.outline),
            .border_width = w.border_width,
            .opacity = eff_opacity
        });
    }

    // Spring-sliding active pill for BottomNavigationBar / SegmentedControl (works smoothly with or without Liquid Glass!)
    if (w.sliding_indicator_count > 0) {
        float inner_w = std::max(1.0f, draw_rect.w - w.padding.horizontal());
        float slot_w = inner_w / static_cast<float>(w.sliding_indicator_count);
        float slide_idx = std::clamp(node->slide_spring.value, 0.0f, static_cast<float>(w.sliding_indicator_count - 1));
        float ks = node->knob_spring.value;
        float pop_t = std::clamp((ks - 1.0f) / 0.38f, 0.0f, 1.0f);
        float vel_stretch = 1.0f + std::min(0.24f, std::abs(node->slide_spring.velocity) * 0.032f);
        float base_h = std::max(4.0f, draw_rect.h - w.padding.vertical());
        float pill_w = slot_w * (1.0f + 0.10f * pop_t) * vel_stretch;
        float pill_h = base_h * (1.0f + 0.12f * pop_t);
        float slot_cx = draw_rect.x + w.padding.left + (slide_idx + 0.5f) * slot_w;
        float bar_cy = draw_rect.y + draw_rect.h * 0.5f;
        Rect pill_rect{slot_cx - pill_w * 0.5f, bar_cy - pill_h * 0.5f, pill_w, pill_h};

        if (w.foreground_color && !is_glass) {
            // The inset indicator never extends into another tab or outside the bar.
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::RoundedRect,
                .bounds = Rect{slot_cx - slot_w * 0.5f, bar_cy - base_h * 0.5f, slot_w, base_h},
                .radii = CornerRadii::all(std::max(0.0f, w.corner_radius - w.padding.top)),
                .fill_color = *w.foreground_color, .opacity = eff_opacity
            });
        } else if (pop_t > 0.04f && is_glass) {
            GlassStyle lens = GlassStyle::clear(dark_ui);
            lens.refraction.refraction_strength = 1.25f;
            lens.refraction.chromatic_aberration = 0.0f;
            lens.lighting.specular_intensity = 0.95f;
            lens.lighting.border_width = 1.3f;
            lens.lighting.border_alpha = 0.80f;
            lens.lighting.dim = 0.0f;
            snap.glass_regions.push_back(GlassBackdropRegion{.capture_rect = pill_rect, .blur_radius = lens.blur_radius});
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::LiquidGlassPanel,
                .bounds = pill_rect,
                .radii = CornerRadii::all(pill_h * 0.5f),
                .opacity = eff_opacity,
                .glass = lens,
                .local_touch_pos = {slot_cx, bar_cy},
                .local_touch_glow = pop_t * 0.72f
            });
        } else {
            Color pill_fill = (pop_t > 0.04f)
                ? w.sliding_active_color.with_alpha(static_cast<uint8_t>(44 + pop_t * 36))
                : (dark_ui ? Color{255, 255, 255, 28} : Color{255, 255, 255, 195});
            Color pill_border = (pop_t > 0.04f)
                ? w.sliding_active_color.with_alpha(150)
                : (dark_ui ? Color{255, 255, 255, 52} : Color{0, 0, 0, 20});
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::RoundedRect,
                .bounds = pill_rect,
                .radii = CornerRadii::all(pill_h * 0.5f),
                .fill_color = pill_fill,
                .border_color = pill_border,
                .border_width = 0.9f,
                .opacity = eff_opacity
            });
        }
    }

    float button_content_start_x = 0.0f;
    bool button_has_icon_and_text = (w.kind == WidgetKind::Button && w.icon.is_valid() && !w.text.empty());

    if (!w.text.empty() && (w.kind == WidgetKind::Text || w.kind == WidgetKind::RichText ||
                            w.kind == WidgetKind::Icon || w.kind == WidgetKind::Button ||
                            w.kind == WidgetKind::AppBar || w.kind == WidgetKind::Snackbar)) {
        float base_fsize = w.font_size > 0.0f ? w.font_size : theme_.typography.scaled(theme_.typography.body);
        float text_scale = (w.animate_opacity && node->anim_scale > 0.0f) ? node->anim_scale : w.scale;
        float fsize = std::max(8.0f, base_fsize * text_scale);
        // Rasterize at CONSTANT base_fsize (100% glyph-atlas & complex-text cache hit rate!) and scale on GPU!
        uint16_t base_px = static_cast<uint16_t>(std::max(8.0f, std::round(base_fsize)));
        Color fg = w.foreground_color.value_or(
            w.kind == WidgetKind::Button ? theme_.colors.on_primary : theme_.colors.on_surface);
        fg.a = static_cast<uint8_t>(std::clamp(std::round(static_cast<float>(fg.a) * eff_opacity), 0.0f, 255.0f));
        const bool is_bold = (w.font_weight == FontWeight::Bold || w.font_weight == FontWeight::SemiBold);
        const float width_scale = (fsize / static_cast<float>(base_px)) * (is_bold ? 1.11f : 1.02f);
        float avail_w = std::max(0.0f, node->layout_rect.w - w.padding.horizontal());
        float avail_h = std::max(0.0f, node->layout_rect.h - w.padding.vertical());

        auto measure_str = [&](std::string_view sv) -> float {
            if (!default_font_.is_valid()) return static_cast<float>(sv.size()) * fsize * 0.58f;
            auto sh = text_engine_.shape_and_rasterize_cached(default_font_, sv, base_px);
            if (!sh.has_value()) return 0.0f;
            bool has_non_ascii = false;
            for (unsigned char ch : sv) { if (ch >= 0x80) { has_non_ascii = true; break; } }
            return sh.value()->total_width * width_scale * (has_non_ascii ? 1.18f : 1.0f);
        };

        auto ellipsize_line = [&](std::string s, float max_w) -> std::string {
            float safe_w = std::max(0.0f, max_w - 4.0f);
            if (measure_str(s) <= safe_w) return s;
            return fit_ellipsis(s, [&](const std::string& candidate) {
                return measure_str(candidate) <= safe_w;
            });
        };

        if (w.kind == WidgetKind::Text || w.kind == WidgetKind::RichText) {
            // Respect TextOverflow::Wrap (default), Ellipsis, and Clip strictly inside layout_rect!
            const bool need_clip = (w.text_overflow == TextOverflow::Clip || w.text_overflow == TextOverflow::Ellipsis);
            if (need_clip) {
                snap.commands.push_back(DrawCommand{.type = DrawCommandType::PushClip, .bounds = node->layout_rect});
            }

            std::vector<std::string> lines;
            if (avail_w > 4.0f && measure_str(w.text) > avail_w + 0.01f && w.text_overflow != TextOverflow::Clip) {
                if (w.text_overflow == TextOverflow::Ellipsis && w.max_lines == 1) {
                    lines.push_back(ellipsize_line(w.text, avail_w));
                } else {
                    std::string cur;
                    size_t pos = 0;
                    while (pos < w.text.size()) {
                        size_t next_sp = w.text.find(' ', pos);
                        std::string word = (next_sp == std::string::npos)
                            ? w.text.substr(pos)
                            : w.text.substr(pos, next_sp - pos);
                        pos = (next_sp == std::string::npos) ? w.text.size() : (next_sp + 1);
                        std::string cand = cur.empty() ? word : (cur + " " + word);
                        if (!cur.empty() && measure_str(cand) > avail_w) {
                            lines.push_back(cur);
                            cur = word;
                        } else {
                            cur = cand;
                        }
                    }
                    if (!cur.empty()) lines.push_back(cur);
                    if (w.max_lines > 0 && lines.size() > w.max_lines) {
                        lines.resize(w.max_lines);
                        if (w.text_overflow == TextOverflow::Ellipsis) {
                            lines.back() = ellipsize_line(lines.back() + " ", avail_w);
                        }
                    } else if (w.text_overflow == TextOverflow::Ellipsis && !lines.empty() && measure_str(lines.back()) > avail_w) {
                        lines.back() = ellipsize_line(lines.back(), avail_w);
                    }
                }
            } else {
                lines.push_back(w.text);
            }

            float line_step = fsize * 1.24f;
            float cur_y = node->layout_rect.y + w.padding.top;

            // Compute total chars for realtime karaoke word/character sweep!
            size_t total_chars = 0;
            for (const auto& ln : lines) total_chars += ln.size();
            size_t lit_chars = (w.karaoke_progress >= 0.0f)
                ? static_cast<size_t>(std::round(std::clamp(w.karaoke_progress, 0.0f, 1.0f) * static_cast<float>(total_chars)))
                : total_chars;
            size_t seen_chars = 0;

            for (const auto& ln : lines) {
                if (w.karaoke_progress >= 0.0f && default_font_.is_valid()) {
                    // Word-snapped Realtime Karaoke Sweep (99.5% TextEngine cache hit rate -> buttery 60 FPS!)
                    size_t raw_lit = (lit_chars > seen_chars) ? std::min(ln.size(), lit_chars - seen_chars) : 0;
                    seen_chars += ln.size();
                    size_t ln_lit = raw_lit;
                    if (ln_lit > 0 && ln_lit < ln.size()) {
                        size_t sp = ln.find(' ', ln_lit);
                        ln_lit = (sp != std::string::npos) ? (sp + 1) : ln.size();
                    }

                    std::string pre = ln.substr(0, ln_lit);
                    std::string post = ln.substr(ln_lit);
                    float pre_w = 0.0f;

                    if (!pre.empty()) {
                        auto sh_pre = text_engine_.shape_and_rasterize_cached(default_font_, pre, base_px);
                        if (sh_pre.has_value()) {
                            pre_w = sh_pre.value()->total_width * text_scale;
                            float shaped_lh = sh_pre.value()->line_height * text_scale;
                            line_step = std::max(line_step, shaped_lh * 1.14f);
                            float half_lead = std::max(0.0f, (line_step - shaped_lh) * 0.5f) + shaped_lh * 0.04f;
                            snap.commands.push_back(DrawCommand{
                                .type = DrawCommandType::GlyphRun,
                                .bounds = Rect{node->layout_rect.x + w.padding.left, cur_y + half_lead, pre_w, shaped_lh},
                                .fill_color = fg,
                                .opacity = w.opacity,
                                .text = pre,
                                .font_size = base_fsize,
                                .glyph_scale = text_scale,
                                .font_bold = is_bold,
                                .glyphs = sh_pre.value()->quads
                            });
                        }
                    }
                    if (!post.empty()) {
                        auto sh_post = text_engine_.shape_and_rasterize_cached(default_font_, post, base_px);
                        if (sh_post.has_value()) {
                            float shaped_lh = sh_post.value()->line_height * text_scale;
                            line_step = std::max(line_step, shaped_lh * 1.14f);
                            float half_lead = std::max(0.0f, (line_step - shaped_lh) * 0.5f) + shaped_lh * 0.04f;
                            snap.commands.push_back(DrawCommand{
                                .type = DrawCommandType::GlyphRun,
                                .bounds = Rect{node->layout_rect.x + w.padding.left + pre_w, cur_y + half_lead, std::max(0.0f, avail_w - pre_w), shaped_lh},
                                .fill_color = fg.with_alpha(static_cast<uint8_t>(fg.a * 0.40f)),
                                .opacity = w.opacity,
                                .text = post,
                                .font_size = base_fsize,
                                .glyph_scale = text_scale,
                                .font_bold = is_bold,
                                .glyphs = sh_post.value()->quads
                            });
                        }
                    }
                } else {
                    DrawCommand cmd{
                        .type = DrawCommandType::GlyphRun,
                        .bounds = Rect{node->layout_rect.x + w.padding.left, cur_y, avail_w, line_step},
                        .fill_color = fg,
                        .opacity = w.opacity,
                        .text = ln,
                        .font_size = base_fsize,
                        .glyph_scale = text_scale,
                        .font_bold = is_bold
                    };
                    if (default_font_.is_valid()) {
                        auto shaped = text_engine_.shape_and_rasterize_cached(default_font_, ln, base_px);
                        if (shaped.has_value()) {
                            float shaped_lh = shaped.value()->line_height * text_scale;
                            line_step = std::max(line_step, shaped_lh * 1.14f);
                            // Distribute extra line-height leading evenly (CSS/Flutter half-leading + optical cap center)
                            float half_lead = std::max(0.0f, (line_step - shaped_lh) * 0.5f) + shaped_lh * 0.04f;
                            cmd.bounds.y = cur_y + half_lead;
                            cmd.bounds.h = shaped_lh;
                            cmd.glyphs = shaped.value()->quads;
                        }
                    }
                    snap.commands.push_back(std::move(cmd));
                }
                cur_y += line_step;
            }
            if (need_clip) {
                snap.commands.push_back(DrawCommand{.type = DrawCommandType::PopClip});
            }
        } else {
            DrawCommand cmd{
                .type = DrawCommandType::GlyphRun,
                .bounds = Rect{node->layout_rect.x + w.padding.left, node->layout_rect.y + w.padding.top, avail_w, avail_h},
                .fill_color = fg,
                .opacity = w.opacity,
                .text = w.text,
                .font_size = base_fsize,
                .glyph_scale = text_scale,
                .font_bold = is_bold
            };
            if (default_font_.is_valid()) {
                auto shaped = text_engine_.shape_and_rasterize_cached(default_font_, w.text, base_px);
                if (shaped.has_value()) {
                    if (w.kind == WidgetKind::Button) {
                        float total_content_w = shaped.value()->total_width * text_scale + (button_has_icon_and_text ? 26.0f : 0.0f);
                        button_content_start_x = node->layout_rect.x + (node->layout_rect.w - total_content_w) * 0.5f;
                        cmd.bounds.x = button_content_start_x + (button_has_icon_and_text ? 26.0f : 0.0f);
                        cmd.bounds.y = node->layout_rect.y + (node->layout_rect.h - shaped.value()->line_height * text_scale) * 0.5f;
                    }
                    cmd.glyphs = shaped.value()->quads;
                }
            }
            snap.commands.push_back(std::move(cmd));
        }
    }

    if (w.icon.is_valid()) {
        Color fg = w.foreground_color.value_or(
            (w.kind == WidgetKind::Button || w.kind == WidgetKind::IconButton || w.kind == WidgetKind::FloatingActionButton)
                ? theme_.colors.on_primary
                : theme_.colors.on_surface);
        Rect icon_rect{};
        if (w.kind == WidgetKind::Icon) {
            icon_rect = node->layout_rect;
        } else if (button_has_icon_and_text) {
            icon_rect = Rect{
                button_content_start_x,
                node->layout_rect.y + (node->layout_rect.h - 18.0f) * 0.5f,
                18.0f,
                18.0f
            };
        } else {
            float isz = (w.kind == WidgetKind::IconButton) ? std::min(22.0f, std::max(16.0f, node->layout_rect.w - 18.0f)) : 24.0f;
            icon_rect = Rect{
                node->layout_rect.x + (node->layout_rect.w - isz) * 0.5f,
                node->layout_rect.y + (node->layout_rect.h - isz) * 0.5f,
                isz,
                isz
            };
        }
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::VectorIcon,
            .bounds = icon_rect,
            .fill_color = fg,
            .opacity = eff_opacity,
            .icon_id = static_cast<uint16_t>(w.icon.id),
            .stroke_width = w.icon_stroke_width,
            .icon_rotation = w.icon_spin ? node->icon_spin_rad : 0.0f
        });
    }

    if (!w.image_path.empty() || (w.kind == WidgetKind::Image && w.image_texture.is_valid())) {
        snap.commands.push_back(DrawCommand{
            .type = DrawCommandType::ImageQuad,
            .bounds = draw_rect,
            .radii = CornerRadii::all(draw_radius),
            .opacity = eff_opacity,
            .texture = w.image_texture,
            .image_path = w.image_path
        });
    }

    if (node->dirty & (DirtyNeedsPaint | DirtyNeedsComposite)) {
        snap.damage_rects.push_back(node->layout_rect);
    }

    node->dirty &= static_cast<uint8_t>(~(DirtyNeedsPaint | DirtyNeedsComposite));

    const bool clip_children = is_scrollable_kind(w.kind) ||
                               (w.kind == WidgetKind::CustomPaint && w.custom_escape && w.custom_escape->clip_to_bounds);
    std::optional<Rect> child_clip = active_clip;
    if (clip_children) {
        snap.commands.push_back(DrawCommand{.type = DrawCommandType::PushClip, .bounds = node->layout_rect});
        child_clip = node->layout_rect;
    }

    // CustomPaint background painter (executes before child subtree)
    if (w.kind == WidgetKind::CustomPaint && w.custom_escape && w.custom_escape->on_paint) {
        PaintContext pctx(snap, draw_rect, eff_opacity, &text_engine_, default_font_);
        w.custom_escape->on_paint(pctx);
        pctx.finalize();
    }

    const size_t cmd_before_children = snap.commands.size();
    uint32_t next_glass_depth = is_glass ? (glass_depth + 1) : glass_depth;

    // Game-engine Occlusion Culling for Stack: if an upper layer opaquely covers the viewport,
    // skip painting completely occluded layers underneath (while keeping all ElementNode states alive!).
    size_t start_child = 0;
    if (w.kind == WidgetKind::Stack && node->children.size() > 1 && active_clip.has_value()) {
        for (size_t i = node->children.size(); i-- > 1; ) {
            if (auto cres = elements_.get(node->children[i]); cres.has_value()) {
                const auto* cn = cres.value();
                const auto& cw = cn->widget;
                bool opaque_bg = cw.background_color.has_value() && cw.background_color->a >= 250 && cw.opacity >= 0.99f;
                bool covers_view = (cn->layout_rect.x <= active_clip->x + 1.0f &&
                                    cn->layout_rect.y <= active_clip->y + 1.0f &&
                                    cn->layout_rect.right() >= active_clip->right() - 1.0f &&
                                    cn->layout_rect.bottom() >= active_clip->bottom() - 1.0f);
                if (opaque_bg && covers_view && cw.glass.mode == GlassMode::None) {
                    start_child = i;
                    last_metrics_.nodes_occluded += static_cast<uint32_t>(i);
                    break;
                }
            }
        }
    }
    if (reorder_active_ && id == active_reorder_list_id_ && active_reorder_item_id_.is_valid()) {
        // 1) Draw glowing drop-slot placeholder at the live target index so user sees exact landing spot!
        if (reorder_target_idx_ < node->children.size()) {
            if (auto item_r = elements_.get(active_reorder_item_id_); item_r.has_value()) {
                float slot_h = item_r.value()->layout_rect.h;
                float accum_slot_y = 0.0f;
                for (size_t k = 0; k < reorder_target_idx_; ++k) {
                    if (auto kr = elements_.get(node->children[k]); kr.has_value()) {
                        accum_slot_y += std::max(1.0f, kr.value()->layout_rect.h) + w.gap;
                    }
                }
                float slot_y = node->layout_rect.y + w.padding.top - node->live_scroll_offset + accum_slot_y;
                Rect slot_r{
                    node->layout_rect.x + w.padding.left + 2.0f,
                    slot_y + 2.0f,
                    std::max(10.0f, node->layout_rect.w - w.padding.horizontal() - 4.0f),
                    std::max(10.0f, slot_h - 4.0f)
                };
                snap.commands.push_back(DrawCommand{
                    .type = DrawCommandType::RoundedRect,
                    .bounds = slot_r,
                    .radii = CornerRadii::all(12.0f),
                    .fill_color = Color{30, 215, 96, 28},
                    .border_color = Color{30, 215, 96, 155},
                    .border_width = 1.4f,
                    .opacity = eff_opacity
                });
            }
        }
        // 2) Paint all non-dragged children first (smoothly displaced out of the way!)
        for (size_t ci = start_child; ci < node->children.size(); ++ci) {
            if (node->children[ci] == active_reorder_item_id_) continue;
            paint_node(node->children[ci], snap, next_glass_depth, child_clip, eff_opacity);
        }
        // 3) Paint the floating dragged DraggableListItem LAST on top with elevation shadow & highlight!
        if (auto item_r = elements_.get(active_reorder_item_id_); item_r.has_value()) {
            Rect dr = item_r.value()->layout_rect;
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::RoundedRect,
                .bounds = Rect{dr.x - 2.0f, dr.y + 4.0f, dr.w + 4.0f, dr.h + 2.0f},
                .radii = CornerRadii::all(14.0f),
                .fill_color = Color{0, 0, 0, 125},
                .opacity = eff_opacity
            });
            snap.commands.push_back(DrawCommand{
                .type = DrawCommandType::RoundedRect,
                .bounds = Rect{dr.x - 2.0f, dr.y - 1.0f, dr.w + 4.0f, dr.h + 2.0f},
                .radii = CornerRadii::all(13.0f),
                .fill_color = Color{38, 38, 46, 238},
                .border_color = Color{30, 215, 96, 220},
                .border_width = 1.4f,
                .opacity = eff_opacity
            });
            paint_node(active_reorder_item_id_, snap, next_glass_depth, child_clip, eff_opacity);
        }
    } else if (w.kind == WidgetKind::TwoDimensionalScrollView && w.sliver &&
               (w.sliver->pinned_rows > 0 || w.sliver->pinned_cols > 0) &&
               node->materialized_2d_vicinities.size() == node->children.size()) {
        // Layer 0: scrolling body cells, Layer 1: pinned row/col headers, Layer 2: top-left corner cells
        const size_t pr = w.sliver->pinned_rows;
        const size_t pc = w.sliver->pinned_cols;
        for (int pass = 0; pass < 3; ++pass) {
            for (size_t ci = start_child; ci < node->children.size(); ++ci) {
                const auto& vic = node->materialized_2d_vicinities[ci];
                const bool is_pr = vic.y_index < pr;
                const bool is_pc = vic.x_index < pc;
                const int layer = (is_pr && is_pc) ? 2 : ((is_pr || is_pc) ? 1 : 0);
                if (layer == pass) {
                    paint_node(node->children[ci], snap, next_glass_depth, child_clip, eff_opacity);
                }
            }
        }
    } else if (w.kind == WidgetKind::CustomScrollView) {
        // Paint non-pinned slivers first, then pinned SliverPersistentHeaders on top!
        for (size_t ci = start_child; ci < node->children.size(); ++ci) {
            bool is_pinned_hdr = false;
            if (auto cres = elements_.get(node->children[ci]); cres.has_value()) {
                const auto& cw = cres.value()->widget;
                is_pinned_hdr = (cw.kind == WidgetKind::SliverPersistentHeader && cw.sliver && cw.sliver->pinned);
            }
            if (!is_pinned_hdr) {
                paint_node(node->children[ci], snap, next_glass_depth, child_clip, eff_opacity);
            }
        }
        for (size_t ci = start_child; ci < node->children.size(); ++ci) {
            bool is_pinned_hdr = false;
            if (auto cres = elements_.get(node->children[ci]); cres.has_value()) {
                const auto& cw = cres.value()->widget;
                is_pinned_hdr = (cw.kind == WidgetKind::SliverPersistentHeader && cw.sliver && cw.sliver->pinned);
            }
            if (is_pinned_hdr) {
                paint_node(node->children[ci], snap, next_glass_depth, child_clip, eff_opacity);
            }
        }
    } else {
        for (size_t ci = start_child; ci < node->children.size(); ++ci) {
            paint_node(node->children[ci], snap, next_glass_depth, child_clip, eff_opacity);
        }
    }

    // Live hover accent tinting: whichever tab icon/label the BottomNavBar jelly knob hovers over gets accent color!
    if (w.sliding_indicator_count > 1 && id == active_slide_id_) {
        float inner_w = std::max(1.0f, draw_rect.w - w.padding.horizontal());
        float slot_w = inner_w / static_cast<float>(w.sliding_indicator_count);
        float slide_idx = std::clamp(node->slide_spring.value, 0.0f, static_cast<float>(w.sliding_indicator_count - 1));
        float knob_cx = draw_rect.x + w.padding.left + (slide_idx + 0.5f) * slot_w;
        float half_w = slot_w * 0.55f;
        for (size_t ci = cmd_before_children; ci < snap.commands.size(); ++ci) {
            auto& c = snap.commands[ci];
            if (c.type == DrawCommandType::VectorIcon || c.type == DrawCommandType::GlyphRun) {
                float cx = c.bounds.x + c.bounds.w * 0.5f;
                if (std::abs(cx - knob_cx) <= half_w) {
                    c.fill_color = w.sliding_active_color;
                } else {
                    c.fill_color = w.sliding_inactive_color;
                }
            }
        }
    }

    // Spring Pull-to-Refresh indicator: rotates proportionally while pulling, spins while fetching, fades up on done!
    if (is_scrollable_kind(w.kind) &&
        !w.scroll_horizontal && w.on_refresh) {
        float pull = std::max(0.0f, -node->live_scroll_offset);
        if (pull > 1.5f || w.scroll_is_refreshing || node->ptr_fade > 0.02f) {
            constexpr float kThresh = 56.0f;
            float prog = std::clamp(pull / kThresh, 0.0f, 1.0f);
            float alpha = w.scroll_is_refreshing
                ? 1.0f
                : (node->scroll_dragging ? prog : std::min(prog, node->ptr_fade));
            if (alpha > 0.02f) {
                float badge_sz = 38.0f;
                float cx = draw_rect.x + draw_rect.w * 0.5f;
                float cy = draw_rect.y + 4.0f + std::min(pull * 0.58f, 34.0f);
                Rect badge_r{cx - badge_sz * 0.5f, cy - badge_sz * 0.5f, badge_sz, badge_sz};
                snap.commands.push_back(DrawCommand{
                    .type = DrawCommandType::RoundedRect,
                    .bounds = badge_r,
                    .radii = CornerRadii::all(badge_sz * 0.5f),
                    .fill_color = Color{28, 28, 34, 238},
                    .border_color = Color{255, 255, 255, 38},
                    .border_width = 0.9f,
                    .opacity = eff_opacity * alpha
                });
                float isz = 20.0f;
                float rot = (w.scroll_is_refreshing || !node->scroll_dragging)
                    ? node->ptr_spin_rad
                    : (pull / kThresh) * 6.2831853f;
                Color ic = (w.scroll_is_refreshing || pull >= kThresh)
                    ? Color::from_rgb(0x1ED760)
                    : Color::from_rgb(0xFFFFFF);
                snap.commands.push_back(DrawCommand{
                    .type = DrawCommandType::VectorIcon,
                    .bounds = Rect{cx - isz * 0.5f, cy - isz * 0.5f, isz, isz},
                    .fill_color = ic,
                    .opacity = eff_opacity * alpha,
                    .icon_id = static_cast<uint16_t>(Icons.loader.id),
                    .stroke_width = 2.2f,
                    .icon_rotation = rot
                });
            }
        }
    }

    // CustomPaint foreground painter (executes on top of child subtree)
    if (w.kind == WidgetKind::CustomPaint && w.custom_escape && w.custom_escape->on_foreground_paint) {
        PaintContext fg_ctx(snap, draw_rect, eff_opacity, &text_engine_, default_font_);
        w.custom_escape->on_foreground_paint(fg_ctx);
        fg_ctx.finalize();
    }

    if (clip_children) {
        snap.commands.push_back(DrawCommand{.type = DrawCommandType::PopClip});
    }
    if (push_rot) {
        snap.commands.push_back(DrawCommand{.type = DrawCommandType::PopRotation});
    }
}

void UiPipeline::build_frame_into(uint32_t viewport_w, uint32_t viewport_h, FrameSnapshot& snap) {
    last_metrics_ = PipelineFrameMetrics{};
    last_metrics_.total_elements = static_cast<uint32_t>(elements_.size());

    snap.frame_index = ++frame_counter_;
    snap.viewport_width = viewport_w;
    snap.viewport_height = viewport_h;
    snap.clear_color = theme_.colors.surface;
    snap.commands.clear();
    snap.damage_rects.clear();
    snap.glass_regions.clear();
    if (snap.commands.capacity() < last_cmd_count_ + 64) {
        snap.commands.reserve(last_cmd_count_ + 64);
    }

    if (root_.is_valid()) {
        auto t0 = std::chrono::steady_clock::now();
        layout_node(root_, BoxConstraints::tight(static_cast<float>(viewport_w), static_cast<float>(viewport_h)), {0.0f, 0.0f});

        // Framework-level Flutter-style Scrollable.ensureVisible for focused TextField:
        // Whenever the soft keyboard is visible, automatically scroll the enclosing vertical
        // ScrollView/ListView so the focused TextField is NEVER hidden beneath the keyboard!
        if (SoftKeyboard::is_active() && PlatformInsets::get().keyboard_height > 1.0f) {
            ElementId focused_id{};
            std::function<void(ElementId)> find_focused = [&](ElementId cur) {
                if (focused_id.is_valid() || !cur.is_valid()) return;
                auto r = elements_.get(cur);
                if (!r.has_value()) return;
                const auto* n = r.value();
                if ((n->widget.kind == WidgetKind::TextField || n->widget.kind == WidgetKind::TextArea) &&
                    SoftKeyboard::is_focused(n->widget.key)) {
                    focused_id = cur;
                    return;
                }
                for (ElementId c : n->children) find_focused(c);
            };
            find_focused(root_);

            if (focused_id.is_valid()) {
                auto fr = elements_.get(focused_id);
                if (fr.has_value()) {
                    const Rect tf_rect = fr.value()->layout_rect;
                    ElementId anc = fr.value()->parent;
                    while (anc.is_valid()) {
                        auto ar = elements_.get(anc);
                        if (!ar.has_value()) break;
                        auto* sv = ar.value();
                        if (is_scrollable_kind(sv->widget.kind) &&
                            !sv->widget.scroll_horizontal) {
                            const float kb_margin = 20.0f;
                            const float vis_bottom = sv->layout_rect.bottom() - kb_margin;
                            const float vis_top = sv->layout_rect.y + 12.0f;
                            float delta = 0.0f;
                            if (tf_rect.bottom() > vis_bottom) {
                                delta = tf_rect.bottom() - vis_bottom;
                            } else if (tf_rect.y < vis_top) {
                                delta = tf_rect.y - vis_top;
                            }
                            if (std::abs(delta) > 0.5f) {
                                float max_s = std::max(0.0f, sv->max_scroll_extent);
                                float new_s = std::clamp(sv->live_scroll_offset + delta, 0.0f, max_s);
                                float applied = new_s - sv->live_scroll_offset;
                                if (std::abs(applied) > 0.5f) {
                                    sv->live_scroll_offset = new_s;
                                    sv->scroll_velocity = 0.0f;
                                    if (!sv->widget.key.empty()) {
                                        persisted_scroll_offsets_[sv->widget.key] = new_s;
                                    }
                                    for (ElementId ch : sv->children) {
                                        shift_subtree(ch, 0.0f, -applied);
                                    }
                                }
                            }
                            break;
                        }
                        anc = sv->parent;
                    }
                }
            }
        }

        auto t1 = std::chrono::steady_clock::now();
        // Root viewport frustum clip enables game-engine occlusion & frustum culling across the entire tree!
        paint_node(root_, snap, 0, Rect{0.0f, 0.0f, static_cast<float>(viewport_w), static_cast<float>(viewport_h)});

        // Native OS-styled floating selection menu (Cut | Copy | Paste | All) when text is selected!
        selection_menu_visible_ = false;
        if (SoftKeyboard::is_active() && SoftKeyboard::has_selection()) {
            ElementId focused_id{};
            std::function<void(ElementId)> find_f = [&](ElementId cur) {
                if (focused_id.is_valid() || !cur.is_valid()) return;
                auto r = elements_.get(cur);
                if (!r.has_value()) return;
                const auto* n = r.value();
                if ((n->widget.kind == WidgetKind::TextField || n->widget.kind == WidgetKind::TextArea) &&
                    SoftKeyboard::is_focused(n->widget.key)) {
                    focused_id = cur;
                    return;
                }
                for (ElementId c : n->children) find_f(c);
            };
            find_f(root_);
            if (focused_id.is_valid()) {
                if (auto fr = elements_.get(focused_id); fr.has_value()) {
                    const Rect tf = fr.value()->layout_rect;
                    const float mw = 236.0f;
                    const float mh = 38.0f;
                    float mx = std::clamp(tf.x + (tf.w - mw) * 0.5f, 12.0f, std::max(12.0f, static_cast<float>(viewport_w) - mw - 12.0f));
                    float my = tf.y - mh - 8.0f;
                    if (my < 12.0f) my = tf.bottom() + 8.0f;
                    selection_menu_rect_ = Rect{mx, my, mw, mh};
                    selection_menu_visible_ = true;

                    const bool is_apple = (compile_time_platform() == TargetPlatform::IOS || compile_time_platform() == TargetPlatform::MacOS);
                    Color menu_bg = is_apple ? Color::from_rgb(0x2C2C2E) : Color::from_rgb(0x1E222A);
                    Color menu_border = Color{255, 255, 255, 42};
                    float rad = is_apple ? 11.0f : 19.0f;

                    snap.commands.push_back(DrawCommand{
                        .type = DrawCommandType::RoundedRect,
                        .bounds = selection_menu_rect_,
                        .radii = CornerRadii::all(rad),
                        .fill_color = menu_bg,
                        .border_color = menu_border,
                        .border_width = 1.0f,
                        .opacity = 1.0f
                    });

                    static constexpr const char* kMenuLabels[4] = {"Cut", "Copy", "Paste", "All"};
                    const float cell_w = mw / 4.0f;
                    for (int i = 0; i < 4; ++i) {
                        if (i > 0) {
                            snap.commands.push_back(DrawCommand{
                                .type = DrawCommandType::RoundedRect,
                                .bounds = Rect{mx + cell_w * i, my + 8.0f, 1.0f, mh - 16.0f},
                                .radii = CornerRadii::all(0.5f),
                                .fill_color = Color{255, 255, 255, 36},
                                .opacity = 1.0f
                            });
                        }
                        if (default_font_.is_valid()) {
                            auto sh = text_engine_.shape_and_rasterize_cached(default_font_, kMenuLabels[i], 13);
                            float tw = sh.has_value() ? sh.value()->total_width : 28.0f;
                            float lh = sh.has_value() ? sh.value()->line_height : 15.0f;
                            float tx = mx + cell_w * i + (cell_w - tw) * 0.5f;
                            float ty = my + (mh - lh) * 0.5f;
                            DrawCommand tcmd{
                                .type = DrawCommandType::GlyphRun,
                                .bounds = Rect{tx, ty, tw + 2.0f, lh},
                                .fill_color = Color::from_rgb(0xFFFFFF),
                                .opacity = 1.0f,
                                .text = kMenuLabels[i],
                                .font_size = 13.0f,
                                .font_bold = true
                            };
                            if (sh.has_value()) {
                                tcmd.glyphs = sh.value()->quads;
                            }
                            snap.commands.push_back(std::move(tcmd));
                        }
                    }
                }
            }
        }

        // Resolve glass backdrop_dirty against this frame's damage_rects:
        // Static glass whose blur-padded capture rect does not intersect any damage rect
        // reuses its cached backdrop texture on the GPU (zero render-pass break / blit!).
        if (has_previous_frame_ && viewport_w == last_viewport_w_ && viewport_h == last_viewport_h_) {
            for (auto& reg : snap.glass_regions) {
                const float pad = reg.blur_radius * 2.0f + 16.0f;
                const Rect expanded{
                    reg.capture_rect.x - pad,
                    reg.capture_rect.y - pad,
                    reg.capture_rect.w + pad * 2.0f,
                    reg.capture_rect.h + pad * 2.0f
                };
                bool hit_damage = false;
                for (const auto& dmg : snap.damage_rects) {
                    if (!expanded.intersect(dmg).empty()) {
                        hit_damage = true;
                        break;
                    }
                }
                reg.backdrop_dirty = hit_damage;
            }
        }
        has_previous_frame_ = true;
        last_viewport_w_ = viewport_w;
        last_viewport_h_ = viewport_h;

        auto t2 = std::chrono::steady_clock::now();
        last_metrics_.layout_ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
        last_metrics_.paint_ms  = std::chrono::duration<float, std::milli>(t2 - t1).count();
    }
    last_cmd_count_ = static_cast<uint32_t>(snap.commands.size());
}

FrameSnapshot UiPipeline::build_frame(uint32_t viewport_w, uint32_t viewport_h) {
    FrameSnapshot snap;
    build_frame_into(viewport_w, viewport_h, snap);
    return snap;
}

static bool is_opaque_hit_surface(const Widget& w) noexcept {
    if (w.blocks_hit_test) return true;
    if (w.background_color.has_value() && w.background_color->a > 0) return true;
    if (w.glass.mode != GlassMode::None) return true;
    if (!w.image_path.empty() || w.image_texture.is_valid()) return true;
    if (w.border_width > 0.0f && w.border_color.has_value() && w.border_color->a > 0) return true;
    if (w.gestures.on_tap || w.gestures.on_double_tap || w.gestures.on_long_press ||
        w.gestures.on_pan || w.gestures.on_horizontal_drag || w.gestures.on_vertical_drag ||
        w.gestures.on_scroll || w.on_slide_select || w.reorder_handle) {
        return true;
    }
    switch (w.kind) {
        case WidgetKind::Button:
        case WidgetKind::IconButton:
        case WidgetKind::FloatingActionButton:
        case WidgetKind::Slider:
        case WidgetKind::Switch:
        case WidgetKind::Checkbox:
        case WidgetKind::TextField:
        case WidgetKind::TextArea:
        case WidgetKind::TabBar:
        case WidgetKind::Dialog:
        case WidgetKind::BottomSheet:
            return true;
        default:
            return false;
    }
}

void UiPipeline::collect_hit_chain(ElementId id, float px, float py, std::vector<GestureArena::Competitor>& out) {
    std::function<bool(ElementId)> walk = [&](ElementId cur_id) -> bool {
        auto res = elements_.get(cur_id);
        if (!res.has_value()) return false;
        ElementNode* node = res.value();
        if (!node->layout_rect.contains(px, py)) return false;

        bool child_occluded = false;
        // Depth-first reverse so topmost Stack child is tested first; higher Stack surfaces automatically occlude lower layers!
        for (auto it = node->children.rbegin(); it != node->children.rend(); ++it) {
            if (walk(*it)) {
                child_occluded = true;
                if (node->widget.kind == WidgetKind::Stack) break;
            }
        }

        const auto& g = node->widget.gestures;
        bool has_tap = static_cast<bool>(g.on_tap) || static_cast<bool>(g.on_double_tap) || static_cast<bool>(g.on_long_press);
        bool has_drag = static_cast<bool>(g.on_pan) || static_cast<bool>(g.on_horizontal_drag) || static_cast<bool>(g.on_vertical_drag);
        bool has_scroll = static_cast<bool>(g.on_scroll);
        if (has_tap || has_drag || has_scroll) {
            out.push_back(GestureArena::Competitor{
                .target = cur_id,
                .callbacks = g,
                .accepts_tap = has_tap,
                .accepts_drag = has_drag,
                .accepts_scroll = has_scroll
            });
        }
        return child_occluded || is_opaque_hit_surface(node->widget);
    };
    walk(id);
}

void UiPipeline::dispatch_scroll(float x, float y, float dx, float dy) {
    if (!root_.is_valid()) return;
    auto find_scroll = [&](auto&& pred) -> ElementId {
        ElementId hit{};
        std::function<bool(ElementId)> rec = [&](ElementId id) -> bool {
            if (hit.is_valid() || !id.is_valid()) return false;
            auto res = elements_.get(id);
            if (!res.has_value()) return false;
            const auto* n = res.value();
            if (!n->layout_rect.contains(x, y)) return false;
            bool child_occluded = false;
            for (auto it = n->children.rbegin(); it != n->children.rend(); ++it) {
                if (rec(*it)) {
                    child_occluded = true;
                    if (hit.is_valid()) return true;
                    if (n->widget.kind == WidgetKind::Stack) break;
                }
            }
            if (!hit.is_valid() && pred(*n)) hit = id;
            return hit.is_valid() || child_occluded || is_opaque_hit_surface(n->widget);
        };
        rec(root_);
        return hit;
    };
    const bool prefer_horiz = std::abs(dx) > std::abs(dy);
    ElementId target = find_scroll([prefer_horiz](const ElementNode& n) {
        return is_scrollable_kind(n.widget.kind) &&
               (n.widget.kind == WidgetKind::TwoDimensionalScrollView || n.widget.scroll_horizontal == prefer_horiz);
    });
    if (!target.is_valid()) {
        target = find_scroll([](const ElementNode& n) {
            return is_scrollable_kind(n.widget.kind);
        });
    }
    if (!target.is_valid()) return;
    if (auto res = elements_.get(target); res.has_value()) {
        auto* sn = res.value();
        if (sn->widget.kind == WidgetKind::TwoDimensionalScrollView) {
            if (std::abs(dx) > 0.001f) {
                float base_x = sn->has_wheel_target_x ? sn->wheel_target_scroll_x : sn->live_scroll_offset_x;
                sn->wheel_target_scroll_x = std::clamp(base_x - dx * 88.0f, 0.0f, std::max(0.0f, sn->max_scroll_extent_x));
                sn->has_wheel_target_x = true;
                sn->scroll_velocity_x = 0.0f;
            }
            if (std::abs(dy) > 0.001f) {
                float base_y = sn->has_wheel_target ? sn->wheel_target_scroll : sn->live_scroll_offset;
                sn->wheel_target_scroll = std::clamp(base_y - dy * 88.0f, 0.0f, std::max(0.0f, sn->max_scroll_extent));
                sn->has_wheel_target = true;
                sn->scroll_velocity = 0.0f;
            }
            sn->user_scroll_hold_sec = 2.8f;
            mark_needs_layout(target);
            return;
        }
        float delta = sn->widget.scroll_horizontal ? (dx * 88.0f) : (dy * 88.0f);
        float base = sn->has_wheel_target ? sn->wheel_target_scroll : sn->live_scroll_offset;
        sn->wheel_target_scroll = std::clamp(base - delta, 0.0f, std::max(0.0f, sn->max_scroll_extent));
        sn->has_wheel_target = true;
        sn->scroll_velocity = 0.0f;
        sn->user_scroll_hold_sec = 2.8f;
        mark_needs_layout(target);
    }
}

void UiPipeline::dispatch_pointer(const PointerEvent& ev) {
    // Helper: find innermost hit element matching predicate, with automatic Stack Z-index occlusion!
    auto find_innermost = [&](float px, float py, auto&& pred) -> ElementId {
        ElementId hit{};
        std::function<bool(ElementId)> rec = [&](ElementId id) -> bool {
            if (hit.is_valid() || !id.is_valid()) return false;
            auto res = elements_.get(id);
            if (!res.has_value()) return false;
            const auto* n = res.value();
            if (!n->layout_rect.contains(px, py)) return false;
            bool child_occluded = false;
            for (auto it = n->children.rbegin(); it != n->children.rend(); ++it) {
                if (rec(*it)) {
                    child_occluded = true;
                    if (hit.is_valid()) return true;
                    if (n->widget.kind == WidgetKind::Stack) break;
                }
            }
            if (!hit.is_valid() && pred(*n)) hit = id;
            return hit.is_valid() || child_occluded || is_opaque_hit_surface(n->widget);
        };
        rec(root_);
        return hit;
    };

    auto scrub_slider = [&](ElementNode* sn, float px) {
        float pad = sn->widget.slider_wavy ? 10.0f : (sn->widget.slider_thumb_size > 0.0f)
            ? (sn->widget.slider_thumb_size * 0.5f + 2.0f)
            : 14.0f;
        float uw = std::max(1.0f, sn->layout_rect.w - pad * 2.0f);
        float norm = std::clamp((px - (sn->layout_rect.x + pad)) / uw, 0.0f, 1.0f);
        sn->widget.slider_value = norm;
        sn->dirty |= DirtyNeedsPaint;
        if (sn->widget.gestures.on_horizontal_drag) {
            sn->widget.gestures.on_horizontal_drag(norm);
        }
    };

    auto scrub_slide_bar = [&](ElementNode* bn, float px, bool fire_cb) {
        uint32_t n = bn->widget.sliding_indicator_count;
        if (n == 0) return;
        float inner_w = std::max(1.0f, bn->layout_rect.w - bn->widget.padding.horizontal());
        float slot_w = inner_w / static_cast<float>(n);
        float pos = std::clamp((px - (bn->layout_rect.x + bn->widget.padding.left)) / slot_w - 0.5f,
                               0.0f, static_cast<float>(n - 1));
        bn->slide_spring.target = pos;
        bn->dirty |= DirtyNeedsPaint;
        int rounded = std::clamp(static_cast<int>(std::round(pos)), 0, static_cast<int>(n - 1));
        if (fire_cb && rounded != last_slide_idx_) {
            last_slide_idx_ = rounded;
            if (bn->widget.on_slide_select) {
                bn->widget.on_slide_select(static_cast<size_t>(rounded));
            }
        }
    };

    if (ev.type == PointerEventType::Down) {
        pointer_down_x_ = ev.x;
        pointer_down_y_ = ev.y;
        last_pointer_x_ = ev.x;
        last_pointer_y_ = ev.y;
        last_pointer_ms_ = ev.timestamp_ms;
        pointer_dragged_ = false;
        switch_dragged_ = false;
        active_slider_id_ = ElementId{};
        active_switch_id_ = ElementId{};
        active_slide_id_ = ElementId{};
        active_sheet_id_ = ElementId{};
        active_scroll_id_ = ElementId{};
        active_reorder_id_ = ElementId{};
        active_reorder_list_id_ = ElementId{};
        active_reorder_item_id_ = ElementId{};
        reorder_drag_dy_ = 0.0f;
        reorder_active_ = false;
        reorder_hold_sec_ = 0.0f;
        last_slide_idx_ = -1;

        // -1) Native Selection Action Menu (Cut | Copy | Paste | All) hit-test BEFORE TextField unfocus!
        if (selection_menu_visible_ && SoftKeyboard::is_active() && SoftKeyboard::has_selection() &&
            ev.x >= selection_menu_rect_.x && ev.x <= selection_menu_rect_.right() &&
            ev.y >= selection_menu_rect_.y && ev.y <= selection_menu_rect_.bottom()) {
            int idx = static_cast<int>((ev.x - selection_menu_rect_.x) / (selection_menu_rect_.w * 0.25f));
            idx = std::clamp(idx, 0, 3);
            if (idx == 0) {
                // Cut
                std::string sel = SoftKeyboard::selected_text();
                if (!sel.empty()) (void)native::Clipboard::copy(sel);
                SoftKeyboard::backspace();
            } else if (idx == 1) {
                // Copy
                std::string sel = SoftKeyboard::selected_text();
                if (!sel.empty()) (void)native::Clipboard::copy(sel);
                SoftKeyboard::set_cursor(SoftKeyboard::selection_end(), true, false);
            } else if (idx == 2) {
                // Paste
                if (auto clip = native::Clipboard::paste(); clip.has_value() && !clip->empty()) {
                    SoftKeyboard::commit_text(*clip);
                }
            } else if (idx == 3) {
                // Select All
                SoftKeyboard::select_all();
            }
            return;
        }

        // 0) TextField IME focus management: focus tapped TextField, tap-to-cursor, double-tap word select,
        //    or unfocus (hiding keyboard & firing on_focus_exit) if tapped elsewhere.
        auto hit_test_tf_byte = [&](const ElementNode* tnode, float px) -> size_t {
            const auto& tw = tnode->widget;
            std::string cur_txt = SoftKeyboard::current_text();
            if (cur_txt.empty() || !default_font_.is_valid()) return 0;
            float text_left = tnode->layout_rect.x + tw.padding.left;
            if (tw.leading_icon.is_valid()) text_left += 18.0f + 10.0f;
            float max_w = std::max(1.0f, tnode->layout_rect.right() - tw.padding.right - text_left);
            auto measure_pref = [&](size_t byte_end) -> float {
                std::string p = tw.secure ? mask_text(std::string_view(cur_txt).substr(0, byte_end)) : cur_txt.substr(0, byte_end);
                if (p.empty()) return 0.0f;
                auto sh = text_engine_.shape_and_rasterize_cached(default_font_, p, 15);
                return sh.has_value() ? sh.value()->total_width : 0.0f;
            };
            float cur_cx = measure_pref(SoftKeyboard::cursor_pos());
            float scroll_x = (cur_cx > max_w - 6.0f) ? (cur_cx - (max_w - 6.0f)) : 0.0f;
            float rel_x = (px - text_left) + scroll_x;
            size_t best_byte = 0;
            float best_dist = std::abs(rel_x);
            size_t byte_i = 0;
            while (byte_i < cur_txt.size()) {
                unsigned char c = static_cast<unsigned char>(cur_txt[byte_i]);
                size_t adv = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
                byte_i = std::min(cur_txt.size(), byte_i + adv);
                float pw = measure_pref(byte_i);
                float d = std::abs(rel_x - pw);
                if (d <= best_dist) {
                    best_dist = d;
                    best_byte = byte_i;
                }
            }
            return best_byte;
        };

        ElementId tf_hit = find_innermost(ev.x, ev.y, [](const ElementNode& n) {
            return n.widget.kind == WidgetKind::TextField || n.widget.kind == WidgetKind::TextArea;
        });
        active_textfield_id_ = ElementId{};
        if (tf_hit.is_valid()) {
            if (auto res = elements_.get(tf_hit); res.has_value()) {
                auto* tnode = res.value();
                const auto& tw = tnode->widget;
                const bool was_focused = SoftKeyboard::is_focused(tw.key);
                TextInputConfig cfg{tw.keyboard_type, tw.text_input_action, false};
                SoftKeyboard::focus(tw.key, tw.text, tw.on_text_changed, tw.on_text_submit,
                                    cfg, tw.on_focus_enter, tw.on_focus_exit);
                size_t best_byte = hit_test_tf_byte(tnode, ev.x);
                const bool is_double_tap = (was_focused && last_tf_tap_id_ == tf_hit &&
                                            ev.timestamp_ms >= last_tf_tap_ms_ &&
                                            (ev.timestamp_ms - last_tf_tap_ms_) <= 360);
                last_tf_tap_id_ = tf_hit;
                last_tf_tap_ms_ = ev.timestamp_ms;
                if (is_double_tap) {
                    SoftKeyboard::select_word_at(best_byte);
                } else {
                    SoftKeyboard::set_cursor(best_byte, true, false);
                }
                active_textfield_id_ = tf_hit;
                tnode->dirty |= DirtyNeedsPaint;
            }
        } else if (SoftKeyboard::is_active()) {
            SoftKeyboard::unfocus();
        }

        // 0b) Long-press drag reorder handle inside DraggableList (quick tap = normal on_tap, 260ms hold = live drag!)
        active_reorder_id_ = find_innermost(ev.x, ev.y, [](const ElementNode& n) {
            return n.widget.reorder_handle;
        });
        if (active_reorder_id_.is_valid()) {
            reorder_active_ = false;
            reorder_hold_sec_ = 0.0f;
            reorder_drag_dy_ = 0.0f;
            // Walk up to find enclosing DraggableListItem and DraggableList
            ElementId cur = active_reorder_id_;
            while (cur.is_valid()) {
                auto r = elements_.get(cur);
                if (!r.has_value()) break;
                if (!active_reorder_item_id_.is_valid() && r.value()->widget.draggable_list_item) {
                    active_reorder_item_id_ = cur;
                }
                if (r.value()->widget.reorderable_list) {
                    active_reorder_list_id_ = cur;
                    break;
                }
                cur = r.value()->parent;
            }
            if (active_reorder_list_id_.is_valid() && active_reorder_item_id_.is_valid()) {
                if (auto lr = elements_.get(active_reorder_list_id_); lr.has_value()) {
                    reorder_pointer_y_ = ev.y;
                    reorder_start_scroll_ = lr.value()->live_scroll_offset;
                    const auto& ch = lr.value()->children;
                    for (size_t idx = 0; idx < ch.size(); ++idx) {
                        if (ch[idx] == active_reorder_item_id_) {
                            reorder_from_idx_ = idx;
                            reorder_target_idx_ = idx;
                            break;
                        }
                    }
                    if (auto ir = elements_.get(active_reorder_item_id_); ir.has_value()) {
                        reorder_item_stride_ = std::max(36.0f, ir.value()->layout_rect.h + lr.value()->widget.gap);
                    }
                }
            }
            return;
        }

        // 1) Exclusive hold-and-drag lockout for LiquidSlider
        active_slider_id_ = find_innermost(ev.x, ev.y, [](const ElementNode& n) {
            return n.widget.kind == WidgetKind::Slider;
        });
        if (active_slider_id_.is_valid()) {
            if (auto res = elements_.get(active_slider_id_); res.has_value()) {
                res.value()->knob_spring.target = 1.16f;
                scrub_slider(res.value(), ev.x);
            }
            return;
        }

        // 2) Exclusive hold-and-slide jelly lockout for Switch
        active_switch_id_ = find_innermost(ev.x, ev.y, [](const ElementNode& n) {
            return n.widget.kind == WidgetKind::Switch;
        });
        if (active_switch_id_.is_valid()) {
            if (auto res = elements_.get(active_switch_id_); res.has_value()) {
                res.value()->knob_spring.target = 1.15f;
                res.value()->dirty |= DirtyNeedsPaint;
            }
            return;
        }

        // 3) Exclusive hold-and-drag jelly lens lockout for BottomNavigationBar / SegmentedControl
        // NOTE: Only commits page/selection on release (Up), NOT in realtime while sliding!
        active_slide_id_ = find_innermost(ev.x, ev.y, [](const ElementNode& n) {
            return n.widget.sliding_indicator_count > 1 && static_cast<bool>(n.widget.on_slide_select);
        });
        if (active_slide_id_.is_valid()) {
            if (auto res = elements_.get(active_slide_id_); res.has_value()) {
                res.value()->knob_spring.target = 1.38f;
                last_slide_idx_ = static_cast<int>(std::round(res.value()->widget.sliding_indicator_pos));
                scrub_slide_bar(res.value(), ev.x, false);
            }
            return;
        }

        // 3b) Drag-to-close header zone (top 72dp) of DraggableScrollableSheet!
        active_sheet_id_ = find_innermost(ev.x, ev.y, [y = ev.y](const ElementNode& n) {
            return n.widget.draggable_sheet && (y - n.layout_rect.y) <= 78.0f;
        });
        if (active_sheet_id_.is_valid()) {
            if (auto res = elements_.get(active_sheet_id_); res.has_value()) {
                res.value()->sheet_dragging = true;
            }
        }

        // 4) Enclosing ScrollView & innermost interactive button/glass
        active_scroll_id_ = find_innermost(ev.x, ev.y, [](const ElementNode& n) {
            return is_scrollable_kind(n.widget.kind);
        });
        if (active_sheet_id_.is_valid()) {
            ElementId shid = active_sheet_id_;
            active_sheet_id_ = ElementId{};
            if (auto res = elements_.get(shid); res.has_value()) {
                auto* sh = res.value();
                sh->sheet_dragging = false;
                if (sh->sheet_drag_spring.value > 110.0f && sh->widget.on_sheet_dismiss) {
                    sh->sheet_drag_spring.value = sh->sheet_drag_spring.target = 0.0f;
                    sh->widget.on_sheet_dismiss();
                    return;
                }
                sh->sheet_drag_spring.target = 0.0f;
                mark_needs_layout(shid);
            }
        }
        if (active_scroll_id_.is_valid()) {
            if (auto sres = elements_.get(active_scroll_id_); sres.has_value()) {
                sres.value()->scroll_velocity = 0.0f;
                sres.value()->scroll_dragging = false;
            }
        }

        pressed_glass_id_ = find_innermost(ev.x, ev.y, [](const ElementNode& n) {
            return n.widget.jelly_press ||
                   n.widget.kind == WidgetKind::Button ||
                   n.widget.kind == WidgetKind::IconButton ||
                   n.widget.kind == WidgetKind::FloatingActionButton;
        });
        if (pressed_glass_id_.is_valid()) {
            if (auto res = elements_.get(pressed_glass_id_); res.has_value()) {
                res.value()->local_touch_pos = {ev.x, ev.y};
                res.value()->glow_spring.target = 1.0f;
                res.value()->scale_spring.target = 0.97f;
            }
        }
    } else if (ev.type == PointerEventType::Move) {
        if (active_reorder_id_.is_valid()) {
            reorder_pointer_y_ = ev.y;
            if (reorder_active_) {
                update_reorder_drag_targets();
                if (auto res = elements_.get(active_reorder_id_); res.has_value()) {
                    if (res.value()->widget.on_reorder_drag) {
                        res.value()->widget.on_reorder_drag(reorder_drag_dy_);
                    }
                }
                return;
            }
            // If user starts swiping before long-press threshold, cancel reorder handle so scroll takes over
            if (std::hypot(ev.x - pointer_down_x_, ev.y - pointer_down_y_) > 14.0f) {
                active_reorder_id_ = ElementId{};
                active_reorder_list_id_ = ElementId{};
                active_reorder_item_id_ = ElementId{};
                reorder_hold_sec_ = 0.0f;
            } else {
                return;
            }
        }
        if (active_slider_id_.is_valid()) {
            if (auto res = elements_.get(active_slider_id_); res.has_value()) {
                scrub_slider(res.value(), ev.x);
            }
            return;
        }
        if (active_switch_id_.is_valid()) {
            if (auto res = elements_.get(active_switch_id_); res.has_value()) {
                auto* sw = res.value();
                if (std::abs(ev.x - pointer_down_x_) > 4.0f) {
                    switch_dragged_ = true;
                }
                if (switch_dragged_) {
                    float norm = std::clamp((ev.x - sw->layout_rect.x) / std::max(1.0f, sw->layout_rect.w), 0.0f, 1.0f);
                    sw->switch_spring.value = norm;
                    sw->switch_spring.target = norm;
                    sw->switch_spring.velocity = 0.0f;
                    sw->dirty |= DirtyNeedsPaint;
                }
            }
            return;
        }
        if (active_slide_id_.is_valid()) {
            if (auto res = elements_.get(active_slide_id_); res.has_value()) {
                scrub_slide_bar(res.value(), ev.x, false);
            }
            return;
        }

        if (active_sheet_id_.is_valid()) {
            if (auto res = elements_.get(active_sheet_id_); res.has_value()) {
                auto* sh = res.value();
                float dy = std::max(0.0f, ev.y - pointer_down_y_);
                if (dy > 6.0f) pointer_dragged_ = true;
                sh->sheet_drag_spring.value = dy;
                sh->sheet_drag_spring.target = dy;
                sh->sheet_drag_spring.velocity = 0.0f;
                mark_needs_layout(active_sheet_id_);
            }
            if (pointer_dragged_) return;
        }

        // Native horizontal drag-to-select inside focused TextField!
        if (active_textfield_id_.is_valid() && std::abs(ev.x - pointer_down_x_) > 8.0f &&
            std::abs(ev.x - pointer_down_x_) > std::abs(ev.y - pointer_down_y_)) {
            if (auto res = elements_.get(active_textfield_id_); res.has_value()) {
                auto* tnode = res.value();
                const auto& tw = tnode->widget;
                std::string cur_txt = SoftKeyboard::current_text();
                if (!cur_txt.empty() && default_font_.is_valid()) {
                    float text_left = tnode->layout_rect.x + tw.padding.left;
                    if (tw.leading_icon.is_valid()) text_left += 18.0f + 10.0f;
                    float max_w = std::max(1.0f, tnode->layout_rect.right() - tw.padding.right - text_left);
                    auto measure_pref = [&](size_t byte_end) -> float {
                        std::string p = tw.secure ? mask_text(std::string_view(cur_txt).substr(0, byte_end)) : cur_txt.substr(0, byte_end);
                        if (p.empty()) return 0.0f;
                        auto sh = text_engine_.shape_and_rasterize_cached(default_font_, p, 15);
                        return sh.has_value() ? sh.value()->total_width : 0.0f;
                    };
                    float cur_cx = measure_pref(SoftKeyboard::cursor_pos());
                    float scroll_x = (cur_cx > max_w - 6.0f) ? (cur_cx - (max_w - 6.0f)) : 0.0f;
                    float rel_x = (ev.x - text_left) + scroll_x;
                    size_t best_byte = 0;
                    float best_dist = std::abs(rel_x);
                    size_t byte_i = 0;
                    while (byte_i < cur_txt.size()) {
                        unsigned char c = static_cast<unsigned char>(cur_txt[byte_i]);
                        size_t adv = (c < 0x80) ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
                        byte_i = std::min(cur_txt.size(), byte_i + adv);
                        float pw = measure_pref(byte_i);
                        float d = std::abs(rel_x - pw);
                        if (d <= best_dist) { best_dist = d; best_byte = byte_i; }
                    }
                    SoftKeyboard::set_cursor(best_byte, true, /*extend_selection=*/true);
                    tnode->dirty |= DirtyNeedsPaint;
                }
            }
            pointer_dragged_ = true;
            return;
        }

        float dist = std::hypot(ev.x - pointer_down_x_, ev.y - pointer_down_y_);
        if (!pointer_dragged_ && dist > 8.0f) {
            pointer_dragged_ = true;
            // Disambiguate horizontal vs vertical ScrollView cleanly on drag start!
            bool horiz_gesture = std::abs(ev.x - pointer_down_x_) > std::abs(ev.y - pointer_down_y_);
            ElementId matched_scroll = find_innermost(pointer_down_x_, pointer_down_y_, [horiz_gesture](const ElementNode& n) {
                return is_scrollable_kind(n.widget.kind) &&
                       (n.widget.kind == WidgetKind::TwoDimensionalScrollView || n.widget.scroll_horizontal == horiz_gesture);
            });
            if (matched_scroll.is_valid()) {
                active_scroll_id_ = matched_scroll;
                if (auto sres = elements_.get(active_scroll_id_); sres.has_value()) {
                    auto* sn = sres.value();
                    // Two-way Pull-to-Refresh gate: ONLY arm when user starts a deliberate drag ALREADY at top (<= 1px),
                    // not from a mouse wheel scroll, not while already refreshing, and past cooldown!
                    sn->ptr_armed = (!ev.is_wheel && !sn->widget.scroll_horizontal &&
                                     sn->widget.on_refresh && !sn->widget.scroll_is_refreshing &&
                                     sn->live_scroll_offset <= 1.0f &&
                                     ev.timestamp_ms >= sn->ptr_cooldown_until_ms);
                }
            }

            if (pressed_glass_id_.is_valid()) {
                if (auto res = elements_.get(pressed_glass_id_); res.has_value()) {
                    res.value()->glow_spring.target = 0.0f;
                    res.value()->scale_spring.target = 1.0f;
                }
                pressed_glass_id_ = ElementId{};
            }
        }

        if (pointer_dragged_ && active_scroll_id_.is_valid()) {
            if (auto sres = elements_.get(active_scroll_id_); sres.has_value()) {
                auto* sn = sres.value();
                sn->scroll_dragging = true;
                sn->user_scroll_hold_sec = 2.8f; // Let user freely browse before resuming auto-center
                float dt_s = std::clamp(static_cast<float>(ev.timestamp_ms > last_pointer_ms_ ? (ev.timestamp_ms - last_pointer_ms_) : 16) * 0.001f, 0.004f, 0.05f);

                if (sn->widget.kind == WidgetKind::TwoDimensionalScrollView) {
                    const float raw_dx = last_pointer_x_ - ev.x;
                    const float raw_dy = last_pointer_y_ - ev.y;
                    sn->has_wheel_target_x = false;
                    sn->has_wheel_target = false;
                    sn->live_scroll_offset_x = std::clamp(sn->live_scroll_offset_x + raw_dx * 0.92f, 0.0f, sn->max_scroll_extent_x);
                    sn->live_scroll_offset   = std::clamp(sn->live_scroll_offset   + raw_dy * 0.92f, 0.0f, sn->max_scroll_extent);
                    sn->scroll_velocity_x = sn->scroll_velocity_x * 0.50f + (raw_dx * 0.92f / dt_s) * 0.50f;
                    sn->scroll_velocity   = sn->scroll_velocity   * 0.50f + (raw_dy * 0.92f / dt_s) * 0.50f;
                    if (sn->widget.sliver && sn->widget.sliver->on_scroll_2d) {
                        sn->widget.sliver->on_scroll_2d(sn->live_scroll_offset_x, sn->live_scroll_offset);
                    }
                    mark_needs_layout(active_scroll_id_);
                } else {
                float raw_delta = sn->widget.scroll_horizontal ? (last_pointer_x_ - ev.x) : (last_pointer_y_ - ev.y);

                float resist = 0.92f;
                if (sn->live_scroll_offset < 0.0f) {
                    resist = 0.68f / (1.0f + (-sn->live_scroll_offset) / 68.0f);
                } else if (sn->live_scroll_offset > sn->max_scroll_extent) {
                    resist = 0.68f / (1.0f + (sn->live_scroll_offset - sn->max_scroll_extent) / 68.0f);
                }
                if (sn->has_wheel_target) {
                    sn->has_wheel_target = false;
                }
                float min_drag_bound = sn->ptr_armed ? -92.0f : 0.0f;
                float applied = raw_delta * resist;
                sn->live_scroll_offset = std::clamp(sn->live_scroll_offset + applied, min_drag_bound, sn->max_scroll_extent + (ev.is_wheel ? 0.0f : 92.0f));
                if (ev.is_wheel) {
                    // Smooth, responsive desktop mouse-wheel glide (avoids 5,000px/s synthetic touch-fling!)
                    sn->scroll_velocity = std::clamp(applied * 6.5f, -720.0f, 720.0f);
                } else {
                    sn->scroll_velocity = sn->scroll_velocity * 0.50f + (applied / dt_s) * 0.50f;
                }
                mark_needs_layout(active_scroll_id_);
                }
            }
        } else if (pressed_glass_id_.is_valid()) {
            if (auto res = elements_.get(pressed_glass_id_); res.has_value()) {
                bool inside = res.value()->layout_rect.contains(ev.x, ev.y);
                res.value()->local_touch_pos = {ev.x, ev.y};
                res.value()->glow_spring.target = inside ? 1.0f : 0.0f;
                res.value()->scale_spring.target = inside ? 0.97f : 1.0f;
            }
        }
        last_pointer_x_ = ev.x;
        last_pointer_y_ = ev.y;
        last_pointer_ms_ = ev.timestamp_ms;
    } else if (ev.type == PointerEventType::Up || ev.type == PointerEventType::Cancel) {
        active_textfield_id_ = ElementId{};
        if (active_reorder_id_.is_valid()) {
            ElementId rid = active_reorder_id_;
            ElementId lid = active_reorder_list_id_;
            bool was_dragging = reorder_active_;
            size_t from_i = reorder_from_idx_;
            size_t to_i = reorder_target_idx_;
            active_reorder_id_ = ElementId{};
            active_reorder_list_id_ = ElementId{};
            active_reorder_item_id_ = ElementId{};
            reorder_active_ = false;
            reorder_hold_sec_ = 0.0f;
            reorder_drag_dy_ = 0.0f;
            if (lid.is_valid()) {
                if (auto lr = elements_.get(lid); lr.has_value()) {
                    for (ElementId cid : lr.value()->children) {
                        if (auto cr = elements_.get(cid); cr.has_value()) {
                            cr.value()->reorder_offset_spring.value = 0.0f;
                            cr.value()->reorder_offset_spring.target = 0.0f;
                            cr.value()->reorder_offset_spring.velocity = 0.0f;
                        }
                    }
                    mark_needs_layout(lid);
                    if (was_dragging && ev.type == PointerEventType::Up) {
                        // Normalize to 0-based DraggableListItem indices (ignoring any non-draggable headers/footers)
                        size_t drag_from = 0, drag_to = 0;
                        size_t d_ord = 0;
                        for (size_t idx = 0; idx < lr.value()->children.size(); ++idx) {
                            auto cr = elements_.get(lr.value()->children[idx]);
                            if (!cr.has_value() || !cr.value()->widget.draggable_list_item) continue;
                            if (idx == from_i) drag_from = d_ord;
                            if (idx == to_i) drag_to = d_ord;
                            ++d_ord;
                        }
                        if (lr.value()->widget.on_drag_end) {
                            auto cb = lr.value()->widget.on_drag_end;
                            cb(drag_from, drag_to);
                            return;
                        }
                        if (drag_from != drag_to && lr.value()->widget.on_reorder) {
                            auto cb = lr.value()->widget.on_reorder;
                            cb(drag_from, drag_to);
                            return;
                        }
                    }
                }
            }
            if (auto res = elements_.get(rid); res.has_value()) {
                if (was_dragging) {
                    if (res.value()->widget.on_reorder_end) res.value()->widget.on_reorder_end();
                } else if (ev.type == PointerEventType::Up && res.value()->widget.gestures.on_tap) {
                    res.value()->widget.gestures.on_tap();
                }
            }
            return;
        }
        if (active_slider_id_.is_valid()) {
            if (auto res = elements_.get(active_slider_id_); res.has_value()) {
                res.value()->knob_spring.target = 1.0f;
            }
            active_slider_id_ = ElementId{};
            return;
        }
        if (active_switch_id_.is_valid()) {
            ElementId sid = active_switch_id_;
            active_switch_id_ = ElementId{};
            if (auto res = elements_.get(sid); res.has_value()) {
                auto* sw = res.value();
                sw->knob_spring.target = 1.0f;
                bool desired = ev.type == PointerEventType::Cancel ? sw->widget.checked
                    : switch_dragged_ ? sw->switch_spring.value >= 0.5f : !sw->widget.checked;
                sw->switch_spring.target = desired ? 1.0f : 0.0f;
                if (desired != sw->widget.checked && sw->widget.gestures.on_tap) {
                    sw->widget.gestures.on_tap();
                }
            }
            switch_dragged_ = false;
            return;
        }
        if (active_slide_id_.is_valid()) {
            ElementId bid = active_slide_id_;
            active_slide_id_ = ElementId{};
            if (auto res = elements_.get(bid); res.has_value()) {
                auto* bn = res.value();
                bn->knob_spring.target = 1.0f;
                if (ev.type == PointerEventType::Cancel || bn->widget.sliding_indicator_count == 0) {
                    bn->slide_spring.target = std::max(0.0f, bn->widget.sliding_indicator_pos);
                    last_slide_idx_ = -1;
                    return;
                }
                float snapped = std::round(std::clamp(bn->slide_spring.target, 0.0f,
                                                      static_cast<float>(bn->widget.sliding_indicator_count - 1)));
                bn->slide_spring.target = snapped;
                int final_idx = static_cast<int>(snapped);
                if (final_idx != last_slide_idx_ && bn->widget.on_slide_select) {
                    bn->widget.on_slide_select(static_cast<size_t>(final_idx));
                }
            }
            last_slide_idx_ = -1;
            return;
        }
        if (active_sheet_id_.is_valid()) {
            ElementId shid = active_sheet_id_;
            active_sheet_id_ = ElementId{};
            if (auto res = elements_.get(shid); res.has_value()) {
                auto* sh = res.value();
                sh->sheet_dragging = false;
                if (sh->sheet_drag_spring.value > 110.0f && sh->widget.on_sheet_dismiss) {
                    sh->sheet_drag_spring.value = sh->sheet_drag_spring.target = 0.0f;
                    sh->widget.on_sheet_dismiss();
                    return;
                }
                sh->sheet_drag_spring.target = 0.0f;
                mark_needs_layout(shid);
            }
        }
        if (active_scroll_id_.is_valid()) {
            if (auto sres = elements_.get(active_scroll_id_); sres.has_value()) {
                auto* sn = sres.value();
                bool was_armed = sn->ptr_armed;
                sn->scroll_dragging = false;
                sn->ptr_armed = false;
                if (was_armed && !ev.is_wheel && !sn->widget.scroll_horizontal && sn->widget.on_refresh &&
                    !sn->widget.scroll_is_refreshing && sn->live_scroll_offset <= -68.0f &&
                    ev.timestamp_ms >= sn->ptr_cooldown_until_ms) {
                    sn->ptr_spin_rad = std::fmod((-sn->live_scroll_offset / 68.0f) * 6.2831853f, 6.2831853f);
                    sn->ptr_fade = 1.0f;
                    sn->scroll_velocity = 0.0f;
                    sn->ptr_cooldown_until_ms = ev.timestamp_ms + 2500;
                    sn->widget.on_refresh();
                } else if (sn->live_scroll_offset < 0.0f) {
                    sn->ptr_fade = std::clamp(-sn->live_scroll_offset / 68.0f, 0.0f, 1.0f);
                    sn->scroll_velocity = 0.0f;
                }
            }
            active_scroll_id_ = ElementId{};
        }
        if (pressed_glass_id_.is_valid()) {
            if (auto res = elements_.get(pressed_glass_id_); res.has_value()) {
                res.value()->glow_spring.target = 0.0f;
                res.value()->scale_spring.target = 1.0f;
                res.value()->scale_spring.velocity += 0.75f;
            }
            pressed_glass_id_ = ElementId{};
        }
    }

    if (ev.type == PointerEventType::Down || ev.type == PointerEventType::Scroll) {
        std::vector<GestureArena::Competitor> chain;
        if (root_.is_valid()) {
            collect_hit_chain(root_, ev.x, ev.y, chain);
        }
        gesture_arena_.begin_pointer(ev, std::move(chain));
        if (ev.type == PointerEventType::Scroll) {
            if (ev.type == PointerEventType::Up && pointer_dragged_) {
        PointerEvent cancel_ev = ev;
        cancel_ev.type = PointerEventType::Cancel;
        gesture_arena_.update_pointer(cancel_ev);
        return;
    }
    gesture_arena_.update_pointer(ev);
        }
        return;
    }
    if (ev.type == PointerEventType::Up && pointer_dragged_) {
        PointerEvent cancel_ev = ev;
        cancel_ev.type = PointerEventType::Cancel;
        gesture_arena_.update_pointer(cancel_ev);
        return;
    }
    gesture_arena_.update_pointer(ev);
}

bool UiPipeline::step_animations(float dt_sec) {
    dt_sec = std::clamp(dt_sec, 0.001f, 0.05f);
    bool any_active = false;
    // Detect 260ms long-press on a reorder handle to enter live DraggableList drag mode!
    if (active_reorder_id_.is_valid()) {
        if (!reorder_active_) {
            reorder_hold_sec_ += dt_sec;
            any_active = true;
            if (reorder_hold_sec_ >= 0.26f) {
                reorder_active_ = true;
                if (active_reorder_list_id_.is_valid()) {
                    mark_needs_layout(active_reorder_list_id_);
                    if (auto lr = elements_.get(active_reorder_list_id_); lr.has_value() && lr.value()->widget.on_drag_start) {
                        size_t drag_from = 0, d_ord = 0;
                        for (size_t idx = 0; idx < lr.value()->children.size(); ++idx) {
                            auto cr = elements_.get(lr.value()->children[idx]);
                            if (!cr.has_value() || !cr.value()->widget.draggable_list_item) continue;
                            if (idx == reorder_from_idx_) { drag_from = d_ord; break; }
                            ++d_ord;
                        }
                        lr.value()->widget.on_drag_start(drag_from);
                    }
                }
                if (auto res = elements_.get(active_reorder_id_); res.has_value()) {
                    if (res.value()->widget.on_reorder_start) {
                        res.value()->widget.on_reorder_start();
                    }
                }
            }
        } else {
            // Smooth edge auto-scrolling when dragging near/past the top or bottom of DraggableList!
            if (active_reorder_list_id_.is_valid()) {
                if (auto lr = elements_.get(active_reorder_list_id_); lr.has_value()) {
                    auto* ln = lr.value();
                    constexpr float kEdgeZone = 58.0f;
                    constexpr float kMaxAutoSpeed = 360.0f;
                    float top_edge = ln->layout_rect.y + kEdgeZone;
                    float bot_edge = ln->layout_rect.bottom() - kEdgeZone;
                    float old_off = ln->live_scroll_offset;
                    if (reorder_pointer_y_ < top_edge && ln->live_scroll_offset > 0.0f) {
                        float factor = std::clamp((top_edge - reorder_pointer_y_) / kEdgeZone, 0.18f, 1.8f);
                        ln->live_scroll_offset = std::max(0.0f, ln->live_scroll_offset - kMaxAutoSpeed * factor * dt_sec);
                    } else if (reorder_pointer_y_ > bot_edge && ln->live_scroll_offset < ln->max_scroll_extent) {
                        float factor = std::clamp((reorder_pointer_y_ - bot_edge) / kEdgeZone, 0.18f, 1.8f);
                        ln->live_scroll_offset = std::min(ln->max_scroll_extent, ln->live_scroll_offset + kMaxAutoSpeed * factor * dt_sec);
                    }
                    if (std::abs(ln->live_scroll_offset - old_off) > 0.01f) {
                        ln->scroll_velocity = 0.0f;
                        update_reorder_drag_targets();
                    }
                }
            }
            any_active = true;
        }
    }
    size_t write_idx = 0;
    for (size_t i = 0; i < animated_candidates_.size(); ++i) {
        ElementId id = animated_candidates_[i];
        auto res = elements_.get(id);
        if (!res.has_value()) {
            uint64_t packed = (static_cast<uint64_t>(id.generation) << 32) | static_cast<uint64_t>(id.index);
            animated_candidate_keys_.erase(packed);
            continue;
        }
        animated_candidates_[write_idx++] = id;
        auto* n = res.value();
        // Bound integration steps on slow frames to avoid a spring jumping
        // past its target. Reduced motion settles within the current tick.
        auto advance = [&](SpringSimulation& spring) {
            if (!spring.is_active()) return;
            if (theme_.reduced_motion()) {
                spring.value = spring.target;
                spring.velocity = 0.0f;
            } else {
                const int steps = static_cast<int>(std::ceil(dt_sec * 120.0f));
                for (int i = 0; i < steps; ++i) spring.step(dt_sec / steps);
            }
            n->dirty |= DirtyNeedsPaint;
            any_active = true;
        };
        advance(n->scale_spring);
        advance(n->glow_spring);
        advance(n->switch_spring);
        if (n->hero_morph_t < 1.0f) {
            n->hero_morph_t = std::min(1.0f, n->hero_morph_t + dt_sec / 0.42f);
            n->dirty |= DirtyNeedsPaint;
            any_active = true;
        }
        advance(n->slide_spring);
        advance(n->knob_spring);
        if (n->reorder_offset_spring.step(dt_sec)) {
            if (n->parent.is_valid()) mark_needs_layout(n->parent);
            any_active = true;
        }
        if (!n->sheet_dragging && n->sheet_drag_spring.step(dt_sec)) {
            mark_needs_layout(id);
            any_active = true;
        }
        if (n->widget.kind == WidgetKind::Slider && n->widget.slider_wavy) {
            float target_amp = (n->widget.slider_wave_active && !theme_.reduced_motion()) ? 1.0f : 0.0f;
            float diff = target_amp - n->wave_amp;
            if (std::abs(diff) > 0.005f) {
                n->wave_amp += diff * std::min(1.0f, dt_sec * 8.0f);
                n->dirty |= DirtyNeedsPaint;
                any_active = true;
            } else {
                n->wave_amp = target_amp;
            }
            if (n->wave_amp > 0.01f) {
                n->wave_phase = std::fmod(n->wave_phase + dt_sec * 3.0f, 6.2831853f);
                n->dirty |= DirtyNeedsPaint;
                any_active = true;
            }
        }
        if (n->widget.icon_spin && !theme_.reduced_motion()) {
            n->icon_spin_rad = std::fmod(n->icon_spin_rad + dt_sec * 5.2f, 6.2831853f);
            n->dirty |= DirtyNeedsPaint;
            any_active = true;
        }

        // Inertial momentum, elastic overscroll & smooth Apple-style auto-centering scroll (lyrics!)
        // Smooth 480ms cubic-bezier(0.22, 1, 0.36, 1) opacity & scale transitions — 100% locked to ScrollView scroll!
        if (n->widget.animate_opacity) {
            constexpr float kDur = 0.48f;
            auto ease_out_quart = [](float t) {
                float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
                return 1.0f - u * u * u * u;
            };
            if (n->anim_opacity < 0.0f) {
                n->anim_opacity = n->anim_opacity_start = n->anim_opacity_target = n->widget.opacity;
                n->anim_opacity_elapsed = kDur;
            } else if (std::abs(n->widget.opacity - n->anim_opacity_target) > 0.005f) {
                n->anim_opacity_start = n->anim_opacity;
                n->anim_opacity_target = n->widget.opacity;
                n->anim_opacity_elapsed = theme_.reduced_motion() ? kDur : 0.0f;
            }
            if (n->anim_opacity_elapsed < kDur) {
                n->anim_opacity_elapsed = std::min(kDur, n->anim_opacity_elapsed + dt_sec);
                float e = ease_out_quart(n->anim_opacity_elapsed / kDur);
                n->anim_opacity = n->anim_opacity_start + (n->anim_opacity_target - n->anim_opacity_start) * e;
                n->dirty |= DirtyNeedsPaint;
                any_active = true;
            } else {
                n->anim_opacity = n->anim_opacity_target;
            }

            if (n->anim_scale < 0.0f) {
                n->anim_scale = n->anim_scale_start = n->anim_scale_target = n->widget.scale;
                n->anim_scale_elapsed = kDur;
            } else if (std::abs(n->widget.scale - n->anim_scale_target) > 0.002f) {
                n->anim_scale_start = n->anim_scale;
                n->anim_scale_target = n->widget.scale;
                n->anim_scale_elapsed = theme_.reduced_motion() ? kDur : 0.0f;
            }
            if (n->anim_scale_elapsed < kDur) {
                n->anim_scale_elapsed = std::min(kDur, n->anim_scale_elapsed + dt_sec);
                float e = ease_out_quart(n->anim_scale_elapsed / kDur);
                n->anim_scale = n->anim_scale_start + (n->anim_scale_target - n->anim_scale_start) * e;
                n->dirty |= (DirtyNeedsLayout | DirtyNeedsPaint | DirtyNeedsComposite);
                ElementId anc = n->parent;
                while (anc.is_valid()) {
                    if (auto ar = elements_.get(anc); ar.has_value()) {
                        ar.value()->dirty |= DirtyNeedsLayout;
                        anc = ar.value()->parent;
                    } else break;
                }
                any_active = true;
            } else {
                n->anim_scale = n->anim_scale_target;
            }
        }

        if (is_scrollable_kind(n->widget.kind) && !n->scroll_dragging) {
            if (n->user_scroll_hold_sec > 0.0f) {
                n->user_scroll_hold_sec = std::max(0.0f, n->user_scroll_hold_sec - dt_sec);
            }
            if (n->has_wheel_target && !n->scroll_dragging) {
                float diff = n->wheel_target_scroll - n->live_scroll_offset;
                if (std::abs(diff) > 0.25f) {
                    float k = 1.0f - std::exp(-14.0f * dt_sec);
                    n->live_scroll_offset += diff * k;
                    mark_needs_layout(n->id);
                    any_active = true;
                } else {
                    n->live_scroll_offset = n->wheel_target_scroll;
                    n->has_wheel_target = false;
                    mark_needs_layout(n->id);
                }
            }
            if (n->widget.kind == WidgetKind::TwoDimensionalScrollView && !n->scroll_dragging) {
                if (n->has_wheel_target_x) {
                    float diff_x = n->wheel_target_scroll_x - n->live_scroll_offset_x;
                    if (std::abs(diff_x) > 0.25f) {
                        float k = 1.0f - std::exp(-14.0f * dt_sec);
                        n->live_scroll_offset_x += diff_x * k;
                        mark_needs_layout(n->id);
                        any_active = true;
                    } else {
                        n->live_scroll_offset_x = n->wheel_target_scroll_x;
                        n->has_wheel_target_x = false;
                        mark_needs_layout(n->id);
                    }
                } else if (std::abs(n->scroll_velocity_x) > 6.0f) {
                    n->live_scroll_offset_x = std::clamp(n->live_scroll_offset_x + n->scroll_velocity_x * dt_sec,
                                                         0.0f, n->max_scroll_extent_x);
                    n->scroll_velocity_x *= std::exp(-5.8f * dt_sec);
                    mark_needs_layout(n->id);
                    any_active = true;
                } else {
                    n->scroll_velocity_x = 0.0f;
                }
            }
            const bool ptr_active = (!n->widget.scroll_horizontal && n->widget.on_refresh && n->widget.scroll_is_refreshing);
            if (ptr_active) {
                n->ptr_fade = 1.0f;
                n->ptr_spin_rad = std::fmod(n->ptr_spin_rad + dt_sec * 5.8f, 6.2831853f);
                n->dirty |= DirtyNeedsPaint;
                any_active = true;
            } else if (n->ptr_fade > 0.01f) {
                n->ptr_fade = std::max(0.0f, n->ptr_fade - dt_sec * 4.2f);
                n->ptr_spin_rad = std::fmod(n->ptr_spin_rad + dt_sec * 3.2f, 6.2831853f);
                n->dirty |= DirtyNeedsPaint;
                any_active = true;
            }
            float min_bound = ptr_active ? -58.0f : 0.0f;
            float target = std::clamp(n->live_scroll_offset, min_bound, n->max_scroll_extent);
            bool out_of_bounds = std::abs(n->live_scroll_offset - target) > 0.25f;
            if (out_of_bounds) {
                float sub_dt = dt_sec * 0.25f;
                for (int k = 0; k < 4; ++k) {
                    float force = -240.0f * (n->live_scroll_offset - target) - 31.0f * n->scroll_velocity;
                    n->scroll_velocity += force * sub_dt;
                    n->live_scroll_offset += n->scroll_velocity * sub_dt;
                }
                if (std::abs(n->live_scroll_offset - target) < 0.25f && std::abs(n->scroll_velocity) < 2.0f) {
                    n->live_scroll_offset = target;
                    n->scroll_velocity = 0.0f;
                } else {
                    any_active = true;
                }
                mark_needs_layout(id);
            } else if (std::abs(n->scroll_velocity) > 6.0f) {
                n->live_scroll_offset += n->scroll_velocity * dt_sec;
                n->live_scroll_offset = std::clamp(n->live_scroll_offset, -76.0f, n->max_scroll_extent + 76.0f);
                n->scroll_velocity *= std::exp(-5.8f * dt_sec);
                mark_needs_layout(id);
                any_active = true;
            } else {
                n->scroll_velocity = 0.0f;
                float auto_goal = n->resolved_auto_scroll_target;
                if (auto_goal >= 0.0f && n->user_scroll_hold_sec <= 0.0f) {
                    constexpr float kScrollDur = 0.48f; // 480ms cubic-bezier(0.22, 1, 0.36, 1)
                    float goal = std::clamp(auto_goal, 0.0f, n->max_scroll_extent);
                    if (std::abs(goal - n->last_auto_scroll_target) > 0.5f) {
                        n->auto_scroll_start = n->live_scroll_offset;
                        n->last_auto_scroll_target = goal;
                        n->auto_scroll_elapsed = theme_.reduced_motion() ? kScrollDur : 0.0f;
                    }
                    if (n->auto_scroll_elapsed < kScrollDur) {
                        n->auto_scroll_elapsed = std::min(kScrollDur, n->auto_scroll_elapsed + dt_sec);
                        float u = 1.0f - std::clamp(n->auto_scroll_elapsed / kScrollDur, 0.0f, 1.0f);
                        float eased = 1.0f - u * u * u * u;
                        n->live_scroll_offset = std::clamp(
                            n->auto_scroll_start + (goal - n->auto_scroll_start) * eased,
                            0.0f, n->max_scroll_extent);
                        mark_needs_layout(id);
                        any_active = true;
                    } else if (std::abs(goal - n->live_scroll_offset) > 0.45f) {
                        n->live_scroll_offset = goal;
                        mark_needs_layout(id);
                    }
                }
            }
        }

    }
    animated_candidates_.resize(write_idx);
    return any_active;
}

bool UiPipeline::has_active_animations() const noexcept {
    if (active_reorder_id_.is_valid()) return true;
    if (SoftKeyboard::is_active()) return true;
    for (ElementId id : animated_candidates_) {
        auto res = elements_.get(id);
        if (!res.has_value()) continue;
        const auto* n = res.value();
        if (n->scale_spring.is_active() || n->glow_spring.is_active() ||
            n->switch_spring.is_active() || n->slide_spring.is_active() ||
            n->knob_spring.is_active() || n->reorder_offset_spring.is_active() ||
            (!n->sheet_dragging && n->sheet_drag_spring.is_active())) {
            return true;
        }
        if (n->widget.animate_opacity && (n->anim_opacity_elapsed < 0.48f || n->anim_scale_elapsed < 0.48f)) {
            return true;
        }
        if (n->hero_morph_t < 1.0f) {
            return true;
        }
        if (n->widget.kind == WidgetKind::Slider && n->widget.slider_wavy &&
            ((n->widget.slider_wave_active && !theme_.reduced_motion()) || n->wave_amp > 0.01f)) {
            return true;
        }
        if (n->widget.icon_spin && !theme_.reduced_motion()) {
            return true;
        }
        if (is_scrollable_kind(n->widget.kind) && !n->scroll_dragging) {
            if (n->has_wheel_target || n->has_wheel_target_x || std::abs(n->scroll_velocity_x) > 6.0f) return true;
            const bool ptr_active = (!n->widget.scroll_horizontal && n->widget.on_refresh && n->widget.scroll_is_refreshing);
            if (ptr_active || n->ptr_fade > 0.01f) {
                return true;
            }
            float min_bound = ptr_active ? -58.0f : 0.0f;
            float target = std::clamp(n->live_scroll_offset, min_bound, n->max_scroll_extent);
            if (std::abs(n->live_scroll_offset - target) > 0.25f || std::abs(n->scroll_velocity) > 6.0f) {
                return true;
            }
            float auto_goal = n->resolved_auto_scroll_target;
            if (auto_goal >= 0.0f && n->user_scroll_hold_sec <= 0.0f) {
                float goal = std::clamp(auto_goal, 0.0f, n->max_scroll_extent);
                if (std::abs(goal - n->live_scroll_offset) > 0.45f) {
                    return true;
                }
            }
        }
    }
    return false;
}

Result<const ElementNode*> UiPipeline::find_by_key(std::string_view key) const {
    const ElementNode* found = nullptr;
    std::function<void(ElementId)> walk = [&](ElementId id) {
        if (found || !id.is_valid()) return;
        auto res = elements_.get(id);
        if (!res.has_value()) return;
        if (res.value()->widget.key == key) { found = res.value(); return; }
        for (ElementId c : res.value()->children) walk(c);
    };
    walk(root_);
    if (!found) return Err<const ElementNode*>(Status::NotFound("Element key not found"));
    return found;
}

} // namespace pixelzero
