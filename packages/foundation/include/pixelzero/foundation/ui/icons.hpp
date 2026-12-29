#pragma once

#include "lucide_icons.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace pixelzero {

// Value handle representing a Lucide SystemIcon (https://lucide.dev/)
struct IconData {
    vendor::lucide::LucideId id = vendor::lucide::LucideId::None;
    std::string_view name{};
    float default_stroke_width = 2.0f;

    [[nodiscard]] constexpr bool is_valid() const noexcept {
        return id != vendor::lucide::LucideId::None;
    }

    [[nodiscard]] explicit constexpr operator bool() const noexcept {
        return is_valid();
    }

    [[nodiscard]] std::span<const vendor::lucide::StrokePrimitive> primitives() const noexcept {
        return vendor::lucide::get_primitives(id);
    }

    constexpr bool operator==(const IconData& other) const noexcept {
        return id == other.id;
    }
};

// SystemIcons backed by Lucide (https://lucide.dev/, ISC License — see Credits.txt).
// Accessible as BOTH `Icons.home` (member syntax) and `SystemIcons::home` (static syntax).
struct SystemIcons {
    using L = vendor::lucide::LucideId;

    static constexpr IconData home           {L::Home,          "home"};
    static constexpr IconData search         {L::Search,        "search"};
    static constexpr IconData settings       {L::Settings,      "settings"};
    static constexpr IconData menu           {L::Menu,          "menu"};
    static constexpr IconData x              {L::X,             "x"};
    static constexpr IconData close          {L::X,             "close"};
    static constexpr IconData plus           {L::Plus,          "plus"};
    static constexpr IconData minus          {L::Minus,         "minus"};
    static constexpr IconData check          {L::Check,         "check"};
    static constexpr IconData arrow_left     {L::ArrowLeft,     "arrow-left"};
    static constexpr IconData arrow_right    {L::ArrowRight,    "arrow-right"};
    static constexpr IconData arrow_up       {L::ArrowUp,       "arrow-up"};
    static constexpr IconData arrow_down     {L::ArrowDown,     "arrow-down"};
    static constexpr IconData chevron_left   {L::ChevronLeft,   "chevron-left"};
    static constexpr IconData chevron_right  {L::ChevronRight,  "chevron-right"};
    static constexpr IconData chevron_up     {L::ChevronUp,     "chevron-up"};
    static constexpr IconData chevron_down   {L::ChevronDown,   "chevron-down"};
    static constexpr IconData heart          {L::Heart,         "heart"};
    static constexpr IconData star           {L::Star,          "star"};
    static constexpr IconData bell           {L::Bell,          "bell"};
    static constexpr IconData mail           {L::Mail,          "mail"};
    static constexpr IconData user           {L::User,          "user"};
    static constexpr IconData users          {L::Users,         "users"};
    static constexpr IconData camera         {L::Camera,        "camera"};
    static constexpr IconData image          {L::Image,         "image"};
    static constexpr IconData play           {L::Play,          "play"};
    static constexpr IconData pause          {L::Pause,         "pause"};
    static constexpr IconData trash          {L::Trash,         "trash"};
    static constexpr IconData edit           {L::Edit,          "edit"};
    static constexpr IconData share          {L::Share,         "share"};
    static constexpr IconData copy           {L::Copy,          "copy"};
    static constexpr IconData download       {L::Download,      "download"};
    static constexpr IconData upload         {L::Upload,        "upload"};
    static constexpr IconData refresh_cw     {L::RefreshCw,     "refresh-cw"};
    static constexpr IconData lock           {L::Lock,          "lock"};
    static constexpr IconData unlock         {L::Unlock,        "unlock"};
    static constexpr IconData eye            {L::Eye,           "eye"};
    static constexpr IconData eye_off        {L::EyeOff,        "eye-off"};
    static constexpr IconData calendar       {L::Calendar,      "calendar"};
    static constexpr IconData clock          {L::Clock,         "clock"};
    static constexpr IconData map_pin        {L::MapPin,        "map-pin"};
    static constexpr IconData folder         {L::Folder,        "folder"};
    static constexpr IconData file           {L::File,          "file"};
    static constexpr IconData send           {L::Send,          "send"};
    static constexpr IconData bookmark       {L::Bookmark,      "bookmark"};
    static constexpr IconData info           {L::Info,          "info"};
    static constexpr IconData alert_triangle {L::AlertTriangle, "alert-triangle"};
    static constexpr IconData check_circle   {L::CheckCircle,   "check-circle"};
    static constexpr IconData x_circle       {L::XCircle,       "x-circle"};
    static constexpr IconData sun            {L::Sun,           "sun"};
    static constexpr IconData moon           {L::Moon,          "moon"};
    static constexpr IconData wifi           {L::Wifi,          "wifi"};
    static constexpr IconData shopping_cart  {L::ShoppingCart,  "shopping-cart"};
    static constexpr IconData sparkles       {L::Sparkles,      "sparkles"};
    static constexpr IconData globe          {L::Globe,         "globe"};
    static constexpr IconData timer          {L::Timer,         "timer"};
    static constexpr IconData hourglass      {L::Hourglass,     "hourglass"};
    static constexpr IconData rotate_ccw     {L::RotateCcw,     "rotate-ccw"};
    static constexpr IconData flag           {L::Flag,          "flag"};
    static constexpr IconData sliders        {L::Sliders,       "sliders"};
    static constexpr IconData layers         {L::Layers,        "layers"};
    static constexpr IconData shield         {L::Shield,        "shield"};
    static constexpr IconData bluetooth      {L::Bluetooth,     "bluetooth"};
    static constexpr IconData volume         {L::Volume2,       "volume-2"};
    static constexpr IconData palette        {L::Palette,       "palette"};
    static constexpr IconData music          {L::Music,         "music"};
    static constexpr IconData disc           {L::Disc,          "disc"};
    static constexpr IconData skip_back      {L::SkipBack,      "skip-back"};
    static constexpr IconData skip_forward   {L::SkipForward,   "skip-forward"};
    static constexpr IconData shuffle        {L::Shuffle,       "shuffle"};
    static constexpr IconData repeat         {L::Repeat,        "repeat"};
    static constexpr IconData radio          {L::Radio,         "radio"};
    static constexpr IconData mic            {L::Mic,           "mic"};
    static constexpr IconData compass        {L::Compass,       "compass"};
    static constexpr IconData list_music     {L::ListMusic,     "list-music"};
    static constexpr IconData lyrics         {L::Lyrics,        "lyrics"};
    static constexpr IconData mic_vocal      {L::MicVocal,      "mic-vocal"};
    static constexpr IconData loader         {L::Loader,        "loader"};
    static constexpr IconData more_horizontal{L::MoreHorizontal,"more-horizontal"};
    static constexpr IconData maximize       {L::Maximize,      "maximize"};
    static constexpr IconData minimize       {L::Minimize,      "minimize"};
    static constexpr IconData maximize_2     {L::Maximize2,     "maximize-2"};
    static constexpr IconData minimize_2     {L::Minimize2,     "minimize-2"};
    static constexpr IconData volume_x       {L::VolumeX,       "volume-x"};
    static constexpr IconData rewind         {L::Rewind,        "rewind"};
    static constexpr IconData fast_forward   {L::FastForward,   "fast-forward"};

    static constexpr std::optional<IconData> by_name(std::string_view n) noexcept {
        constexpr IconData kAll[] = {
            home, search, settings, menu, x, close, plus, minus, check,
            arrow_left, arrow_right, arrow_up, arrow_down,
            chevron_left, chevron_right, chevron_up, chevron_down,
            heart, star, bell, mail, user, users, camera, image, play, pause,
            trash, edit, share, copy, download, upload, refresh_cw,
            lock, unlock, eye, eye_off, calendar, clock, map_pin,
            folder, file, send, bookmark, info, alert_triangle,
            check_circle, x_circle, sun, moon, wifi, shopping_cart, sparkles,
            globe, timer, hourglass, rotate_ccw, flag,
            sliders, layers, shield, bluetooth, volume, palette,
            music, disc, skip_back, skip_forward, shuffle, repeat,
            radio, mic, compass, list_music, lyrics, mic_vocal, loader,
            more_horizontal, maximize, minimize, maximize_2, minimize_2, volume_x, rewind, fast_forward
        };
        for (const auto& icon : kAll) {
            if (icon.name == n) return icon;
        }
        return std::nullopt;
    }
};

// Ergonomic global value instance enabling `Icon(Icons.home)`, `Icon(Icons.search)`, etc.
inline constexpr SystemIcons Icons{};

} // namespace pixelzero
