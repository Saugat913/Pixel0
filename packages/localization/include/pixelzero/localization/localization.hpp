#pragma once

#include "pixelzero/foundation/ui/layout.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace pixelzero::localization {

struct Locale {
    std::string language = "en";
    std::string region = "US";

    [[nodiscard]] std::string tag() const {
        return region.empty() ? language : (language + "-" + region);
    }

    [[nodiscard]] TextDirection text_direction() const noexcept {
        if (language == "ar" || language == "he" || language == "fa" || language == "ur") {
            return TextDirection::Rtl;
        }
        return TextDirection::Ltr;
    }
};

struct PluralForms {
    std::string zero;
    std::string one;
    std::string other;
};

class Localizer {
public:
    explicit Localizer(Locale active = {}) : active_(std::move(active)) {}

    void set_locale(Locale locale) { active_ = std::move(locale); }
    [[nodiscard]] const Locale& locale() const noexcept { return active_; }
    [[nodiscard]] TextDirection layout_direction() const noexcept { return active_.text_direction(); }

    void add_string(std::string_view locale_tag, std::string_view key, std::string value);
    void add_plural(std::string_view locale_tag, std::string_view key, PluralForms forms);

    [[nodiscard]] std::string tr(std::string_view key) const;
    [[nodiscard]] std::string tr_plural(std::string_view key, int64_t count) const;

private:
    Locale active_;
    std::unordered_map<std::string, std::unordered_map<std::string, std::string>> strings_;
    std::unordered_map<std::string, std::unordered_map<std::string, PluralForms>> plurals_;
};

} // namespace pixelzero::localization
