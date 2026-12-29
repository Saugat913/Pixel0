#include "pixelzero/localization/localization.hpp"

namespace pixelzero::localization {

void Localizer::add_string(std::string_view locale_tag, std::string_view key, std::string value) {
    strings_[std::string(locale_tag)][std::string(key)] = std::move(value);
}

void Localizer::add_plural(std::string_view locale_tag, std::string_view key, PluralForms forms) {
    plurals_[std::string(locale_tag)][std::string(key)] = std::move(forms);
}

std::string Localizer::tr(std::string_view key) const {
    std::string k(key);
    for (const auto& tag : {active_.tag(), active_.language, std::string("en")}) {
        auto lit = strings_.find(tag);
        if (lit != strings_.end()) {
            auto kit = lit->second.find(k);
            if (kit != lit->second.end()) return kit->second;
        }
    }
    return k;
}

std::string Localizer::tr_plural(std::string_view key, int64_t count) const {
    std::string k(key);
    const PluralForms* pf = nullptr;
    for (const auto& tag : {active_.tag(), active_.language, std::string("en")}) {
        auto lit = plurals_.find(tag);
        if (lit != plurals_.end()) {
            auto kit = lit->second.find(k);
            if (kit != lit->second.end()) { pf = &kit->second; break; }
        }
    }
    if (!pf) return k;
    std::string tpl = (count == 0 && !pf->zero.empty()) ? pf->zero
                    : (count == 1 && !pf->one.empty())  ? pf->one
                                                        : pf->other;
    constexpr std::string_view token = "{count}";
    auto pos = tpl.find(token);
    if (pos == std::string::npos) return tpl;
    const auto number = std::to_string(count);
    do {
        tpl.replace(pos, token.size(), number);
        pos = tpl.find(token, pos + number.size());
    } while (pos != std::string::npos);
    return tpl;
}

} // namespace pixelzero::localization
