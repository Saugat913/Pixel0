#pragma once
// Vendored Lucide Icons (https://lucide.dev/) — ISC License (see vendor/lucide/LICENSE & Credits.txt)
// Canonical 24x24 viewBox stroke primitives (stroke-width: 2, round linecap & linejoin).

#include <cstdint>
#include <span>
#include <string_view>

namespace pixelzero::vendor::lucide {

enum class PrimitiveKind : uint8_t {
    Line = 0,       // (x1, y1) -> (x2, y2)
    Circle,         // center (x1, y1), radius r = x2
    RoundedRect     // top-left (x1, y1), size (x2, y2), radius = r
};

struct StrokePrimitive {
    PrimitiveKind kind = PrimitiveKind::Line;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    float r  = 0.0f;

    static constexpr StrokePrimitive line(float ax, float ay, float bx, float by) noexcept {
        return {PrimitiveKind::Line, ax, ay, bx, by, 0.0f};
    }
    static constexpr StrokePrimitive circle(float cx, float cy, float radius) noexcept {
        return {PrimitiveKind::Circle, cx, cy, radius, 0.0f, radius};
    }
    static constexpr StrokePrimitive rect(float x, float y, float w, float h, float rx = 2.0f) noexcept {
        return {PrimitiveKind::RoundedRect, x, y, w, h, rx};
    }
};

enum class LucideId : uint16_t {
    None = 0,
    Home,
    Search,
    Settings,
    Menu,
    X,
    Plus,
    Minus,
    Check,
    ArrowLeft,
    ArrowRight,
    ArrowUp,
    ArrowDown,
    ChevronLeft,
    ChevronRight,
    ChevronUp,
    ChevronDown,
    Heart,
    Star,
    Bell,
    Mail,
    User,
    Users,
    Camera,
    Image,
    Play,
    Pause,
    Trash,
    Edit,
    Share,
    Copy,
    Download,
    Upload,
    RefreshCw,
    Lock,
    Unlock,
    Eye,
    EyeOff,
    Calendar,
    Clock,
    MapPin,
    Folder,
    File,
    Send,
    Bookmark,
    Info,
    AlertTriangle,
    CheckCircle,
    XCircle,
    Sun,
    Moon,
    Wifi,
    ShoppingCart,
    Sparkles,
    Globe,
    Timer,
    Hourglass,
    RotateCcw,
    Flag,
    Sliders,
    Layers,
    Shield,
    Bluetooth,
    Volume2,
    Palette,
    Music,
    Disc,
    SkipBack,
    SkipForward,
    Shuffle,
    Repeat,
    Radio,
    Mic,
    Compass,
    ListMusic,
    Lyrics,
    MicVocal,
    Loader,
    MoreHorizontal,
    Maximize,
    Minimize,
    Maximize2,
    Minimize2,
    VolumeX,
    Rewind,
    FastForward,
    Count
};

inline std::span<const StrokePrimitive> get_primitives(LucideId id) noexcept {
    using P = StrokePrimitive;

    static constexpr P kHome[] = {
        P::line(3, 10, 12, 3), P::line(12, 3, 21, 10),
        P::line(5, 8.5f, 5, 20), P::line(19, 8.5f, 19, 20),
        P::line(5, 20, 19, 20),
        P::line(9, 20, 9, 13), P::line(9, 13, 15, 13), P::line(15, 13, 15, 20)
    };
    static constexpr P kSearch[] = {
        P::circle(11, 11, 8),
        P::line(21, 21, 16.65f, 16.65f)
    };
    // Lucide settings-2 (clean two-slider icon, unmistakable at 16-24px)
    static constexpr P kSettings[] = {
        P::circle(7, 7, 3),
        P::line(10, 7, 20, 7),
        P::line(4, 17, 14, 17),
        P::circle(17, 17, 3)
    };
    static constexpr P kMenu[] = {
        P::line(4, 6, 20, 6), P::line(4, 12, 20, 12), P::line(4, 18, 20, 18)
    };
    static constexpr P kX[] = {
        P::line(18, 6, 6, 18), P::line(6, 6, 18, 18)
    };
    static constexpr P kPlus[] = {
        P::line(5, 12, 19, 12), P::line(12, 5, 12, 19)
    };
    static constexpr P kMinus[] = {
        P::line(5, 12, 19, 12)
    };
    static constexpr P kCheck[] = {
        P::line(4, 12, 9, 17), P::line(9, 17, 20, 6)
    };
    static constexpr P kArrowLeft[] = {
        P::line(19, 12, 5, 12), P::line(12, 19, 5, 12), P::line(5, 12, 12, 5)
    };
    static constexpr P kArrowRight[] = {
        P::line(5, 12, 19, 12), P::line(12, 5, 19, 12), P::line(19, 12, 12, 19)
    };
    static constexpr P kArrowUp[] = {
        P::line(12, 19, 12, 5), P::line(5, 12, 12, 5), P::line(12, 5, 19, 12)
    };
    static constexpr P kArrowDown[] = {
        P::line(12, 5, 12, 19), P::line(5, 12, 12, 19), P::line(12, 19, 19, 12)
    };
    static constexpr P kChevronLeft[] = {
        P::line(15, 18, 9, 12), P::line(9, 12, 15, 6)
    };
    static constexpr P kChevronRight[] = {
        P::line(9, 18, 15, 12), P::line(15, 12, 9, 6)
    };
    static constexpr P kChevronUp[] = {
        P::line(18, 15, 12, 9), P::line(12, 9, 6, 15)
    };
    static constexpr P kChevronDown[] = {
        P::line(6, 9, 12, 15), P::line(12, 15, 18, 9)
    };
    static constexpr P kHeart[] = {
        P::line(12, 20, 4, 12), P::line(4, 12, 4, 8), P::line(4, 8, 7.5f, 5),
        P::line(7.5f, 5, 12, 8), P::line(12, 8, 16.5f, 5), P::line(16.5f, 5, 20, 8),
        P::line(20, 8, 20, 12), P::line(20, 12, 12, 20)
    };
    static constexpr P kStar[] = {
        P::line(12, 2, 15, 8.5f), P::line(15, 8.5f, 22, 9.3f),
        P::line(22, 9.3f, 17, 14), P::line(17, 14, 18.2f, 21),
        P::line(18.2f, 21, 12, 17.7f), P::line(12, 17.7f, 5.8f, 21),
        P::line(5.8f, 21, 7, 14), P::line(7, 14, 2, 9.3f),
        P::line(2, 9.3f, 9, 8.5f), P::line(9, 8.5f, 12, 2)
    };
    static constexpr P kBell[] = {
        P::line(6, 17, 6, 10), P::line(6, 10, 12, 4), P::line(12, 4, 18, 10),
        P::line(18, 10, 18, 17), P::line(4, 17, 20, 17), P::line(10, 20, 14, 20)
    };
    static constexpr P kMail[] = {
        P::rect(2, 4, 20, 16, 2),
        P::line(2, 7, 12, 13), P::line(12, 13, 22, 7)
    };
    static constexpr P kUser[] = {
        P::circle(12, 8, 4),
        P::line(5, 20, 7, 16), P::line(7, 16, 17, 16), P::line(17, 16, 19, 20)
    };
    static constexpr P kUsers[] = {
        P::circle(9, 8, 3.5f), P::circle(17, 9, 2.5f),
        P::line(3, 20, 5, 16), P::line(5, 16, 13, 16), P::line(13, 16, 15, 20),
        P::line(15, 16, 19, 16), P::line(19, 16, 21, 20)
    };
    static constexpr P kCamera[] = {
        P::rect(2, 7, 20, 13, 2),
        P::line(7, 7, 9, 4), P::line(9, 4, 15, 4), P::line(15, 4, 17, 7),
        P::circle(12, 13.5f, 3.5f)
    };
    static constexpr P kImage[] = {
        P::rect(3, 3, 18, 18, 2),
        P::circle(9, 9, 2),
        P::line(21, 15, 16, 10), P::line(16, 10, 5, 21)
    };
    static constexpr P kPlay[] = {
        // Lucide rounded play triangle
        P::line(6.5f, 5.8f, 6.5f, 18.2f),
        P::line(6.5f, 5.8f, 7.4f, 4.7f), P::line(7.4f, 4.7f, 8.8f, 5.1f),
        P::line(8.8f, 5.1f, 18.4f, 10.7f),
        P::line(18.4f, 10.7f, 19.2f, 12.0f), P::line(19.2f, 12.0f, 18.4f, 13.3f),
        P::line(18.4f, 13.3f, 8.8f, 18.9f),
        P::line(8.8f, 18.9f, 7.4f, 19.3f), P::line(7.4f, 19.3f, 6.5f, 18.2f)
    };
    static constexpr P kPause[] = {
        P::rect(6.5f, 4.5f, 3.8f, 15.0f, 1.9f), P::rect(13.7f, 4.5f, 3.8f, 15.0f, 1.9f)
    };
    static constexpr P kTrash[] = {
        P::line(3, 6, 21, 6), P::line(8, 6, 9, 3), P::line(9, 3, 15, 3), P::line(15, 3, 16, 6),
        P::line(5, 6, 6, 20), P::line(6, 20, 18, 20), P::line(18, 20, 19, 6),
        P::line(10, 11, 10, 17), P::line(14, 11, 14, 17)
    };
    static constexpr P kEdit[] = {
        P::line(4, 20, 8, 19), P::line(8, 19, 19, 8), P::line(19, 8, 16, 5),
        P::line(16, 5, 5, 16), P::line(5, 16, 4, 20)
    };
    static constexpr P kShare[] = {
        P::circle(18, 5, 3), P::circle(6, 12, 3), P::circle(18, 19, 3),
        P::line(8.6f, 13.5f, 15.4f, 17.5f), P::line(15.4f, 6.5f, 8.6f, 10.5f)
    };
    static constexpr P kCopy[] = {
        P::rect(8, 8, 14, 14, 2),
        P::line(4, 16, 4, 4), P::line(4, 4, 16, 4)
    };
    static constexpr P kDownload[] = {
        P::line(12, 3, 12, 15), P::line(7, 10, 12, 15), P::line(12, 15, 17, 10),
        P::line(4, 17, 4, 20), P::line(4, 20, 20, 20), P::line(20, 20, 20, 17)
    };
    static constexpr P kUpload[] = {
        P::line(12, 15, 12, 3), P::line(7, 8, 12, 3), P::line(12, 3, 17, 8),
        P::line(4, 17, 4, 20), P::line(4, 20, 20, 20), P::line(20, 20, 20, 17)
    };
    static constexpr P kRefreshCw[] = {
        P::circle(12, 12, 7.5f),
        P::line(19, 4, 19, 9), P::line(14, 9, 19, 9)
    };
    static constexpr P kLock[] = {
        P::rect(4, 11, 16, 10, 2),
        P::line(8, 11, 8, 7), P::line(8, 7, 12, 4), P::line(12, 4, 16, 7), P::line(16, 7, 16, 11)
    };
    static constexpr P kUnlock[] = {
        P::rect(4, 11, 16, 10, 2),
        P::line(8, 11, 8, 7), P::line(8, 7, 12, 4), P::line(12, 4, 16, 6)
    };
    static constexpr P kEye[] = {
        P::line(2, 12, 7, 7), P::line(7, 7, 17, 7), P::line(17, 7, 22, 12),
        P::line(22, 12, 17, 17), P::line(17, 17, 7, 17), P::line(7, 17, 2, 12),
        P::circle(12, 12, 3)
    };
    static constexpr P kEyeOff[] = {
        P::line(2, 12, 7, 7), P::line(7, 7, 17, 7), P::line(17, 7, 22, 12),
        P::line(22, 12, 17, 17), P::line(17, 17, 7, 17), P::line(7, 17, 2, 12),
        P::line(3, 3, 21, 21)
    };
    static constexpr P kCalendar[] = {
        P::rect(3, 4, 18, 18, 2),
        P::line(8, 2, 8, 6), P::line(16, 2, 16, 6), P::line(3, 10, 21, 10)
    };
    static constexpr P kClock[] = {
        P::circle(12, 12, 10),
        P::line(12, 6, 12, 12), P::line(12, 12, 16, 14)
    };
    static constexpr P kMapPin[] = {
        P::circle(12, 10, 3),
        P::line(12, 22, 6, 13), P::line(6, 13, 6, 9), P::line(6, 9, 12, 3),
        P::line(12, 3, 18, 9), P::line(18, 9, 18, 13), P::line(18, 13, 12, 22)
    };
    static constexpr P kFolder[] = {
        P::line(3, 6, 10, 6), P::line(10, 6, 12, 9), P::line(12, 9, 21, 9),
        P::line(21, 9, 21, 19), P::line(21, 19, 3, 19), P::line(3, 19, 3, 6)
    };
    static constexpr P kFile[] = {
        P::line(6, 2, 14, 2), P::line(14, 2, 19, 7), P::line(19, 7, 19, 22),
        P::line(19, 22, 6, 22), P::line(6, 22, 6, 2),
        P::line(14, 2, 14, 7), P::line(14, 7, 19, 7)
    };
    static constexpr P kSend[] = {
        P::line(22, 2, 11, 13), P::line(22, 2, 15, 22),
        P::line(15, 22, 11, 13), P::line(11, 13, 2, 9), P::line(2, 9, 22, 2)
    };
    static constexpr P kBookmark[] = {
        P::line(5, 3, 19, 3), P::line(19, 3, 19, 21),
        P::line(19, 21, 12, 16), P::line(12, 16, 5, 21), P::line(5, 21, 5, 3)
    };
    static constexpr P kInfo[] = {
        P::circle(12, 12, 10), P::line(12, 16, 12, 12), P::line(12, 8, 12.01f, 8)
    };
    static constexpr P kAlertTriangle[] = {
        P::line(12, 3, 22, 20), P::line(22, 20, 2, 20), P::line(2, 20, 12, 3),
        P::line(12, 9, 12, 14), P::line(12, 17, 12.01f, 17)
    };
    static constexpr P kCheckCircle[] = {
        P::circle(12, 12, 10), P::line(8, 12, 11, 15), P::line(11, 15, 16, 9)
    };
    static constexpr P kXCircle[] = {
        P::circle(12, 12, 10), P::line(15, 9, 9, 15), P::line(9, 9, 15, 15)
    };
    static constexpr P kSun[] = {
        P::circle(12, 12, 4),
        P::line(12, 2, 12, 4), P::line(12, 20, 12, 22),
        P::line(2, 12, 4, 12), P::line(20, 12, 22, 12),
        P::line(4.9f, 4.9f, 6.3f, 6.3f), P::line(17.7f, 17.7f, 19.1f, 19.1f),
        P::line(19.1f, 4.9f, 17.7f, 6.3f), P::line(6.3f, 17.7f, 4.9f, 19.1f)
    };
    static constexpr P kMoon[] = {
        P::circle(12, 12, 8),
        P::line(14, 5, 11, 10), P::line(11, 10, 14, 15), P::line(14, 15, 19, 15)
    };
    static constexpr P kWifi[] = {
        P::line(2, 9, 12, 5), P::line(12, 5, 22, 9),
        P::line(5, 13, 12, 10), P::line(12, 10, 19, 13),
        P::line(8.5f, 16.5f, 12, 15), P::line(12, 15, 15.5f, 16.5f),
        P::circle(12, 19.5f, 1)
    };
    static constexpr P kShoppingCart[] = {
        P::circle(8, 21, 1), P::circle(19, 21, 1),
        P::line(2, 3, 5, 3), P::line(5, 3, 7, 15), P::line(7, 15, 19, 15),
        P::line(19, 15, 21, 7), P::line(21, 7, 6, 7)
    };
    static constexpr P kSparkles[] = {
        P::line(12, 2, 14, 9), P::line(14, 9, 21, 11), P::line(21, 11, 14, 13),
        P::line(14, 13, 12, 20), P::line(12, 20, 10, 13), P::line(10, 13, 3, 11),
        P::line(3, 11, 10, 9), P::line(10, 9, 12, 2)
    };
    static constexpr P kGlobe[] = {
        P::circle(12, 12, 9.5f),
        P::line(2.5f, 12, 21.5f, 12),
        P::line(12, 2.5f, 9, 7), P::line(9, 7, 9, 17), P::line(9, 17, 12, 21.5f),
        P::line(12, 2.5f, 15, 7), P::line(15, 7, 15, 17), P::line(15, 17, 12, 21.5f)
    };
    static constexpr P kTimer[] = {
        P::line(10, 2, 14, 2),
        P::line(12, 14, 15.5f, 10.5f),
        P::circle(12, 14, 8)
    };
    static constexpr P kHourglass[] = {
        P::line(5, 2, 19, 2), P::line(5, 22, 19, 22),
        P::line(6, 2, 6, 7), P::line(6, 7, 12, 12), P::line(12, 12, 18, 7), P::line(18, 7, 18, 2),
        P::line(6, 22, 6, 17), P::line(6, 17, 12, 12), P::line(12, 12, 18, 17), P::line(18, 17, 18, 22)
    };
    static constexpr P kRotateCcw[] = {
        P::circle(12, 12, 7.5f),
        P::line(5, 4, 5, 9), P::line(5, 9, 10, 9)
    };
    static constexpr P kFlag[] = {
        P::line(4, 22, 4, 3),
        P::line(4, 4, 19, 4), P::line(19, 4, 16, 9), P::line(16, 9, 19, 14), P::line(19, 14, 4, 14)
    };
    static constexpr P kSliders[] = {
        P::line(4, 6, 9, 6), P::line(13, 6, 20, 6), P::circle(11, 6, 2),
        P::line(4, 12, 15, 12), P::line(19, 12, 20, 12), P::circle(17, 12, 2),
        P::line(4, 18, 7, 18), P::line(11, 18, 20, 18), P::circle(9, 18, 2)
    };
    static constexpr P kLayers[] = {
        P::line(12, 2, 2, 7), P::line(2, 7, 12, 12), P::line(12, 12, 22, 7), P::line(22, 7, 12, 2),
        P::line(2, 12, 12, 17), P::line(12, 17, 22, 12),
        P::line(2, 17, 12, 22), P::line(12, 22, 22, 17)
    };
    static constexpr P kShield[] = {
        P::line(12, 2, 4, 5.5f), P::line(4, 5.5f, 4, 11.5f), P::line(4, 11.5f, 12, 22),
        P::line(12, 22, 20, 11.5f), P::line(20, 11.5f, 20, 5.5f), P::line(20, 5.5f, 12, 2)
    };
    static constexpr P kBluetooth[] = {
        P::line(6.5f, 6.5f, 17.5f, 17.5f), P::line(17.5f, 17.5f, 12, 22), P::line(12, 22, 12, 2),
        P::line(12, 2, 17.5f, 6.5f), P::line(17.5f, 6.5f, 6.5f, 17.5f)
    };
    static constexpr P kVolume2[] = {
        P::line(11, 5, 6, 9), P::line(6, 9, 2, 9), P::line(2, 9, 2, 15), P::line(2, 15, 6, 15),
        P::line(6, 15, 11, 19), P::line(11, 19, 11, 5),
        P::line(15.5f, 8.5f, 17, 12), P::line(17, 12, 15.5f, 15.5f),
        P::line(19, 6, 21, 12), P::line(21, 12, 19, 18)
    };
    static constexpr P kPalette[] = {
        P::circle(12, 12, 9),
        P::circle(8.5f, 10, 1.3f), P::circle(12, 7.5f, 1.3f), P::circle(15.5f, 10, 1.3f), P::circle(15, 14.5f, 1.3f)
    };
    static constexpr P kMusic[] = {
        P::line(9, 18, 9, 5), P::line(9, 5, 21, 3), P::line(21, 3, 21, 16),
        P::circle(6.5f, 18, 2.5f), P::circle(18.5f, 16, 2.5f)
    };
    static constexpr P kDisc[] = {
        P::circle(12, 12, 9.5f), P::circle(12, 12, 2.8f)
    };
    static constexpr P kSkipBack[] = {
        P::line(5, 5, 5, 19),
        P::line(19, 5, 9, 12), P::line(9, 12, 19, 19), P::line(19, 19, 19, 5)
    };
    static constexpr P kSkipForward[] = {
        P::line(19, 5, 19, 19),
        P::line(5, 5, 15, 12), P::line(15, 12, 5, 19), P::line(5, 19, 5, 5)
    };
    static constexpr P kShuffle[] = {
        P::line(4, 18, 9, 18), P::line(9, 18, 15, 6), P::line(15, 6, 20, 6),
        P::line(4, 6, 9, 6), P::line(9, 6, 15, 18), P::line(15, 18, 20, 18),
        P::line(17, 3.5f, 20, 6), P::line(17, 8.5f, 20, 6),
        P::line(17, 15.5f, 20, 18), P::line(17, 20.5f, 20, 18)
    };
    static constexpr P kRepeat[] = {
        P::line(4, 11, 4, 8), P::line(4, 8, 20, 8), P::line(17, 5, 20, 8), P::line(17, 11, 20, 8),
        P::line(20, 13, 20, 16), P::line(20, 16, 4, 16), P::line(7, 13, 4, 16), P::line(7, 19, 4, 16)
    };
    static constexpr P kRadio[] = {
        P::circle(12, 12, 2.2f),
        P::circle(12, 12, 6.0f),
        P::circle(12, 12, 9.5f)
    };
    static constexpr P kMic[] = {
        P::rect(9, 3, 6, 11, 3.0f),
        P::line(5, 11, 5, 13), P::line(19, 11, 19, 13),
        P::line(5, 13, 12, 17), P::line(19, 13, 12, 17),
        P::line(12, 17, 12, 21), P::line(8, 21, 16, 21)
    };
    static constexpr P kCompass[] = {
        P::circle(12, 12, 9.5f),
        P::line(16, 8, 13.5f, 13.5f), P::line(13.5f, 13.5f, 8, 16), P::line(8, 16, 10.5f, 10.5f), P::line(10.5f, 10.5f, 16, 8)
    };
    static constexpr P kListMusic[] = {
        P::line(3, 6, 15, 6), P::line(3, 12, 11, 12), P::line(3, 18, 9, 18),
        P::line(17, 17, 17, 9), P::line(17, 9, 21, 8), P::circle(15, 17.5f, 2.0f)
    };
    static constexpr P kLyrics[] = {
        // Apple Music / Lucide MessageSquareQuote lyrics icon
        P::rect(3, 3, 18, 14, 3.0f),
        P::line(7, 17, 5, 21), P::line(5, 21, 11, 17),
        P::line(7.5f, 8.0f, 16.5f, 8.0f),
        P::line(7.5f, 12.0f, 13.5f, 12.0f)
    };
    static constexpr P kMicVocal[] = {
        // Lucide mic-vocal (tilted stage vocal microphone + flowing cord)
        P::circle(15.5f, 8.5f, 4.5f),
        P::line(11.6f, 9.6f, 4.2f, 17.0f),
        P::line(14.4f, 12.4f, 7.0f, 19.8f),
        P::line(4.2f, 17.0f, 4.4f, 18.8f),
        P::line(4.4f, 18.8f, 5.6f, 19.9f),
        P::line(5.6f, 19.9f, 7.0f, 19.8f),
        P::line(5.0f, 19.5f, 6.2f, 21.4f),
        P::line(6.2f, 21.4f, 9.5f, 20.8f),
        P::line(9.5f, 20.8f, 13.5f, 20.4f),
        P::line(13.5f, 20.4f, 16.0f, 21.8f)
    };
    static constexpr P kLoader[] = {
        // Official Lucide 8-spoke loader spinner (https://lucide.dev/icons/loader)
        P::line(12.0f, 2.0f, 12.0f, 6.0f),
        P::line(16.2f, 7.8f, 19.1f, 4.9f),
        P::line(18.0f, 12.0f, 22.0f, 12.0f),
        P::line(16.2f, 16.2f, 19.1f, 19.1f),
        P::line(12.0f, 18.0f, 12.0f, 22.0f),
        P::line(4.9f, 19.1f, 7.8f, 16.2f),
        P::line(2.0f, 12.0f, 6.0f, 12.0f),
        P::line(4.9f, 4.9f, 7.8f, 7.8f)
    };
    static constexpr P kMoreHorizontal[] = {
        P::circle(5, 12, 1.5f), P::circle(12, 12, 1.5f), P::circle(19, 12, 1.5f)
    };
    static constexpr P kMaximize[] = {
        // 4 outward corner brackets (fullscreen expand)
        P::line(4, 9, 4, 4),   P::line(4, 4, 9, 4),
        P::line(15, 4, 20, 4), P::line(20, 4, 20, 9),
        P::line(4, 15, 4, 20), P::line(4, 20, 9, 20),
        P::line(15, 20, 20, 20), P::line(20, 20, 20, 15)
    };
    static constexpr P kMinimize[] = {
        // 4 inward corner brackets (exit fullscreen)
        P::line(4, 9, 9, 9),   P::line(9, 9, 9, 4),
        P::line(15, 4, 15, 9), P::line(15, 9, 20, 9),
        P::line(4, 15, 9, 15), P::line(9, 15, 9, 20),
        P::line(15, 20, 15, 15), P::line(15, 15, 20, 15)
    };
    static constexpr P kMaximize2[] = {
        // Lucide maximize-2: diagonal outward arrows
        P::line(15, 3, 21, 3), P::line(21, 3, 21, 9), P::line(21, 3, 14, 10),
        P::line(9, 21, 3, 21), P::line(3, 21, 3, 15), P::line(3, 21, 10, 14)
    };
    static constexpr P kMinimize2[] = {
        // Lucide minimize-2: diagonal inward arrows
        P::line(14, 4, 14, 10), P::line(14, 10, 20, 10), P::line(21, 3, 14, 10),
        P::line(4, 14, 10, 14), P::line(10, 14, 10, 20), P::line(3, 21, 10, 14)
    };
    static constexpr P kVolumeX[] = {
        // Speaker cone + crisp X (muted)
        P::line(11, 5, 6, 9), P::line(6, 9, 2, 9), P::line(2, 9, 2, 15), P::line(2, 15, 6, 15),
        P::line(6, 15, 11, 19), P::line(11, 19, 11, 5),
        P::line(16, 9, 22, 15), P::line(22, 9, 16, 15)
    };
    static constexpr P kRewind[] = {
        // Double left triangles (<<)
        P::line(11, 6, 3, 12),  P::line(3, 12, 11, 18),  P::line(11, 18, 11, 6),
        P::line(21, 6, 13, 12), P::line(13, 12, 21, 18), P::line(21, 18, 21, 6)
    };
    static constexpr P kFastForward[] = {
        // Double right triangles (>>)
        P::line(3, 6, 11, 12),  P::line(11, 12, 3, 18),  P::line(3, 18, 3, 6),
        P::line(13, 6, 21, 12), P::line(21, 12, 13, 18), P::line(13, 18, 13, 6)
    };

    switch (id) {
        case LucideId::Home:          return kHome;
        case LucideId::Search:        return kSearch;
        case LucideId::Settings:      return kSettings;
        case LucideId::Menu:          return kMenu;
        case LucideId::X:             return kX;
        case LucideId::Plus:          return kPlus;
        case LucideId::Minus:         return kMinus;
        case LucideId::Check:         return kCheck;
        case LucideId::ArrowLeft:     return kArrowLeft;
        case LucideId::ArrowRight:    return kArrowRight;
        case LucideId::ArrowUp:       return kArrowUp;
        case LucideId::ArrowDown:     return kArrowDown;
        case LucideId::ChevronLeft:   return kChevronLeft;
        case LucideId::ChevronRight:  return kChevronRight;
        case LucideId::ChevronUp:     return kChevronUp;
        case LucideId::ChevronDown:   return kChevronDown;
        case LucideId::Heart:         return kHeart;
        case LucideId::Star:          return kStar;
        case LucideId::Bell:          return kBell;
        case LucideId::Mail:          return kMail;
        case LucideId::User:          return kUser;
        case LucideId::Users:         return kUsers;
        case LucideId::Camera:        return kCamera;
        case LucideId::Image:         return kImage;
        case LucideId::Play:          return kPlay;
        case LucideId::Pause:         return kPause;
        case LucideId::Trash:         return kTrash;
        case LucideId::Edit:          return kEdit;
        case LucideId::Share:         return kShare;
        case LucideId::Copy:          return kCopy;
        case LucideId::Download:      return kDownload;
        case LucideId::Upload:        return kUpload;
        case LucideId::RefreshCw:     return kRefreshCw;
        case LucideId::Lock:          return kLock;
        case LucideId::Unlock:        return kUnlock;
        case LucideId::Eye:           return kEye;
        case LucideId::EyeOff:        return kEyeOff;
        case LucideId::Calendar:      return kCalendar;
        case LucideId::Clock:         return kClock;
        case LucideId::MapPin:        return kMapPin;
        case LucideId::Folder:        return kFolder;
        case LucideId::File:          return kFile;
        case LucideId::Send:          return kSend;
        case LucideId::Bookmark:      return kBookmark;
        case LucideId::Info:          return kInfo;
        case LucideId::AlertTriangle: return kAlertTriangle;
        case LucideId::CheckCircle:   return kCheckCircle;
        case LucideId::XCircle:       return kXCircle;
        case LucideId::Sun:           return kSun;
        case LucideId::Moon:          return kMoon;
        case LucideId::Wifi:          return kWifi;
        case LucideId::ShoppingCart:  return kShoppingCart;
        case LucideId::Sparkles:      return kSparkles;
        case LucideId::Globe:         return kGlobe;
        case LucideId::Timer:         return kTimer;
        case LucideId::Hourglass:     return kHourglass;
        case LucideId::RotateCcw:     return kRotateCcw;
        case LucideId::Flag:          return kFlag;
        case LucideId::Sliders:       return kSliders;
        case LucideId::Layers:        return kLayers;
        case LucideId::Shield:        return kShield;
        case LucideId::Bluetooth:     return kBluetooth;
        case LucideId::Volume2:       return kVolume2;
        case LucideId::Palette:       return kPalette;
        case LucideId::Music:         return kMusic;
        case LucideId::Disc:          return kDisc;
        case LucideId::SkipBack:      return kSkipBack;
        case LucideId::SkipForward:   return kSkipForward;
        case LucideId::Shuffle:       return kShuffle;
        case LucideId::Repeat:        return kRepeat;
        case LucideId::Radio:         return kRadio;
        case LucideId::Mic:           return kMic;
        case LucideId::Compass:       return kCompass;
        case LucideId::ListMusic:     return kListMusic;
        case LucideId::Lyrics:         return kLyrics;
        case LucideId::MicVocal:       return kMicVocal;
        case LucideId::Loader:         return kLoader;
        case LucideId::MoreHorizontal: return kMoreHorizontal;
        case LucideId::Maximize:       return kMaximize;
        case LucideId::Minimize:       return kMinimize;
        case LucideId::Maximize2:      return kMaximize2;
        case LucideId::Minimize2:      return kMinimize2;
        case LucideId::VolumeX:        return kVolumeX;
        case LucideId::Rewind:         return kRewind;
        case LucideId::FastForward:    return kFastForward;
        default:                      return {};
    }
}

} // namespace pixelzero::vendor::lucide
