'use strict';

const vscode = require('vscode');
const fs = require('fs');
const path = require('path');
const { execFileSync, execSync } = require('child_process');

const catalog = require('./data/widgets.json');

const WIDGET_MAP = new Map(catalog.widgets.map((w) => [w.name, w]));

function isSdkRoot(dir) {
  if (!dir) return false;
  try {
    return fs.existsSync(path.join(dir, 'packages', 'foundation', 'CMakeLists.txt'));
  } catch {
    return false;
  }
}

function walkUpForSdk(startDir) {
  let cur = startDir;
  for (let i = 0; i < 8 && cur; i++) {
    if (isSdkRoot(cur)) return cur;
    const parent = path.dirname(cur);
    if (parent === cur) break;
    cur = parent;
  }
  return null;
}

/**
 * Resolve the Pixel0 SDK root automatically:
 * 1. Explicit `pixel0.sdkPath` setting
 * 2. `PIXELZERO_SDK_ROOT` environment variable
 * 3. `pixelzero sdk-path` via CLI on PATH
 * 4. Walking up from the CLI binary location (`where` / `which`)
 * 5. Walking up from the active workspace folder
 */
function resolveSdkRoot(workspaceDir) {
  const cfg = vscode.workspace.getConfiguration('pixel0');
  const explicitPath = (cfg.get('sdkPath') || '').trim();
  if (explicitPath && isSdkRoot(explicitPath)) {
    return path.resolve(explicitPath);
  }

  const envSdk = (process.env.PIXELZERO_SDK_ROOT || '').trim();
  if (envSdk && isSdkRoot(envSdk)) {
    return path.resolve(envSdk);
  }

  const cliBin = (cfg.get('cliPath') || 'pixelzero').trim() || 'pixelzero';

  // Try `pixelzero sdk-path` directly (works when CLI is placed anywhere in PATH)
  try {
    const out = execFileSync(cliBin, ['sdk-path'], {
      encoding: 'utf8',
      timeout: 3000,
      windowsHide: true,
    }).trim();
    if (out && isSdkRoot(out)) {
      return path.resolve(out);
    }
  } catch {
    // Fall through to PATH binary lookup
  }

  // Try locating the CLI binary on PATH and walking up parent directories
  try {
    const lookupCmd = process.platform === 'win32' ? `where ${cliBin}` : `which ${cliBin}`;
    const binPath = execSync(lookupCmd, { encoding: 'utf8', timeout: 2500, windowsHide: true })
      .split(/\r?\n/)[0]
      .trim();
    if (binPath) {
      const found = walkUpForSdk(path.dirname(fs.realpathSync(binPath)));
      if (found) return found;
    }
  } catch {
    // Fall through to workspace walk-up
  }

  if (workspaceDir) {
    const found = walkUpForSdk(workspaceDir);
    if (found) return found;
  }

  return null;
}

function toPosix(p) {
  return p.replace(/\\/g, '/');
}

function findPixel0ProjectRoot(workspaceDir) {
  if (!workspaceDir) return null;
  if (fs.existsSync(path.join(workspaceDir, 'app.toml'))) return workspaceDir;
  const exampleMusic = path.join(workspaceDir, 'examples', 'music');
  if (fs.existsSync(path.join(exampleMusic, 'app.toml'))) return workspaceDir;
  return workspaceDir;
}

/**
 * Write a clean `.clangd` configuration with all Pixel0 SDK include paths so
 * clangd provides full C++23 IntelliSense with zero include-path errors.
 */
async function configureClangd(workspaceDir, silent = false) {
  if (!workspaceDir) {
    if (!silent) vscode.window.showWarningMessage('Pixel0: Open a folder or workspace first.');
    return false;
  }

  const sdkRoot = resolveSdkRoot(workspaceDir);
  if (!sdkRoot) {
    if (!silent) {
      const pick = await vscode.window.showWarningMessage(
        'Pixel0 SDK not found automatically. Add `pixelzero` to PATH, set PIXELZERO_SDK_ROOT, or select the SDK folder.',
        'Select SDK Folder'
      );
      if (pick === 'Select SDK Folder') {
        const picked = await vscode.window.showOpenDialog({
          canSelectFiles: false,
          canSelectFolders: true,
          canSelectMany: false,
          openLabel: 'Select Pixel0 SDK Root',
        });
        if (picked && picked[0] && isSdkRoot(picked[0].fsPath)) {
          await vscode.workspace
            .getConfiguration('pixel0')
            .update('sdkPath', picked[0].fsPath, vscode.ConfigurationTarget.Global);
          return configureClangd(workspaceDir, silent);
        }
      }
    }
    return false;
  }

  const includeDirs = [
    path.join(sdkRoot, 'packages', 'foundation', 'include'),
    path.join(sdkRoot, 'packages', 'networking', 'include'),
    path.join(sdkRoot, 'packages', 'storage', 'include'),
    path.join(sdkRoot, 'packages', 'serialization', 'include'),
    path.join(sdkRoot, 'packages', 'testing', 'include'),
    path.join(sdkRoot, 'vendor', 'lucide'),
    path.join(sdkRoot, 'vendor', 'stb'),
    path.join(sdkRoot, 'vendor', 'freetype', 'include'),
    path.join(sdkRoot, 'vendor', 'harfbuzz', 'include'),
  ];

  // Add workspace-local src and external headers if present
  const localCandidates = [
    path.join(workspaceDir, 'src'),
    path.join(workspaceDir, 'external', 'sqlite3'),
    path.join(workspaceDir, 'external', 'ytmcpp', 'ytmcpp', 'include'),
    path.join(workspaceDir, 'external', 'ytmcpp', 'ytmcpp', 'third_party'),
    path.join(workspaceDir, 'examples', 'music', 'src'),
    path.join(workspaceDir, 'examples', 'music', 'external', 'sqlite3'),
    path.join(workspaceDir, 'examples', 'music', 'external', 'ytmcpp', 'ytmcpp', 'include'),
    path.join(workspaceDir, 'examples', 'music', 'external', 'ytmcpp', 'ytmcpp', 'third_party'),
  ];
  for (const cand of localCandidates) {
    if (fs.existsSync(cand)) includeDirs.push(cand);
  }

  const lines = [
    '# Auto-generated by Pixel0 VS Code Extension for zero-error clangd IntelliSense',
    'CompileFlags:',
    '  Add:',
    '    - -std=c++23',
    '    - -DPIXELZERO_DEV_HOT_RELOAD=0',
    ...includeDirs.map((d) => `    - -I${toPosix(d)}`),
    'Diagnostics:',
    '  UnusedIncludes: None',
    '  Suppress:',
    '    - missing-designated-field-initializers',
    'InlayHints:',
    '  Designators: Yes',
    '  ParameterNames: Yes',
    '',
  ];

  const clangdPath = path.join(workspaceDir, '.clangd');
  fs.writeFileSync(clangdPath, lines.join('\n'), 'utf8');

  // Restart clangd if the clangd extension is installed
  try {
    await vscode.commands.executeCommand('clangd.restart');
  } catch {
    // clangd extension may not be installed yet
  }

  if (!silent) {
    vscode.window.showInformationMessage(`Pixel0: Configured .clangd with SDK at ${toPosix(sdkRoot)}`);
  }
  return true;
}

/**
 * Find the balanced widget call expression surrounding or starting at the current selection.
 */
function extractWidgetRange(document, range) {
  if (!range.isEmpty) return range;
  const line = document.lineAt(range.start.line);
  const text = line.text;
  const trimmed = text.trim();
  if (!trimmed) return null;

  // Find start of widget identifier on the current line
  const match = /^(\s*)([A-Z][A-Za-z0-9_]*\s*\()/.exec(text);
  if (!match) return null;

  const startOffset = document.offsetAt(new vscode.Position(range.start.line, match[1].length));
  const fullText = document.getText();
  let depth = 0;
  let inString = false;
  let escaped = false;

  for (let i = startOffset; i < fullText.length; i++) {
    const ch = fullText[i];
    if (inString) {
      if (escaped) escaped = false;
      else if (ch === '\\') escaped = true;
      else if (ch === '"') inString = false;
      continue;
    }
    if (ch === '"') {
      inString = true;
    } else if (ch === '(') {
      depth++;
    } else if (ch === ')') {
      depth--;
      if (depth === 0) {
        return new vscode.Range(document.positionAt(startOffset), document.positionAt(i + 1));
      }
    }
  }
  return null;
}

function indentBlock(text, extraIndent) {
  return text
    .split(/\r?\n/)
    .map((line) => (line.trim().length ? extraIndent + line : line))
    .join('\n');
}

function makeWrapAction(title, document, targetRange, wrapperFn) {
  const action = new vscode.CodeAction(title, vscode.CodeActionKind.RefactorRewrite);
  const expr = document.getText(targetRange);
  const baseIndent = document.lineAt(targetRange.start.line).text.match(/^\s*/)[0];
  const edit = new vscode.WorkspaceEdit();
  edit.replace(document.uri, targetRange, wrapperFn(expr, baseIndent));
  action.edit = edit;
  return action;
}

/**
 * @param {vscode.ExtensionContext} context
 */
function activate(context) {
  const workspaceDir = vscode.workspace.workspaceFolders?.[0]?.uri.fsPath || null;

  // Status bar item
  const statusBar = vscode.window.createStatusBarItem(vscode.StatusBarAlignment.Right, 100);
  statusBar.command = 'pixel0.showWidgetCatalog';
  const refreshStatusBar = () => {
    const sdk = resolveSdkRoot(workspaceDir);
    if (sdk) {
      statusBar.text = '$(sparkle) Pixel0 SDK';
      statusBar.tooltip = `Pixel0 SDK detected at ${toPosix(sdk)}\nClick to browse widgets or run Pixel0 commands`;
    } else {
      statusBar.text = '$(warning) Pixel0: Setup SDK';
      statusBar.tooltip = 'Click to configure Pixel0 SDK & clangd paths';
      statusBar.command = 'pixel0.configureLsp';
    }
    statusBar.show();
  };
  refreshStatusBar();
  context.subscriptions.push(statusBar);

  // Auto-configure .clangd on workspace open if enabled and in a Pixel0 project
  const cfg = vscode.workspace.getConfiguration('pixel0');
  if (cfg.get('autoConfigureClangd', true) && workspaceDir) {
    const isPixel0Workspace =
      fs.existsSync(path.join(workspaceDir, 'app.toml')) ||
      isSdkRoot(workspaceDir);
    const hasClangd = fs.existsSync(path.join(workspaceDir, '.clangd'));
    if (isPixel0Workspace && !hasClangd) {
      configureClangd(workspaceDir, true).then(refreshStatusBar);
    }
  }

  // 1. Completion provider for Pixel0 widgets & Icons.*
  const completionProvider = vscode.languages.registerCompletionItemProvider(
    [{ language: 'cpp' }, { language: 'c' }],
    {
      provideCompletionItems(document, position) {
        const linePrefix = document.lineAt(position).text.slice(0, position.character);

        // Icons.<lucide_icon> completion
        if (/\bIcons\.\w*$/.test(linePrefix)) {
          return catalog.icons.map((iconName) => {
            const item = new vscode.CompletionItem(iconName, vscode.CompletionItemKind.Constant);
            item.detail = 'Pixel0 Lucide Vector Icon';
            item.documentation = new vscode.MarkdownString(`GPU vector icon \`Icons.${iconName}\``);
            return item;
          });
        }

        // Widget & utility completions
        return catalog.widgets.map((w) => {
          const item = new vscode.CompletionItem(w.name, vscode.CompletionItemKind.Constructor);
          item.detail = `Pixel0 ${w.category} | ${w.signature}`;
          item.insertText = new vscode.SnippetString(w.snippet);
          const md = new vscode.MarkdownString();
          md.appendCodeblock(w.signature, 'cpp');
          md.appendMarkdown(`\n${w.description}\n\n`);
          if (w.props && w.props.length) {
            md.appendMarkdown(`**Properties:** ${w.props.map((p) => `\`${p}\``).join(', ')}`);
          }
          item.documentation = md;
          return item;
        });
      },
    },
    '.'
  );
  context.subscriptions.push(completionProvider);

  // 2. Hover documentation provider for all Pixel0 widgets & utilities
  const hoverProvider = vscode.languages.registerHoverProvider(
    [{ language: 'cpp' }, { language: 'c' }],
    {
      provideHover(document, position) {
        const wordRange = document.getWordRangeAtPosition(position);
        if (!wordRange) return null;
        const word = document.getText(wordRange);
        const w = WIDGET_MAP.get(word);
        if (!w) return null;

        const md = new vscode.MarkdownString();
        md.appendMarkdown(`### Pixel0 ${w.category}: \`${w.name}\`\n`);
        md.appendCodeblock(w.signature, 'cpp');
        md.appendMarkdown(`\n${w.description}\n\n`);
        if (w.props && w.props.length) {
          md.appendMarkdown(`**Props:** ${w.props.map((p) => `\`${p}\``).join(', ')}`);
        }
        return new vscode.Hover(md, wordRange);
      },
    }
  );
  context.subscriptions.push(hoverProvider);

  // 3. Flutter-style "Wrap with ..." Code Actions (Ctrl+.)
  const codeActionProvider = vscode.languages.registerCodeActionsProvider(
    [{ language: 'cpp' }],
    {
      provideCodeActions(document, range) {
        const target = extractWidgetRange(document, range);
        if (!target) return [];

        return [
          makeWrapAction('Pixel0: Wrap with Padding', document, target, (expr, ind) =>
            `Padding({\n${ind}    .padding = EdgeInsets::all(16.0f),\n${ind}    .children = {\n${indentBlock(expr, ind + '        ')}\n${ind}    }\n${ind}})`
          ),
          makeWrapAction('Pixel0: Wrap with Center', document, target, (expr, ind) =>
            `Center(\n${indentBlock(expr, ind + '    ')}\n${ind})`
          ),
          makeWrapAction('Pixel0: Wrap with Container', document, target, (expr, ind) =>
            `Container({\n${ind}    .padding = EdgeInsets::all(14.0f),\n${ind}    .corner_radius = 14.0f,\n${ind}    .color = Color::from_rgb(0x18181C),\n${ind}    .children = {\n${indentBlock(expr, ind + '        ')}\n${ind}    }\n${ind}})`
          ),
          makeWrapAction('Pixel0: Wrap with SafeArea', document, target, (expr, ind) =>
            `SafeArea(\n${indentBlock(expr, ind + '    ')}\n${ind})`
          ),
          makeWrapAction('Pixel0: Wrap with Expanded', document, target, (expr, ind) =>
            `Expanded({\n${ind}    .flex = 1.0f,\n${ind}    .children = {\n${indentBlock(expr, ind + '        ')}\n${ind}    }\n${ind}})`
          ),
          makeWrapAction('Pixel0: Wrap with Column', document, target, (expr, ind) =>
            `Column({\n${ind}    .gap = 10.0f,\n${ind}    .children = {\n${indentBlock(expr, ind + '        ')}\n${ind}    }\n${ind}})`
          ),
          makeWrapAction('Pixel0: Wrap with Row', document, target, (expr, ind) =>
            `Row({\n${ind}    .gap = 10.0f,\n${ind}    .cross_axis = CrossAxisAlignment::Center,\n${ind}    .children = {\n${indentBlock(expr, ind + '        ')}\n${ind}    }\n${ind}})`
          ),
          makeWrapAction('Pixel0: Wrap with GestureDetector', document, target, (expr, ind) =>
            `GestureDetector(\n${ind}    GestureCallbacks{.on_tap = []() {}},\n${indentBlock(expr, ind + '    ')}\n${ind})`
          ),
        ];
      },
    },
    { providedCodeActionKinds: [vscode.CodeActionKind.RefactorRewrite] }
  );
  context.subscriptions.push(codeActionProvider);

  // 4. Commands
  context.subscriptions.push(
    vscode.commands.registerCommand('pixel0.configureLsp', async () => {
      await configureClangd(workspaceDir, false);
      refreshStatusBar();
    })
  );

  context.subscriptions.push(
    vscode.commands.registerCommand('pixel0.showSdkPath', () => {
      const sdk = resolveSdkRoot(workspaceDir);
      if (sdk) {
        vscode.window.showInformationMessage(`Pixel0 SDK Path: ${toPosix(sdk)}`);
      } else {
        vscode.window.showWarningMessage(
          'Pixel0 SDK path not detected. Place `pixelzero` in PATH or set `pixel0.sdkPath`.'
        );
      }
    })
  );

  context.subscriptions.push(
    vscode.commands.registerCommand('pixel0.showWidgetCatalog', async () => {
      const picks = catalog.widgets.map((w) => ({
        label: `$(symbol-class) ${w.name}`,
        description: w.category,
        detail: w.description,
        widget: w,
      }));
      const selected = await vscode.window.showQuickPick(picks, {
        placeHolder: 'Search Pixel0 widgets & utilities (press Enter to insert at cursor)',
        matchOnDescription: true,
        matchOnDetail: true,
      });
      if (selected && vscode.window.activeTextEditor) {
        await vscode.window.activeTextEditor.insertSnippet(
          new vscode.SnippetString(selected.widget.snippet)
        );
      }
    })
  );

  context.subscriptions.push(
    vscode.commands.registerCommand('pixel0.createScreen', async () => {
      if (!workspaceDir) {
        vscode.window.showWarningMessage('Open a Pixel0 workspace first.');
        return;
      }
      const rawName = await vscode.window.showInputBox({
        prompt: 'Enter new screen name (e.g. profile, settings, checkout)',
        placeHolder: 'profile',
      });
      if (!rawName) return;
      const slug = rawName.trim().toLowerCase().replace(/[^a-z0-9_]/g, '_');
      const title = slug
        .split('_')
        .filter(Boolean)
        .map((s) => s[0].toUpperCase() + s.slice(1))
        .join(' ');

      const dir = path.join(workspaceDir, 'src', 'features', slug);
      fs.mkdirSync(dir, { recursive: true });

      const hppPath = path.join(dir, `${slug}_screen.hpp`);
      const cppPath = path.join(dir, `${slug}_screen.cpp`);

      if (!fs.existsSync(hppPath)) {
        fs.writeFileSync(
          hppPath,
          `#pragma once\n#include <pixelzero/base.hpp>\n\npixelzero::Widget build_${slug}_screen();\n`,
          'utf8'
        );
      }
      if (!fs.existsSync(cppPath)) {
        fs.writeFileSync(
          cppPath,
          `#include "${slug}_screen.hpp"\n\nusing namespace pixelzero;\n\nWidget build_${slug}_screen() {\n    return SafeArea(\n        Scaffold({\n            .background_color = Color::from_rgb(0x0B0B0D),\n            .body = Padding({\n                .padding = EdgeInsets::all(16.0f),\n                .children = {\n                    Column({\n                        .gap = 12.0f,\n                        .cross_axis = CrossAxisAlignment::Stretch,\n                        .children = {\n                            Row({\n                                .gap = 10.0f,\n                                .cross_axis = CrossAxisAlignment::Center,\n                                .children = {\n                                    IconButton({\n                                        .icon = Icons.chevron_left,\n                                        .width = 38.0f,\n                                        .height = 38.0f,\n                                        .color = Color{255, 255, 255, 18},\n                                        .text_color = Color::from_rgb(0xFFFFFF),\n                                        .on_tap = []() { Navigator::pop(); }\n                                    }),\n                                    Text("${title}", {\n                                        .font_size = 22.0f,\n                                        .weight = FontWeight::Bold,\n                                        .color = Color::from_rgb(0xFFFFFF)\n                                    })\n                                }\n                            })\n                        }\n                    })\n                }\n            })\n        })\n    );\n}\n`,
          'utf8'
        );
      }

      const doc = await vscode.workspace.openTextDocument(cppPath);
      await vscode.window.showTextDocument(doc);
      vscode.window.showInformationMessage(`Created ${slug}_screen.hpp and ${slug}_screen.cpp`);
    })
  );

  context.subscriptions.push(
    vscode.commands.registerCommand('pixel0.optimizeIcons', async () => {
      const proj = findPixel0ProjectRoot(workspaceDir);
      const sdk = resolveSdkRoot(workspaceDir);
      if (!proj || !sdk) {
        vscode.window.showWarningMessage('Could not locate Pixel0 SDK or project root.');
        return;
      }
      const script = path.join(sdk, 'tools', 'cli', 'icon_optimizer.py');
      const logo = path.join(proj, 'logo.png');
      if (!fs.existsSync(script) || !fs.existsSync(logo)) {
        vscode.window.showWarningMessage('Expected logo.png in project root and tools/cli/icon_optimizer.py in SDK.');
        return;
      }
      const term = vscode.window.createTerminal('Pixel0 Icons');
      term.show();
      term.sendText(`python "${script}" --source "${logo}" --project "${proj}" --splash-bg "#000000"`);
    })
  );
}

function deactivate() {}

module.exports = { activate, deactivate };
