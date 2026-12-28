<p align="center">
  <img src="logo.png" alt="Pixel0 Logo" width="112" />
</p>

<h1 align="center">Pixel0</h1>

<p align="center">
  <strong>An experimental native C/C++ cross-platform UI framework powered by Vulkan and Metal.</strong><br/>
  Declarative UI, full-stack C/C++ architecture, and adaptive platform support from a single codebase, built for native performance and a minimal footprint across Android, iOS, Windows, macOS, and Linux.
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Status-Experimental%20%2F%20Early%20Dev-orange?style=flat-square" alt="Experimental" />
  <img src="https://img.shields.io/badge/C%2B%2B-23-00599C?style=flat-square&logo=cplusplus" alt="C++23" />
  <img src="https://img.shields.io/badge/Android-Vulkan-3DDC84?style=flat-square&logo=android" alt="Android Vulkan" />
  <img src="https://img.shields.io/badge/iOS%20%26%20macOS-Metal-000000?style=flat-square&logo=apple" alt="Apple Metal" />
  <img src="https://img.shields.io/badge/Windows%20%26%20Linux-Vulkan%20%2B%20GLFW-0078D6?style=flat-square&logo=vulkan" alt="Desktop Vulkan" />
  <img src="https://img.shields.io/badge/License-MIT-blue?style=flat-square" alt="MIT License" />
</p>

> [!WARNING]
> **Experimental / Early Development**: Pixel0 is currently in active early development. APIs, rendering internals, and platform backends may evolve quickly. We welcome testing, feedback, bug reports, and pull requests from the community.

---

## Platform Support

One shared C++23 application codebase compiles natively across all five targets:

| Platform | Windowing / Host | GPU Renderer | Status |
| :--- | :--- | :--- | :--- |
| **Android** | `ANativeActivity` + `AChoreographer` | Vulkan (16 KB pages) | Active |
| **iOS** | `UIKit` + `MTKView` / `CADisplayLink` | Metal | Active |
| **Windows** | GLFW + Win32 (Per-Monitor V2 DPI) | Vulkan + WASAPI | Active |
| **macOS** | GLFW + Cocoa (`CAMetalLayer`) | Metal | Experimental |
| **Linux** | GLFW + X11 / Wayland | Vulkan | Experimental |

---

## Why Pixel0?

- **Full-Stack C/C++ with Zero Runtime Overhead**: No garbage collector, no scripting VM, and no language-bridge serialization. Application logic, declarative UI, layout, and GPU draw commands compile directly to native machine code with a minimal memory and binary footprint.
- **VSync-Locked Adaptive Pacing**: Uses `AChoreographer` on Android, `CADisplayLink` on iOS, and VSync + idle-frame dirty gating on desktop (0% GPU burn when static, smooth 60 to 120+ Hz animation ramp on interaction).
- **Retained-Mode Layout & Smooth Input**:
  - O(N) keyed reconciliation and origin-only `shift_subtree()` scroll translation without full-list relayout.
  - Automatic `Stack` Z-index hit-test occlusion for modals, sheets, and overlays.
  - Responsive `MediaQuery` breakpoints (`Phone`, `Tablet`, `Desktop`), `ListViewBuilder` virtualization, `DraggableList` spring reordering, two-way Pull-to-Refresh, and smooth exponential desktop wheel scrolling.
- **Crisp GPU Rendering & Typography**:
  - Full GPU mipmap chains with trilinear filtering for razor-sharp logos and thumbnails at any scale.
  - Embedded **Google Sans** shaped via **HarfBuzz + FreeType** with 1:1 physical-pixel snapping and live OS DPI scale switching, plus native complex-script fallback.
- **Built-In Desktop Window Chrome & System Tray**:
  - Declarative `DesktopWindowOptions` right inside `ExpressiveApp` (`width`, `height`, `min/max`, `fullscreen`, `resizable`, `minimize_on_close`, `minimize_to_tray_on_close`, `minimize_to_tray_on_minimize`).
  - Built-in macOS-style traffic-light custom title bar (left on macOS, right on Windows/Linux) with hover symbols, hand cursor, native OS drag, double-click maximize, and custom title/icon support.
  - Native system tray with right-click context menus (`Shell_NotifyIconW` on Windows, `NSStatusItem` on macOS).
- **5 Native Module Suites**:
  - **Device**: `Camera`, `Microphone`, `AudioPlayer` (with live output-device switching and volume), `Location`, `Notifications`, `Vibration`, `Sensors`.
  - **Storage & Files**: Per-app persistent `FileSystem`, `SecureStorage` (DPAPI / Keychain / Keystore), `Preferences`, `FilePicker`, `MediaPicker`, `Clipboard`.
  - **OS Integration**: `Permissions`, `AppLifecycle`, `DeviceInfo`, `NetworkConnectivity`, `UrlLauncher`, `Share`, `DeepLinks`, `AppInfo`, `SystemTheme`.
  - **Networking**: `HttpClient`, `WebSocket`, `DownloadManager`, `UploadManager`.
  - **Connectivity & Hardware**: `Nfc`, `WiFi`, `Bluetooth` (Classic + BLE GATT), `Mdns`.

---

## Pixel0 Tech Demo

Want to see what full cross-platform apps built with Pixel0 look like? Check out our official Pixel0 tech demos:

### [Pixel0Music](https://github.com/sudarshan0sharma/Pixel0Music)
- **Repository**: [github.com/sudarshan0sharma/Pixel0Music](https://github.com/sudarshan0sharma/Pixel0Music)
- **What it showcases**: One shared C++23 media application running natively on Android (Vulkan), iOS (Metal), Windows (Vulkan + WASAPI), macOS (Metal + AVFoundation), and Linux (Vulkan) with a sub-10 MB footprint, custom traffic-light desktop chrome, native system tray menu, live audio output device switching, synchronized lyrics, and a local SQLite3 library.

### [Infinity](https://github.com/sudarshan0sharma/Infinity)
- **Repository**: [github.com/sudarshan0sharma/Infinity](https://github.com/sudarshan0sharma/Infinity)
- **What it showcases**: Zero-cloud local network file sharing across Windows, macOS, Linux, Android, and iOS from one C++23 codebase (~2.3 MB on macOS/iOS, ~6.7 MB on Windows/Android), featuring multi-NIC LAN discovery, parallel multi-stream TCP transfers, Group Sharing lobby & fan-out, native OS Share Sheets (Windows 11 Share Target, macOS Share Extension, iOS Document Types, Android `ACTION_SEND`), drag-and-drop, and UUID device trust.

---

## Quick Start

### 1. Application Entry (`src/main.cpp`)

```cpp
#include "screens/home_screen.hpp"
#include <pixelzero/base.hpp>

using namespace pixelzero;

ExpressiveApp create_app() {
    return ExpressiveApp{
        .title = "Hello Pixel0",
        .theme = ExpressiveTheme::dark(),
        .window = DesktopWindowOptions{
            .width = 1200,
            .height = 760,
            .min_width = 420,
            .min_height = 560,
            .title_bar = TitleBarStyle::CustomDefault,
            .title_bar_title = "Hello Pixel0",
            .minimize_to_tray_on_close = false,
            .enable_system_tray = true
        },
        .initial_route = "/",
        .routes = {
            {"/", [](const RouteArgs&) { return build_home_screen(); }}
        },
        .builder = [](Widget active_screen) {
            return Scaffold({
                .body = std::move(active_screen),
                .background_color = Color::from_rgb(0x121214)
            });
        }
    };
}

PIXELZERO_RUN_APP(create_app)
```

### 2. Declarative Screen (`src/screens/home_screen.hpp`)

```cpp
#pragma once
#include <pixelzero/base.hpp>

inline pixelzero::Widget build_home_screen() {
    using namespace pixelzero;
    return SafeArea(
        Center(Column({
            .gap = 14.0f,
            .cross_axis = CrossAxisAlignment::Center,
            .children = {
                Icon(Icons.sparkles, {.size = 36.0f, .color = Color::from_rgb(0x1ED760)}),
                Text("Hello, Pixel0!", {.font_size = 28.0f, .weight = FontWeight::Bold}),
                Text("Native C++23 across Mobile & Desktop.", {.font_size = 15.0f, .color = Color::from_rgb(0xA7A7AE)}),
                Button({
                    .label = "Show Toast",
                    .height = 44.0f,
                    .corner_radius = 22.0f,
                    .color = Color::from_rgb(0x1ED760),
                    .text_color = Color::from_rgb(0x000000),
                    .on_tap = []() { showToast("Running natively!", Icons.check, Color::from_rgb(0x1ED760)); }
                })
            }
        }))
    );
}
```

### 3. Build & Run Unit Tests

```bash
# Configure and run desktop platform & foundation unit tests
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target test_m7_desktop_platform
./build/tests/test_m7_desktop_platform
```

### 4. CLI & VS Code Extension

- **CLI (`tools/cli`)**: Scaffold projects, run on Android/iOS/Desktop, sync `app.toml` versions (`version_sync.py`), and generate multi-platform app icons (`icon_optimizer.py`).
- **VS Code Extension (`tools/vscode-pixel0`)**: Provides `stl`/`stf`/widget snippets and automatic `clangd` LSP configuration.

---

## Contributing & Feedback

Pixel0 is in early development and community feedback helps shape it directly.

- **Report a Bug or Known Issue**: Open a GitHub Issue using the prefix **`issue/<short-title>`** (example: `issue/wayland-clipboard-paste`). Include your OS, GPU, and reproduction steps.
- **Propose a Feature or Improvement**: Open a GitHub Issue using the prefix **`feature/<short-title>`** (example: `feature/linux-tray-statusnotifier`).
- **Submit a Pull Request**: If you know a fix or built a new capability, open a PR using **`fix/<short-title>`** or **`feature/<short-title>`** for both your branch name and PR title (example: `fix/vulkan-swapchain-resize`).

---

## License

Pixel0 is released under the [MIT License](LICENSE).
