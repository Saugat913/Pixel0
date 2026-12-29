#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

namespace pixelzero {

enum class TextInputType : uint8_t {
    Text      = 0,
    Multiline = 1,
    Number    = 2,
    Decimal   = 3,
    Phone     = 4,
    Email     = 5,
    Url       = 6,
    Password  = 7,
};

enum class TextInputAction : uint8_t {
    Done   = 0,
    Search = 1,
    Go     = 2,
    Send   = 3,
    Next   = 4,
};

struct TextInputConfig {
    TextInputType input_type = TextInputType::Text;
    TextInputAction action = TextInputAction::Done;
    bool autocorrect = false;
};

struct TextSelection {
    size_t base = 0;
    size_t extent = 0;

    [[nodiscard]] size_t start() const noexcept { return std::min(base, extent); }
    [[nodiscard]] size_t end() const noexcept { return std::max(base, extent); }
    [[nodiscard]] bool is_collapsed() const noexcept { return base == extent; }
};

namespace utf8_edit {
// Offsets exposed by the controller remain UTF-8 byte offsets.
inline size_t boundary(std::string_view text, size_t offset) noexcept {
    offset = std::min(offset, text.size());
    while (offset > 0 && offset < text.size() &&
           (static_cast<unsigned char>(text[offset]) & 0xC0) == 0x80) --offset;
    return offset;
}
} // namespace utf8_edit

// PixelZero-drawn TextField/TextArea controller receiving OS IME preedit, commit, and clipboard callbacks
class TextInputController {
public:
    explicit TextInputController(std::string initial = "")
        : text_(std::move(initial)), selection_{text_.size(), text_.size()} {}

    void set_on_changed(std::function<void(const std::string&)> cb) {
        on_changed_ = std::move(cb);
    }

    // OS IME preedit / composition update (e.g., CJK/accented input)
    void on_ime_preedit(std::string_view composing) {
        composing_text_ = std::string(composing);
    }

    // OS IME commit text at current selection
    void on_ime_commit(std::string_view committed) {
        composing_text_.clear();
        replace_selection(committed);
    }

    void on_backspace() {
        if (!composing_text_.empty()) {
            composing_text_.resize(utf8_edit::boundary(composing_text_, composing_text_.size() - 1));
            return;
        }
        if (!selection_.is_collapsed()) {
            replace_selection("");
            return;
        }
        if (selection_.base > 0) {
            const size_t start = utf8_edit::boundary(text_, selection_.base - 1);
            text_.erase(start, selection_.base - start);
            selection_.base = start;
            selection_.extent = selection_.base;
            if (on_changed_) on_changed_(text_);
        }
    }

    void set_selection(size_t base, size_t extent) {
        selection_.base = utf8_edit::boundary(text_, base);
        selection_.extent = utf8_edit::boundary(text_, extent);
    }

    [[nodiscard]] std::string selected_text() const {
        return text_.substr(selection_.start(), selection_.end() - selection_.start());
    }

    void paste(std::string_view clipboard_text) {
        on_ime_commit(clipboard_text);
    }

    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    [[nodiscard]] const std::string& composing_text() const noexcept { return composing_text_; }
    [[nodiscard]] TextSelection selection() const noexcept { return selection_; }

    [[nodiscard]] std::string display_text() const {
        if (composing_text_.empty()) return text_;
        std::string out = text_;
        out.replace(selection_.start(), selection_.end() - selection_.start(), composing_text_);
        return out;
    }

private:
    void replace_selection(std::string_view replacement) {
        size_t s = selection_.start();
        size_t e = selection_.end();
        text_.replace(s, e - s, replacement);
        size_t cursor = s + replacement.size();
        selection_ = {cursor, cursor};
        if (on_changed_) on_changed_(text_);
    }

    std::string text_;
    std::string composing_text_;
    TextSelection selection_{};
    std::function<void(const std::string&)> on_changed_;
};

// Global OS Soft Keyboard / IME Bridge (Android InputMethodManager / ANativeActivity + iOS UIKeyInput)
class SoftKeyboard {
public:
    using TextCallback = std::function<void(const std::string&)>;

    static void set_platform_handlers(std::function<void()> show_fn,
                                      std::function<void()> hide_fn,
                                      std::function<void(size_t)> cursor_fn = {},
                                      std::function<void(const std::string&, size_t)> sync_text_fn = {}) {
        std::lock_guard<std::mutex> lk(mu());
        auto& s = state();
        s.show_fn = std::move(show_fn);
        s.hide_fn = std::move(hide_fn);
        s.cursor_fn = std::move(cursor_fn);
        s.sync_text_fn = std::move(sync_text_fn);
    }

    static void set_selection_handler(std::function<void(size_t, size_t)> sel_fn) {
        std::lock_guard<std::mutex> lk(mu());
        state().selection_fn = std::move(sel_fn);
    }

    static size_t utf8_to_utf16_index(std::string_view utf8, size_t byte_pos) noexcept {
        size_t limit = std::min(byte_pos, utf8.size());
        size_t u16 = 0;
        for (size_t i = 0; i < limit; ) {
            unsigned char c = static_cast<unsigned char>(utf8[i]);
            if (c < 0x80) { i += 1; u16 += 1; }
            else if ((c & 0xE0) == 0xC0) { i += 2; u16 += 1; }
            else if ((c & 0xF0) == 0xE0) { i += 3; u16 += 1; }
            else if ((c & 0xF8) == 0xF0) { i += 4; u16 += 2; }
            else { i += 1; u16 += 1; }
        }
        return u16;
    }

    static size_t utf16_to_utf8_index(std::string_view utf8, size_t u16_pos) noexcept {
        size_t u16 = 0;
        size_t i = 0;
        while (i < utf8.size() && u16 < u16_pos) {
            unsigned char c = static_cast<unsigned char>(utf8[i]);
            size_t adv = 1;
            size_t u16_adv = 1;
            if (c < 0x80) { adv = 1; u16_adv = 1; }
            else if ((c & 0xE0) == 0xC0) { adv = 2; u16_adv = 1; }
            else if ((c & 0xF0) == 0xE0) { adv = 3; u16_adv = 1; }
            else if ((c & 0xF8) == 0xF0) { adv = 4; u16_adv = 2; }
            if (i + adv > utf8.size()) break;
            i += adv;
            u16 += u16_adv;
        }
        return i;
    }

    static void focus(std::string key, std::string initial_text, TextCallback on_changed,
                      TextCallback on_submit = {},
                      TextInputConfig config = {},
                      std::function<void()> on_focus_enter = {},
                      std::function<void()> on_focus_exit = {}) {
        std::function<void()> show_fn_copy;
        std::function<void()> prev_exit_cb;
        std::function<void()> enter_cb;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            const bool same_field = s.active && !key.empty() && s.focused_key == key;
            if (!same_field && s.active && s.on_focus_exit) {
                prev_exit_cb = std::move(s.on_focus_exit);
            }
            s.focused_key = std::move(key);
            s.on_changed = std::move(on_changed);
            s.on_submit = std::move(on_submit);
            s.config = config;
            s.on_focus_exit = std::move(on_focus_exit);
            if (same_field) {
                show_fn_copy = s.show_fn;
            } else {
                s.text = std::move(initial_text);
                s.cursor_pos = s.text.size();
                s.selection_anchor = s.cursor_pos;
                s.active = true;
                s.cursor_activity_tp = std::chrono::steady_clock::now();
                enter_cb = std::move(on_focus_enter);
                show_fn_copy = s.show_fn;
            }
        }
        if (prev_exit_cb) prev_exit_cb();
        if (enter_cb) enter_cb();
        if (show_fn_copy) show_fn_copy();
    }

    static void unfocus() {
        std::function<void()> hide_fn_copy;
        std::function<void()> exit_cb;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active) return;
            s.active = false;
            s.focused_key.clear();
            s.cursor_pos = 0;
            s.selection_anchor = 0;
            s.on_changed = nullptr;
            s.on_submit = nullptr;
            exit_cb = std::move(s.on_focus_exit);
            hide_fn_copy = s.hide_fn;
        }
        if (exit_cb) exit_cb();
        if (hide_fn_copy) hide_fn_copy();
    }

    static TextInputConfig current_config() noexcept {
        std::lock_guard<std::mutex> lk(mu());
        return state().config;
    }

    static void set_selection_from_utf16(int u16_start, int u16_end) {
        std::lock_guard<std::mutex> lk(mu());
        auto& s = state();
        if (!s.active) return;
        size_t a = utf16_to_utf8_index(s.text, static_cast<size_t>(std::max(0, u16_start)));
        size_t b = utf16_to_utf8_index(s.text, static_cast<size_t>(std::max(0, u16_end)));
        s.selection_anchor = std::min(a, s.text.size());
        s.cursor_pos = std::min(b, s.text.size());
        s.cursor_activity_tp = std::chrono::steady_clock::now();
    }

    static void select_word_at(size_t byte_pos) {
        std::function<void(size_t, size_t)> sfn;
        std::function<void(size_t)> cfn;
        size_t u16_s = 0, u16_e = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active || s.text.empty()) return;
            size_t p = std::min(byte_pos, s.text.size());
            auto is_word = [](char c) {
                unsigned char u = static_cast<unsigned char>(c);
                return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
                       (u >= '0' && u <= '9') || u == '_' || u >= 0x80;
            };
            size_t start = p;
            size_t end = p;
            if (p < s.text.size() && is_word(s.text[p])) {
                while (start > 0 && is_word(s.text[start - 1])) --start;
                while (end < s.text.size() && is_word(s.text[end])) ++end;
            } else if (p > 0 && is_word(s.text[p - 1])) {
                while (start > 0 && is_word(s.text[start - 1])) --start;
            } else {
                start = 0;
                end = s.text.size();
            }
            s.selection_anchor = start;
            s.cursor_pos = end;
            s.cursor_activity_tp = std::chrono::steady_clock::now();
            u16_s = utf8_to_utf16_index(s.text, start);
            u16_e = utf8_to_utf16_index(s.text, end);
            sfn = s.selection_fn;
            cfn = s.cursor_fn;
        }
        if (sfn) sfn(u16_s, u16_e);
        else if (cfn) cfn(u16_e);
    }

    static bool cursor_blink_visible() noexcept {
        std::lock_guard<std::mutex> lk(mu());
        const auto& s = state();
        if (!s.active) return false;
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - s.cursor_activity_tp).count();
        if (ms < 0) return true;
        return ((ms / 530) % 2) == 0;
    }

    static bool is_active() noexcept {
        std::lock_guard<std::mutex> lk(mu());
        return state().active;
    }

    static bool is_focused(std::string_view key) noexcept {
        std::lock_guard<std::mutex> lk(mu());
        const auto& s = state();
        return s.active && !key.empty() && s.focused_key == key;
    }

    static std::string current_text() {
        std::lock_guard<std::mutex> lk(mu());
        return state().text;
    }

    static size_t cursor_pos() noexcept {
        std::lock_guard<std::mutex> lk(mu());
        const auto& s = state();
        return std::min(s.cursor_pos, s.text.size());
    }

    static size_t selection_start() noexcept {
        std::lock_guard<std::mutex> lk(mu());
        const auto& s = state();
        return std::min(std::min(s.cursor_pos, s.selection_anchor), s.text.size());
    }

    static size_t selection_end() noexcept {
        std::lock_guard<std::mutex> lk(mu());
        const auto& s = state();
        return std::min(std::max(s.cursor_pos, s.selection_anchor), s.text.size());
    }

    static bool has_selection() noexcept {
        std::lock_guard<std::mutex> lk(mu());
        const auto& s = state();
        size_t a = std::min(s.cursor_pos, s.text.size());
        size_t b = std::min(s.selection_anchor, s.text.size());
        return s.active && a != b;
    }

    static std::string selected_text() {
        std::lock_guard<std::mutex> lk(mu());
        const auto& s = state();
        size_t a = std::min(std::min(s.cursor_pos, s.selection_anchor), s.text.size());
        size_t b = std::min(std::max(s.cursor_pos, s.selection_anchor), s.text.size());
        return (b > a) ? s.text.substr(a, b - a) : std::string{};
    }

    static void select_all() {
        std::function<void(size_t, size_t)> sfn;
        size_t u16_e = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active) return;
            s.selection_anchor = 0;
            s.cursor_pos = s.text.size();
            u16_e = utf8_to_utf16_index(s.text, s.cursor_pos);
            sfn = s.selection_fn;
        }
        if (sfn) sfn(0, u16_e);
    }

    static void set_cursor(size_t byte_pos, bool notify_platform = true, bool extend_selection = false) {
        std::function<void(size_t, size_t)> sfn;
        std::function<void(size_t)> cfn;
        size_t u16_s = 0, u16_e = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active) return;
            size_t clamped = std::min(byte_pos, s.text.size());
            while (clamped < s.text.size() && (static_cast<unsigned char>(s.text[clamped]) & 0xC0) == 0x80) {
                ++clamped;
            }
            s.cursor_pos = clamped;
            s.cursor_activity_tp = std::chrono::steady_clock::now();
            if (!extend_selection) s.selection_anchor = clamped;
            if (notify_platform) {
                size_t a = std::min(s.selection_anchor, s.cursor_pos);
                size_t b = std::max(s.selection_anchor, s.cursor_pos);
                u16_s = utf8_to_utf16_index(s.text, a);
                u16_e = utf8_to_utf16_index(s.text, b);
                if (a != b && s.selection_fn) sfn = s.selection_fn;
                else if (s.cursor_fn) cfn = s.cursor_fn;
            }
        }
        if (sfn) sfn(u16_s, u16_e);
        else if (cfn) cfn(u16_e);
    }

    static void move_cursor_left(bool extend_selection = false) {
        size_t target = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active) return;
            size_t cur = std::min(s.cursor_pos, s.text.size());
            size_t anc = std::min(s.selection_anchor, s.text.size());
            if (!extend_selection && cur != anc) {
                target = std::min(cur, anc);
            } else if (cur == 0) {
                return;
            } else {
                size_t p = cur - 1;
                while (p > 0 && (static_cast<unsigned char>(s.text[p]) & 0xC0) == 0x80) --p;
                target = p;
            }
        }
        set_cursor(target, true, extend_selection);
    }

    static void move_cursor_right(bool extend_selection = false) {
        size_t target = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active) return;
            size_t cur = std::min(s.cursor_pos, s.text.size());
            size_t anc = std::min(s.selection_anchor, s.text.size());
            if (!extend_selection && cur != anc) {
                target = std::max(cur, anc);
            } else if (cur >= s.text.size()) {
                return;
            } else {
                size_t p = cur + 1;
                while (p < s.text.size() && (static_cast<unsigned char>(s.text[p]) & 0xC0) == 0x80) ++p;
                target = p;
            }
        }
        set_cursor(target, true, extend_selection);
    }

    static void move_cursor_home(bool extend_selection = false) {
        set_cursor(0, true, extend_selection);
    }

    static void move_cursor_end(bool extend_selection = false) {
        size_t end_pos = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            end_pos = state().text.size();
        }
        set_cursor(end_pos, true, extend_selection);
    }

    // Atomic full-string + UTF-16 cursor sync from native Android EditText / iOS UITextField IME
    static void set_text_and_cursor(std::string utf8, int utf16_cursor) {
        TextCallback cb;
        std::string txt;
        bool text_changed = false;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active) return;
            text_changed = (s.text != utf8);
            s.text = std::move(utf8);
            if (utf16_cursor >= 0) {
                s.cursor_pos = utf16_to_utf8_index(s.text, static_cast<size_t>(utf16_cursor));
            } else {
                s.cursor_pos = s.text.size();
            }
            s.selection_anchor = s.cursor_pos;
            if (text_changed) {
                txt = s.text;
                cb = s.on_changed;
            }
        }
        if (text_changed && cb) cb(txt);
    }

    // Full-string sync from native Android EditText / iOS UITextField IME (thread-safe, zero ghost text!)
    static void set_text(std::string utf8) {
        set_text_and_cursor(std::move(utf8), -1);
    }

    static void set_cursor_from_utf16(int utf16_cursor) {
        std::lock_guard<std::mutex> lk(mu());
        auto& s = state();
        if (!s.active || utf16_cursor < 0) return;
        s.cursor_pos = utf16_to_utf8_index(s.text, static_cast<size_t>(utf16_cursor));
        s.selection_anchor = s.cursor_pos;
    }

    static void commit_text(std::string_view utf8) {
        if ((utf8 == "\n" || utf8 == "\r" || utf8 == "\r\n") &&
            current_config().input_type != TextInputType::Multiline) {
            submit();
            return;
        }
        TextCallback cb;
        std::function<void(const std::string&, size_t)> sync_fn;
        std::string txt;
        size_t u16_pos = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active || utf8.empty()) return;
            std::string filtered;
            filtered.reserve(utf8.size());
            const bool multiline = s.config.input_type == TextInputType::Multiline;
            for (size_t i = 0; i < utf8.size(); ++i) {
                const char ch = utf8[i];
                if (multiline && (ch == '\r' || ch == '\n')) {
                    filtered.push_back('\n');
                    if (ch == '\r' && i + 1 < utf8.size() && utf8[i + 1] == '\n') ++i;
                } else if (static_cast<unsigned char>(ch) >= 32) {
                    filtered.push_back(ch);
                }
            }
            if (filtered.empty()) return;
            size_t sel_a = std::min(std::min(s.cursor_pos, s.selection_anchor), s.text.size());
            size_t sel_b = std::min(std::max(s.cursor_pos, s.selection_anchor), s.text.size());
            s.text.replace(sel_a, sel_b - sel_a, filtered);
            s.cursor_pos = sel_a + filtered.size();
            s.selection_anchor = s.cursor_pos;
            s.cursor_activity_tp = std::chrono::steady_clock::now();
            txt = s.text;
            u16_pos = utf8_to_utf16_index(s.text, s.cursor_pos);
            cb = s.on_changed;
            sync_fn = s.sync_text_fn;
        }
        if (sync_fn) sync_fn(txt, u16_pos);
        if (cb) cb(txt);
    }

    static void backspace() {
        TextCallback cb;
        std::function<void(const std::string&, size_t)> sync_fn;
        std::string txt;
        size_t u16_pos = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active || s.text.empty()) return;
            size_t sel_a = std::min(std::min(s.cursor_pos, s.selection_anchor), s.text.size());
            size_t sel_b = std::min(std::max(s.cursor_pos, s.selection_anchor), s.text.size());
            if (sel_b > sel_a) {
                s.text.erase(sel_a, sel_b - sel_a);
                s.cursor_pos = sel_a;
                s.selection_anchor = sel_a;
            } else {
                if (sel_a == 0) return;
                size_t start = sel_a - 1;
                while (start > 0 && (static_cast<unsigned char>(s.text[start]) & 0xC0) == 0x80) {
                    --start;
                }
                s.text.erase(start, sel_a - start);
                s.cursor_pos = start;
                s.selection_anchor = start;
            }
            txt = s.text;
            u16_pos = utf8_to_utf16_index(s.text, s.cursor_pos);
            cb = s.on_changed;
            sync_fn = s.sync_text_fn;
        }
        if (sync_fn) sync_fn(txt, u16_pos);
        if (cb) cb(txt);
    }

    static void delete_forward() {
        TextCallback cb;
        std::function<void(const std::string&, size_t)> sync_fn;
        std::string txt;
        size_t u16_pos = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active || s.text.empty()) return;
            size_t sel_a = std::min(std::min(s.cursor_pos, s.selection_anchor), s.text.size());
            size_t sel_b = std::min(std::max(s.cursor_pos, s.selection_anchor), s.text.size());
            if (sel_b > sel_a) {
                s.text.erase(sel_a, sel_b - sel_a);
                s.cursor_pos = sel_a;
                s.selection_anchor = sel_a;
            } else {
                if (sel_a >= s.text.size()) return;
                size_t end = sel_a + 1;
                while (end < s.text.size() && (static_cast<unsigned char>(s.text[end]) & 0xC0) == 0x80) {
                    ++end;
                }
                s.text.erase(sel_a, end - sel_a);
            }
            txt = s.text;
            u16_pos = utf8_to_utf16_index(s.text, s.cursor_pos);
            cb = s.on_changed;
            sync_fn = s.sync_text_fn;
        }
        if (sync_fn) sync_fn(txt, u16_pos);
        if (cb) cb(txt);
    }

    static void delete_word_backward() {
        if (has_selection()) {
            backspace();
            return;
        }
        TextCallback cb;
        std::function<void(const std::string&, size_t)> sync_fn;
        std::string txt;
        size_t u16_pos = 0;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active || s.text.empty()) return;
            size_t pos = std::min(s.cursor_pos, s.text.size());
            if (pos == 0) return;
            size_t start = pos;
            while (start > 0 && s.text[start - 1] == ' ') --start;
            while (start > 0 && s.text[start - 1] != ' ') --start;
            s.text.erase(start, pos - start);
            s.cursor_pos = start;
            s.selection_anchor = start;
            txt = s.text;
            u16_pos = utf8_to_utf16_index(s.text, s.cursor_pos);
            cb = s.on_changed;
            sync_fn = s.sync_text_fn;
        }
        if (sync_fn) sync_fn(txt, u16_pos);
        if (cb) cb(txt);
    }

    // Programmatic clear/replace from app UI (e.g. Clear X button) while field may still be focused
    static void clear_text() {
        std::function<void(const std::string&, size_t)> sync_fn;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            s.text.clear();
            s.cursor_pos = 0;
            s.selection_anchor = 0;
            sync_fn = s.sync_text_fn;
        }
        if (sync_fn) sync_fn("", 0);
    }

    static void submit() {
        TextCallback cb;
        std::string txt;
        {
            std::lock_guard<std::mutex> lk(mu());
            auto& s = state();
            if (!s.active) return;
            cb = s.on_submit;
            txt = s.text;
        }
        unfocus();
        if (cb) cb(txt);
    }

private:
    static std::mutex& mu() noexcept {
        static std::mutex m{};
        return m;
    }
    struct State {
        bool active = false;
        std::string focused_key{};
        std::string text{};
        size_t cursor_pos = 0;
        size_t selection_anchor = 0;
        std::chrono::steady_clock::time_point cursor_activity_tp = std::chrono::steady_clock::now();
        TextInputConfig config{};
        TextCallback on_changed{};
        TextCallback on_submit{};
        std::function<void()> on_focus_exit{};
        std::function<void()> show_fn{};
        std::function<void()> hide_fn{};
        std::function<void(size_t)> cursor_fn{};
        std::function<void(size_t, size_t)> selection_fn{};
        std::function<void(const std::string&, size_t)> sync_text_fn{};
    };

    static State& state() noexcept {
        static State s{};
        return s;
    }
};

} // namespace pixelzero
