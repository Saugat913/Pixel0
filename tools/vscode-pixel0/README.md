# Pixel0 Framework for VS Code

Flutter-style developer experience for **Pixel0** C++23 apps with zero-error `clangd` LSP setup.

## Features

- **Automatic SDK Discovery & Zero-Error `clangd` LSP**:
  - Automatically finds your Pixel0 SDK from `pixelzero` on `PATH` (`pixelzero sdk-path`), `PIXELZERO_SDK_ROOT`, or your workspace tree.
  - Generates `.clangd` with `-std=c++23` and all Pixel0 SDK include directories (`packages/*/include`, `vendor/*`, `src`) so `<pixelzero/base.hpp>` and all widgets resolve cleanly with zero red squiggles.
- **Flutter-Style Snippets**:
  - `stl`: Stateless screen builder (`Widget build_<name>_screen()`)
  - `stf`: Stateful widget with `std::shared_ptr<State>` and reactive rebuild
  - `pzapp`: Complete `ExpressiveApp` + `PIXELZERO_APP` entry point
  - `pzrouter`: Declarative `RouteTable` with typed `RouteArgs`
  - `pzscaf`, `pzsheet`, `pzlist`, `pzdrag`, `pzcol`, `pzrow`, `pzcont`, `pzbtn`, `pziconbtn`, `pzimg`, `pztext`, `pzgesture`, `pzprovider`, `pznav`, `pztoast`
- **Widget & `Icons.` Autocomplete + Hover Docs**:
  - Full completion and inline documentation for 35+ Pixel0 widgets, native utilities (`Navigator`, `Provider`, `SoftKeyboard`, `CacheManager`, `Compute`, `MediaQuery`), and Lucide `Icons.*`.
- **Wrap-With Refactorings (`Ctrl+.` / `Cmd+.`)**:
  - Place your cursor on any widget and wrap it instantly with `Padding`, `Center`, `Container`, `SafeArea`, `Expanded`, `Column`, `Row`, or `GestureDetector`.
- **Commands (`Ctrl+Shift+P`)**:
  - `Pixel0: Configure clangd & Auto-Detect SDK`
  - `Pixel0: Create New Screen (.hpp + .cpp)`
  - `Pixel0: Browse & Insert Widget`
  - `Pixel0: Regenerate Icons & Splash from app.toml`
  - `Pixel0: Show Detected SDK Path`

## Quick Install (No npm build required)

1. Install the official **clangd** extension (`llvm-vs-code-extensions.vscode-clangd`) in VS Code.
2. Copy or symlink `tools/vscode-pixel0` into your VS Code extensions folder:

**Windows (PowerShell):**
```powershell
Copy-Item -Recurse -Force tools\vscode-pixel0 "$env:USERPROFILE\.vscode\extensions\pixel0framework.pixel0-vscode-1.0.0"
```

**macOS / Linux:**
```bash
ln -s "$(pwd)/tools/vscode-pixel0" "$HOME/.vscode/extensions/pixel0framework.pixel0-vscode-1.0.0"
```

3. Reload VS Code and run `Pixel0: Configure clangd & Auto-Detect SDK` (or let it auto-configure when opening a project with `app.toml`).
