# -*- coding: utf-8 -*-
"""
mouse_cycle.py
按住 Ctrl + 鼠标右键，松开时把光标按屏幕顺序跳到下一块屏幕中央。
按住 Ctrl + 鼠标左键 + 右键同时按下，把当前前台窗口移到下一块屏幕中央。
纯 ctypes 实现，无需第三方依赖。

设计要点（对应源码审查修复）：
- WH_MOUSE_LL 回调只做手势识别并 PostMessage 投递，实际跳屏/移窗在主线程执行，
  避免回调内枚举显示器/写日志超过 LowLevelHooksTimeout 被系统静默卸载。
- 手势用显式状态机跟踪左右键 DOWN/UP：纯 Ctrl+右键在“松开时”跳屏；
  左右键同时按下只触发一次移窗，且不受按下顺序影响、不误触点击。
- 日志由后台线程 + 队列异步落盘，带大小上限与单备份轮转，默认关闭。
- 单实例 Mutex、DPI 感知、托盘双击打开设置、退出时释放自建图标。
- 默认以普通用户权限运行，不请求管理员、开机自启动不弹 UAC；仅当需要移动
  “以管理员身份运行”的窗口时，在设置窗口点“以管理员运行（免重复 UAC）”。
  该按钮在已开启自启动时，会把自启动迁移为任务计划程序的最高权限任务，
  以后开机静默管理员、不再弹 UAC；点“恢复普通权限”则删任务、退回 Run 键。
  重启自身时按 PyInstaller 要求重置 onefile 运行环境，避免旧 _MEI 临时目录
  被新实例占用；降权优先复制 explorer.exe 的标准用户令牌，失败时回退到
  一次性 LIMITED 计划任务，确保真正回到普通权限。

- 任务栏通知区（托盘）图标，右键菜单：开机自启动 / 设置… / 退出。
- 设置窗口：
  * 光标是否随窗口一起移动到新屏幕（cursor_follow_on_move）。
  * 按 Windows 显示设置里的屏幕编号（\\.\\DISPLAYn）列出屏幕，
    用上移/下移调整切换顺序，保存后立即生效。
- 开机自启动双载体：普通权限用 HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run；
  管理员免 UAC 用任务计划程序（登录触发 + HIGHEST），由 _autostart_mode() 判别。
- 程序白名单：焦点在名单内程序时，跳屏与移窗两个手势都完全放行（不吞鼠标消息、
  不执行动作）；支持按进程名（notepad.exe）或完整路径匹配，按前台窗口句柄缓存
  进程路径，保证钩子回调轻量。

config.json 示例：
{
  "order": [0, 1, 2],
  "cursor_follow_on_move": true,
  "log": false,
  "whitelist_enabled": false,
  "whitelist": ["notepad.exe"]
}
order 中的数字是“按位置排序后的屏幕下标”（从 0 开始），代表循环顺序。
"""

import ctypes
from ctypes import wintypes
import json
import os
import queue
import re
import shutil
import subprocess
import sys
import threading
import time
import winreg

# ---------- 类型与常量 ----------
LRESULT = getattr(wintypes, "LRESULT", ctypes.c_ssize_t)
ATOM = getattr(wintypes, "ATOM", ctypes.c_ushort)
ULONG_PTR = ctypes.c_size_t
HHOOK = ctypes.c_void_p
HCURSOR = getattr(wintypes, "HCURSOR", ctypes.c_void_p)

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
shell32 = ctypes.WinDLL("shell32", use_last_error=True)
advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
comdlg32 = ctypes.WinDLL("comdlg32", use_last_error=True)

WH_MOUSE_LL = 14
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_LBUTTONDBLCLK = 0x0203
WM_RBUTTONDOWN = 0x0204
WM_RBUTTONUP = 0x0205
WM_COMMAND = 0x0111
WM_CLOSE = 0x0010
WM_DESTROY = 0x0002
WM_SETTEXT = 0x000C
WM_SETFONT = 0x0030
WM_NULL = 0x0000
VK_LBUTTON = 0x01
VK_RBUTTON = 0x02
VK_CONTROL = 0x11
PM_REMOVE = 0x0001

MONITOR_DEFAULTTONEAREST = 2
MONITORINFOF_PRIMARY = 0x00000001
SW_RESTORE = 9
SW_MAXIMIZE = 3
SW_SHOW = 5
SWP_NOZORDER = 0x0004
SWP_NOACTIVATE = 0x0010
CREATE_NO_WINDOW = 0x08000000   # schtasks 子进程不弹命令行窗口

MB_OK = 0x00000000
MB_ICONINFORMATION = 0x00000040
MB_ICONWARNING = 0x00000030

WS_CHILD = 0x40000000
WS_VISIBLE = 0x10000000
WS_BORDER = 0x00800000
WS_VSCROLL = 0x00200000
WS_TABSTOP = 0x00010000
WS_CAPTION = 0x00C00000
WS_SYSMENU = 0x00080000
BS_PUSHBUTTON = 0x00000000
BS_AUTOCHECKBOX = 0x00000003
LBS_NOTIFY = 0x0001
SS_LEFT = 0x00000000
BM_GETCHECK = 0x00F0
BM_SETCHECK = 0x00F1
LB_ADDSTRING = 0x0180
LB_INSERTSTRING = 0x0181
LB_DELETESTRING = 0x0182
LB_RESETCONTENT = 0x0184
LB_GETCOUNT = 0x018B
LB_GETCURSEL = 0x0188
LB_SETCURSEL = 0x0186
LB_SETITEMDATA = 0x0191
LB_GETITEMDATA = 0x0199
BST_UNCHECKED = 0x0000
BST_CHECKED = 0x0001
DEFAULT_GUI_FONT = 17
COLOR_BTNFACE = 15
WS_CLIPCHILDREN = 0x02000000
ERROR_CLASS_ALREADY_EXISTS = 1410
ERROR_ALREADY_EXISTS = 183

IDC_FOLLOW = 1001
IDC_LIST = 1002
IDC_UP = 1003
IDC_DOWN = 1004
IDC_SAVE = 1005
IDC_CANCEL = 1006
IDC_ORDER_TEXT = 1007
IDC_WL_ENABLE = 1008
IDC_WL_EDIT = 1009
IDC_WL_ADD = 1010
IDC_WL_PICK = 1011
IDC_WL_LIST = 1012
IDC_WL_REMOVE = 1013
IDC_WL_BROWSE = 1014
IDC_ADMIN_STATUS = 1015
IDC_ELEVATE = 1016
IDC_AUTOSTART_STATUS = 1018    # 自启动方式文字（只读）

WM_APP = 0x8000
TRAY_MSG = WM_APP + 1
ACTION_JUMP_MSG = WM_APP + 2   # 主线程执行：光标跳下一屏
ACTION_MOVE_MSG = WM_APP + 3   # 主线程执行：活动窗口移到下一屏

NIM_ADD = 0x00000000
NIM_DELETE = 0x00000002
NIF_MESSAGE = 0x00000001
NIF_ICON = 0x00000002
NIF_TIP = 0x00000004

MF_STRING = 0x00000000
MF_SEPARATOR = 0x00000800
TPM_LEFTALIGN = 0x00000000
TPM_RIGHTBUTTON = 0x00000002
TPM_RETURNCMD = 0x0100

IMAGE_ICON = 1
LR_LOADFROMFILE = 0x0010
IDI_APPLICATION = 32512
WS_POPUP = 0x80000000
ES_AUTOHSCROLL = 0x00000080
WM_GETTEXT = 0x000D
WM_SETICON = 0x0080
ICON_SMALL = 0
ICON_BIG = 1
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000

# 通用文件对话框（浏览选择 exe）
OFN_EXPLORER = 0x00080000
OFN_FILEMUSTEXIST = 0x00001000
OFN_PATHMUSTEXIST = 0x00000800
OFN_HIDEREADONLY = 0x00000004
OFN_NOCHANGEDIR = 0x00000008
OFN_ENABLESIZING = 0x00800000

APP_VERSION = "3.5.2"
RUN_KEY = r"Software\Microsoft\Windows\CurrentVersion\Run"
RUN_NAME = "MouseCycle"
TASK_NAME = "MouseCycle"                       # 免 UAC 自启动任务
DROP_TASK_NAME = "MouseCycleDrop"              # 降权时的一次性 LIMITED 任务
MUTEX_NAME = r"Local\MouseCycle_SingleInstance"

# 提权/降权重启意图：命令行参数为主，环境变量仅为兼容旧启动路径保留
ARG_TAKEOVER = "--mousecycle-takeover"
ARG_SETUP_TASK = "--mousecycle-setup-task"
ENV_TAKEOVER = "MOUSECYCLE_TAKEOVER"
ENV_SETUP_TASK = "MOUSECYCLE_SETUP_TASK"

# PyInstaller onefile 重启自身时必须重置运行环境，否则新进程会复用旧 _MEI 目录
PYI_RESET_ENV = "PYINSTALLER_RESET_ENVIRONMENT"
PYI_PRIVATE_ENV = (
    "_PYI_ARCHIVE_FILE",
    "_PYI_APPLICATION_HOME_DIR",
    "_PYI_PARENT_PROCESS_LEVEL",
    "_PYI_SPLASH_IPC",
    "_MEIPASS",
    "_MEIPASS2",
)
_TRAY_CLASS_NAME = "MouseCycleTrayWindow"
_SETTINGS_CLASS_NAME = "MouseCycleSettingsWindow"

if getattr(sys, "frozen", False):
    # PyInstaller 打包后，配置和日志放到 exe 所在目录
    _APP_DIR = os.path.dirname(os.path.abspath(sys.executable))
else:
    _APP_DIR = os.path.dirname(os.path.abspath(__file__))
_CONFIG_PATH = os.path.join(_APP_DIR, "config.json")
_LOG_PATH = os.path.join(_APP_DIR, "mouse_cycle.log")
_LOG_MAX_BYTES = 512 * 1024

_ORDER = None
_LOG_ENABLED = False          # 审查建议：默认关闭日志
_CURSOR_FOLLOW = True
_WHITELIST_ENABLED = False
_WHITELIST = []               # 条目为小写字符串：进程名 或 完整路径
_hook_handle = None
_hook_proc = None
_mutex_handle = None
_running = True
_tray_hwnd = None
_tray_nid = None
_tray_proc = None
_tray_hicon = None
_tray_icon_owned = False
_settings_proc = None
_settings_class_registered = False
_settings_hwnd = None
_settings_order = []
_settings_monitors = []
_settings_whitelist = []
_settings_capture_exe = ""    # 打开设置前抓取的前台程序完整路径
_settings_hicon = None        # 设置窗口标题栏鼠标图标
_settings_icon_owned = False

# 重启后的新实例意图（由命令行参数或兼容环境变量解析）
_pending_takeover = False
_pending_setup_task = False

# 模态 UI（文件浏览对话框）显示期间，钩子完全放行，避免误触手势
_UI_MODAL = False

# 白名单前台进程缓存（按 HWND 缓存，避免钩子回调里重复查进程）
_fg_hwnd_cache = None
_fg_path_cache = ""
_fg_name_cache = ""
_last_app_exe = ""            # 最近一个非本程序的前台进程完整路径

# 手势状态机（只跟踪按下时处于 Ctrl 状态的按键）
_gesture_active = False
_left_down = False
_right_down = False
_left_swallow = False          # 左键抬起是否需要吞掉（组合键时为真）
_combo_triggered = False       # 本次手势是否已触发过移窗

# 异步日志
_log_queue = queue.Queue()
_log_thread = None


class POINT(ctypes.Structure):
    _fields_ = [("x", wintypes.LONG), ("y", wintypes.LONG)]


class RECT(ctypes.Structure):
    _fields_ = [
        ("left", wintypes.LONG),
        ("top", wintypes.LONG),
        ("right", wintypes.LONG),
        ("bottom", wintypes.LONG),
    ]


class MSLLHOOKSTRUCT(ctypes.Structure):
    _fields_ = [
        ("pt", POINT),
        ("mouseData", wintypes.DWORD),
        ("flags", wintypes.DWORD),
        ("time", wintypes.DWORD),
        ("dwExtraInfo", ULONG_PTR),
    ]


class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_byte * 8),
    ]


class MONITORINFOEXW(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.DWORD),
        ("rcMonitor", RECT),
        ("rcWork", RECT),
        ("dwFlags", wintypes.DWORD),
        ("szDevice", wintypes.WCHAR * 32),
    ]


class NOTIFYICONDATAW(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.DWORD),
        ("hWnd", wintypes.HWND),
        ("uID", wintypes.UINT),
        ("uFlags", wintypes.UINT),
        ("uCallbackMessage", wintypes.UINT),
        ("hIcon", wintypes.HICON),
        ("szTip", wintypes.WCHAR * 128),
        ("dwState", wintypes.DWORD),
        ("dwStateMask", wintypes.DWORD),
        ("szInfo", wintypes.WCHAR * 256),
        ("uTimeoutOrVersion", wintypes.UINT),
        ("szInfoTitle", wintypes.WCHAR * 64),
        ("dwInfoFlags", wintypes.DWORD),
        ("guidItem", GUID),
        ("hBalloonIcon", wintypes.HICON),
    ]


class OPENFILENAMEW(ctypes.Structure):
    _fields_ = [
        ("lStructSize", wintypes.DWORD),
        ("hwndOwner", wintypes.HWND),
        ("hInstance", wintypes.HINSTANCE),
        ("lpstrFilter", wintypes.LPCWSTR),
        ("lpstrCustomFilter", wintypes.LPWSTR),
        ("nMaxCustFilter", wintypes.DWORD),
        ("nFilterIndex", wintypes.DWORD),
        ("lpstrFile", wintypes.LPWSTR),
        ("nMaxFile", wintypes.DWORD),
        ("lpstrFileTitle", wintypes.LPWSTR),
        ("nMaxFileTitle", wintypes.DWORD),
        ("lpstrInitialDir", wintypes.LPCWSTR),
        ("lpstrTitle", wintypes.LPCWSTR),
        ("Flags", wintypes.DWORD),
        ("nFileOffset", wintypes.WORD),
        ("nFileExtension", wintypes.WORD),
        ("lpstrDefExt", wintypes.LPCWSTR),
        ("lCustData", wintypes.LPARAM),
        ("lpfnHook", ctypes.c_void_p),
        ("lpTemplateName", wintypes.LPCWSTR),
        ("pvReserved", ctypes.c_void_p),
        ("dwReserved", wintypes.DWORD),
        ("FlagsEx", wintypes.DWORD),
    ]


WNDPROC = ctypes.WINFUNCTYPE(
    LRESULT, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM
)


class WNDCLASSW(ctypes.Structure):
    _fields_ = [
        ("style", wintypes.UINT),
        ("lpfnWndProc", WNDPROC),
        ("cbClsExtra", ctypes.c_int),
        ("cbWndExtra", ctypes.c_int),
        ("hInstance", wintypes.HINSTANCE),
        ("hIcon", wintypes.HICON),
        ("hCursor", HCURSOR),
        ("hbrBackground", wintypes.HBRUSH),
        ("lpszMenuName", wintypes.LPCWSTR),
        ("lpszClassName", wintypes.LPCWSTR),
    ]


HOOKPROC = ctypes.WINFUNCTYPE(LRESULT, ctypes.c_int, wintypes.WPARAM, wintypes.LPARAM)
MONITORENUMPROC = ctypes.WINFUNCTYPE(
    wintypes.BOOL, wintypes.HMONITOR, wintypes.HDC, ctypes.POINTER(RECT), wintypes.LPARAM
)

# ---------- Win32 函数声明 ----------
user32.SetWindowsHookExW.argtypes = [
    ctypes.c_int, HOOKPROC, wintypes.HMODULE, wintypes.DWORD
]
user32.SetWindowsHookExW.restype = HHOOK

user32.CallNextHookEx.argtypes = [HHOOK, ctypes.c_int, wintypes.WPARAM, wintypes.LPARAM]
user32.CallNextHookEx.restype = LRESULT

user32.UnhookWindowsHookEx.argtypes = [HHOOK]
user32.UnhookWindowsHookEx.restype = wintypes.BOOL

user32.PeekMessageW.argtypes = [
    ctypes.c_void_p, wintypes.HWND, wintypes.UINT, wintypes.UINT, wintypes.UINT
]
user32.PeekMessageW.restype = wintypes.BOOL

user32.GetMessageW.argtypes = [
    ctypes.c_void_p, wintypes.HWND, wintypes.UINT, wintypes.UINT
]
user32.GetMessageW.restype = ctypes.c_int

user32.PostQuitMessage.argtypes = [ctypes.c_int]
user32.PostQuitMessage.restype = None

user32.TranslateMessage.argtypes = [ctypes.c_void_p]
user32.TranslateMessage.restype = wintypes.BOOL

user32.DispatchMessageW.argtypes = [ctypes.c_void_p]
user32.DispatchMessageW.restype = LRESULT

user32.GetAsyncKeyState.argtypes = [ctypes.c_int]
user32.GetAsyncKeyState.restype = wintypes.SHORT

user32.GetCursorPos.argtypes = [ctypes.POINTER(POINT)]
user32.GetCursorPos.restype = wintypes.BOOL

user32.SetCursorPos.argtypes = [ctypes.c_int, ctypes.c_int]
user32.SetCursorPos.restype = wintypes.BOOL

user32.EnumDisplayMonitors.argtypes = [
    wintypes.HDC, ctypes.POINTER(RECT), MONITORENUMPROC, wintypes.LPARAM
]
user32.EnumDisplayMonitors.restype = wintypes.BOOL

user32.GetMonitorInfoW.argtypes = [
    wintypes.HMONITOR, ctypes.POINTER(MONITORINFOEXW)
]
user32.GetMonitorInfoW.restype = wintypes.BOOL

user32.GetForegroundWindow.restype = wintypes.HWND

user32.GetWindowThreadProcessId.argtypes = [
    wintypes.HWND, ctypes.POINTER(wintypes.DWORD)
]
user32.GetWindowThreadProcessId.restype = wintypes.DWORD

kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE

kernel32.QueryFullProcessImageNameW.argtypes = [
    wintypes.HANDLE, wintypes.DWORD, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD)
]
kernel32.QueryFullProcessImageNameW.restype = wintypes.BOOL

user32.MonitorFromWindow.argtypes = [wintypes.HWND, wintypes.DWORD]
user32.MonitorFromWindow.restype = wintypes.HMONITOR

user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(RECT)]
user32.GetWindowRect.restype = wintypes.BOOL

user32.IsZoomed.argtypes = [wintypes.HWND]
user32.IsZoomed.restype = wintypes.BOOL

user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.ShowWindow.restype = wintypes.BOOL

user32.SetWindowPos.argtypes = [
    wintypes.HWND, wintypes.HWND,
    ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
    wintypes.UINT,
]
user32.SetWindowPos.restype = wintypes.BOOL

user32.RegisterClassW.argtypes = [ctypes.POINTER(WNDCLASSW)]
user32.RegisterClassW.restype = ATOM

user32.CreateWindowExW.argtypes = [
    wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
    ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
    wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, ctypes.c_void_p,
]
user32.CreateWindowExW.restype = wintypes.HWND

# IDI_APPLICATION 是整数资源 ID（MAKEINTRESOURCE），按指针大小整数传入
user32.LoadIconW.argtypes = [wintypes.HINSTANCE, ULONG_PTR]
user32.LoadIconW.restype = wintypes.HICON

user32.LoadImageW.argtypes = [
    wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT,
    ctypes.c_int, ctypes.c_int, wintypes.UINT,
]
user32.LoadImageW.restype = wintypes.HICON

user32.DestroyIcon.argtypes = [wintypes.HICON]
user32.DestroyIcon.restype = wintypes.BOOL

user32.DefWindowProcW.argtypes = [
    wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM
]
user32.DefWindowProcW.restype = LRESULT

user32.DestroyWindow.argtypes = [wintypes.HWND]
user32.DestroyWindow.restype = wintypes.BOOL

user32.IsWindow.argtypes = [wintypes.HWND]
user32.IsWindow.restype = wintypes.BOOL

user32.SetForegroundWindow.argtypes = [wintypes.HWND]
user32.SetForegroundWindow.restype = wintypes.BOOL

user32.GetDlgItem.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetDlgItem.restype = wintypes.HWND

comdlg32.GetOpenFileNameW.argtypes = [ctypes.POINTER(OPENFILENAMEW)]
comdlg32.GetOpenFileNameW.restype = wintypes.BOOL

gdi32.GetStockObject.argtypes = [ctypes.c_int]
gdi32.GetStockObject.restype = ULONG_PTR

user32.GetSysColorBrush.argtypes = [ctypes.c_int]
user32.GetSysColorBrush.restype = wintypes.HBRUSH

user32.GetSystemMetrics.argtypes = [ctypes.c_int]
user32.GetSystemMetrics.restype = ctypes.c_int

user32.AdjustWindowRectEx.argtypes = [
    ctypes.POINTER(RECT), wintypes.DWORD, wintypes.BOOL, wintypes.DWORD
]
user32.AdjustWindowRectEx.restype = wintypes.BOOL

user32.SendMessageW.argtypes = [
    wintypes.HWND, wintypes.UINT, wintypes.WPARAM, ctypes.c_void_p
]
user32.SendMessageW.restype = LRESULT

user32.PostMessageW.argtypes = [
    wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM
]
user32.PostMessageW.restype = wintypes.BOOL

user32.CreatePopupMenu.restype = wintypes.HMENU

user32.AppendMenuW.argtypes = [
    wintypes.HMENU, wintypes.UINT, ULONG_PTR, wintypes.LPCWSTR
]
user32.AppendMenuW.restype = wintypes.BOOL

user32.TrackPopupMenuEx.argtypes = [
    wintypes.HMENU, wintypes.UINT, ctypes.c_int, ctypes.c_int,
    wintypes.HWND, ctypes.c_void_p,
]
user32.TrackPopupMenuEx.restype = wintypes.BOOL

user32.DestroyMenu.argtypes = [wintypes.HMENU]
user32.DestroyMenu.restype = wintypes.BOOL

shell32.Shell_NotifyIconW.argtypes = [
    wintypes.DWORD, ctypes.POINTER(NOTIFYICONDATAW)
]
shell32.Shell_NotifyIconW.restype = wintypes.BOOL

shell32.IsUserAnAdmin.argtypes = []
shell32.IsUserAnAdmin.restype = wintypes.BOOL

shell32.ShellExecuteW.argtypes = [
    wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR,
    wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_int,
]
shell32.ShellExecuteW.restype = ctypes.c_void_p

user32.MessageBoxW.argtypes = [
    wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.UINT
]
user32.MessageBoxW.restype = ctypes.c_int

kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
kernel32.GetModuleHandleW.restype = wintypes.HMODULE

kernel32.CreateMutexW.argtypes = [ctypes.c_void_p, wintypes.BOOL, wintypes.LPCWSTR]
kernel32.CreateMutexW.restype = wintypes.HANDLE

kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.CloseHandle.restype = wintypes.BOOL


# 用于从 explorer.exe 复制标准用户令牌，真正降权启动新实例
class LUID(ctypes.Structure):
    _fields_ = [("LowPart", wintypes.DWORD), ("HighPart", wintypes.LONG)]


class LUID_AND_ATTRIBUTES(ctypes.Structure):
    _fields_ = [("Luid", LUID), ("Attributes", wintypes.DWORD)]


class TOKEN_PRIVILEGES(ctypes.Structure):
    _fields_ = [
        ("PrivilegeCount", wintypes.DWORD),
        ("Privileges", LUID_AND_ATTRIBUTES * 1),
    ]


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [
        ("dwSize", wintypes.DWORD),
        ("cntUsage", wintypes.DWORD),
        ("th32ProcessID", wintypes.DWORD),
        ("th32DefaultHeapID", ULONG_PTR),
        ("th32ModuleID", wintypes.DWORD),
        ("cntThreads", wintypes.DWORD),
        ("th32ParentProcessID", wintypes.DWORD),
        ("pcPriClassBase", wintypes.LONG),
        ("dwFlags", wintypes.DWORD),
        ("szExeFile", wintypes.WCHAR * 260),
    ]


class STARTUPINFOW(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("lpReserved", wintypes.LPCWSTR),
        ("lpDesktop", wintypes.LPCWSTR),
        ("lpTitle", wintypes.LPCWSTR),
        ("dwX", wintypes.DWORD),
        ("dwY", wintypes.DWORD),
        ("dwXSize", wintypes.DWORD),
        ("dwYSize", wintypes.DWORD),
        ("dwXCountChars", wintypes.DWORD),
        ("dwYCountChars", wintypes.DWORD),
        ("dwFillAttribute", wintypes.DWORD),
        ("dwFlags", wintypes.DWORD),
        ("wShowWindow", ctypes.c_ushort),
        ("cbReserved2", ctypes.c_ushort),
        ("lpReserved2", ctypes.POINTER(ctypes.c_byte)),
        ("hStdInput", wintypes.HANDLE),
        ("hStdOutput", wintypes.HANDLE),
        ("hStdError", wintypes.HANDLE),
    ]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("hProcess", wintypes.HANDLE),
        ("hThread", wintypes.HANDLE),
        ("dwProcessId", wintypes.DWORD),
        ("dwThreadId", wintypes.DWORD),
    ]


kernel32.GetCurrentProcess.argtypes = []
kernel32.GetCurrentProcess.restype = wintypes.HANDLE
kernel32.SetProcessWorkingSetSize.argtypes = [
    wintypes.HANDLE, ctypes.c_size_t, ctypes.c_size_t
]
kernel32.SetProcessWorkingSetSize.restype = wintypes.BOOL
kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
kernel32.Process32FirstW.argtypes = [
    wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)
]
kernel32.Process32FirstW.restype = wintypes.BOOL
kernel32.Process32NextW.argtypes = [
    wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)
]
kernel32.Process32NextW.restype = wintypes.BOOL

advapi32.OpenProcessToken.argtypes = [
    wintypes.HANDLE, wintypes.DWORD, ctypes.POINTER(wintypes.HANDLE)
]
advapi32.OpenProcessToken.restype = wintypes.BOOL
advapi32.DuplicateTokenEx.argtypes = [
    wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p,
    ctypes.c_int, ctypes.c_int, ctypes.POINTER(wintypes.HANDLE),
]
advapi32.DuplicateTokenEx.restype = wintypes.BOOL
advapi32.LookupPrivilegeValueW.argtypes = [
    wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.POINTER(LUID)
]
advapi32.LookupPrivilegeValueW.restype = wintypes.BOOL
advapi32.AdjustTokenPrivileges.argtypes = [
    wintypes.HANDLE, wintypes.BOOL, ctypes.POINTER(TOKEN_PRIVILEGES),
    wintypes.DWORD, ctypes.c_void_p, ctypes.c_void_p,
]
advapi32.AdjustTokenPrivileges.restype = wintypes.BOOL
advapi32.CreateProcessWithTokenW.argtypes = [
    wintypes.HANDLE, wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPWSTR,
    wintypes.DWORD, wintypes.LPWSTR, wintypes.LPCWSTR,
    ctypes.POINTER(STARTUPINFOW), ctypes.POINTER(PROCESS_INFORMATION),
]
advapi32.CreateProcessWithTokenW.restype = wintypes.BOOL

# DPI 感知：老系统可能没有 SetProcessDpiAwarenessContext，取不到就跳过
try:
    user32.SetProcessDpiAwarenessContext.argtypes = [ctypes.c_void_p]
    user32.SetProcessDpiAwarenessContext.restype = wintypes.BOOL
except Exception:
    pass
try:
    user32.SetProcessDPIAware.argtypes = []
    user32.SetProcessDPIAware.restype = wintypes.BOOL
except Exception:
    pass


# ---------- 基础辅助函数 ----------
def _say(msg):
    try:
        if sys.stdout:
            print(msg)
    except Exception:
        pass


def _log_writer():
    """后台线程：从队列取日志行，落盘并在超限时做单备份轮转。"""
    while True:
        line = _log_queue.get()
        if line is None:
            break
        try:
            try:
                if os.path.exists(_LOG_PATH) and os.path.getsize(_LOG_PATH) >= _LOG_MAX_BYTES:
                    backup = _LOG_PATH + ".1"
                    try:
                        if os.path.exists(backup):
                            os.remove(backup)
                        os.replace(_LOG_PATH, backup)
                    except OSError:
                        pass
            except OSError:
                pass
            with open(_LOG_PATH, "a", encoding="utf-8") as f:
                f.write(line)
        except Exception:
            pass


def _start_log_thread():
    global _log_thread
    if _log_thread is None:
        _log_thread = threading.Thread(
            target=_log_writer, daemon=True, name="MouseCycleLog"
        )
        _log_thread.start()


def _stop_log_thread():
    try:
        _log_queue.put(None)
    except Exception:
        pass


def _trim_working_set():
    """空闲时回收工作集：不改变私有提交内存，只把驻留页换出，降低任务管理器可见占用。"""
    try:
        kernel32.SetProcessWorkingSetSize(
            kernel32.GetCurrentProcess(), ctypes.c_size_t(-1), ctypes.c_size_t(-1)
        )
    except Exception:
        pass


def _log(msg):
    """异步入队，绝不在鼠标钩子里同步写盘。"""
    if not _LOG_ENABLED:
        return
    try:
        if _log_thread is None:
            _start_log_thread()
        _log_queue.put_nowait(time.strftime("%Y-%m-%d %H:%M:%S") + " " + msg + "\n")
    except Exception:
        pass


def _normalize_whitelist(items):
    """规范化白名单条目：去空白、小写、正斜杠统一为反斜杠、去重。"""
    result = []
    seen = set()
    if isinstance(items, list):
        for x in items:
            if not isinstance(x, str):
                continue
            s = x.strip().replace("/", "\\").lower().strip('"')
            if s and s not in seen:
                seen.add(s)
                result.append(s)
    return result


def _load_config():
    global _ORDER, _LOG_ENABLED, _CURSOR_FOLLOW, _WHITELIST_ENABLED, _WHITELIST
    _ORDER = None
    _LOG_ENABLED = False
    _CURSOR_FOLLOW = True
    _WHITELIST_ENABLED = False
    _WHITELIST = []
    try:
        with open(_CONFIG_PATH, "r", encoding="utf-8") as f:
            cfg = json.load(f)
        _LOG_ENABLED = bool(cfg.get("log", False))
        order = cfg.get("order")
        if (isinstance(order, list) and order
                and all(type(x) is int for x in order)):
            _ORDER = order
        if "cursor_follow_on_move" in cfg:
            _CURSOR_FOLLOW = bool(cfg["cursor_follow_on_move"])
        _WHITELIST_ENABLED = bool(cfg.get("whitelist_enabled", False))
        _WHITELIST = _normalize_whitelist(cfg.get("whitelist"))
    except FileNotFoundError:
        pass
    except Exception as exc:
        _log("config load failed: %r" % exc)


def _save_config():
    cfg = {
        "order": _ORDER or [],
        "cursor_follow_on_move": bool(_CURSOR_FOLLOW),
        "log": bool(_LOG_ENABLED),
        "whitelist_enabled": bool(_WHITELIST_ENABLED),
        "whitelist": list(_WHITELIST),
    }
    try:
        with open(_CONFIG_PATH, "w", encoding="utf-8") as f:
            json.dump(cfg, f, ensure_ascii=False, indent=2)
        _log("config saved: %r" % cfg)
        return True
    except Exception as exc:
        _log("config save failed: %r" % exc)
        return False


def _normalize_order(order, count):
    """过滤掉越界/重复项，并补齐缺失下标，得到长度为 count 的排列。"""
    result = []
    seen = set()
    if isinstance(order, list):
        for x in order:
            if type(x) is int and 0 <= x < count and x not in seen:
                seen.add(x)
                result.append(x)
    for i in range(count):
        if i not in seen:
            result.append(i)
    return result


def _get_monitors():
    """返回按左上角坐标排序的显示器：(hmonitor, left, top, right, bottom)。"""
    monitors = []

    def _enum(hmonitor, hdc, lprc, lparam):
        r = lprc.contents
        monitors.append((hmonitor, r.left, r.top, r.right, r.bottom))
        return True

    cb = MONITORENUMPROC(_enum)
    user32.EnumDisplayMonitors(None, None, cb, 0)
    monitors.sort(key=lambda m: (m[1], m[2]))
    return monitors


def _screen_number(hmonitor):
    """返回 (Windows 显示编号, 是否主屏)；编号来自 \\.\\DISPLAYn。"""
    info = MONITORINFOEXW()
    info.cbSize = ctypes.sizeof(MONITORINFOEXW)
    num = None
    primary = False
    try:
        if user32.GetMonitorInfoW(hmonitor, ctypes.byref(info)):
            primary = bool(info.dwFlags & MONITORINFOF_PRIMARY)
            m = re.search(r"DISPLAY(\d+)", info.szDevice or "")
            if m:
                num = int(m.group(1))
    except Exception as exc:
        _log("GetMonitorInfoW failed: %r" % exc)
    return num, primary


def _next_index(cur_idx, count):
    order = _normalize_order(_ORDER, count)
    if cur_idx not in order:
        return order[0] if order else 0
    pos = order.index(cur_idx)
    return order[(pos + 1) % count]


def _is_ctrl_down():
    return bool(user32.GetAsyncKeyState(VK_CONTROL) & 0x8000)


# ---------- 程序白名单 ----------
def _refresh_foreground_process():
    """按前台窗口句柄缓存其进程完整路径与文件名；句柄未变则不查进程。

    只做 GetForegroundWindow + 句柄比较，绝大多数鼠标事件不会触发 OpenProcess，
    因此放在鼠标钩子里也足够轻量。
    """
    global _fg_hwnd_cache, _fg_path_cache, _fg_name_cache, _last_app_exe

    hwnd = user32.GetForegroundWindow()
    if not hwnd:
        _fg_hwnd_cache = None
        _fg_path_cache = ""
        _fg_name_cache = ""
        return "", ""

    if hwnd == _fg_hwnd_cache:
        return _fg_path_cache, _fg_name_cache

    path = ""
    name = ""
    cur_pid = 0
    try:
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        cur_pid = pid.value
        if cur_pid:
            hproc = kernel32.OpenProcess(
                PROCESS_QUERY_LIMITED_INFORMATION, False, cur_pid
            )
            if hproc:
                try:
                    buf = ctypes.create_unicode_buffer(1024)
                    size = wintypes.DWORD(1024)
                    if kernel32.QueryFullProcessImageNameW(
                        hproc, 0, buf, ctypes.byref(size)
                    ):
                        path = buf.value
                        name = os.path.basename(path).lower()
                finally:
                    kernel32.CloseHandle(hproc)
    except Exception as exc:
        _log("query foreground process failed: %r" % exc)

    _fg_hwnd_cache = hwnd
    _fg_path_cache = path.lower().replace("/", "\\")
    _fg_name_cache = name

    # 记录最近一个“可用的目标程序”，供设置窗口“添加当前程序”使用。
    # 关键点：托盘图标属于 explorer.exe 的任务栏，点托盘菜单/设置窗口时前台
    # 会短暂切到 explorer.exe 或本程序；若不排除，一键添加永远拿到 explorer.exe。
    skip_names = {
        "mousecycle.exe", "python.exe", "pythonw.exe", "explorer.exe",
        os.path.basename(sys.executable).lower(),
    }
    if path and cur_pid != os.getpid() and name not in skip_names:
        if _last_app_exe != _fg_path_cache:
            _log("last app captured: %s" % _fg_path_cache)
        _last_app_exe = _fg_path_cache
    return _fg_path_cache, _fg_name_cache


def _foreground_blocked():
    """前台程序是否命中白名单；读缓存，不在这里查进程。"""
    if not _WHITELIST_ENABLED or not _WHITELIST:
        return False
    path, name = _fg_path_cache, _fg_name_cache
    if not path and not name:
        return False
    for entry in _WHITELIST:
        if "\\" in entry:
            if path == entry:
                return True
        elif name == entry:
            return True
    return False


def _capture_foreground_exe():
    """把最近一个非本程序的前台进程路径冻结为“一键添加”候选。

    用 _last_app_exe 而不是当前前台：因为点托盘菜单时前台已切到本程序窗口，
    当前前台是 MouseCycle 自身，用户想要的是打开菜单之前所在的程序。
    """
    global _settings_capture_exe
    # 先刷新一次，确保包含用户刚离开的那个程序
    _refresh_foreground_process()
    _settings_capture_exe = _last_app_exe
    return _settings_capture_exe


def _browse_exe_path(hwnd):
    """弹出系统“打开”对话框，让用户浏览选择一个 exe 文件。取消返回空串。"""
    global _UI_MODAL
    ofn = OPENFILENAMEW()
    ofn.lStructSize = ctypes.sizeof(OPENFILENAMEW)
    ofn.hwndOwner = hwnd
    ofn.lpstrFilter = (
        "可执行文件 (*.exe)\x00*.exe\x00"
        "所有文件 (*.*)\x00*.*\x00\x00"
    )
    ofn.nFilterIndex = 1
    buf = ctypes.create_unicode_buffer(2048)
    ofn.lpstrFile = ctypes.cast(buf, wintypes.LPWSTR)
    ofn.nMaxFile = 2048
    ofn.lpstrTitle = "选择要加入白名单的可执行程序"
    ofn.lpstrDefExt = "exe"
    ofn.Flags = (
        OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST
        | OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_ENABLESIZING
    )
    _UI_MODAL = True
    try:
        ok = comdlg32.GetOpenFileNameW(ctypes.byref(ofn))
    except Exception as exc:
        _log("GetOpenFileNameW failed: %r" % exc)
        ok = False
    finally:
        _UI_MODAL = False
    if not ok:
        return ""
    raw = ofn.lpstrFile
    chosen = raw.value if hasattr(raw, "value") else raw
    return (chosen or "").strip().replace("/", "\\").lower()


def _jump_to_next_monitor():
    """在主线程执行：光标跳到下一块屏幕中央。"""
    monitors = _get_monitors()
    if not monitors:
        _log("no monitor found")
        return

    pt = POINT()
    user32.GetCursorPos(ctypes.byref(pt))

    cur_idx = None
    for i, (_hm, left, top, right, bottom) in enumerate(monitors):
        if left <= pt.x < right and top <= pt.y < bottom:
            cur_idx = i
            break
    if cur_idx is None:
        cur_idx = 0

    next_idx = _next_index(cur_idx, len(monitors))
    _hm, left, top, right, bottom = monitors[next_idx]
    x = left + (right - left) // 2
    y = top + (bottom - top) // 2
    ok = user32.SetCursorPos(x, y)
    _log(
        "jump screen %d -> %d (total=%d) pos=(%d,%d) ok=%s"
        % (cur_idx + 1, next_idx + 1, len(monitors), x, y, bool(ok))
    )


def _move_active_window_to_next_monitor():
    """在主线程执行：把当前前台窗口移到下一块屏幕中央，保持尺寸与最大化状态。"""
    monitors = _get_monitors()
    if not monitors:
        _log("no monitor found (window move)")
        return

    hwnd = user32.GetForegroundWindow()
    if not hwnd:
        _log("no foreground window")
        return

    hmon = user32.MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
    cur_idx = None
    for i, (hm, _l, _t, _r, _b) in enumerate(monitors):
        if hm == hmon:
            cur_idx = i
            break
    if cur_idx is None:
        cur_idx = 0

    next_idx = _next_index(cur_idx, len(monitors))
    _hm, left, top, right, bottom = monitors[next_idx]
    screen_w = right - left
    screen_h = bottom - top

    wr = RECT()
    if not user32.GetWindowRect(hwnd, ctypes.byref(wr)):
        _log("GetWindowRect failed")
        return
    width = wr.right - wr.left
    height = wr.bottom - wr.top

    was_maximized = bool(user32.IsZoomed(hwnd))
    if was_maximized:
        user32.ShowWindow(hwnd, SW_RESTORE)

    if width > screen_w:
        width = screen_w
    if height > screen_h:
        height = screen_h

    x = left + (screen_w - width) // 2
    y = top + (screen_h - height) // 2
    ok = user32.SetWindowPos(
        hwnd, None, x, y, width, height,
        SWP_NOZORDER | SWP_NOACTIVATE,
    )

    if was_maximized:
        user32.ShowWindow(hwnd, SW_MAXIMIZE)

    if _CURSOR_FOLLOW:
        wr2 = RECT()
        if user32.GetWindowRect(hwnd, ctypes.byref(wr2)):
            cx = (wr2.left + wr2.right) // 2
            cy = (wr2.top + wr2.bottom) // 2
            user32.SetCursorPos(cx, cy)
            _log("cursor followed to (%d,%d)" % (cx, cy))

    _log(
        "window screen %d -> %d (total=%d) hwnd=%s pos=(%d,%d) size=(%d,%d) ok=%s"
        % (cur_idx + 1, next_idx + 1, len(monitors), hwnd,
           x, y, width, height, bool(ok))
    )


# ---------- 管理员权限 / 独立重启 ----------
TH32CS_SNAPPROCESS = 0x00000002
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
TOKEN_QUERY = 0x0008
TOKEN_DUPLICATE = 0x0002
TOKEN_ADJUST_PRIVILEGES = 0x0001
TOKEN_ASSIGN_PRIMARY = 0x0001
TOKEN_ADJUST_DEFAULT = 0x0080
TOKEN_ADJUST_SESSIONID = 0x0100
TOKEN_ALL_ACCESS = 0xF01FF
SECURITY_IMPERSONATION = 2
TOKEN_PRIMARY = 1
SE_PRIVILEGE_ENABLED = 0x00000002


def _is_admin():
    try:
        return bool(shell32.IsUserAnAdmin())
    except Exception:
        return False


def _restart_flags(takeover=True, setup_task=False):
    """生成传给新实例的命令行参数（UAC/计划任务不保证继承环境变量）。"""
    flags = []
    if takeover:
        flags.append(ARG_TAKEOVER)
    if setup_task:
        flags.append(ARG_SETUP_TASK)
    return " ".join(flags)


def _consume_restart_flags():
    """在 main 启动时解析一次：命令行优先，旧环境变量仅作兼容。"""
    global _pending_takeover, _pending_setup_task
    argv = set(sys.argv[1:])
    env_takeover = os.environ.get(ENV_TAKEOVER) == "1"
    env_setup_task = os.environ.get(ENV_SETUP_TASK) == "1"
    _pending_takeover = (ARG_TAKEOVER in argv) or env_takeover
    _pending_setup_task = (ARG_SETUP_TASK in argv) or env_setup_task
    os.environ.pop(ENV_TAKEOVER, None)
    os.environ.pop(ENV_SETUP_TASK, None)


def _snapshot_restart_env():
    keys = tuple(PYI_PRIVATE_ENV) + (
        PYI_RESET_ENV, ENV_TAKEOVER, ENV_SETUP_TASK
    )
    return {key: os.environ[key] for key in keys if key in os.environ}


def _restore_restart_env(snapshot):
    for key in tuple(PYI_PRIVATE_ENV) + (
            PYI_RESET_ENV, ENV_TAKEOVER, ENV_SETUP_TASK):
        os.environ.pop(key, None)
    os.environ.update(snapshot)


def _prepare_direct_restart_env():
    """直接 ShellExecute 同一 exe 时，强制新进程作为独立顶层实例启动。"""
    for key in PYI_PRIVATE_ENV:
        os.environ.pop(key, None)
    os.environ[PYI_RESET_ENV] = "1"


def _elevation_target(takeover=False, setup_task=False):
    """返回重启自身所需的 (exe, args, cwd)。"""
    base_args = ""
    if getattr(sys, "frozen", False):
        exe = os.path.abspath(sys.executable)
        cwd = os.path.dirname(exe)
    else:
        script = os.path.join(_APP_DIR, "mouse_cycle.pyw")
        if not os.path.exists(script):
            script = os.path.abspath(__file__)
        pyw = os.path.join(os.path.dirname(sys.executable), "pythonw.exe")
        if not os.path.exists(pyw):
            pyw = shutil.which("pythonw") or sys.executable
        exe = pyw
        base_args = '"%s"' % script
        cwd = _APP_DIR
    args = (base_args + " " + _restart_flags(takeover, setup_task)).strip()
    return exe, args, cwd


def _find_explorer_pid():
    """找一个 explorer.exe：它以标准用户令牌运行，用它派生真正降权的进程。"""
    snapshot = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if not snapshot or snapshot == INVALID_HANDLE_VALUE:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(entry)
        if not kernel32.Process32FirstW(snapshot, ctypes.byref(entry)):
            raise ctypes.WinError(ctypes.get_last_error())
        while True:
            if entry.szExeFile.lower() == "explorer.exe":
                return entry.th32ProcessID
            if not kernel32.Process32NextW(snapshot, ctypes.byref(entry)):
                break
    finally:
        kernel32.CloseHandle(snapshot)
    raise RuntimeError("explorer.exe not found")


def _enable_impersonate_privilege():
    """管理员进程默认可能禁用 SeImpersonatePrivilege，显式启用以便复制令牌。"""
    handle = kernel32.GetCurrentProcess()
    token = wintypes.HANDLE()
    if not advapi32.OpenProcessToken(
            handle, TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, ctypes.byref(token)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        luid = LUID()
        if not advapi32.LookupPrivilegeValueW(
                None, "SeImpersonatePrivilege", ctypes.byref(luid)):
            raise ctypes.WinError(ctypes.get_last_error())
        privileges = TOKEN_PRIVILEGES()
        privileges.PrivilegeCount = 1
        privileges.Privileges[0].Luid = luid
        privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED
        if not advapi32.AdjustTokenPrivileges(
                token, False, ctypes.byref(privileges),
                ctypes.sizeof(privileges), None, None):
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        kernel32.CloseHandle(token)


def _child_env_block():
    """清理 PyInstaller 私有变量并重置环境，给新实例全新的 _MEI 目录。"""
    env = {k: v for k, v in os.environ.items() if k not in PYI_PRIVATE_ENV}
    for key in (ENV_TAKEOVER, ENV_SETUP_TASK):
        env.pop(key, None)
    env[PYI_RESET_ENV] = "1"
    parts = [
        "%s=%s" % (k, v) for k, v in env.items()
        if "\x00" not in k and "\x00" not in v
    ]
    return "\x00".join(parts) + "\x00\x00"


def _spawn_elevated_self(hwnd, exe, args, cwd):
    """普通 → 管理员：ShellExecute(runas) + 独立实例环境。"""
    snapshot = _snapshot_restart_env()
    try:
        _prepare_direct_restart_env()
        return shell32.ShellExecuteW(hwnd, "runas", exe, args, cwd, 1)
    finally:
        _restore_restart_env(snapshot)


def _spawn_normal_self(exe, args, cwd):
    """管理员 → 普通：复制 explorer.exe 的标准用户令牌启动新实例。"""
    explorer_pid = _find_explorer_pid()
    _enable_impersonate_privilege()
    process = kernel32.OpenProcess(
        PROCESS_QUERY_LIMITED_INFORMATION, False, explorer_pid
    )
    if not process:
        raise ctypes.WinError(ctypes.get_last_error())
    source_token = wintypes.HANDLE()
    dup_token = wintypes.HANDLE()
    try:
        if not advapi32.OpenProcessToken(
                process, TOKEN_DUPLICATE | TOKEN_QUERY,
                ctypes.byref(source_token)):
            raise ctypes.WinError(ctypes.get_last_error())
        if not advapi32.DuplicateTokenEx(
                source_token, TOKEN_ALL_ACCESS, None,
                SECURITY_IMPERSONATION, TOKEN_PRIMARY,
                ctypes.byref(dup_token)):
            raise ctypes.WinError(ctypes.get_last_error())
        startup = STARTUPINFOW()
        startup.cb = ctypes.sizeof(startup)
        info = PROCESS_INFORMATION()
        cmdline = ('"%s" %s' % (exe, args)).strip() if args else '"%s"' % exe
        env_block = _child_env_block()
        ok = advapi32.CreateProcessWithTokenW(
            dup_token, 0, exe, cmdline, 0,
            env_block, cwd,
            ctypes.byref(startup), ctypes.byref(info),
        )
        if not ok:
            raise ctypes.WinError(ctypes.get_last_error())
        pid = info.dwProcessId
        if info.hThread:
            kernel32.CloseHandle(info.hThread)
        if info.hProcess:
            kernel32.CloseHandle(info.hProcess)
        return pid
    finally:
        for handle in (dup_token, source_token):
            if handle:
                kernel32.CloseHandle(handle)
        kernel32.CloseHandle(process)


def _spawn_normal_by_task(exe, args, cwd):
    """降权备用路径：用一次性 LIMITED 计划任务启动标准权限新实例。

    令牌复制路径在部分安全软件/域策略环境会被拒绝；计划任务与本项目已有的
    免 UAC 自启动走同一套 schtasks，权限更可控。任务只在 /Run 期间存在。
    """
    command = ('"%s" %s' % (exe, args)).strip() if args else '"%s"' % exe
    ok, out = _run_schtasks([
        "/Create", "/TN", DROP_TASK_NAME, "/TR", command,
        "/SC", "ONCE", "/ST", "00:00", "/RL", "LIMITED", "/IT", "/F",
    ])
    if not ok:
        raise RuntimeError("create LIMITED task failed: %s" % out[:200])
    try:
        ok, out = _run_schtasks(["/Run", "/TN", DROP_TASK_NAME])
        if not ok:
            raise RuntimeError("run LIMITED task failed: %s" % out[:200])
    finally:
        _run_schtasks(["/Delete", "/TN", DROP_TASK_NAME, "/F"])
    return True


def _restart_as_admin(hwnd):
    """普通 → 管理员：请求一次 UAC，同意后退出旧实例、管理员新实例接管。"""
    global _running
    if _is_admin():
        user32.MessageBoxW(
            hwnd, "当前已经以管理员身份运行。", "MouseCycle",
            MB_OK | MB_ICONINFORMATION,
        )
        return
    try:
        migrate = _is_run_autostart_enabled()
        exe, args, cwd = _elevation_target(True, migrate)
        rc = _spawn_elevated_self(hwnd, exe, args, cwd)
        _log("restart as admin: rc=%s migrate_task=%s" % (rc, migrate))
        if rc is not None and int(rc) > 32:
            _running = False
            user32.DestroyWindow(hwnd)
        else:
            user32.MessageBoxW(
                hwnd, "未能获得管理员权限（可能取消了 UAC 确认）。", "MouseCycle",
                MB_OK | MB_ICONWARNING,
            )
    except Exception as exc:
        _log("restart as admin failed: %r" % exc)
        user32.MessageBoxW(
            hwnd, "请求管理员权限失败。", "MouseCycle", MB_OK | MB_ICONWARNING,
        )


def _drop_to_normal(hwnd):
    """管理员 → 普通：删除最高权限任务、恢复 Run 键，标准权限新实例接管。"""
    global _running
    if not _is_admin():
        user32.MessageBoxW(
            hwnd, "当前不是管理员权限运行。", "MouseCycle", MB_OK | MB_ICONINFORMATION
        )
        return
    had_task = _task_exists()
    if had_task:
        if not _delete_task():
            user32.MessageBoxW(
                hwnd, "删除计划任务失败，请手动删除名为 MouseCycle 的任务。",
                "MouseCycle", MB_OK | MB_ICONWARNING,
            )
            return
        if not _set_run_autostart(True):
            _log("restore Run-key autostart failed after drop")
    try:
        exe, args, cwd = _elevation_target(True, False)
        errors = []
        try:
            pid = _spawn_normal_self(exe, args, cwd)
            method = "token"
        except Exception as exc:
            errors.append("token: %r" % exc)
            _log("drop via token failed, fallback to LIMITED task: %r" % exc)
            pid = _spawn_normal_by_task(exe, args, cwd)
            method = "task"
        _log("drop to normal: pid=%s method=%s had_task=%s" % (pid, method, had_task))
        if pid:
            _running = False
            user32.DestroyWindow(hwnd)
        else:
            user32.MessageBoxW(
                hwnd, "以普通权限重启失败，当前仍以管理员权限运行。",
                "MouseCycle", MB_OK | MB_ICONWARNING,
            )
    except Exception as exc:
        _log("drop to normal failed: %r" % exc)
        user32.MessageBoxW(
            hwnd,
            "降权失败，当前仍以管理员权限运行。\n%s" % str(exc)[:200],
            "MouseCycle", MB_OK | MB_ICONWARNING,
        )


# ---------- 单实例与 DPI ----------
def _acquire_single_instance():
    """创建命名 Mutex；已有一个实例在跑则返回 False。失败时放行(fail-open)。

    提权/降权重启时旧实例要等新进程起来后才退出，新进程带
    --mousecycle-takeover 参数（兼容旧环境变量），允许短暂重试。
    """
    global _mutex_handle
    takeover = _pending_takeover or os.environ.pop(ENV_TAKEOVER, "") == "1"
    deadline = time.monotonic() + (5.0 if takeover else 0.0)
    try:
        while True:
            h = kernel32.CreateMutexW(None, True, MUTEX_NAME)
            if not h:
                return True
            if ctypes.get_last_error() != ERROR_ALREADY_EXISTS:
                _mutex_handle = h
                return True
            kernel32.CloseHandle(h)
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.1)
    except Exception as exc:
        _log("single instance check failed: %r" % exc)
        return True


def _set_dpi_awareness():
    """声明 Per-Monitor V2 DPI 感知，老系统回退到 SetProcessDPIAware。"""
    try:
        fn = getattr(user32, "SetProcessDpiAwarenessContext", None)
        if fn and fn(ctypes.c_void_p(-4)):   # PER_MONITOR_AWARE_V2
            return
    except Exception:
        pass
    try:
        fn = getattr(user32, "SetProcessDPIAware", None)
        if fn:
            fn()
    except Exception:
        pass


# ---------- 开机自启动（Run 键 / 最高权限计划任务 双载体）----------
def _autostart_command():
    if getattr(sys, "frozen", False):
        return '"%s"' % os.path.abspath(sys.executable)
    pyw = os.path.join(_APP_DIR, "mouse_cycle.pyw")
    # 依次尝试：解释器同目录的 pythonw → PATH 里的 pythonw → 当前解释器兜底
    py = os.path.join(os.path.dirname(sys.executable), "pythonw.exe")
    if not os.path.exists(py):
        found = shutil.which("pythonw")
        py = found if found else sys.executable
    return '"%s" "%s"' % (py, pyw)


def _run_schtasks(args):
    """执行 schtasks 子进程，返回 (成功, 输出文本)。不弹命令行窗口。"""
    try:
        proc = subprocess.run(
            ["schtasks.exe"] + list(args),
            capture_output=True, text=True, timeout=15,
            creationflags=CREATE_NO_WINDOW,
        )
        out = (proc.stdout or "") + (proc.stderr or "")
        return proc.returncode == 0, out.strip()
    except Exception as exc:
        _log("schtasks failed: %r" % exc)
        return False, str(exc)


def _task_exists():
    ok, _out = _run_schtasks(["/Query", "/TN", TASK_NAME])
    return ok


def _set_run_autostart(enable, value_name=RUN_NAME):
    """写/删 HKCU Run 键。"""
    try:
        with winreg.CreateKeyEx(
            winreg.HKEY_CURRENT_USER, RUN_KEY, 0, winreg.KEY_SET_VALUE
        ) as key:
            if enable:
                winreg.SetValueEx(
                    key, value_name, 0, winreg.REG_SZ, _autostart_command()
                )
            else:
                try:
                    winreg.DeleteValue(key, value_name)
                except FileNotFoundError:
                    pass
        return True
    except Exception as exc:
        _log("run autostart failed: %r" % exc)
        return False


def _is_run_autostart_enabled():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, RUN_KEY) as key:
            value, _ = winreg.QueryValueEx(key, RUN_NAME)
        return value == _autostart_command()
    except Exception:
        return False


def _create_task():
    """创建登录触发、最高权限运行的计划任务；路径含空格时用 /TR 原样传命令。"""
    cmd = _autostart_command()
    ok, out = _run_schtasks([
        "/Create", "/TN", TASK_NAME, "/TR", cmd,
        "/SC", "ONLOGON", "/RL", "HIGHEST", "/F",
    ])
    _log("create task: ok=%s out=%s" % (ok, out[:200]))
    return ok


def _delete_task():
    ok, out = _run_schtasks(["/Delete", "/TN", TASK_NAME, "/F"])
    _log("delete task: ok=%s out=%s" % (ok, out[:200]))
    return ok


def _task_command():
    """读取计划任务当前执行的命令，失败返回空串。"""
    ok, out = _run_schtasks(["/Query", "/TN", TASK_NAME, "/FO", "LIST", "/V"])
    if not ok:
        return ""
    for line in out.splitlines():
        line = line.strip()
        if line.lower().startswith("task to run:"):
            return line.split(":", 1)[1].strip()
    return ""


def _resetup_task_if_needed():
    """提权后调用：若需迁移则删 Run 键并建任务；路径已变则重建任务。"""
    if _pending_setup_task or os.environ.pop(ENV_SETUP_TASK, "") == "1":
        if _set_run_autostart(False):
            _log("migrated autostart from Run key to scheduled task")
        ok = _create_task()
        _say("已启用免 UAC 管理员启动；以后开机不再弹 UAC。" if ok
             else "创建计划任务失败，已保留普通权限自启动。")
        return
    # 任务已存在但路径变了（用户搬过 exe）：静默重建，保证能启动
    if _task_exists():
        want = _autostart_command()
        if _task_command() != want:
            _log("task command changed, recreate: %r -> %r" % (_task_command(), want))
            _create_task()


def _autostart_mode():
    """返回当前自启动载体：'task' 免UAC / 'run' 注册表 / 'none' 未开启。"""
    if _task_exists():
        return "task"
    if _is_run_autostart_enabled():
        return "run"
    return "none"


def _is_autostart_enabled():
    return _autostart_mode() != "none"


def _set_autostart(enable, value_name=RUN_NAME):
    """托盘菜单开关。管理员态用计划任务，普通态用 Run 键。"""
    if not enable:
        ok_run = _set_run_autostart(False, value_name)
        ok_task = _delete_task() if _task_exists() else True
        _log("autostart disabled (run=%s task=%s)" % (ok_run, ok_task))
        return ok_run and ok_task
    if _is_admin():
        ok = _create_task()
        if ok:
            _set_run_autostart(False, value_name)  # 避免两套同时启动
        _log("autostart enabled via task: %s" % ok)
        return ok
    ok = _set_run_autostart(True, value_name)
    _log("autostart enabled via Run key: %s" % ok)
    return ok


# ---------- 设置窗口 ----------
def _monitor_label(pos_idx):
    m = _settings_monitors[pos_idx]
    _hm, left, top, right, bottom = m
    num, primary = _screen_number(_hm)
    w = right - left
    h = bottom - top
    parts = ["屏幕 %s" % (num if num else (pos_idx + 1)), "%dx%d" % (w, h)]
    if primary:
        parts.append("主屏")
    return " · ".join(parts)


def _settings_update_order_text(hwnd):
    parts = []
    for pos_idx in _settings_order:
        num, _primary = _screen_number(_settings_monitors[pos_idx][0])
        parts.append("屏幕%s" % (num if num else (pos_idx + 1)))
    if parts:
        parts.append(parts[0])
    text = "当前顺序：" + " → ".join(parts)
    lbl = user32.GetDlgItem(hwnd, IDC_ORDER_TEXT)
    if lbl:
        user32.SendMessageW(lbl, WM_SETTEXT, 0, ctypes.c_wchar_p(text))


def _settings_refresh_list(hwnd, select=0):
    lst = user32.GetDlgItem(hwnd, IDC_LIST)
    if not lst:
        return
    user32.SendMessageW(lst, LB_RESETCONTENT, 0, None)
    for pos_idx in _settings_order:
        label = _monitor_label(pos_idx)
        item = user32.SendMessageW(
            lst, LB_ADDSTRING, 0, ctypes.c_wchar_p(label)
        )
        user32.SendMessageW(lst, LB_SETITEMDATA, item, pos_idx)
    if _settings_order:
        user32.SendMessageW(lst, LB_SETCURSEL, select, None)
    _settings_update_order_text(hwnd)


def _settings_move_selected(delta, hwnd):
    global _settings_order
    lst = user32.GetDlgItem(hwnd, IDC_LIST)
    if not lst:
        return
    sel = user32.SendMessageW(lst, LB_GETCURSEL, 0, None)
    if sel < 0 or sel >= len(_settings_order):
        return
    tgt = sel + delta
    if tgt < 0 or tgt >= len(_settings_order):
        return
    _settings_order[sel], _settings_order[tgt] = _settings_order[tgt], _settings_order[sel]
    _settings_refresh_list(hwnd, select=tgt)


def _settings_refresh_whitelist_list(hwnd, select=0):
    lst = user32.GetDlgItem(hwnd, IDC_WL_LIST)
    if not lst:
        return
    user32.SendMessageW(lst, LB_RESETCONTENT, 0, None)
    for entry in _settings_whitelist:
        label = entry if entry else "(空)"
        user32.SendMessageW(lst, LB_ADDSTRING, 0, ctypes.c_wchar_p(label))
    if _settings_whitelist:
        user32.SendMessageW(lst, LB_SETCURSEL, select, None)


def _settings_add_whitelist(text, hwnd):
    global _settings_whitelist
    items = _normalize_whitelist([text])
    if not items:
        return
    entry = items[0]
    if entry in _settings_whitelist:
        return
    _settings_whitelist.append(entry)
    _settings_refresh_whitelist_list(hwnd, select=len(_settings_whitelist) - 1)


def _settings_wnd_proc(hwnd, msg, wParam, lParam):
    global _ORDER, _CURSOR_FOLLOW, _WHITELIST_ENABLED, _WHITELIST

    if msg == WM_COMMAND:
        cid = wParam & 0xFFFF
        if cid == IDC_UP:
            _settings_move_selected(-1, hwnd)
            return 0
        if cid == IDC_DOWN:
            _settings_move_selected(1, hwnd)
            return 0
        if cid == IDC_WL_ADD:
            edit = user32.GetDlgItem(hwnd, IDC_WL_EDIT)
            if edit:
                buf = ctypes.create_unicode_buffer(1024)
                user32.SendMessageW(edit, WM_GETTEXT, 1024, buf)
                _settings_add_whitelist(buf.value, hwnd)
                user32.SendMessageW(edit, WM_SETTEXT, 0, ctypes.c_wchar_p(""))
            return 0
        if cid == IDC_WL_PICK:
            # 即时添加：打开设置前正在使用的程序（已排除 explorer/本程序）
            if _settings_capture_exe:
                _settings_add_whitelist(_settings_capture_exe, hwnd)
            return 0
        if cid == IDC_WL_BROWSE:
            picked = _browse_exe_path(hwnd)
            if picked:
                _settings_add_whitelist(picked, hwnd)
            return 0
        if cid == IDC_WL_REMOVE:
            lst = user32.GetDlgItem(hwnd, IDC_WL_LIST)
            if lst:
                sel = user32.SendMessageW(lst, LB_GETCURSEL, 0, None)
                if 0 <= sel < len(_settings_whitelist):
                    del _settings_whitelist[sel]
                    _settings_refresh_whitelist_list(
                        hwnd, select=min(sel, len(_settings_whitelist) - 1)
                    )
            return 0
        if cid == IDC_ELEVATE:
            if _is_admin():
                _drop_to_normal(hwnd)
            else:
                _restart_as_admin(hwnd)
            return 0
        if cid == IDC_SAVE:
            chk = user32.GetDlgItem(hwnd, IDC_FOLLOW)
            if chk:
                _CURSOR_FOLLOW = (
                    user32.SendMessageW(chk, BM_GETCHECK, 0, None) == BST_CHECKED
                )
            wl_chk = user32.GetDlgItem(hwnd, IDC_WL_ENABLE)
            if wl_chk:
                _WHITELIST_ENABLED = (
                    user32.SendMessageW(wl_chk, BM_GETCHECK, 0, None) == BST_CHECKED
                )
            _WHITELIST = list(_settings_whitelist)
            lst = user32.GetDlgItem(hwnd, IDC_LIST)
            if lst:
                cnt = user32.SendMessageW(lst, LB_GETCOUNT, 0, None)
                # 列表行序与 _settings_order 始终一致（刷新时逐行重建），
                # 直接按行号取下标，避免依赖 LB_SETITEMDATA（ctypes 下不可靠）
                if cnt == len(_settings_order) and cnt > 0:
                    new_order = list(_settings_order)
                    if (sorted(new_order) == list(range(len(new_order)))
                            and all(type(x) is int for x in new_order)):
                        _ORDER = new_order
                        _log("settings order saved: %r" % _ORDER)
            _save_config()
            user32.DestroyWindow(hwnd)
            return 0
        if cid == IDC_CANCEL:
            user32.DestroyWindow(hwnd)
            return 0
    elif msg == WM_CLOSE:
        user32.DestroyWindow(hwnd)
        return 0
    elif msg == WM_DESTROY:
        return 0

    return user32.DefWindowProcW(hwnd, msg, wParam, lParam)


def _load_mouse_icon(size):
    """加载 mouse.ico，返回 (hicon, owned)；失败回退系统默认图标。"""
    candidates = []
    if getattr(sys, "frozen", False):
        candidates.append(
            os.path.join(getattr(sys, "_MEIPASS", _APP_DIR), "mouse.ico")
        )
    candidates.append(os.path.join(_APP_DIR, "mouse.ico"))
    for path in candidates:
        try:
            if os.path.exists(path):
                hicon = user32.LoadImageW(
                    None, path, IMAGE_ICON, size, size, LR_LOADFROMFILE
                )
                if hicon:
                    return hicon, True
        except Exception as exc:
            _log("load icon %s failed: %r" % (path, exc))
    return user32.LoadIconW(None, IDI_APPLICATION), False


def _show_settings_dialog(hmod):
    """模态打开设置窗口；回调与窗口类只创建一次，鼠标钩子全程保持运行。"""
    global _settings_proc, _settings_class_registered, _settings_hwnd
    global _settings_order, _settings_monitors, _settings_whitelist
    global _settings_hicon, _settings_icon_owned

    # 抓取打开设置前用户所在的程序，供“添加当前程序”使用
    _capture_foreground_exe()

    # 设置窗口也用同一个鼠标图标
    if _settings_hicon is None:
        _settings_hicon, _settings_icon_owned = _load_mouse_icon(32)

    monitors = _get_monitors()
    _settings_monitors = monitors
    _settings_order = _normalize_order(_ORDER, len(monitors))
    _settings_whitelist = list(_WHITELIST)
    _log("settings open: order=%r follow=%s wl=%s/%d monitors=%d"
         % (_settings_order, _CURSOR_FOLLOW, _WHITELIST_ENABLED,
            len(_WHITELIST), len(monitors)))

    # 不卸载钩子：改由鼠标回调判断光标是否在设置窗口内，窗口内一律放行。
    _clear_gesture_state()

    hwnd = None
    try:
        if not _settings_class_registered:
            wc = WNDCLASSW()
            wc.style = 0
            wc.cbClsExtra = 0
            wc.cbWndExtra = 0
            wc.hInstance = hmod
            wc.hIcon = _settings_hicon
            wc.hCursor = None
            # 背景画刷：否则子控件悬停重绘时会留下残影/错乱
            wc.hbrBackground = user32.GetSysColorBrush(COLOR_BTNFACE)
            wc.lpszMenuName = None
            wc.lpszClassName = _SETTINGS_CLASS_NAME
            # 回调对象必须常驻，不能每次打开都重新创建后覆盖
            if _settings_proc is None:
                _settings_proc = WNDPROC(_settings_wnd_proc)
            wc.lpfnWndProc = _settings_proc
            atom = user32.RegisterClassW(ctypes.byref(wc))
            last_err = ctypes.get_last_error()
            if not atom and last_err != ERROR_CLASS_ALREADY_EXISTS:
                _log("settings class register failed: %s" % last_err)
                return
            _settings_class_registered = True

        # 从目标客户区尺寸反算外框尺寸，保证底部按钮完整可见
        style = WS_CAPTION | WS_SYSMENU | WS_BORDER
        client_w, client_h = 470, 700
        rc = RECT(0, 0, client_w, client_h)
        user32.AdjustWindowRectEx(ctypes.byref(rc), style, False, 0)
        w = rc.right - rc.left
        h = rc.bottom - rc.top
        sw = user32.GetSystemMetrics(0)
        sh = user32.GetSystemMetrics(1)
        x = (sw - w) // 2
        y = (sh - h) // 2
        hwnd = user32.CreateWindowExW(
            0, _SETTINGS_CLASS_NAME, "MouseCycle 设置",
            style,
            x, y, w, h, None, None, hmod, None,
        )
        if not hwnd:
            _log("settings window create failed: %s" % ctypes.get_last_error())
            return
        _settings_hwnd = hwnd
        if _settings_hicon:
            user32.SendMessageW(hwnd, WM_SETICON, ICON_SMALL, _settings_hicon)
            user32.SendMessageW(hwnd, WM_SETICON, ICON_BIG, _settings_hicon)

        hfont = gdi32.GetStockObject(DEFAULT_GUI_FONT)

        def mk(cls, text, cx, cy, cw, ch, style, cid):
            ctrl = user32.CreateWindowExW(
                0, cls, text, WS_CHILD | WS_VISIBLE | style,
                cx, cy, cw, ch, hwnd, cid, hmod, None,
            )
            if ctrl and hfont:
                user32.SendMessageW(ctrl, WM_SETFONT, hfont, 1)
            return ctrl

        mk("Static", "移窗行为", 20, 16, 430, 20, SS_LEFT, 0)
        mk("Button", "光标随窗口一起移动到新屏幕",
           24, 42, 420, 24, BS_AUTOCHECKBOX | WS_TABSTOP, IDC_FOLLOW)
        mk("Static", "屏幕切换顺序（选中后用箭头调整）", 20, 82, 430, 20, SS_LEFT, 0)
        mk("ListBox", "", 24, 108, 290, 150,
           LBS_NOTIFY | WS_BORDER | WS_VSCROLL | WS_TABSTOP, IDC_LIST)
        mk("Button", "上移", 326, 112, 110, 30, BS_PUSHBUTTON | WS_TABSTOP, IDC_UP)
        mk("Button", "下移", 326, 150, 110, 30, BS_PUSHBUTTON | WS_TABSTOP, IDC_DOWN)
        mk("Static", "", 24, 264, 430, 22, SS_LEFT, IDC_ORDER_TEXT)

        mk("Static", "程序白名单（名单内程序获得焦点时，跳屏/移窗均不生效）",
           20, 300, 440, 20, SS_LEFT, 0)
        mk("Button", "启用白名单",
           24, 326, 420, 24, BS_AUTOCHECKBOX | WS_TABSTOP, IDC_WL_ENABLE)
        mk("Edit", "", 24, 358, 290, 24,
           WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, IDC_WL_EDIT)
        mk("Button", "手动添加", 326, 358, 110, 24,
           BS_PUSHBUTTON | WS_TABSTOP, IDC_WL_ADD)
        mk("Button", "浏览 exe…", 326, 388, 110, 24,
           BS_PUSHBUTTON | WS_TABSTOP, IDC_WL_BROWSE)
        mk("Button", "添加当前程序", 326, 418, 110, 24,
           BS_PUSHBUTTON | WS_TABSTOP, IDC_WL_PICK)
        mk("ListBox", "", 24, 388, 290, 110,
           LBS_NOTIFY | WS_BORDER | WS_VSCROLL | WS_TABSTOP, IDC_WL_LIST)
        mk("Button", "移除", 326, 448, 110, 24,
           BS_PUSHBUTTON | WS_TABSTOP, IDC_WL_REMOVE)
        mk("Static", "可输入进程名（notepad.exe）或完整路径，也可用“浏览 exe…”选择，均不区分大小写。",
           24, 506, 440, 20, SS_LEFT, 0)
        mk("Static", "添加当前程序：打开设置前正在使用的程序。",
           24, 526, 440, 20, SS_LEFT, 0)

        _mode = _autostart_mode()
        _mode_text = {"task": "任务计划程序（免 UAC 管理员）",
                      "run": "注册表（普通权限）", "none": "未开启"}.get(_mode, "未开启")
        mk("Static", "运行权限：%s" % ("管理员" if _is_admin() else "普通用户"),
           24, 558, 300, 20, SS_LEFT, IDC_ADMIN_STATUS)
        mk("Static", "自启动方式：%s" % _mode_text,
           24, 580, 440, 20, SS_LEFT, IDC_AUTOSTART_STATUS)
        _elevate_text = "恢复普通权限" if _is_admin() else "以管理员运行（免重复 UAC）"
        mk("Button", _elevate_text, 24, 606, 420, 26,
           BS_PUSHBUTTON | WS_TABSTOP, IDC_ELEVATE)

        mk("Button", "保存", 250, 648, 100, 32, BS_PUSHBUTTON | WS_TABSTOP, IDC_SAVE)
        mk("Button", "取消", 360, 648, 100, 32, BS_PUSHBUTTON | WS_TABSTOP, IDC_CANCEL)

        chk = user32.GetDlgItem(hwnd, IDC_FOLLOW)
        if chk:
            user32.SendMessageW(
                chk, BM_SETCHECK, BST_CHECKED if _CURSOR_FOLLOW else BST_UNCHECKED, None
            )
        wl_chk = user32.GetDlgItem(hwnd, IDC_WL_ENABLE)
        if wl_chk:
            user32.SendMessageW(
                wl_chk, BM_SETCHECK,
                BST_CHECKED if _WHITELIST_ENABLED else BST_UNCHECKED, None
            )
        _settings_refresh_list(hwnd, select=0)
        _settings_refresh_whitelist_list(hwnd, select=0)

        user32.ShowWindow(hwnd, SW_SHOW)
        user32.UpdateWindow(hwnd)
        _log("settings window opened")

        msg = ctypes.create_string_buffer(128)
        while user32.IsWindow(hwnd):
            if user32.GetMessageW(msg, None, 0, 0) <= 0:
                # 外部 WM_QUIT：重新投递，让外层主循环也能退出
                user32.PostQuitMessage(0)
                break
            user32.TranslateMessage(msg)
            user32.DispatchMessageW(msg)
        _log("settings window closed")
    finally:
        # 钩子全程未卸载，只需清掉窗口引用与可能残留的手势状态
        _settings_hwnd = None
        _clear_gesture_state()
        _trim_working_set()


# ---------- 托盘图标与菜单 ----------
def _show_tray_menu(hwnd):
    global _running

    hmenu = user32.CreatePopupMenu()
    if not hmenu:
        return

    mode = _autostart_mode()
    if mode == "task":
        text = "开机自启动：已开启（免 UAC 管理员）"
    elif mode == "run":
        text = "开机自启动：已开启"
    else:
        text = "开机自启动：已关闭"
    user32.AppendMenuW(hmenu, MF_STRING, 1, text)
    user32.AppendMenuW(hmenu, MF_STRING, 2, "设置…")
    user32.AppendMenuW(hmenu, MF_SEPARATOR, 0, None)
    user32.AppendMenuW(hmenu, MF_STRING, 3, "退出")

    pt = POINT()
    user32.GetCursorPos(ctypes.byref(pt))
    user32.SetForegroundWindow(hwnd)
    cmd = user32.TrackPopupMenuEx(
        hmenu,
        TPM_LEFTALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
        pt.x, pt.y,
        hwnd, None,
    )
    user32.DestroyMenu(hmenu)
    user32.PostMessageW(hwnd, WM_NULL, 0, 0)
    _log("tray menu cmd=%s" % cmd)

    if cmd == 1:
        _set_autostart(mode == "none")
    elif cmd == 2:
        hmod = kernel32.GetModuleHandleW(None)
        try:
            _show_settings_dialog(hmod)
        except Exception as exc:
            _log("settings dialog failed: %r" % exc)
    elif cmd == 3:
        _log("exit via tray menu")
        _running = False


def _wnd_proc(hwnd, msg, wParam, lParam):
    global _running

    if msg == TRAY_MSG:
        if lParam == WM_RBUTTONUP:
            try:
                _show_tray_menu(hwnd)
            except Exception as exc:
                _log("tray menu failed: %r" % exc)
            return 0
        elif lParam == WM_LBUTTONDBLCLK:
            # 双击托盘图标打开设置窗口
            try:
                _show_settings_dialog(kernel32.GetModuleHandleW(None))
            except Exception as exc:
                _log("settings dialog (dblclick) failed: %r" % exc)
            return 0

    elif msg == ACTION_JUMP_MSG:
        # 从鼠标钩子投递过来，在主线程做真正的跳屏（不占钩子时间）
        # 双保险：执行前再按当前焦点判断一次白名单，避免手势中途焦点切到白名单程序
        try:
            _refresh_foreground_process()
            if _foreground_blocked():
                _log("jump skipped: foreground whitelisted")
                return 0
            _jump_to_next_monitor()
        except Exception as exc:
            _log("jump (main thread) failed: %r" % exc)
        return 0

    elif msg == ACTION_MOVE_MSG:
        try:
            _refresh_foreground_process()
            if _foreground_blocked():
                _log("window move skipped: foreground whitelisted")
                return 0
            _move_active_window_to_next_monitor()
        except Exception as exc:
            _log("window move (main thread) failed: %r" % exc)
        return 0

    return user32.DefWindowProcW(hwnd, msg, wParam, lParam)


def _load_tray_icon():
    """优先加载同目录（或 exe 内置）的 mouse.ico，失败则回退系统默认图标。"""
    global _tray_icon_owned
    hicon, _tray_icon_owned = _load_mouse_icon(16)
    return hicon


def _create_tray_icon(hmod):
    global _tray_hwnd, _tray_nid, _tray_proc, _tray_hicon

    hicon = _load_tray_icon()
    _tray_hicon = hicon

    wc = WNDCLASSW()
    wc.style = 0
    wc.cbClsExtra = 0
    wc.cbWndExtra = 0
    wc.hInstance = hmod
    wc.hIcon = hicon
    wc.hCursor = None
    wc.hbrBackground = None
    wc.lpszMenuName = None
    wc.lpszClassName = _TRAY_CLASS_NAME

    _tray_proc = WNDPROC(_wnd_proc)
    wc.lpfnWndProc = _tray_proc
    user32.RegisterClassW(ctypes.byref(wc))

    hwnd = user32.CreateWindowExW(
        0, _TRAY_CLASS_NAME, "MouseCycle", WS_POPUP,
        0, 0, 0, 0,
        None, None, hmod, None,
    )
    if not hwnd:
        return False, ctypes.get_last_error()

    # 先记录隐藏窗口：即使托盘图标添加失败，也保留它作为钩子动作的投递目标
    _tray_hwnd = hwnd

    nid = NOTIFYICONDATAW()
    nid.cbSize = ctypes.sizeof(NOTIFYICONDATAW)
    nid.hWnd = hwnd
    nid.uID = 1
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP
    nid.uCallbackMessage = TRAY_MSG
    nid.hIcon = hicon
    nid.szTip = "MouseCycle  Ctrl+右键松开跳屏 / Ctrl+左右键移窗 / 托盘设置"

    ok = shell32.Shell_NotifyIconW(NIM_ADD, ctypes.byref(nid))
    if not ok:
        err = ctypes.get_last_error()
        return False, err

    _tray_nid = nid
    _log("tray icon added")
    return True, 0


def _destroy_tray_icon():
    global _tray_hwnd, _tray_nid, _tray_hicon, _tray_icon_owned
    if _tray_nid is not None:
        shell32.Shell_NotifyIconW(NIM_DELETE, ctypes.byref(_tray_nid))
        _tray_nid = None
    if _tray_hwnd:
        user32.DestroyWindow(_tray_hwnd)
        _tray_hwnd = None
    # 只释放自己 LoadImageW 出来的图标，系统共享的 IDI_APPLICATION 不能 Destroy
    if _tray_icon_owned and _tray_hicon:
        try:
            user32.DestroyIcon(_tray_hicon)
        except Exception as exc:
            _log("DestroyIcon failed: %r" % exc)
    _tray_hicon = None
    _tray_icon_owned = False
    _log("tray icon removed")


# ---------- 鼠标钩子（只做识别与投递，不做耗时操作）----------
def _clear_gesture_state():
    """清掉所有手势中间状态，防止跨窗口/跨会话残留导致误吞鼠标消息。"""
    global _gesture_active, _left_down, _right_down, _left_swallow, _combo_triggered
    _gesture_active = False
    _left_down = False
    _right_down = False
    _left_swallow = False
    _combo_triggered = False


def _cursor_in_settings_window():
    """光标是否落在设置窗口矩形内（含标题栏与边框）。"""
    if not _settings_hwnd or not user32.IsWindow(_settings_hwnd):
        return False
    pt = POINT()
    if not user32.GetCursorPos(ctypes.byref(pt)):
        return False
    rc = RECT()
    if not user32.GetWindowRect(_settings_hwnd, ctypes.byref(rc)):
        return False
    return rc.left <= pt.x < rc.right and rc.top <= pt.y < rc.bottom


def _post_action(msg):
    """把实际动作投递给隐藏窗口，由主线程消息循环执行。"""
    hwnd = _tray_hwnd
    if hwnd and user32.IsWindow(hwnd):
        return bool(user32.PostMessageW(hwnd, msg, 0, 0))
    _log("post action failed: no target window")
    return False


def _low_level_mouse_proc(nCode, wParam, lParam):
    global _gesture_active, _left_down, _right_down, _left_swallow, _combo_triggered

    if nCode >= 0:
        # 模态对话框（浏览 exe）显示期间完全放行，避免误触手势
        if _UI_MODAL:
            return user32.CallNextHookEx(_hook_handle, nCode, wParam, lParam)

        # 每个鼠标事件刷新一次前台进程缓存（句柄未变时只做一次句柄比较，很轻），
        # 保证“一键添加”记录到用户离开程序前的路径，也让白名单判断基于最新焦点。
        _refresh_foreground_process()

        # 白名单命中：完全放行（不吞鼠标消息、不投递动作），并清掉可能残留的手势状态
        if _foreground_blocked():
            if _gesture_active or _left_down or _right_down:
                _clear_gesture_state()
            return user32.CallNextHookEx(_hook_handle, nCode, wParam, lParam)

        # 光标在设置窗口内：先清状态再放行，避免右键抑制残留污染界面点击
        if _cursor_in_settings_window():
            if _gesture_active:
                _clear_gesture_state()
            return user32.CallNextHookEx(_hook_handle, nCode, wParam, lParam)

        ctrl = _is_ctrl_down()

        if wParam == WM_LBUTTONDOWN:
            if ctrl:
                _gesture_active = True
                if _right_down and not _combo_triggered:
                    # 先右后左：组合成立，吞掉本次左键按下，标记左键抬起也要吞
                    _combo_triggered = True
                    _left_down = True
                    _left_swallow = True
                    _post_action(ACTION_MOVE_MSG)
                    return 1
                # 普通 Ctrl+左键：仅记录状态，点击照常透传
                _left_down = True
                _left_swallow = False

        elif wParam == WM_RBUTTONDOWN:
            if ctrl:
                _gesture_active = True
                _right_down = True
                if _left_down and not _combo_triggered:
                    # 先左后右：组合成立；之前透传的左键抬起现在要吞掉
                    _combo_triggered = True
                    _left_swallow = True
                    _post_action(ACTION_MOVE_MSG)
                # Ctrl+右键按下一律吞掉（不弹菜单），跳屏推迟到抬起时决定
                return 1

        elif wParam == WM_LBUTTONUP:
            if _left_down:
                swallow = _left_swallow
                _left_down = False
                _left_swallow = False
                if not _left_down and not _right_down:
                    _clear_gesture_state()
                if swallow:
                    return 1

        elif wParam == WM_RBUTTONUP:
            if _right_down:
                _right_down = False
                if not _combo_triggered:
                    # 纯 Ctrl+右键：抬起时才跳屏
                    _post_action(ACTION_JUMP_MSG)
                if not _left_down:
                    _clear_gesture_state()
                return 1

    return user32.CallNextHookEx(_hook_handle, nCode, wParam, lParam)


def main():
    global _hook_handle, _hook_proc, _running

    _consume_restart_flags()

    _set_dpi_awareness()

    # 默认普通权限运行：启动不申请管理员、不弹 UAC（exe 清单为 asInvoker）。
    # 普通窗口的跳屏/移窗均可用；需要移动“以管理员身份运行”的窗口时，
    # 由设置窗口“以管理员运行（免重复 UAC）”按钮请求提权。
    if not _acquire_single_instance():
        _say("MouseCycle 已在运行，本次启动退出。")
        _log("another instance running, exit")
        _stop_log_thread()
        return 0

    _load_config()
    _running = True
    _log("starting v%s (admin=%s takeover=%s setup_task=%s cursor_follow=%s order=%r)"
         % (APP_VERSION, _is_admin(), _pending_takeover, _pending_setup_task,
            _CURSOR_FOLLOW, _ORDER))

    # 提权后的新实例：若带迁移标志，把自启动从 Run 键切到免 UAC 计划任务；
    # 另校验已存在的任务路径是否失效（用户搬过 exe）。仅在管理员态处理。
    if _is_admin():
        try:
            _resetup_task_if_needed()
        except Exception as exc:
            _log("resetup task failed: %r" % exc)

    hmod = kernel32.GetModuleHandleW(None)
    _hook_proc = HOOKPROC(_low_level_mouse_proc)
    _hook_handle = user32.SetWindowsHookExW(WH_MOUSE_LL, _hook_proc, hmod, 0)

    if not _hook_handle:
        err = ctypes.get_last_error()
        _say("安装鼠标钩子失败，错误码: %s" % err)
        _log("SetWindowsHookEx failed: %s" % err)
        _stop_log_thread()
        return 1

    tray_ok, tray_err = _create_tray_icon(hmod)
    if not tray_ok:
        _say("托盘图标创建失败，错误码: %s（热键仍可用）" % tray_err)
        _log("tray icon failed: %s" % tray_err)

    _say("已启动：Ctrl+右键松开 = 光标跳下一屏；Ctrl+左键+右键 = 活动窗口移到下一屏。")
    _say("托盘图标右键菜单：开机自启动 / 设置 / 退出；双击图标打开设置。")
    if _LOG_ENABLED:
        _say("日志文件: %s" % _LOG_PATH)
    _trim_working_set()

    try:
        msg = ctypes.create_string_buffer(128)
        # 阻塞式消息循环：平时 0 唤醒，不再每 10ms 轮询；低级鼠标钩子回调仍由本线程消息泵驱动。
        while _running:
            if user32.GetMessageW(msg, None, 0, 0) <= 0:
                break
            user32.TranslateMessage(msg)
            user32.DispatchMessageW(msg)
    except KeyboardInterrupt:
        _running = False
    finally:
        _destroy_tray_icon()
        user32.UnhookWindowsHookEx(_hook_handle)
        _hook_handle = None
        if _mutex_handle:
            kernel32.CloseHandle(_mutex_handle)
        _log("stopped")
        _say("已退出。")
        _stop_log_thread()
    return 0


if __name__ == "__main__":
    sys.exit(main())
