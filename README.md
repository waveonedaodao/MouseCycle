<a id="chinese"></a>

# MouseCycle 多屏鼠标切换

**用 Ctrl + 鼠标手势，在多台显示器之间快速切换光标与活动窗口。**

![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%7C%2011-0078D6?logo=windows&logoColor=white)
![Version](https://img.shields.io/badge/Version-v1.0.1-blue)

**简体中文** | [English](#english)

## 目录

- [简介](#简介)
- [功能特性](#功能特性)
- [系统要求](#系统要求)
- [快速开始](#快速开始)
- [鼠标手势](#鼠标手势)
- [托盘图标](#托盘图标)
- [设置窗口](#设置窗口)
- [开机自启动](#开机自启动)
- [配置文件](#配置文件)
- [从源码构建](#从源码构建)
- [常见问题](#常见问题)
- [English](#english)

## 简介

MouseCycle 是常驻 Windows 系统托盘的鼠标工具，用于在多台显示器之间快速切换光标和窗口。程序启动后没有主窗口，只在任务栏通知区域显示一个图标，所有操作通过 `Ctrl` + 鼠标手势完成。手势只在按住 `Ctrl` 时生效，不影响正常的鼠标点击与拖拽。

## 功能特性

- **光标跳屏**：按住 `Ctrl` 单击右键，光标跳到下一块屏幕中央。
- **组合键移窗**：按住 `Ctrl` 同时按下左右键，把当前窗口移到下一块屏幕中央。
- **滑动移窗**：按住 `Ctrl` 用右键沿设定方向滑动后松开，窗口切到上一块 / 下一块屏幕。
- **自定义屏幕顺序**：在设置窗口中调整多块屏幕的循环顺序。
- **手势独立开关**：三种手势可分别启用或停用，默认全部开启。
- **光标跟随**：移动窗口时可让鼠标一起移到窗口中心。
- **程序白名单**：前台程序命中白名单时手势不生效，鼠标操作原样透传。
- **开机自启动**：托盘菜单一键开启或关闭，支持普通权限与免 UAC 管理员两种方式。
- **按需管理员**：默认以普通权限运行，需要移动管理员窗口时再提权，平时不弹 UAC。
- **中英双语界面**：界面语言自动跟随系统（中文系统显示中文，其他显示英文），可在配置中用 `lang` 强制指定。

## 系统要求

- Windows 10 / Windows 11（64 位）
- 建议两台及以上显示器；单屏可运行但没有切换目标
- 无运行依赖，单个 exe，图标已内嵌

## 快速开始

1. 运行 `MouseCycle.exe`（可从本仓库 Releases 页面下载，或按[从源码构建](#从源码构建)自行编译）。建议放在固定位置（如 `C:\Program Files\MouseCycle\`），避免日后移动导致自启动失效。
2. 启动后托盘出现 MouseCycle 图标（Windows 11 可能在隐藏图标区 `^` 中）。
3. 双击托盘图标，或右键托盘图标 →「设置…」，打开设置窗口调整后点「保存」。
4. 程序单实例运行，重复启动会自动退出。

## 鼠标手势

| 手势 | 操作方式 | 效果 |
| --- | --- | --- |
| 光标跳屏 | 按住 `Ctrl`，右键原地单击（位移不超过 5 像素） | 光标移到**下一块**屏幕中央 |
| 组合键移窗 | 按住 `Ctrl`，左右键原地先后按下（位移不超过 5 像素） | 当前窗口移到**下一块**屏幕中央 |
| 滑动移窗 | 按住 `Ctrl` + 右键，沿设定方向滑动后松开 | 窗口按方向切到**上一块 / 下一块**屏幕 |

- 滑动移窗：左右平移时左 = 上一块、右 = 下一块；上下平移时上 = 上一块、下 = 下一块。
- 滑动距离由设置窗口中的「设定范围」决定（30–600 像素，默认 100），另一轴位移不能超过主轴的一半。
- 三种手势都需要按住 `Ctrl`；光标位于设置窗口内时手势不生效。
- 前台程序命中白名单（且已启用白名单）时，所有手势不执行。
- 切换顺序在设置窗口中设置，首尾循环。
- 组合键移窗：窗口会先还原最大化状态，移动后重新最大化；窗口大于目标屏幕时缩放到屏幕大小。

## 托盘图标

- **悬停**：显示操作提示。
- **双击**：打开设置窗口，已打开时激活到前台。
- **右键菜单**：
  - `开机自启动：…`：点击切换自启动，立即生效。
  - `设置…`：打开设置窗口。
  - `退出`：退出程序。关闭设置窗口不会退出程序。

## 设置窗口

点击「保存」后生效并关闭；点「取消」或直接关闭则丢弃改动。

### 屏幕切换顺序

- 列表显示所有屏幕，格式为 `屏幕N · 分辨率 · 主屏`。
- 选中一行后用「上移 / 下移」调整顺序，下方显示完整循环顺序。
- 该顺序同时用于光标跳屏、组合键移窗与滑动移窗。

### 光标跳转 / 移窗行为

- **启用光标跳转**、**启用组合键移窗**、**启用滑动移窗**：三个手势开关，默认勾选。
- **左右平移 / 上下平移**：滑动方向，默认左右平移。
- **设定范围（30-600 像素）**：滑动触发距离，默认 100。
- **选中则鼠标随窗口一起移动**：默认勾选，移窗后鼠标跟到窗口中心。

### 白名单功能

- **启用白名单**：默认不勾选，未勾选时列表不生效。
- 添加方式：输入进程名（如 `notepad.exe`）或完整路径后点「手动添加」；或点「浏览 exe…」选择文件。
- 选中条目后可点「移除」。匹配不区分大小写：含路径分隔符的条目按完整路径匹配，否则按进程名匹配。
- 列表与开关均需点击「保存」后生效。

### 运行权限（以管理员权限运行的程序窗口，需要本软件提权至管理员运行）

- 实时显示当前运行权限与自启动方式。
- 普通权限下点击 **以管理员运行**：弹出 UAC，确认后以管理员权限重启；若已开启自启动，会顺带迁移为免 UAC 的计划任务。
- 管理员权限下点击 **恢复普通权限**：以普通权限重启，并删除计划任务，自启动退回注册表方式。

## 开机自启动

- 通过托盘右键菜单第一项切换，立即生效。
- 普通权限下写入注册表 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`；管理员权限下（或迁移后）使用任务计划程序中的 `MouseCycle` 任务，登录时以最高权限运行。
- 移动或重命名 exe 后，自启动仍指向旧路径，请关闭后重新开启一次。

## 配置文件

配置文件与日志位于 `%APPDATA%\MouseCycle\`（通常为 `C:\Users\<用户名>\AppData\Roaming\MouseCycle\`）。

| 文件 | 说明 |
| --- | --- |
| `config.json` | 设置项；格式错误时按默认值运行 |
| `mouse_cycle.log` | 日志，默认关闭；超过 512 KB 自动轮转一份 `.1` 备份 |

配置键：

| 键 | 默认值 | 说明 |
| --- | --- | --- |
| `order` | `[]` | 屏幕切换顺序（屏幕下标），建议在设置窗口调整 |
| `cursor_follow_on_move` | `true` | 移窗时鼠标跟随到窗口中心 |
| `lang` | `"auto"` | 界面语言：`auto` 跟随系统，`zh` 中文，`en` 英文 |
| `swipe_distance` | `100` | 滑动触发距离（30–600 像素） |
| `swipe_axis` | `"horizontal"` | 滑动方向：`horizontal` 左右，`vertical` 上下 |
| `jump_enabled` | `true` | 启用光标跳屏 |
| `combo_move_enabled` | `true` | 启用组合键移窗 |
| `swipe_enabled` | `true` | 启用滑动移窗 |
| `log` | `false` | 是否输出日志 |
| `whitelist_enabled` | `false` | 启用程序白名单 |
| `whitelist` | `[]` | 白名单条目（进程名或完整路径） |

旧版本留在 exe 同目录的 `config.json` 会在首次运行时自动复制到 `%APPDATA%\MouseCycle\`（保留原件）。手动编辑前请先退出程序。

## 从源码构建

需要 [Zig](https://ziglang.org/download/)（提供 C++ 编译器）和 Python 3（把图标写入 exe 资源）：

```powershell
powershell -ExecutionPolicy Bypass -File cpp\build.ps1 -ZigExe "D:\tools\zig\zig.exe"
```

产物输出到 `dist_cpp\MouseCycle\MouseCycle.exe`。`-ZigExe` 与 `-PythonExe` 按本机路径传入，默认从 `PATH` 查找。

## 常见问题

**手势没有反应？**
确认按住 `Ctrl`、对应手势开关已勾选并保存、白名单未命中当前程序、光标不在设置窗口内。

**无法移动某个窗口？**
该窗口以管理员身份运行，请点击「以管理员运行」后在 UAC 中选「是」再试。

**滑动移窗不触发？**
检查滑动开关、滑动方向、距离是否达到设定值且不超过 600 像素、倾斜是否过大。

**改了设置没生效？**
需要点击「保存」；点「取消」或直接关闭会丢弃改动。

**开机没有自启动？**
在托盘菜单查看自启动状态；若移动过 exe，请关闭后重新开启一次。

**找不到托盘图标？**
展开任务栏隐藏图标区（`^`），或右键任务栏 →「任务栏设置」设为始终显示。

---

<a id="english"></a>

# MouseCycle — Multi-Monitor Mouse & Window Switcher

**Switch the cursor and the active window across monitors with Ctrl + mouse gestures.**

**English** | [简体中文](#chinese)

## Table of Contents

- [Overview](#overview)
- [Features](#features)
- [System Requirements](#system-requirements)
- [Quick Start](#quick-start)
- [Mouse Gestures](#mouse-gestures)
- [Tray Icon](#tray-icon)
- [Settings Window](#settings-window)
- [Start with Windows](#start-with-windows)
- [Configuration File](#configuration-file)
- [Building from Source](#building-from-source)
- [FAQ](#faq)

## Overview

MouseCycle is a tray utility for switching the cursor and windows quickly across multiple monitors on Windows. It has no main window: a tray icon appears after launch, and all actions are performed with `Ctrl` + mouse gestures. Gestures only work while `Ctrl` is held, so normal clicks and drags are unaffected.

## Features

- **Cursor jump**: hold `Ctrl` and right-click to move the cursor to the center of the next monitor.
- **Combo window move**: hold `Ctrl` and press the left and right buttons together to move the active window to the center of the next monitor.
- **Swipe window move**: hold `Ctrl`, press the right button, swipe along the configured axis, and release to move the active window to the previous / next monitor.
- **Custom screen order**: arrange the monitor cycle in the Settings window.
- **Independent gesture switches**: enable or disable each gesture separately; all enabled by default.
- **Cursor follow**: optionally move the pointer to the window center after a window move.
- **Program whitelist**: gestures are ignored while a whitelisted program is in the foreground.
- **Start with Windows**: toggle from the tray menu, with standard or UAC-free administrator startup.
- **On-demand elevation**: runs as a standard user by default; elevate only when moving administrator windows.
- **Bilingual UI (Chinese / English)**: follows the system language automatically (Chinese systems show Chinese, others English); force it with the `lang` config key.

## System Requirements

- Windows 10 / Windows 11 (64-bit)
- Two or more monitors recommended; a single monitor works without a switch target
- No runtime dependencies; a single exe with an embedded icon

## Quick Start

1. Run `MouseCycle.exe` (download from this repository's Releases page, or [build from source](#building-from-source)). Keep it in a fixed location (e.g. `C:\Program Files\MouseCycle\`) so autostart is not broken if the file moves.
2. A MouseCycle icon appears in the notification area (on Windows 11 it may be in the hidden icons area `^`).
3. Double-click the tray icon, or right-click it and choose "Settings…", adjust options, and click "Save".
4. Only one instance runs at a time; launching another copy exits automatically.

## Mouse Gestures

| Gesture | How to perform | Result |
| --- | --- | --- |
| Cursor jump | Hold `Ctrl`, right-click in place (movement within 5 px) | Cursor moves to the center of the **next** monitor |
| Combo window move | Hold `Ctrl`, press left and right buttons in place (within 5 px) | Active window moves to the center of the **next** monitor |
| Swipe window move | Hold `Ctrl` + right button, swipe along the configured axis, release | Window moves to the **previous / next** monitor by direction |

- Swipe: horizontal — left = previous, right = next; vertical — up = previous, down = next.
- Swipe distance is set by "Distance range" in Settings (30–600 px, default 100); displacement on the other axis must not exceed half of the main axis.
- All gestures require `Ctrl`; gestures are disabled while the cursor is inside the Settings window.
- While a whitelisted program is in the foreground (with the whitelist enabled), all gestures are skipped.
- The screen order is configured in Settings and wraps around.
- Combo move restores maximized windows before moving and re-maximizes them afterwards; windows larger than the target monitor are resized to fit.

## Tray Icon

- **Hover**: shows a usage hint.
- **Double-click**: opens the Settings window (activates it if already open).
- **Right-click menu**:
  - `Start with Windows: …`: toggles autostart, effective immediately.
  - `Settings…`: opens the Settings window.
  - `Exit`: quits the program. Closing the Settings window does not quit.

## Settings Window

Changes take effect and the window closes on "Save"; "Cancel" or closing discards them.

### Screen Switch Order

- Lists all monitors as `Screen N · resolution · primary`.
- Select a row and use "Move Up / Move Down" to reorder; the full cycle is shown below.
- The order applies to cursor jump, combo move, and swipe move.

### Cursor Jump / Window Move Behavior

- **Enable cursor jump**, **Enable combo move**, **Enable swipe move**: three gesture switches, all checked by default.
- **Horizontal / Vertical swipe**: swipe axis, horizontal by default.
- **Distance range (30-600 px)**: swipe trigger distance, default 100.
- **Move the cursor together with the window**: checked by default; moves the pointer to the window center after a move.

### Program Whitelist

- **Enable whitelist**: unchecked by default; the list has no effect until checked and saved.
- Add entries: type a process name (e.g. `notepad.exe`) or full path and click "Add"; or click "Browse exe…" to pick a file.
- Select an entry and click "Remove" to delete it. Matching is case-insensitive: entries containing a path separator match by full path, others by process name.
- The list and the switch take effect only after clicking "Save".

### Run Privileges (administrator windows require elevating this app to administrator)

- Shows the current run privilege and autostart method.
- Under standard privileges, click **Run as administrator**: confirm UAC to restart elevated; if autostart is on, it migrates to a UAC-free scheduled task.
- Under administrator privileges, click **Return to standard privileges**: restarts as standard, deletes the scheduled task, and reverts autostart to the registry method.

## Start with Windows

- Toggle via the first item in the tray right-click menu; effective immediately.
- Under standard privileges, writes to `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`; under administrator privileges (or after migration), uses a Task Scheduler task named `MouseCycle` that runs at logon with highest privileges.
- After moving or renaming the exe, autostart still points to the old path; turn it off and on again.

## Configuration File

Config and log live in `%APPDATA%\MouseCycle\` (usually `C:\Users\<username>\AppData\Roaming\MouseCycle\`).

| File | Description |
| --- | --- |
| `config.json` | Settings; defaults are used if the JSON is invalid |
| `mouse_cycle.log` | Log, off by default; rotates to a `.1` backup above 512 KB |

Keys:

| Key | Default | Description |
| --- | --- | --- |
| `order` | `[]` | Monitor cycle order (monitor indices); prefer adjusting in Settings |
| `cursor_follow_on_move` | `true` | Move the cursor to the window center after a window move |
| `lang` | `"auto"` | UI language: `auto` follows the system, `zh` Chinese, `en` English |
| `swipe_distance` | `100` | Swipe trigger distance (30–600 px) |
| `swipe_axis` | `"horizontal"` | Swipe axis: `horizontal` or `vertical` |
| `jump_enabled` | `true` | Enable cursor jump |
| `combo_move_enabled` | `true` | Enable combo window move |
| `swipe_enabled` | `true` | Enable swipe window move |
| `log` | `false` | Write the log file |
| `whitelist_enabled` | `false` | Enable the program whitelist |
| `whitelist` | `[]` | Whitelist entries (process names or full paths) |

A legacy `config.json` next to the exe is copied to `%APPDATA%\MouseCycle\` on first run (the original is kept). Exit the program before editing the file manually.

## Building from Source

Requires [Zig](https://ziglang.org/download/) (provides the C++ compiler) and Python 3 (to embed icon resources into the exe):

```powershell
powershell -ExecutionPolicy Bypass -File cpp\build.ps1 -ZigExe "D:\tools\zig\zig.exe"
```

The output is `dist_cpp\MouseCycle\MouseCycle.exe`. Pass `-ZigExe` and `-PythonExe` for your local paths; both default to `PATH` lookup.

## FAQ

**Gestures do nothing?**
Make sure `Ctrl` is held, the gesture switch is checked and saved, the foreground program is not whitelisted, and the cursor is not inside the Settings window.

**A window cannot be moved?**
It runs as administrator. Click "Run as administrator", confirm UAC, and try again.

**Swipe move does not trigger?**
Check the swipe switch, swipe axis, whether the distance reaches the configured value and stays within 600 px, and whether the swipe is too steep.

**Settings changes have no effect?**
Click "Save"; "Cancel" or closing the window discards changes.

**Autostart does not work after a reboot?**
Check the autostart state in the tray menu; if the exe was moved, turn it off and on again.

**Cannot find the tray icon?**
Expand the hidden icons area (`^`) of the taskbar, or right-click the taskbar → Taskbar settings to always show it.
