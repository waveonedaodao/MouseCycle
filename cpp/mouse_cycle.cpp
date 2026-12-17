// mouse_cycle.cpp — Win32 C++ 重写版（功能对齐 mouse_cycle.py v3.5.2）
//
// 纯 Win32 API，无第三方依赖。静态编译后为单个 exe，不产生 _MEI 临时目录。
//
// 功能：
// - Ctrl+右键原地单击（位移<=5px）：光标跳到下一块屏幕中央（按屏幕顺序循环）
// - Ctrl+右键按住并沿所选方向（左右/上下，可配置）滑动再松开：活动窗口按滑动方向切到
//   上/下一块屏幕。左右：左=上一个、右=下一个；上下：上=上一个、下=下一个。
//   滑动仅在主轴位移落在 [设定距离,600px] 且倾斜度<=26.6° 时生效；位移超出原地点击容差
//   但又达不到滑动区间时手势直接丢弃，不触发任何操作（不收敛为边界值）。
// - Ctrl+左键+右键同时按下：当前前台窗口移到下一块屏幕中央；两键按下点相距须<=5px（原地）
//   才执行，鼠标已移动则丢弃。
// - 托盘图标右键菜单：开机自启动 / 设置… / 退出；双击打开设置
// - 设置窗口（标题：MouseCycle多屏鼠标切换_设置   作者：waveone  版本：1.0.1）：
//   屏幕切换顺序；光标跳转/移窗行为（三个功能各有启用开关：jump_enabled / combo_move_enabled /
//   swipe_enabled，默认全开；左右/上下平移方向；设定范围 30-600；光标随窗口一起移动）；
//   白名单；运行权限。
// - 托盘悬停提示：双击进入设置界面；点击右键选择是否随Windows启动
// - 普通权限启动不弹 UAC；按需提权到管理员（免重复 UAC 任务计划）或恢复普通权限

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <tlhelp32.h>
#include <wincrypt.h>
#include <sddl.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <deque>
#include <string>
#include <utility>
#include <vector>

// ---------- 常量 ----------
static const wchar_t* APP_VERSION = L"3.5.2";
static const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* RUN_NAME = L"MouseCycle";
static const wchar_t* TASK_NAME = L"MouseCycle";
static const wchar_t* DROP_TASK_NAME = L"MouseCycleDrop";
static const wchar_t* MUTEX_NAME = L"Local\\MouseCycle_SingleInstance";

// 启动交接（relay）开关。固定 flag 仅为兼容旧实例保留，不再单独作为授权凭据：
// 真正授权来自一次性 token + 注册表交接项（write_handoff / read_and_clear_handoff）。
static const wchar_t* ARG_TAKEOVER = L"--mousecycle-takeover";
static const wchar_t* ARG_SETUP_TASK = L"--mousecycle-setup-task";
static const wchar_t* ARG_TOKEN = L"--mousecycle-token=";   // 后接 32 位十六进制 GUID
static const wchar_t* ENV_TAKEOVER = L"MOUSECYCLE_TAKEOVER";
static const wchar_t* ENV_SETUP_TASK = L"MOUSECYCLE_SETUP_TASK";
static const wchar_t* PYI_RESET_ENV = L"PYINSTALLER_RESET_ENVIRONMENT";
// 一次性交接凭据存于 HKCU（普通权限与管理员实例均可见），读取后立即删除。
static const wchar_t* HANDOFF_KEY = L"Software\\MouseCycle\\Handoff";
static const wchar_t* HANDOFF_VAL_TOKEN = L"Token";
static const wchar_t* HANDOFF_VAL_TS = L"Ts";
static const wchar_t* HANDOFF_VAL_SETUP = L"Setup";
static const ULONGLONG HANDOFF_TTL_MS = 60000;  // 交接凭据 60 秒有效

static const wchar_t* PYI_PRIVATE_ENV[] = {
    L"_PYI_ARCHIVE_FILE",
    L"_PYI_APPLICATION_HOME_DIR",
    L"_PYI_PARENT_PROCESS_LEVEL",
    L"_PYI_SPLASH_IPC",
    L"_MEIPASS",
    L"_MEIPASS2",
};

static const wchar_t* TRAY_CLASS_NAME = L"MouseCycleTrayWindow";
static const wchar_t* SETTINGS_CLASS_NAME = L"MouseCycleSettingsWindow";

static const UINT TRAY_MSG = WM_APP + 1;
static const UINT ACTION_JUMP_MSG = WM_APP + 2;
static const UINT ACTION_MOVE_MSG = WM_APP + 3;
static const UINT ACTION_SWIPE_PREV_MSG = WM_APP + 4;  // 滑动手势：上一个屏幕
static const UINT ACTION_SWIPE_NEXT_MSG = WM_APP + 5;  // 滑动手势：下一个屏幕

// 滑动手势：触发距离（像素）与倾斜系数。dy <= dx * SWIPE_SLOPE 视为水平滑动。
// SWIPE_SLOPE = 0.5 对应夹角 arctan(0.5) ≈ 26.565°。
static const int SWIPE_DEFAULT_DISTANCE = 100;
static const int SWIPE_MIN_DISTANCE = 30;
static const int SWIPE_MAX_DISTANCE = 600;
static const double SWIPE_SLOPE = 0.5;

// “原地右键单击”容差：上下、左右位移均不超过该值才算原地单击（执行跳屏）。
// Windows 自身拖拽阈值 SM_CXDRAG/SM_CYDRAG 默认为 4px，常规点击容差取 3~5px。
// 位移超过该值又达不到滑动生效区间（见下方 RBUTTONUP 判定）时，手势直接丢弃、不触发任何操作。
static const int CLICK_TOLERANCE_PX = 5;

static const UINT_PTR IDC_FOLLOW = 1001;
static const UINT_PTR IDC_LIST = 1002;
static const UINT_PTR IDC_UP = 1003;
static const UINT_PTR IDC_DOWN = 1004;
static const UINT_PTR IDC_SAVE = 1005;
static const UINT_PTR IDC_CANCEL = 1006;
static const UINT_PTR IDC_ORDER_TEXT = 1007;
static const UINT_PTR IDC_WL_ENABLE = 1008;
static const UINT_PTR IDC_WL_EDIT = 1009;
static const UINT_PTR IDC_WL_ADD = 1010;
static const UINT_PTR IDC_WL_LIST = 1012;
static const UINT_PTR IDC_WL_REMOVE = 1013;
static const UINT_PTR IDC_WL_BROWSE = 1014;
static const UINT_PTR IDC_ADMIN_STATUS = 1015;
static const UINT_PTR IDC_ELEVATE = 1016;
static const UINT_PTR IDC_AUTOSTART_STATUS = 1018;
static const UINT_PTR IDC_SWIPE_DIST = 1019;   // 滑动距离输入框
static const UINT_PTR IDC_SWIPE_TEXT = 1020;   // 滑动距离说明文字（随配置更新）
static const UINT_PTR IDC_SWIPE_H = 1021;      // 滑动方向：左右平移
static const UINT_PTR IDC_SWIPE_V = 1022;      // 滑动方向：上下平移
static const UINT_PTR IDC_JUMP_ENABLE = 1023;  // 启用光标跳转（Ctrl+右键单击）
static const UINT_PTR IDC_COMBO_ENABLE = 1024; // 启用组合键移窗（Ctrl+左右键）
static const UINT_PTR IDC_SWIPE_ENABLE = 1025; // 启用滑动移窗（Ctrl+右键滑动）

static const DWORD LOG_MAX_BYTES = 512 * 1024;
static const DWORD CFG_READ_LIMIT = 4 * 1024 * 1024;

// ---------- 全局状态 ----------
struct MonitorInfo {
    HMONITOR hm;
    int left, top, right, bottom;
    int display_num;   // 屏幕编号：EnumDisplayMonitors 枚举顺序（1 起），与 Windows 显示设置里的编号一致
    bool primary;
};

struct AppError {
    std::wstring msg;
};

static std::wstring g_exe_path;
static std::wstring g_app_dir;
static std::wstring g_config_path;
static std::wstring g_log_path;

static bool g_has_order = false;
static std::vector<int> g_order;
static bool g_log_enabled = false;
static bool g_cursor_follow = true;
static int g_swipe_distance = SWIPE_DEFAULT_DISTANCE;
static bool g_swipe_vertical = false;   // false=左右平移（默认），true=上下平移
static bool g_jump_enabled = true;      // 启用光标跳转（Ctrl+右键单击移动光标）
static bool g_combo_enabled = true;     // 启用组合键移窗（Ctrl+左右键同时按下）
static bool g_swipe_enabled = true;     // 启用滑动移窗（Ctrl+右键滑动）
static bool g_whitelist_enabled = false;
static std::vector<std::wstring> g_whitelist;

static HHOOK g_hook = nullptr;
static HANDLE g_mutex = nullptr;
static volatile bool g_running = true;

static HWND g_tray_hwnd = nullptr;
static NOTIFYICONDATAW g_tray_nid{};
static bool g_tray_added = false;
static HICON g_tray_hicon = nullptr;
static bool g_tray_icon_owned = false;

static HWND g_settings_hwnd = nullptr;
static bool g_settings_class_registered = false;
static std::vector<int> g_settings_order;
static std::vector<MonitorInfo> g_settings_monitors;
static std::vector<std::wstring> g_settings_whitelist;
static HICON g_settings_hicon = nullptr;
static bool g_settings_icon_owned = false;

static bool g_pending_takeover = false;
static bool g_pending_setup_task = false;
static std::wstring g_handoff_token;   // 本次启动携带的一次性交接 token（已校验通过）
static volatile bool g_ui_modal = false;

static HWND g_fg_hwnd_cache = nullptr;
static std::wstring g_fg_path_cache;
static std::wstring g_fg_name_cache;

static bool g_gesture_active = false;
static bool g_left_down = false;
static bool g_right_down = false;
static bool g_left_swallow = false;
static bool g_combo_triggered = false;
// 滑动手势：右键按下时记录起点，松开时按总位移判断短按跳屏 / 水平滑动切换
static POINT g_swipe_start{0, 0};
static bool g_swipe_tracking = false;
// 组合移窗（Ctrl+左键+右键）的第一个按键起点与坐标，用于“原地”5px 判定
static POINT g_combo_start{0, 0};
static bool g_combo_start_set = false;

// 异步日志
static CRITICAL_SECTION g_log_cs;
static bool g_log_cs_inited = false;
static HANDLE g_log_event = nullptr;
static HANDLE g_log_thread = nullptr;
static std::deque<std::wstring> g_log_queue;
static bool g_log_stop = false;

// ---------- 界面语言（跟随系统语言，可用配置 lang=zh/en 强制）----------
enum UiLang { UI_LANG_ZH = 0, UI_LANG_EN = 1 };
static UiLang g_ui_lang = UI_LANG_ZH;
static std::wstring g_lang_setting = L"auto";  // auto / zh / en

static void apply_language_setting() {
    if (g_lang_setting == L"zh") {
        g_ui_lang = UI_LANG_ZH;
    } else if (g_lang_setting == L"en") {
        g_ui_lang = UI_LANG_EN;
    } else {
        LANGID lid = GetUserDefaultUILanguage();
        g_ui_lang = (PRIMARYLANGID(lid) == LANG_CHINESE) ? UI_LANG_ZH : UI_LANG_EN;
    }
}
static bool is_en() { return g_ui_lang == UI_LANG_EN; }
static std::wstring tr(const wchar_t* zh, const wchar_t* en) {
    return std::wstring(g_ui_lang == UI_LANG_EN ? en : zh);
}

// ---------- 前向声明 ----------
static void log_msg(const std::wstring& msg);
static void say(const std::wstring& msg);
static void clear_gesture_state();
static void refresh_foreground_process();
static bool foreground_blocked();
static std::wstring browse_exe_path(HWND hwnd);
static void jump_to_next_monitor();
static void move_active_window_to_next_monitor();
static bool is_admin();
static void restart_as_admin(HWND hwnd);
static void drop_to_normal(HWND hwnd);
static bool acquire_single_instance();
static std::wstring app_data_dir();
static void migrate_legacy_config(const std::wstring& data_dir);
static std::wstring gen_handoff_token();
static void write_handoff(const std::wstring& token, bool setup_task);
static bool read_and_clear_handoff(const std::wstring& token, bool& takeover, bool& setup_task);
static std::wstring autostart_command();
static bool is_run_autostart_enabled();
static bool set_run_autostart(bool enable);
static bool task_exists();
static bool create_task();
static bool delete_task();
static int autostart_mode();
static bool set_autostart(bool enable);
static void resetup_task_if_needed();
static void show_settings_dialog(HINSTANCE hmod);
static void settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result);
static void tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result);
static LRESULT CALLBACK settings_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
static LRESULT CALLBACK tray_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
static LRESULT CALLBACK low_level_mouse_proc(int nCode, WPARAM wParam, LPARAM lParam);

// ---------- 基础工具 ----------
static bool is_ws(wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\n' || c == L'\r' || c == L'\f' || c == L'\v';
}

static std::wstring trim_ws(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && is_ws(s[a])) ++a;
    while (b > a && is_ws(s[b - 1])) --b;
    return s.substr(a, b - a);
}

static std::wstring lower_w(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

static bool ieq(const std::wstring& a, const wchar_t* b) {
    return _wcsicmp(a.c_str(), b) == 0;
}

static std::wstring basename_of(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return path;
    return path.substr(pos + 1);
}

static std::wstring dirname_of(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    return path.substr(0, pos);
}

static std::wstring get_exe_path() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD n = GetModuleFileNameW(NULL, buf.data(), (DWORD)buf.size());
        if (n == 0) return L"";
        if (n < buf.size() - 1) {
            buf.resize(n);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

// ---------- 数据目录（H1：配置/日志与可执行目录解耦）----------
// 配置与日志改存 %APPDATA%\MouseCycle，使 exe 可安装到受 ACL 保护的
// Program Files 目录，切断"最高权限自启动任务指向用户可写 exe"的提权链。
static std::wstring app_data_dir() {
    wchar_t path[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, SHGFP_TYPE_CURRENT, path))) {
        std::wstring dir = std::wstring(path) + L"\\MouseCycle";
        CreateDirectoryW(dir.c_str(), NULL);  // 已存在时返回 ERROR_ALREADY_EXISTS，忽略
        if (GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES) return dir;
    }
    return g_app_dir;  // 极端情况下回退到 exe 同目录（保持可用）
}

// 一次性迁移：旧版把 config.json 放在 exe 同目录。若新目录尚无配置而旧位置有，
// 复制过去（保留旧文件，绝不删除，避免任何数据丢失）。日志不迁移（仅追加诊断信息）。
static void migrate_legacy_config(const std::wstring& data_dir) {
    std::wstring old_cfg = g_app_dir + L"\\config.json";
    std::wstring new_cfg = data_dir + L"\\config.json";
    if (GetFileAttributesW(new_cfg.c_str()) != INVALID_FILE_ATTRIBUTES) return;
    if (GetFileAttributesW(old_cfg.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    if (CopyFileW(old_cfg.c_str(), new_cfg.c_str(), TRUE)) {
        OutputDebugStringW(L"[MouseCycle] config migrated from exe dir to %APPDATA%\n");
    }
}

static std::string wide_to_utf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, NULL, NULL);
    return out;
}

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0);
    if (n <= 0) return std::wstring();
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

static std::wstring mb_to_wide_cp(const std::string& s, UINT cp) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), NULL, 0);
    if (n <= 0) return utf8_to_wide(s);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(cp, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

static std::wstring winerr(DWORD e) {
    std::wstring s = L"WinError " + std::to_wstring(e);
    LPWSTR buf = nullptr;
    DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        NULL, e, 0, (LPWSTR)&buf, 0, NULL);
    if (n && buf) {
        std::wstring m(buf, n);
        while (!m.empty() && (m.back() == L'\r' || m.back() == L'\n' || m.back() == L' '))
            m.pop_back();
        s += L": " + m;
    }
    if (buf) LocalFree(buf);
    return s;
}

static void say(const std::wstring& msg) {
    OutputDebugStringW(msg.c_str());
    OutputDebugStringW(L"\n");
}

static void msgbox(HWND h, const std::wstring& text, UINT flags) {
    MessageBoxW(h, text.c_str(), L"MouseCycle", flags);
}

// ---------- 异步日志 ----------
static void write_log_line(const std::wstring& line) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(g_log_path.c_str(), GetFileExInfoStandard, &fad)) {
        ULARGE_INTEGER sz;
        sz.HighPart = fad.nFileSizeHigh;
        sz.LowPart = fad.nFileSizeLow;
        if (sz.QuadPart >= LOG_MAX_BYTES) {
            std::wstring backup = g_log_path + L".1";
            DeleteFileW(backup.c_str());
            MoveFileExW(g_log_path.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
    }
    std::string u8 = wide_to_utf8(line);
    HANDLE h = CreateFileW(
        g_log_path.c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(h, u8.data(), (DWORD)u8.size(), &written, NULL);
        CloseHandle(h);
    }
}

static DWORD WINAPI log_thread_proc(LPVOID) {
    for (;;) {
        WaitForSingleObject(g_log_event, INFINITE);
        std::vector<std::wstring> batch;
        bool stopping = false;
        EnterCriticalSection(&g_log_cs);
        batch.assign(g_log_queue.begin(), g_log_queue.end());
        g_log_queue.clear();
        stopping = g_log_stop;
        LeaveCriticalSection(&g_log_cs);
        for (auto& line : batch) write_log_line(line);
        if (stopping) break;
    }
    return 0;
}

static void start_log_thread() {
    if (g_log_thread) return;
    if (!g_log_cs_inited) {
        InitializeCriticalSection(&g_log_cs);
        g_log_cs_inited = true;
    }
    g_log_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_log_thread = CreateThread(NULL, 0, log_thread_proc, NULL, 0, NULL);
}

static void stop_log_thread() {
    if (!g_log_thread) return;
    EnterCriticalSection(&g_log_cs);
    g_log_stop = true;
    LeaveCriticalSection(&g_log_cs);
    if (g_log_event) SetEvent(g_log_event);
    WaitForSingleObject(g_log_thread, 5000);
    CloseHandle(g_log_thread);
    g_log_thread = NULL;
    if (g_log_event) {
        CloseHandle(g_log_event);
        g_log_event = NULL;
    }
}

// 空闲时回收工作集：不改变私有提交内存，只把驻留页换出，降低任务管理器可见占用。
static void trim_working_set() {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

static void log_msg(const std::wstring& msg) {
    if (!g_log_enabled || !g_log_cs_inited || !g_log_event) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t ts[48];
    swprintf(ts, 48, L"%04d-%02d-%02d %02d:%02d:%02d ",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring line = std::wstring(ts) + msg + L"\n";
    EnterCriticalSection(&g_log_cs);
    g_log_queue.push_back(line);
    LeaveCriticalSection(&g_log_cs);
    SetEvent(g_log_event);
}

// ---------- 环境变量小工具 ----------
static bool env_get(const std::wstring& key, std::wstring& val) {
    DWORD n = GetEnvironmentVariableW(key.c_str(), NULL, 0);
    if (n == 0) return false;
    std::wstring buf(n, L'\0');
    DWORD m = GetEnvironmentVariableW(key.c_str(), buf.data(), n);
    if (m == 0 || m >= n) return false;
    buf.resize(m);
    val = buf;
    return true;
}

static void env_clear(const std::wstring& key) {
    SetEnvironmentVariableW(key.c_str(), NULL);
}

static void env_set(const std::wstring& key, const std::wstring& val) {
    SetEnvironmentVariableW(key.c_str(), val.c_str());
}

// ---------- 一次性交接凭据（M2）----------
// 用 32 位十六进制随机串作为本次提权/降权 relay 的一次性凭据，
// 经命令行传给新实例；同时在 HKCU 登记，新实例校验一致且未过期后才授权
// takeover/setup_task，读取后立即删除（不可 replay）。
static std::wstring gen_handoff_token() {
    HCRYPTPROV prov = 0;
    if (!CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT))
        return std::wstring();
    unsigned char bytes[16] = {0};
    BOOL ok = CryptGenRandom(prov, sizeof(bytes), bytes);
    CryptReleaseContext(prov, 0);
    if (!ok) return std::wstring();
    static const wchar_t* hex = L"0123456789abcdef";
    std::wstring token;
    token.reserve(32);
    for (unsigned char b : bytes) {
        token.push_back(hex[b >> 4]);
        token.push_back(hex[b & 0x0F]);
    }
    return token;
}

static void write_handoff(const std::wstring& token, bool setup_task) {
    if (token.empty()) return;
    HKEY hk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, HANDOFF_KEY, 0, NULL, 0, KEY_SET_VALUE,
                        NULL, &hk, NULL) != ERROR_SUCCESS)
        return;
    RegSetValueExW(hk, HANDOFF_VAL_TOKEN, 0, REG_SZ,
                   (const BYTE*)token.c_str(), (DWORD)((token.size() + 1) * sizeof(wchar_t)));
    ULONGLONG now = GetTickCount64();
    RegSetValueExW(hk, HANDOFF_VAL_TS, 0, REG_QWORD,
                   (const BYTE*)&now, sizeof(now));
    DWORD setup_dword = setup_task ? 1 : 0;
    RegSetValueExW(hk, HANDOFF_VAL_SETUP, 0, REG_DWORD,
                   (const BYTE*)&setup_dword, sizeof(setup_dword));
    RegFlushKey(hk);
    RegCloseKey(hk);
}

static bool read_and_clear_handoff(const std::wstring& token, bool& takeover, bool& setup_task) {
    takeover = false;
    setup_task = false;
    if (token.empty()) return false;
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, HANDOFF_KEY, 0, KEY_READ | KEY_WRITE, &hk) != ERROR_SUCCESS)
        return false;

    bool authorized = false;
    // 读 Token（REG_SZ）
    wchar_t stored[128] = {0};
    DWORD stored_len = sizeof(stored);
    DWORD type = 0;
    LONG r = RegQueryValueExW(hk, HANDOFF_VAL_TOKEN, NULL, &type,
                              (BYTE*)stored, &stored_len);
    if (r == ERROR_SUCCESS && type == REG_SZ) {
        stored[127] = L'\0';
        std::wstring s(stored);
        // 时间戳（REG_QWORD）与时效
        ULONGLONG ts = 0;
        DWORD ts_len = sizeof(ts), ts_type = 0;
        LONG tr = RegQueryValueExW(hk, HANDOFF_VAL_TS, NULL, &ts_type,
                                   (BYTE*)&ts, &ts_len);
        if (tr == ERROR_SUCCESS && ts_type == REG_QWORD &&
            s == token && GetTickCount64() - ts <= HANDOFF_TTL_MS) {
            authorized = true;
            DWORD setup = 0, slen = sizeof(setup), stype = 0;
            if (RegQueryValueExW(hk, HANDOFF_VAL_SETUP, NULL, &stype,
                                 (BYTE*)&setup, &slen) == ERROR_SUCCESS && stype == REG_DWORD)
                setup_task = (setup != 0);
            takeover = true;
        }
    }
    // 一次性：无论校验结果如何都清除凭据，杜绝 replay。
    RegDeleteValueW(hk, HANDOFF_VAL_TOKEN);
    RegDeleteValueW(hk, HANDOFF_VAL_TS);
    RegDeleteValueW(hk, HANDOFF_VAL_SETUP);
    RegCloseKey(hk);
    return authorized;
}

// ---------- JSON ----------
struct JVal {
    enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = NUL;
    bool b = false;
    long long n = 0;
    bool is_int = false;
    std::wstring s;
    std::vector<JVal> arr;
    std::vector<std::pair<std::wstring, JVal>> obj;

    const JVal* get(const wchar_t* key) const {
        if (type != OBJ) return nullptr;
        for (auto& kv : obj)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
};

class JsonParser {
   public:
    explicit JsonParser(const std::wstring& t) : text(t) {}

    bool parse(JVal& out) {
        pos = 0;
        ok = true;
        skip_ws();
        if (!parse_value(out)) return false;
        skip_ws();
        return ok && pos == text.size();
    }

   private:
    const std::wstring& text;
    size_t pos = 0;
    bool ok = true;

    void skip_ws() {
        while (pos < text.size() && is_ws(text[pos])) ++pos;
    }

    bool parse_value(JVal& out) {
        if (pos >= text.size()) return false;
        wchar_t c = text[pos];
        if (c == L'{') return parse_object(out);
        if (c == L'[') return parse_array(out);
        if (c == L'"') {
            out.type = JVal::STR;
            return parse_string(out.s);
        }
        if (c == L't' && text.compare(pos, 4, L"true") == 0) {
            pos += 4;
            out.type = JVal::BOOL;
            out.b = true;
            return true;
        }
        if (c == L'f' && text.compare(pos, 5, L"false") == 0) {
            pos += 5;
            out.type = JVal::BOOL;
            out.b = false;
            return true;
        }
        if (c == L'n' && text.compare(pos, 4, L"null") == 0) {
            pos += 4;
            out.type = JVal::NUL;
            return true;
        }
        if (c == L'-' || (c >= L'0' && c <= L'9')) return parse_number(out);
        return false;
    }

    bool parse_object(JVal& out) {
        out.type = JVal::OBJ;
        ++pos;  // {
        skip_ws();
        if (pos < text.size() && text[pos] == L'}') {
            ++pos;
            return true;
        }
        for (;;) {
            skip_ws();
            if (pos >= text.size() || text[pos] != L'"') return false;
            std::wstring key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos >= text.size() || text[pos] != L':') return false;
            ++pos;
            skip_ws();
            JVal val;
            if (!parse_value(val)) return false;
            out.obj.emplace_back(key, std::move(val));
            skip_ws();
            if (pos < text.size() && text[pos] == L',') {
                ++pos;
                continue;
            }
            if (pos < text.size() && text[pos] == L'}') {
                ++pos;
                return true;
            }
            return false;
        }
    }

    bool parse_array(JVal& out) {
        out.type = JVal::ARR;
        ++pos;  // [
        skip_ws();
        if (pos < text.size() && text[pos] == L']') {
            ++pos;
            return true;
        }
        for (;;) {
            skip_ws();
            JVal val;
            if (!parse_value(val)) return false;
            out.arr.push_back(std::move(val));
            skip_ws();
            if (pos < text.size() && text[pos] == L',') {
                ++pos;
                continue;
            }
            if (pos < text.size() && text[pos] == L']') {
                ++pos;
                return true;
            }
            return false;
        }
    }

    static int hexval(wchar_t c) {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'a' && c <= L'f') return c - L'a' + 10;
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        return -1;
    }

    bool parse_string(std::wstring& out) {
        if (pos >= text.size() || text[pos] != L'"') return false;
        ++pos;
        out.clear();
        while (pos < text.size()) {
            wchar_t c = text[pos++];
            if (c == L'"') return true;
            if (c != L'\\') {
                out.push_back(c);
                continue;
            }
            if (pos >= text.size()) return false;
            wchar_t e = text[pos++];
            switch (e) {
                case L'"': out.push_back(L'"'); break;
                case L'\\': out.push_back(L'\\'); break;
                case L'/': out.push_back(L'/'); break;
                case L'b': out.push_back(L'\b'); break;
                case L'f': out.push_back(L'\f'); break;
                case L'n': out.push_back(L'\n'); break;
                case L'r': out.push_back(L'\r'); break;
                case L't': out.push_back(L'\t'); break;
                case L'u': {
                    if (pos + 4 > text.size()) return false;
                    int v = 0;
                    for (int i = 0; i < 4; ++i) {
                        int h = hexval(text[pos + i]);
                        if (h < 0) return false;
                        v = (v << 4) | h;
                    }
                    pos += 4;
                    out.push_back((wchar_t)v);
                    break;
                }
                default:
                    return false;
            }
        }
        return false;
    }

    bool parse_number(JVal& out) {
        size_t start = pos;
        if (pos < text.size() && text[pos] == L'-') ++pos;
        size_t digits_start = pos;
        while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') ++pos;
        if (pos == digits_start) return false;
        bool is_int = true;
        if (pos < text.size() && text[pos] == L'.') {
            is_int = false;
            ++pos;
            while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') ++pos;
        }
        if (pos < text.size() && (text[pos] == L'e' || text[pos] == L'E')) {
            is_int = false;
            ++pos;
            if (pos < text.size() && (text[pos] == L'+' || text[pos] == L'-')) ++pos;
            while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') ++pos;
        }
        std::wstring tok = text.substr(start, pos - start);
        out.type = JVal::NUM;
        out.is_int = is_int;
        out.n = is_int ? _wtoi64(tok.c_str()) : 0;
        return true;
    }
};

static bool truthy(const JVal* v) {
    if (!v) return false;
    switch (v->type) {
        case JVal::BOOL: return v->b;
        case JVal::NUM: return v->n != 0;
        case JVal::STR: return !v->s.empty();
        case JVal::ARR: return !v->arr.empty();
        case JVal::OBJ: return !v->obj.empty();
        default: return false;
    }
}

// ---------- 配置 ----------
static std::vector<std::wstring> normalize_whitelist(const std::vector<std::wstring>& items) {
    std::vector<std::wstring> result;
    for (auto x : items) {
        std::wstring s = trim_ws(x);
        for (auto& c : s)
            if (c == L'/') c = L'\\';
        s = lower_w(s);
        size_t a = 0, b = s.size();
        while (a < b && s[a] == L'"') ++a;
        while (b > a && s[b - 1] == L'"') --b;
        s = s.substr(a, b - a);
        if (s.empty()) continue;
        bool dup = false;
        for (auto& e : result)
            if (e == s) {
                dup = true;
                break;
            }
        if (!dup) result.push_back(s);
    }
    return result;
}

static std::vector<int> normalize_order(const std::vector<int>& order, int count) {
    std::vector<int> result;
    std::vector<bool> seen((size_t)(count > 0 ? count : 0), false);
    if (count > 0) {
        for (int x : order) {
            if (x >= 0 && x < count && !seen[(size_t)x]) {
                seen[(size_t)x] = true;
                result.push_back(x);
            }
        }
        for (int i = 0; i < count; ++i)
            if (!seen[(size_t)i]) result.push_back(i);
    }
    return result;
}

static void reset_config_defaults() {
    g_lang_setting = L"auto";
    apply_language_setting();
    g_has_order = false;
    g_order.clear();
    g_log_enabled = false;
    g_cursor_follow = true;
    g_swipe_distance = SWIPE_DEFAULT_DISTANCE;
    g_swipe_vertical = false;
    g_jump_enabled = true;
    g_combo_enabled = true;
    g_swipe_enabled = true;
    g_whitelist_enabled = false;
    g_whitelist.clear();
}

static void apply_config_json(const JVal& root) {
    if (root.type != JVal::OBJ) return;
    if (const JVal* lg = root.get(L"lang")) {
        if (lg->type == JVal::STR && (lg->s == L"zh" || lg->s == L"en" || lg->s == L"auto"))
            g_lang_setting = lg->s;
        apply_language_setting();
    }
    if (const JVal* v = root.get(L"log")) g_log_enabled = truthy(v);
    if (const JVal* order = root.get(L"order")) {
        if (order->type == JVal::ARR && !order->arr.empty()) {
            bool ok = true;
            std::vector<int> vals;
            for (auto& item : order->arr) {
                if (item.type != JVal::NUM || !item.is_int) {
                    ok = false;
                    break;
                }
                vals.push_back((int)item.n);
            }
            if (ok) {
                g_order = vals;
                g_has_order = true;
            }
        }
    }
    if (const JVal* cf = root.get(L"cursor_follow_on_move"))
        g_cursor_follow = truthy(cf);
    if (const JVal* sd = root.get(L"swipe_distance")) {
        if (sd->type == JVal::NUM) {
            int v = (int)sd->n;
            if (v < SWIPE_MIN_DISTANCE) v = SWIPE_MIN_DISTANCE;
            if (v > SWIPE_MAX_DISTANCE) v = SWIPE_MAX_DISTANCE;
            g_swipe_distance = v;
        }
    }
    if (const JVal* sa = root.get(L"swipe_axis")) {
        if (sa->type == JVal::STR) g_swipe_vertical = (sa->s == L"vertical");
    }
    if (const JVal* je = root.get(L"jump_enabled"))
        g_jump_enabled = truthy(je);
    if (const JVal* ce = root.get(L"combo_move_enabled"))
        g_combo_enabled = truthy(ce);
    if (const JVal* se = root.get(L"swipe_enabled"))
        g_swipe_enabled = truthy(se);
    if (const JVal* we = root.get(L"whitelist_enabled"))
        g_whitelist_enabled = truthy(we);
    if (const JVal* wl = root.get(L"whitelist")) {
        if (wl->type == JVal::ARR) {
            std::vector<std::wstring> items;
            for (auto& item : wl->arr)
                if (item.type == JVal::STR) items.push_back(item.s);
            g_whitelist = normalize_whitelist(items);
        } else {
            g_whitelist.clear();
        }
    }
}

static void load_config() {
    reset_config_defaults();
    HANDLE h = CreateFileW(g_config_path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) {
            // 读取失败按默认配置运行
        }
        return;
    }
    std::string raw;
    char buf[8192];
    DWORD got = 0;
    while (raw.size() < CFG_READ_LIMIT && ReadFile(h, buf, sizeof(buf), &got, NULL) && got > 0)
        raw.append(buf, got);
    CloseHandle(h);
    if (raw.empty()) return;
    std::wstring text = utf8_to_wide(raw);
    if (!text.empty() && text[0] == 0xFEFF) text.erase(text.begin());
    JVal root;
    JsonParser parser(text);
    if (!parser.parse(root) || root.type != JVal::OBJ) {
        log_msg(L"config load failed: parse error");
        return;
    }
    apply_config_json(root);
}

static std::string json_quote(const std::wstring& s) {
    std::wstring r = L"\"";
    for (wchar_t c : s) {
        switch (c) {
            case L'"': r += L"\\\""; break;
            case L'\\': r += L"\\\\"; break;
            case L'\b': r += L"\\b"; break;
            case L'\f': r += L"\\f"; break;
            case L'\n': r += L"\\n"; break;
            case L'\r': r += L"\\r"; break;
            case L'\t': r += L"\\t"; break;
            default:
                if (c < 0x20) {
                    wchar_t b[8];
                    swprintf(b, 8, L"\\u%04x", (unsigned)c);
                    r += b;
                } else {
                    r.push_back(c);
                }
        }
    }
    r += L"\"";
    return wide_to_utf8(r);
}

static bool save_config() {
    std::wstring s = L"{\n";
    s += L"  \"order\": ";
    std::vector<int> ord = g_has_order ? g_order : std::vector<int>();
    if (ord.empty()) {
        s += L"[]";
    } else {
        s += L"[\n";
        for (size_t i = 0; i < ord.size(); ++i) {
            s += L"    " + std::to_wstring(ord[i]);
            if (i + 1 < ord.size()) s += L",";
            s += L"\n";
        }
        s += L"  ]";
    }
    s += L",\n";
    s += std::wstring(L"  \"cursor_follow_on_move\": ") + (g_cursor_follow ? L"true" : L"false") + L",\n";
    s += std::wstring(L"  \"lang\": \"") + g_lang_setting + L"\",\n";
    s += std::wstring(L"  \"swipe_distance\": ") + std::to_wstring(g_swipe_distance) + L",\n";
    s += std::wstring(L"  \"swipe_axis\": \"") + (g_swipe_vertical ? L"vertical" : L"horizontal") + L"\",\n";
    s += std::wstring(L"  \"jump_enabled\": ") + (g_jump_enabled ? L"true" : L"false") + L",\n";
    s += std::wstring(L"  \"combo_move_enabled\": ") + (g_combo_enabled ? L"true" : L"false") + L",\n";
    s += std::wstring(L"  \"swipe_enabled\": ") + (g_swipe_enabled ? L"true" : L"false") + L",\n";
    s += std::wstring(L"  \"log\": ") + (g_log_enabled ? L"true" : L"false") + L",\n";
    s += std::wstring(L"  \"whitelist_enabled\": ") + (g_whitelist_enabled ? L"true" : L"false") + L",\n";
    s += L"  \"whitelist\": ";
    if (g_whitelist.empty()) {
        s += L"[]\n";
    } else {
        s += L"[\n";
        for (size_t i = 0; i < g_whitelist.size(); ++i) {
            s += L"    " + utf8_to_wide(json_quote(g_whitelist[i]));
            if (i + 1 < g_whitelist.size()) s += L",";
            s += L"\n";
        }
        s += L"  ]\n";
    }
    s += L"}\n";
    std::string u8 = wide_to_utf8(s);
    HANDLE h = CreateFileW(g_config_path.c_str(), GENERIC_WRITE, 0, NULL,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        log_msg(L"config save failed: " + winerr(GetLastError()));
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, u8.data(), (DWORD)u8.size(), &written, NULL);
    CloseHandle(h);
    if (!ok || written != (DWORD)u8.size()) {
        log_msg(L"config save failed: write error");
        return false;
    }
    log_msg(L"config saved: order_count=" + std::to_wstring(g_order.size()) +
            L" follow=" + (g_cursor_follow ? L"True" : L"False") +
            L" swipe_distance=" + std::to_wstring(g_swipe_distance) +
            L" axis=" + std::wstring(g_swipe_vertical ? L"vertical" : L"horizontal") +
            L" jump=" + (g_jump_enabled ? L"True" : L"False") +
            L" combo=" + (g_combo_enabled ? L"True" : L"False") +
            L" swipe=" + (g_swipe_enabled ? L"True" : L"False") +
            L" wl_enabled=" + (g_whitelist_enabled ? L"True" : L"False") +
            L" wl_count=" + std::to_wstring(g_whitelist.size()));
    return true;
}

// ---------- 显示器 ----------
static BOOL CALLBACK enum_mon_proc(HMONITOR hm, HDC, LPRECT rc, LPARAM lp) {
    auto* v = reinterpret_cast<std::vector<MonitorInfo>*>(lp);
    MonitorInfo m{};
    m.hm = hm;
    m.left = rc->left;
    m.top = rc->top;
    m.right = rc->right;
    m.bottom = rc->bottom;
    // Windows 显示设置“标识”里的数字对应设备名 \\.\DISPLAYn 的 n。
    // 实测 EnumDisplayMonitors 的枚举顺序可能与它不一致（例如枚举到
    // DISPLAY1 / DISPLAY3 / DISPLAY2，而设置里显示的是 1 / 2 / 3），
    // 所以优先解析 szDevice 后缀；解析失败时才回退到枚举序号。
    int enum_num = (int)v->size() + 1;
    m.display_num = enum_num;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    BOOL got_info = GetMonitorInfoW(hm, reinterpret_cast<MONITORINFO*>(&info));
    m.primary = got_info && (info.dwFlags & MONITORINFOF_PRIMARY);
    if (got_info) {
        const wchar_t* p = wcsstr(info.szDevice, L"DISPLAY");
        if (p) {
            p += 7;  // wcslen(L"DISPLAY")
            if (*p >= L'0' && *p <= L'9') {
                int n = 0;
                while (*p >= L'0' && *p <= L'9') {
                    n = n * 10 + (*p - L'0');
                    ++p;
                }
                if (n > 0) m.display_num = n;
            }
        }
    }
    v->push_back(m);
    return TRUE;
}

static std::vector<MonitorInfo> get_monitors() {
    std::vector<MonitorInfo> v;
    EnumDisplayMonitors(NULL, NULL, enum_mon_proc, (LPARAM)&v);
    std::stable_sort(v.begin(), v.end(), [](const MonitorInfo& a, const MonitorInfo& b) {
        if (a.left != b.left) return a.left < b.left;
        return a.top < b.top;
    });
    return v;
}

static std::wstring monitor_device_name(HMONITOR hm) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(hm, reinterpret_cast<MONITORINFO*>(&info))) return info.szDevice;
    return L"";
}

static int next_index(int cur_idx, int count) {
    std::vector<int> order = normalize_order(g_has_order ? g_order : std::vector<int>(), count);
    if (order.empty()) return 0;
    int pos = -1;
    for (int i = 0; i < (int)order.size(); ++i) {
        if (order[i] == cur_idx) {
            pos = i;
            break;
        }
    }
    if (pos < 0) return order[0];
    return order[(pos + 1) % count];
}

// 切换顺序里的上一个屏幕（左滑方向），到头循环到末尾。
static int prev_index(int cur_idx, int count) {
    std::vector<int> order = normalize_order(g_has_order ? g_order : std::vector<int>(), count);
    if (order.empty()) return 0;
    int pos = -1;
    for (int i = 0; i < (int)order.size(); ++i) {
        if (order[i] == cur_idx) {
            pos = i;
            break;
        }
    }
    if (pos < 0) return order[count - 1];
    return order[(pos - 1 + count) % count];
}

// ---------- 白名单 / 前台进程缓存 ----------
static void refresh_foreground_process() {
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        g_fg_hwnd_cache = nullptr;
        g_fg_path_cache.clear();
        g_fg_name_cache.clear();
        return;
    }
    if (hwnd == g_fg_hwnd_cache) return;

    std::wstring path, name;
    DWORD cur_pid = 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    cur_pid = pid;
    if (cur_pid) {
        HANDLE hproc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, cur_pid);
        if (hproc) {
            wchar_t buf[1024];
            DWORD sz = 1024;
            if (QueryFullProcessImageNameW(hproc, 0, buf, &sz)) {
                path = buf;
                name = lower_w(basename_of(path));
            }
            CloseHandle(hproc);
        }
    }
    g_fg_hwnd_cache = hwnd;
    std::wstring lowered = lower_w(path);
    for (auto& c : lowered)
        if (c == L'/') c = L'\\';
    g_fg_path_cache = lowered;
    g_fg_name_cache = name;
}

static bool foreground_blocked() {
    if (!g_whitelist_enabled || g_whitelist.empty()) return false;
    if (g_fg_path_cache.empty() && g_fg_name_cache.empty()) return false;
    for (auto& entry : g_whitelist) {
        if (entry.find(L'\\') != std::wstring::npos) {
            if (g_fg_path_cache == entry) return true;
        } else {
            if (g_fg_name_cache == entry) return true;
        }
    }
    return false;
}

static std::wstring browse_exe_path(HWND hwnd) {
    wchar_t buf[2048];
    buf[0] = L'\0';
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = is_en() ? L"Executable (*.exe)\0*.exe\0All files (*.*)\0*.*\0\0"
                              : L"可执行文件 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 2048;
    ofn.lpstrTitle = is_en() ? L"Select an executable to add to the whitelist"
                             : L"选择要加入白名单的可执行程序";
    ofn.lpstrDefExt = L"exe";
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                OFN_HIDEREADONLY | OFN_NOCHANGEDIR | OFN_ENABLESIZING;
    g_ui_modal = true;
    BOOL ok = GetOpenFileNameW(&ofn);
    g_ui_modal = false;
    if (!ok) return L"";
    std::wstring chosen = buf;
    chosen = trim_ws(chosen);
    for (auto& c : chosen)
        if (c == L'/') c = L'\\';
    return lower_w(chosen);
}

// ---------- 动作（主线程执行）----------
static void post_action(UINT msg) {
    if (g_tray_hwnd && IsWindow(g_tray_hwnd)) {
        PostMessageW(g_tray_hwnd, msg, 0, 0);
        return;
    }
    log_msg(L"post action failed: no target window");
}

static void jump_to_next_monitor() {
    std::vector<MonitorInfo> monitors = get_monitors();
    if (monitors.empty()) {
        log_msg(L"no monitor found");
        return;
    }
    POINT pt{};
    GetCursorPos(&pt);
    // 与移窗保持一致：用系统 API 判定光标所在屏，避免手写矩形命中在负坐标副屏 /
    // DPI 缩放 / 屏幕边界处判错当前屏（这正是"移窗顺序对、跳屏顺序错"的差异来源）。
    HMONITOR hmon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    int cur_idx = -1;
    for (int i = 0; i < (int)monitors.size(); ++i) {
        if (monitors[(size_t)i].hm == hmon) {
            cur_idx = i;
            break;
        }
    }
    if (cur_idx < 0) cur_idx = 0;
    int next_idx = next_index(cur_idx, (int)monitors.size());
    const auto& m = monitors[(size_t)next_idx];
    int x = m.left + (m.right - m.left) / 2;
    int y = m.top + (m.bottom - m.top) / 2;
    BOOL ok = SetCursorPos(x, y);
    log_msg(L"jump screen " + std::to_wstring(monitors[(size_t)cur_idx].display_num) + L" -> " +
            std::to_wstring(m.display_num) + L" (total=" + std::to_wstring(monitors.size()) +
            L") cursor=(" + std::to_wstring(pt.x) + L"," + std::to_wstring(pt.y) +
            L") pos=(" + std::to_wstring(x) + L"," + std::to_wstring(y) +
            L") ok=" + (ok ? L"True" : L"False"));
}

// dir: +1 = 切换顺序里的下一个（右滑 / Ctrl+左右键），-1 = 上一个（左滑）
static void move_active_window_to_monitor(int dir) {
    std::vector<MonitorInfo> monitors = get_monitors();
    if (monitors.empty()) {
        log_msg(L"no monitor found (window move)");
        return;
    }
    HWND hwnd = GetForegroundWindow();
    if (!hwnd) {
        log_msg(L"no foreground window");
        return;
    }
    HMONITOR hmon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    int cur_idx = -1;
    for (int i = 0; i < (int)monitors.size(); ++i) {
        if (monitors[(size_t)i].hm == hmon) {
            cur_idx = i;
            break;
        }
    }
    if (cur_idx < 0) cur_idx = 0;
    int next_idx = (dir >= 0)
        ? next_index(cur_idx, (int)monitors.size())
        : prev_index(cur_idx, (int)monitors.size());
    const auto& m = monitors[(size_t)next_idx];
    int screen_w = m.right - m.left;
    int screen_h = m.bottom - m.top;

    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) {
        log_msg(L"GetWindowRect failed");
        return;
    }
    int width = wr.right - wr.left;
    int height = wr.bottom - wr.top;
    bool was_maximized = IsZoomed(hwnd) != FALSE;
    if (was_maximized) ShowWindow(hwnd, SW_RESTORE);
    if (width > screen_w) width = screen_w;
    if (height > screen_h) height = screen_h;
    int x = m.left + (screen_w - width) / 2;
    int y = m.top + (screen_h - height) / 2;
    BOOL ok = SetWindowPos(hwnd, NULL, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    if (was_maximized) ShowWindow(hwnd, SW_MAXIMIZE);
    if (g_cursor_follow) {
        RECT wr2{};
        if (GetWindowRect(hwnd, &wr2)) {
            int cx = (wr2.left + wr2.right) / 2;
            int cy = (wr2.top + wr2.bottom) / 2;
            SetCursorPos(cx, cy);
            log_msg(L"cursor followed to (" + std::to_wstring(cx) + L"," + std::to_wstring(cy) + L")");
        }
    }
    log_msg(L"window screen " + std::to_wstring(monitors[(size_t)cur_idx].display_num) + L" -> " +
            std::to_wstring(m.display_num) + L" (dir=" + std::to_wstring(dir) +
            L" total=" + std::to_wstring(monitors.size()) +
            L") pos=(" + std::to_wstring(x) + L"," + std::to_wstring(y) +
            L") size=(" + std::to_wstring(width) + L"," + std::to_wstring(height) +
            L") ok=" + (ok ? L"True" : L"False"));
}

static void move_active_window_to_next_monitor() {
    move_active_window_to_monitor(1);
}

// ---------- 进程/命令工具 ----------
static std::wstring quote_arg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    for (size_t i = 0;;) {
        size_t backslashes = 0;
        while (i < a.size() && a[i] == L'\\') {
            ++backslashes;
            ++i;
        }
        if (i == a.size()) {
            r.append(backslashes * 2, L'\\');
            break;
        } else if (a[i] == L'"') {
            r.append(backslashes * 2 + 1, L'\\');
            r.push_back(L'"');
            ++i;
        } else {
            r.append(backslashes, L'\\');
            r.push_back(a[i]);
            ++i;
        }
    }
    r.push_back(L'"');
    return r;
}

static bool run_schtasks(const std::vector<std::wstring>& args, std::wstring& out) {
    out.clear();
    wchar_t sysdir[MAX_PATH];
    UINT n = GetSystemDirectoryW(sysdir, MAX_PATH);
    std::wstring exe = n ? std::wstring(sysdir) + L"\\schtasks.exe" : L"schtasks.exe";
    std::wstring cmd = quote_arg(exe);
    for (auto& a : args) {
        cmd += L" ";
        cmd += quote_arg(a);
    }

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hRead = NULL, hWrite = NULL;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        log_msg(L"schtasks failed: " + winerr(GetLastError()));
        return false;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    si.hStdInput = NULL;

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdbuf(cmd.begin(), cmd.end());
    cmdbuf.push_back(L'\0');
    BOOL ok = CreateProcessW(NULL, cmdbuf.data(), NULL, NULL, TRUE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(hWrite);
    if (!ok) {
        DWORD e = GetLastError();
        CloseHandle(hRead);
        log_msg(L"schtasks failed: " + winerr(e));
        return false;
    }

    std::string raw;
    ULONGLONG start = GetTickCount64();
    bool timedout = false;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(hRead, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            char tmp[4096];
            DWORD toread = avail > sizeof(tmp) ? (DWORD)sizeof(tmp) : avail;
            DWORD got = 0;
            if (!ReadFile(hRead, tmp, toread, &got, NULL) || got == 0) break;
            raw.append(tmp, got);
            if (raw.size() > (1u << 20)) break;
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0) {
            DWORD avail2 = 0;
            while (PeekNamedPipe(hRead, NULL, 0, NULL, &avail2, NULL) && avail2 > 0) {
                char tmp[4096];
                DWORD toread = avail2 > sizeof(tmp) ? (DWORD)sizeof(tmp) : avail2;
                DWORD got = 0;
                if (!ReadFile(hRead, tmp, toread, &got, NULL) || got == 0) break;
                raw.append(tmp, got);
            }
            break;
        }
        if (GetTickCount64() - start > 15000) {
            timedout = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1000);
            break;
        }
        Sleep(10);
    }

    DWORD code = 1;
    if (!timedout) {
        WaitForSingleObject(pi.hProcess, 2000);
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(hRead);
    if (pi.hThread) CloseHandle(pi.hThread);
    if (pi.hProcess) CloseHandle(pi.hProcess);

    out = trim_ws(mb_to_wide_cp(raw, CP_OEMCP));
    return !timedout && code == 0;
}

// ---------- 自启动（Run 键 / 最高权限计划任务）----------
static std::wstring autostart_command() {
    return L"\"" + g_exe_path + L"\"";
}

static bool set_run_autostart(bool enable) {
    HKEY hk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) !=
        ERROR_SUCCESS) {
        log_msg(L"run autostart failed: " + winerr(GetLastError()));
        return false;
    }
    bool ok = true;
    if (enable) {
        std::wstring cmd = autostart_command();
        if (RegSetValueExW(hk, RUN_NAME, 0, REG_SZ, (const BYTE*)cmd.c_str(),
                           (DWORD)((cmd.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS) {
            ok = false;
            log_msg(L"run autostart failed: " + winerr(GetLastError()));
        }
    } else {
        LONG s = RegDeleteValueW(hk, RUN_NAME);
        if (s != ERROR_SUCCESS && s != ERROR_FILE_NOT_FOUND) ok = false;
    }
    RegCloseKey(hk);
    return ok;
}

static bool is_run_autostart_enabled() {
    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_QUERY_VALUE, &hk) != ERROR_SUCCESS)
        return false;
    DWORD type = 0, size = 0;
    bool ok = false;
    if (RegQueryValueExW(hk, RUN_NAME, NULL, &type, NULL, &size) == ERROR_SUCCESS &&
        type == REG_SZ && size >= sizeof(wchar_t)) {
        std::wstring val(size / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(hk, RUN_NAME, NULL, &type, (BYTE*)val.data(), &size) == ERROR_SUCCESS) {
            while (!val.empty() && val.back() == L'\0') val.pop_back();
            ok = (val == autostart_command());
        }
    }
    RegCloseKey(hk);
    return ok;
}

static bool task_exists() {
    std::wstring out;
    return run_schtasks({L"/Query", L"/TN", TASK_NAME}, out);
}

static bool create_task() {
    std::wstring out;
    bool ok = run_schtasks(
        {L"/Create", L"/TN", TASK_NAME, L"/TR", autostart_command(),
         L"/SC", L"ONLOGON", L"/RL", L"HIGHEST", L"/F"},
        out);
    log_msg(L"create task: ok=" + std::wstring(ok ? L"True" : L"False") +
            L" out=" + out.substr(0, 200));
    return ok;
}

static bool delete_task() {
    std::wstring out;
    bool ok = run_schtasks({L"/Delete", L"/TN", TASK_NAME, L"/F"}, out);
    log_msg(L"delete task: ok=" + std::wstring(ok ? L"True" : L"False") +
            L" out=" + out.substr(0, 200));
    return ok;
}

static bool task_command_matches(const std::wstring& want) {
    std::wstring out;
    if (!run_schtasks({L"/Query", L"/TN", TASK_NAME, L"/FO", L"LIST", L"/V"}, out))
        return false;
    return out.find(want) != std::wstring::npos;
}

static int autostart_mode() {
    if (task_exists()) return 1;  // task
    if (is_run_autostart_enabled()) return 2;  // run
    return 0;  // none
}

static bool set_autostart(bool enable) {
    if (!enable) {
        bool ok_run = set_run_autostart(false);
        bool ok_task = task_exists() ? delete_task() : true;
        log_msg(L"autostart disabled (run=" + std::wstring(ok_run ? L"True" : L"False") +
                L" task=" + std::wstring(ok_task ? L"True" : L"False") + L")");
        return ok_run && ok_task;
    }
    if (is_admin()) {
        bool ok = create_task();
        if (ok) set_run_autostart(false);
        log_msg(L"autostart enabled via task: " + std::wstring(ok ? L"True" : L"False"));
        return ok;
    }
    bool ok = set_run_autostart(true);
    log_msg(L"autostart enabled via Run key: " + std::wstring(ok ? L"True" : L"False"));
    return ok;
}

static void resetup_task_if_needed() {
    if (g_pending_setup_task) {
        if (set_run_autostart(false)) log_msg(L"migrated autostart from Run key to scheduled task");
        bool ok = create_task();
        say(ok ? tr(L"已启用免 UAC 管理员启动；以后开机不再弹 UAC。",
                    L"UAC-free admin startup enabled; future logons will not prompt UAC.")
               : tr(L"创建计划任务失败，已保留普通权限自启动。",
                    L"Failed to create scheduled task; standard autostart kept."));
        return;
    }
    if (task_exists()) {
        std::wstring want = autostart_command();
        if (!task_command_matches(want)) {
            log_msg(L"task command changed, recreate: " + want);
            create_task();
        }
    }
}

// ---------- 权限 ----------
static bool is_admin() {
    static int cached = -1;
    if (cached >= 0) return cached != 0;
    typedef BOOL(WINAPI * Fn)(void);
    HMODULE m = GetModuleHandleW(L"shell32.dll");
    Fn fn = (Fn)GetProcAddress(m, "IsUserAnAdmin");
    bool ok = fn ? (fn() != FALSE) : false;
    cached = ok ? 1 : 0;
    return ok;
}

static void elevation_target(bool takeover, bool setup_task, std::wstring& exe,
                             std::wstring& args, std::wstring& cwd) {
    exe = g_exe_path;
    cwd = g_app_dir;
    // M2：生成一次性 token 并在 HKCU 登记授权，经命令行传给新实例。
    // setup_task 意图写入交接项，只有持有效 token 的新实例才能重建 HIGHEST 任务。
    std::wstring token = gen_handoff_token();
    write_handoff(token, setup_task);
    args = std::wstring(ARG_TOKEN) + token;
    // 保留旧 takeover flag 仅用于兼容旧实例的等待行为（不携带任何高权限授权）。
    if (takeover) args += std::wstring(L" ") + ARG_TAKEOVER;
}

// 取当前进程的会话 ID 与用户 SID（M1：降权目标须同会话、同用户）。
static DWORD current_session_id() {
    DWORD sid = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sid);
    return sid;
}

static bool token_user_sid(HANDLE tok, std::wstring& out_sid) {
    DWORD len = 0;
    GetTokenInformation(tok, TokenUser, NULL, 0, &len);
    if (!len) return false;
    std::vector<char> buf(len);
    if (!GetTokenInformation(tok, TokenUser, buf.data(), len, &len)) return false;
    TOKEN_USER* tu = reinterpret_cast<TOKEN_USER*>(buf.data());
    DWORD slen = GetLengthSid(tu->User.Sid);
    (void)slen;
    LPWSTR ss = NULL;
    if (!ConvertSidToStringSidW(tu->User.Sid, &ss)) return false;
    out_sid = ss;
    LocalFree(ss);
    return true;
}

static DWORD find_explorer_pid() {
    DWORD my_session = current_session_id();
    HANDLE my_tok = NULL;
    std::wstring my_sid;
    bool got_sid = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &my_tok) &&
                   token_user_sid(my_tok, my_sid);
    if (my_tok) CloseHandle(my_tok);
    if (!got_sid) throw AppError{L"query current user SID failed"};

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        throw AppError{L"CreateToolhelp32Snapshot: " + winerr(GetLastError())};
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    DWORD found = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"explorer.exe") != 0) continue;
            DWORD sess = 0;
            if (!ProcessIdToSessionId(pe.th32ProcessID, &sess) || sess != my_session) continue;
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!proc) continue;
            HANDLE tok = NULL;
            std::wstring sid;
            bool ok = OpenProcessToken(proc, TOKEN_QUERY, &tok) && token_user_sid(tok, sid) &&
                      sid == my_sid;
            if (tok) CloseHandle(tok);
            CloseHandle(proc);
            if (ok) {
                found = pe.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    // 找不到合格目标时明确报错，不再回退到任意 explorer（由上层回退到 LIMITED 任务）。
    if (!found) throw AppError{L"no explorer.exe in same session/user"};
    return found;
}

// M3：SeImpersonatePrivilege 用 RAII 压缩到最小作用域。构造时启用并保存原状态，
// 析构时恢复（含异常路径），避免进程级长期持有该高价值提权原语。
class ImpersonatePrivGuard {
   public:
    ImpersonatePrivGuard() {
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok_))
            throw AppError{L"OpenProcessToken: " + winerr(GetLastError())};
        LUID luid{};
        if (!LookupPrivilegeValueW(NULL, L"SeImpersonatePrivilege", &luid)) {
            DWORD e = GetLastError();
            CloseHandle(tok_);
            tok_ = NULL;
            throw AppError{L"LookupPrivilegeValueW: " + winerr(e)};
        }
        TOKEN_PRIVILEGES want{};
        want.PrivilegeCount = 1;
        want.Privileges[0].Luid = luid;
        want.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        // 查询原状态（PreviousState）以便析构时精确回滚。
        TOKEN_PRIVILEGES prev{};
        DWORD prev_len = sizeof(prev);
        BOOL ok = AdjustTokenPrivileges(tok_, FALSE, &want, sizeof(want), &prev, &prev_len);
        DWORD e = GetLastError();
        if (!ok || e == ERROR_NOT_ALL_ASSIGNED) {
            CloseHandle(tok_);
            tok_ = NULL;
            throw AppError{L"AdjustTokenPrivileges: " + winerr(e ? e : GetLastError())};
        }
        prev_ = prev;       // 保存原状态
        has_prev_ = true;
    }
    ~ImpersonatePrivGuard() {
        if (tok_) {
            if (has_prev_) AdjustTokenPrivileges(tok_, FALSE, &prev_, sizeof(prev_), NULL, NULL);
            CloseHandle(tok_);
        }
    }
    ImpersonatePrivGuard(const ImpersonatePrivGuard&) = delete;
    ImpersonatePrivGuard& operator=(const ImpersonatePrivGuard&) = delete;

   private:
    HANDLE tok_ = NULL;
    TOKEN_PRIVILEGES prev_{};
    bool has_prev_ = false;
};

static std::wstring build_child_env_block() {
    std::vector<std::pair<std::wstring, std::wstring>> items;
    LPWCH block = GetEnvironmentStringsW();
    if (block) {
        for (const wchar_t* p = block; *p;) {
            std::wstring entry(p);
            p += entry.size() + 1;
            size_t eq = entry.find(L'=');
            if (eq == std::wstring::npos) continue;
            size_t key_end = eq;
            if (!entry.empty() && entry[0] == L'=') {
                size_t eq2 = entry.find(L'=', 1);
                key_end = (eq2 == std::wstring::npos) ? std::wstring::npos : eq2;
            }
            if (key_end == std::wstring::npos) continue;
            std::wstring key = entry.substr(0, key_end);
            std::wstring val = entry.substr(key_end + 1);
            bool skip = false;
            if (_wcsicmp(key.c_str(), ENV_TAKEOVER) == 0 ||
                _wcsicmp(key.c_str(), ENV_SETUP_TASK) == 0 ||
                _wcsicmp(key.c_str(), PYI_RESET_ENV) == 0)
                skip = true;
            for (auto pk : PYI_PRIVATE_ENV)
                if (_wcsicmp(key.c_str(), pk) == 0) skip = true;
            if (skip) continue;
            items.emplace_back(key, val);
        }
        FreeEnvironmentStringsW(block);
    }
    items.emplace_back(PYI_RESET_ENV, L"1");
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) {
        return _wcsicmp(a.first.c_str(), b.first.c_str()) < 0;
    });
    std::wstring out;
    for (auto& kv : items) {
        out += kv.first;
        out.push_back(L'=');
        out += kv.second;
        out.push_back(L'\0');
    }
    if (out.empty()) out.push_back(L'\0');
    out.push_back(L'\0');
    return out;
}

static INT_PTR spawn_elevated_self(HWND hwnd, const std::wstring& exe, const std::wstring& args,
                                   const std::wstring& cwd) {
    std::vector<std::wstring> keys;
    for (auto k : PYI_PRIVATE_ENV) keys.push_back(k);
    keys.push_back(PYI_RESET_ENV);
    keys.push_back(ENV_TAKEOVER);
    keys.push_back(ENV_SETUP_TASK);
    std::vector<std::pair<std::wstring, std::wstring>> snapshot;
    for (auto& k : keys) {
        std::wstring v;
        if (env_get(k, v)) snapshot.emplace_back(k, v);
    }
    for (auto k : PYI_PRIVATE_ENV) env_clear(k);
    env_set(PYI_RESET_ENV, L"1");
    INT_PTR rc = (INT_PTR)ShellExecuteW(hwnd, L"runas", exe.c_str(),
                                        args.empty() ? NULL : args.c_str(),
                                        cwd.c_str(), SW_SHOWNORMAL);
    for (auto& k : keys) env_clear(k);
    for (auto& kv : snapshot) env_set(kv.first, kv.second);
    return rc;
}

static DWORD spawn_normal_self(const std::wstring& exe, const std::wstring& args,
                               const std::wstring& cwd) {
    DWORD explorer_pid = find_explorer_pid();
    // M3：特权仅在本次降权期间持有，作用域结束（含异常）即回滚。
    ImpersonatePrivGuard priv_guard;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, explorer_pid);
    if (!process) throw AppError{L"OpenProcess: " + winerr(GetLastError())};
    HANDLE source_token = NULL;
    HANDLE dup_token = NULL;
    DWORD pid = 0;
    std::wstring err_msg;
    bool failed = false;
    if (!OpenProcessToken(process, TOKEN_DUPLICATE | TOKEN_QUERY, &source_token)) {
        err_msg = L"OpenProcessToken: " + winerr(GetLastError());
        failed = true;
    }
    // M1：按最小权限申请复制令牌（仅需作为 primary 启动进程 + 查询）。
    if (!failed && !DuplicateTokenEx(source_token,
                                     TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_QUERY,
                                     NULL, SecurityImpersonation, TokenPrimary, &dup_token)) {
        err_msg = L"DuplicateTokenEx: " + winerr(GetLastError());
        failed = true;
    }
    if (!failed) {
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::wstring cmdline = L"\"" + exe + L"\"";
        if (!args.empty()) cmdline += L" " + args;
        std::wstring env_block = build_child_env_block();
        if (!CreateProcessWithTokenW(dup_token, 0, exe.c_str(), cmdline.data(), 0,
                                     (LPVOID)env_block.data(), cwd.c_str(), &si, &pi)) {
            err_msg = L"CreateProcessWithTokenW: " + winerr(GetLastError());
            failed = true;
        } else {
            pid = pi.dwProcessId;
            if (pi.hThread) CloseHandle(pi.hThread);
            if (pi.hProcess) CloseHandle(pi.hProcess);
        }
    }
    if (dup_token) CloseHandle(dup_token);
    if (source_token) CloseHandle(source_token);
    CloseHandle(process);
    if (failed) throw AppError{err_msg};
    return pid;
}

static bool spawn_normal_by_task(const std::wstring& exe, const std::wstring& args,
                                 const std::wstring& /*cwd*/) {
    std::wstring command = L"\"" + exe + L"\"";
    if (!args.empty()) command += L" " + args;
    std::wstring out;
    bool ok = run_schtasks({L"/Create", L"/TN", DROP_TASK_NAME, L"/TR", command,
                            L"/SC", L"ONCE", L"/ST", L"00:00", L"/RL", L"LIMITED",
                            L"/IT", L"/F"},
                           out);
    if (!ok) throw AppError{L"create LIMITED task failed: " + out.substr(0, 200)};
    bool ran_ok = false;
    try {
        ok = run_schtasks({L"/Run", L"/TN", DROP_TASK_NAME}, out);
        if (!ok) throw AppError{L"run LIMITED task failed: " + out.substr(0, 200)};
        ran_ok = true;
    } catch (...) {
        run_schtasks({L"/Delete", L"/TN", DROP_TASK_NAME, L"/F"}, out);
        throw;
    }
    run_schtasks({L"/Delete", L"/TN", DROP_TASK_NAME, L"/F"}, out);
    return ran_ok;
}

static void restart_as_admin(HWND hwnd) {
    if (is_admin()) {
        msgbox(hwnd, tr(L"当前已经以管理员身份运行。", L"Already running as administrator."),
               MB_OK | MB_ICONINFORMATION);
        return;
    }
    try {
        bool migrate = is_run_autostart_enabled();
        std::wstring exe, args, cwd;
        elevation_target(true, migrate, exe, args, cwd);
        INT_PTR rc = spawn_elevated_self(hwnd, exe, args, cwd);
        log_msg(L"restart as admin: rc=" + std::to_wstring(rc) +
                L" migrate_task=" + (migrate ? L"True" : L"False"));
        if (rc > 32) {
            g_running = false;
            DestroyWindow(hwnd);
        } else {
            msgbox(hwnd,
                   tr(L"未能获得管理员权限（可能取消了 UAC 确认）。",
                      L"Failed to get administrator privileges (the UAC prompt may have been cancelled)."),
                   MB_OK | MB_ICONWARNING);
        }
    } catch (const AppError& e) {
        log_msg(L"restart as admin failed: " + e.msg);
        msgbox(hwnd, tr(L"请求管理员权限失败。", L"Failed to request administrator privileges."),
               MB_OK | MB_ICONWARNING);
    } catch (...) {
        log_msg(L"restart as admin failed: unknown");
        msgbox(hwnd, tr(L"请求管理员权限失败。", L"Failed to request administrator privileges."),
               MB_OK | MB_ICONWARNING);
    }
}

static void drop_to_normal(HWND hwnd) {
    if (!is_admin()) {
        msgbox(hwnd, tr(L"当前不是管理员权限运行。", L"Not running with administrator privileges."),
               MB_OK | MB_ICONINFORMATION);
        return;
    }
    bool had_task = task_exists();
    if (had_task) {
        if (!delete_task()) {
            msgbox(hwnd,
                   tr(L"删除计划任务失败，请手动删除名为 MouseCycle 的任务。",
                      L"Failed to delete the scheduled task. Please remove the task named MouseCycle manually."),
                   MB_OK | MB_ICONWARNING);
            return;
        }
        if (!set_run_autostart(true)) log_msg(L"restore Run-key autostart failed after drop");
    }
    try {
        std::wstring exe, args, cwd;
        elevation_target(true, false, exe, args, cwd);
        DWORD pid = 0;
        std::wstring method;
        try {
            pid = spawn_normal_self(exe, args, cwd);
            method = L"token";
        } catch (const AppError& e) {
            log_msg(L"drop via token failed, fallback to LIMITED task: " + e.msg);
            pid = spawn_normal_by_task(exe, args, cwd) ? 1 : 0;
            method = L"task";
        }
        log_msg(L"drop to normal: pid=" + std::to_wstring(pid) + L" method=" + method +
                L" had_task=" + (had_task ? L"True" : L"False"));
        if (pid) {
            g_running = false;
            DestroyWindow(hwnd);
        } else {
            msgbox(hwnd,
                   tr(L"以普通权限重启失败，当前仍以管理员权限运行。",
                      L"Failed to restart as standard user; still running as administrator."),
                   MB_OK | MB_ICONWARNING);
        }
    } catch (const AppError& e) {
        log_msg(L"drop to normal failed: " + e.msg);
        msgbox(hwnd,
               tr(L"降权失败，当前仍以管理员权限运行。\n",
                  L"Failed to drop privileges; still running as administrator.\n") +
                   e.msg.substr(0, 200),
               MB_OK | MB_ICONWARNING);
    } catch (...) {
        log_msg(L"drop to normal failed: unknown");
        msgbox(hwnd, tr(L"降权失败，当前仍以管理员权限运行。",
                        L"Failed to drop privileges; still running as administrator."),
               MB_OK | MB_ICONWARNING);
    }
}

// ---------- 单实例 / DPI ----------
static bool acquire_single_instance() {
    ULONGLONG deadline = GetTickCount64() + (g_pending_takeover ? 5000 : 0);
    for (;;) {
        HANDLE h = CreateMutexW(NULL, TRUE, MUTEX_NAME);
        if (!h) return true;  // fail-open
        if (GetLastError() != ERROR_ALREADY_EXISTS) {
            g_mutex = h;
            return true;
        }
        CloseHandle(h);
        if (GetTickCount64() >= deadline) return false;
        Sleep(100);
    }
}

static void set_dpi_awareness() {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    typedef BOOL(WINAPI * FnCtx)(HANDLE);
    FnCtx fn = (FnCtx)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (fn) {
        if (fn((HANDLE)(INT_PTR)-4)) return;  // PER_MONITOR_AWARE_V2
    }
    typedef BOOL(WINAPI * FnDpi)(void);
    FnDpi fn2 = (FnDpi)GetProcAddress(u, "SetProcessDPIAware");
    if (fn2) fn2();
}

static void consume_restart_flags() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    g_pending_takeover = false;
    g_pending_setup_task = false;
    g_handoff_token.clear();
    std::wstring token;
    bool legacy_takeover = false;
    if (argv) {
        size_t prefix = wcslen(ARG_TOKEN);
        for (int i = 1; i < argc; ++i) {
            if (wcsncmp(argv[i], ARG_TOKEN, prefix) == 0) token = argv[i] + prefix;
            // 旧固定 flag 仅作兼容：可请求 takeover 等待，但不能授权 setup_task。
            if (wcscmp(argv[i], ARG_TAKEOVER) == 0) legacy_takeover = true;
        }
        LocalFree(argv);
    }
    // M2：setup_task 等高权限动作必须由一次性 token + HKCU 交接项授权。
    bool auth_takeover = false, auth_setup = false;
    if (read_and_clear_handoff(token, auth_takeover, auth_setup) && auth_takeover) {
        g_pending_takeover = true;
        g_pending_setup_task = auth_setup;
        g_handoff_token = token;
    } else if (legacy_takeover) {
        g_pending_takeover = true;  // 旧实例兼容：仅延长单实例等待，不重建任务
    }
    // 旧环境变量方式降级为仅 takeover 等待，不再授权 setup_task。
    std::wstring v;
    if (env_get(ENV_TAKEOVER, v) && v == L"1") g_pending_takeover = true;
    env_clear(ENV_TAKEOVER);
    env_clear(ENV_SETUP_TASK);
}

// ---------- 图标 ----------
// 优先从 exe 内嵌的 RT_GROUP_ICON(ID=1) 加载，避免依赖外部 mouse.ico。
// 从资源加载得到的是共享图标，不能 DestroyIcon，故 owned=false。
static std::pair<HICON, bool> load_mouse_icon(int size) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    if (inst) {
        HICON h = (HICON)LoadImageW(inst, MAKEINTRESOURCE(1), IMAGE_ICON, size, size,
                                    LR_DEFAULTCOLOR);
        if (h) return {h, false};
    }
    // 兜底：兼容旧交付目录里仍带 mouse.ico 的情况。
    std::vector<std::wstring> candidates;
    candidates.push_back(g_app_dir + L"\\mouse.ico");
    candidates.push_back(g_app_dir + L"\\_internal\\mouse.ico");
    for (auto& path : candidates) {
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        HICON h = (HICON)LoadImageW(NULL, path.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE);
        if (h) return {h, true};
    }
    return {(HICON)LoadIconW(NULL, IDI_APPLICATION), false};
}

// ---------- 设置窗口 ----------
static std::wstring monitor_label(int pos_idx) {
    const auto& m = g_settings_monitors[(size_t)pos_idx];
    std::wstring label = tr(L"屏幕", L"Screen ") + std::to_wstring(m.display_num);
    label += L" · " + std::to_wstring(m.right - m.left) + L"x" + std::to_wstring(m.bottom - m.top);
    if (m.primary) label += tr(L" · 主屏", L" · Primary");
    return label;
}

static void settings_update_order_text(HWND hwnd) {
    std::vector<std::wstring> parts;
    for (int pos_idx : g_settings_order) {
        parts.push_back(tr(L"屏幕", L"Screen ") +
                        std::to_wstring(g_settings_monitors[(size_t)pos_idx].display_num));
    }
    if (!parts.empty()) parts.push_back(parts[0]);
    std::wstring text = tr(L"当前顺序：", L"Current order: ");
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) text += L" → ";
        text += parts[i];
    }
    HWND lbl = GetDlgItem(hwnd, (int)IDC_ORDER_TEXT);
    if (lbl) SetWindowTextW(lbl, text.c_str());
}

static void settings_refresh_list(HWND hwnd, int select) {
    HWND lst = GetDlgItem(hwnd, (int)IDC_LIST);
    if (!lst) return;
    SendMessageW(lst, LB_RESETCONTENT, 0, 0);
    for (int pos_idx : g_settings_order) {
        std::wstring label = monitor_label(pos_idx);
        LRESULT item = SendMessageW(lst, LB_ADDSTRING, 0, (LPARAM)label.c_str());
        SendMessageW(lst, LB_SETITEMDATA, (WPARAM)item, (LPARAM)pos_idx);
    }
    if (!g_settings_order.empty())
        SendMessageW(lst, LB_SETCURSEL, (WPARAM)select, 0);
    settings_update_order_text(hwnd);
}

static void settings_move_selected(int delta, HWND hwnd) {
    HWND lst = GetDlgItem(hwnd, (int)IDC_LIST);
    if (!lst) return;
    int sel = (int)SendMessageW(lst, LB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= (int)g_settings_order.size()) return;
    int tgt = sel + delta;
    if (tgt < 0 || tgt >= (int)g_settings_order.size()) return;
    std::swap(g_settings_order[(size_t)sel], g_settings_order[(size_t)tgt]);
    settings_refresh_list(hwnd, tgt);
}

static void settings_refresh_whitelist_list(HWND hwnd, int select) {
    HWND lst = GetDlgItem(hwnd, (int)IDC_WL_LIST);
    if (!lst) return;
    SendMessageW(lst, LB_RESETCONTENT, 0, 0);
    for (auto& entry : g_settings_whitelist) {
        std::wstring label = entry.empty() ? tr(L"(空)", L"(empty)") : entry;
        SendMessageW(lst, LB_ADDSTRING, 0, (LPARAM)label.c_str());
    }
    if (!g_settings_whitelist.empty())
        SendMessageW(lst, LB_SETCURSEL, (WPARAM)select, 0);
}

static void settings_add_whitelist(const std::wstring& text, HWND hwnd) {
    std::vector<std::wstring> items = normalize_whitelist({text});
    if (items.empty()) return;
    const std::wstring& entry = items[0];
    for (auto& e : g_settings_whitelist)
        if (e == entry) return;
    g_settings_whitelist.push_back(entry);
    settings_refresh_whitelist_list(hwnd, (int)g_settings_whitelist.size() - 1);
}

static void settings_handle_command(HWND hwnd, UINT cid, LRESULT* result) {
    *result = 0;
    switch (cid) {
        case IDC_UP:
            settings_move_selected(-1, hwnd);
            return;
        case IDC_DOWN:
            settings_move_selected(1, hwnd);
            return;
        case IDC_WL_ADD: {
            HWND edit = GetDlgItem(hwnd, (int)IDC_WL_EDIT);
            if (edit) {
                wchar_t buf[1024];
                buf[0] = L'\0';
                GetWindowTextW(edit, buf, 1024);
                settings_add_whitelist(buf, hwnd);
                SetWindowTextW(edit, L"");
            }
            return;
        }
        case IDC_WL_BROWSE: {
            std::wstring picked = browse_exe_path(hwnd);
            if (!picked.empty()) settings_add_whitelist(picked, hwnd);
            return;
        }
        case IDC_WL_REMOVE: {
            HWND lst = GetDlgItem(hwnd, (int)IDC_WL_LIST);
            if (lst) {
                int sel = (int)SendMessageW(lst, LB_GETCURSEL, 0, 0);
                if (sel >= 0 && sel < (int)g_settings_whitelist.size()) {
                    g_settings_whitelist.erase(g_settings_whitelist.begin() + sel);
                    int n = (int)g_settings_whitelist.size();
                    int nsel = n > 0 ? (sel < n ? sel : n - 1) : 0;
                    settings_refresh_whitelist_list(hwnd, nsel);
                }
            }
            return;
        }
        case IDC_ELEVATE:
            if (is_admin())
                drop_to_normal(hwnd);
            else
                restart_as_admin(hwnd);
            return;
        case IDC_SAVE: {
            HWND chk = GetDlgItem(hwnd, (int)IDC_FOLLOW);
            if (chk)
                g_cursor_follow =
                    (SendMessageW(chk, BM_GETCHECK, 0, 0) == BST_CHECKED);
            HWND jumpChk = GetDlgItem(hwnd, (int)IDC_JUMP_ENABLE);
            if (jumpChk)
                g_jump_enabled = (SendMessageW(jumpChk, BM_GETCHECK, 0, 0) == BST_CHECKED);
            HWND comboChk = GetDlgItem(hwnd, (int)IDC_COMBO_ENABLE);
            if (comboChk)
                g_combo_enabled = (SendMessageW(comboChk, BM_GETCHECK, 0, 0) == BST_CHECKED);
            HWND swipeChk = GetDlgItem(hwnd, (int)IDC_SWIPE_ENABLE);
            if (swipeChk)
                g_swipe_enabled = (SendMessageW(swipeChk, BM_GETCHECK, 0, 0) == BST_CHECKED);
            HWND distEdit = GetDlgItem(hwnd, (int)IDC_SWIPE_DIST);
            if (distEdit) {
                wchar_t txt[16]{};
                GetWindowTextW(distEdit, txt, 16);
                int v = _wtoi(txt);
                bool digits = txt[0] != L'\0';
                for (const wchar_t* p = txt; *p; ++p)
                    if (!iswdigit(*p)) { digits = false; break; }
                if (digits) {
                    if (v < SWIPE_MIN_DISTANCE) v = SWIPE_MIN_DISTANCE;
                    if (v > SWIPE_MAX_DISTANCE) v = SWIPE_MAX_DISTANCE;
                    g_swipe_distance = v;
                }
            }
            HWND vRad = GetDlgItem(hwnd, (int)IDC_SWIPE_V);
            if (vRad)
                g_swipe_vertical = (SendMessageW(vRad, BM_GETCHECK, 0, 0) == BST_CHECKED);
            HWND wlchk = GetDlgItem(hwnd, (int)IDC_WL_ENABLE);
            if (wlchk)
                g_whitelist_enabled =
                    (SendMessageW(wlchk, BM_GETCHECK, 0, 0) == BST_CHECKED);
            g_whitelist = g_settings_whitelist;
            HWND lst = GetDlgItem(hwnd, (int)IDC_LIST);
            if (lst) {
                int cnt = (int)SendMessageW(lst, LB_GETCOUNT, 0, 0);
                if (cnt == (int)g_settings_order.size() && cnt > 0) {
                    std::vector<int> new_order = g_settings_order;
                    std::vector<int> sorted = new_order;
                    std::sort(sorted.begin(), sorted.end());
                    bool valid = ((int)sorted.size() == cnt);
                    for (int i = 0; valid && i < cnt; ++i)
                        if (sorted[(size_t)i] != i) valid = false;
                    if (valid) {
                        g_order = new_order;
                        g_has_order = true;
                        log_msg(L"settings order saved: count=" + std::to_wstring(g_order.size()));
                    }
                }
            }
            save_config();
            DestroyWindow(hwnd);
            return;
        }
        case IDC_CANCEL:
            DestroyWindow(hwnd);
            return;
        default:
            break;
    }
    *result = 0;
}

static void settings_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result) {
    if (msg == WM_COMMAND) {
        UINT cid = LOWORD(wParam);
        if (cid >= IDC_FOLLOW && cid <= IDC_SWIPE_ENABLE) {
            settings_handle_command(hwnd, cid, result);
            return;
        }
    } else if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        *result = 0;
        return;
    } else if (msg == WM_DESTROY) {
        *result = 0;
        return;
    }
    *result = DefWindowProcW(hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK settings_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT r = 0;
    settings_wnd_proc(hwnd, msg, wParam, lParam, &r);
    return r;
}

static void show_settings_dialog(HINSTANCE hmod) {
    // 单实例：已打开则把原窗口激活到前台，不再新建一个（避免重复双击叠出多个设置窗口）
    if (g_settings_hwnd && IsWindow(g_settings_hwnd)) {
        ShowWindow(g_settings_hwnd, SW_RESTORE);
        SetWindowPos(g_settings_hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetWindowPos(g_settings_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(g_settings_hwnd);
        BringWindowToTop(g_settings_hwnd);
        log_msg(L"settings already open: activated existing window");
        return;
    }
    if (!g_settings_hicon) {
        auto r = load_mouse_icon(32);
        g_settings_hicon = r.first;
        g_settings_icon_owned = r.second;
    }
    std::vector<MonitorInfo> monitors = get_monitors();
    g_settings_monitors = monitors;
    {
        std::wstring ml = L"monitors:";
        for (size_t i = 0; i < monitors.size(); ++i) {
            const auto& mm = monitors[i];
            ml += L" [#" + std::to_wstring(mm.display_num) +
                  L" pos=" + std::to_wstring(i) +
                  L" " + std::to_wstring(mm.right - mm.left) + L"x" +
                  std::to_wstring(mm.bottom - mm.top) +
                  L" at(" + std::to_wstring(mm.left) + L"," + std::to_wstring(mm.top) + L")" +
                  (mm.primary ? L" primary" : L"") +
                  L" " + monitor_device_name(mm.hm) + L"]";
        }
        log_msg(ml);
    }
    std::vector<int> base;
    if (g_has_order) base = g_order;
    g_settings_order = normalize_order(base, (int)monitors.size());
    g_settings_whitelist = g_whitelist;
    log_msg(L"settings open: follow=" + std::wstring(g_cursor_follow ? L"True" : L"False") +
            L" swipe_distance=" + std::to_wstring(g_swipe_distance) +
            L" axis=" + std::wstring(g_swipe_vertical ? L"vertical" : L"horizontal") +
            L" jump=" + (g_jump_enabled ? L"True" : L"False") +
            L" combo=" + (g_combo_enabled ? L"True" : L"False") +
            L" swipe=" + (g_swipe_enabled ? L"True" : L"False") +
            L" wl_enabled=" + (g_whitelist_enabled ? L"True" : L"False") +
            L" wl_count=" + std::to_wstring(g_whitelist.size()) +
            L" monitors=" + std::to_wstring(monitors.size()));
    clear_gesture_state();

    if (!g_settings_class_registered) {
        WNDCLASSW wc{};
        wc.style = 0;
        wc.lpfnWndProc = settings_proc;
        wc.cbClsExtra = 0;
        wc.cbWndExtra = 0;
        wc.hInstance = hmod;
        wc.hIcon = g_settings_hicon;
        wc.hCursor = NULL;
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszMenuName = NULL;
        wc.lpszClassName = SETTINGS_CLASS_NAME;
        ATOM atom = RegisterClassW(&wc);
        DWORD last_err = GetLastError();
        if (!atom && last_err != ERROR_CLASS_ALREADY_EXISTS) {
            log_msg(L"settings class register failed: " + std::to_wstring(last_err));
            return;
        }
        g_settings_class_registered = true;
    }

    DWORD style = WS_CAPTION | WS_SYSMENU | WS_BORDER;
    int client_w = is_en() ? 720 : 560, client_h = 760;
    RECT rc{0, 0, client_w, client_h};
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int x = (sw - w) / 2;
    int y = (sh - h) / 2;
    std::wstring title = tr(L"MouseCycle多屏鼠标切换_设置   作者：waveone  版本：1.0.1",
                            L"MouseCycle Settings - author: waveone  version: 1.0.1");
    HWND hwnd = CreateWindowExW(0, SETTINGS_CLASS_NAME, title.c_str(), style, x, y, w, h,
                                NULL, NULL, hmod, NULL);
    if (!hwnd) {
        log_msg(L"settings window create failed: " + std::to_wstring(GetLastError()));
        return;
    }
    g_settings_hwnd = hwnd;
    if (g_settings_hicon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_settings_hicon);
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_settings_hicon);
    }

    HFONT hfont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    // 四个部分标题：加粗 + 下划线，突出分区
    static HFONT g_head_font = nullptr;
    if (!g_head_font) {
        LOGFONTW lf{};
        if (hfont) GetObjectW(hfont, sizeof(lf), &lf);
        lf.lfWeight = FW_BOLD;
        lf.lfUnderline = TRUE;
        g_head_font = CreateFontIndirectW(&lf);
    }
    auto mk = [&](const wchar_t* cls, const wchar_t* text, int cx, int cy, int cw, int ch,
                  DWORD st, UINT_PTR cid) -> HWND {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | st, cx, cy, cw, ch,
                                 hwnd, (HMENU)(INT_PTR)cid, hmod, NULL);
        if (c && hfont) SendMessageW(c, WM_SETFONT, (WPARAM)hfont, TRUE);
        return c;
    };
    auto mk_head = [&](const wchar_t* text, int cx, int cy, int cw, int ch) -> HWND {
        HWND c = mk(L"Static", text, cx, cy, cw, ch, SS_LEFT, 0);
        if (c && g_head_font) SendMessageW(c, WM_SETFONT, (WPARAM)g_head_font, TRUE);
        return c;
    };

    // 第一部分：屏幕切换顺序
    mk_head(tr(L"屏幕切换顺序（选中后用箭头调整）",
               L"Screen switch order (select, then use the arrows)").c_str(),
            20, 14, client_w - 40, 22);
    mk(L"ListBox", L"", 24, 42, client_w - 180, 130,
       LBS_NOTIFY | WS_BORDER | WS_VSCROLL | WS_TABSTOP, IDC_LIST);
    mk(L"Button", tr(L"上移", L"Move Up").c_str(), client_w - 144, 46, 110, 30,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_UP);
    mk(L"Button", tr(L"下移", L"Move Down").c_str(), client_w - 144, 84, 110, 30,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_DOWN);
    mk(L"Static", L"", 24, 176, client_w - 40, 22, SS_LEFT, IDC_ORDER_TEXT);

    // 第二部分：光标跳转/移窗行为
    mk_head(tr(L"光标跳转/移窗行为", L"Cursor jump / window move behavior").c_str(),
            20, 206, client_w - 40, 22);
    mk(L"Button",
       tr(L"启用光标跳转（Ctrl+鼠标右键单击移动光标）",
          L"Enable cursor jump (Ctrl + right-click moves the cursor)").c_str(),
       24, 234, client_w - 50, 24, BS_AUTOCHECKBOX | WS_TABSTOP, IDC_JUMP_ENABLE);
    mk(L"Button",
       tr(L"启用组合键移窗（Ctrl+鼠标左右键同时按下，移动当前激活窗口）",
          L"Enable combo move (Ctrl + left & right buttons moves the active window)").c_str(),
       24, 262, client_w - 50, 24, BS_AUTOCHECKBOX | WS_TABSTOP, IDC_COMBO_ENABLE);
    mk(L"Button",
       tr(L"启用滑动移窗（Ctrl+右键滑动移动当前激活窗口）",
          L"Enable swipe move (Ctrl + right-button swipe moves the active window)").c_str(),
       24, 290, client_w - 50, 24, BS_AUTOCHECKBOX | WS_TABSTOP, IDC_SWIPE_ENABLE);
    // 平移方向与设定范围放在同一行
    mk(L"Button", tr(L"左右平移", L"Horizontal").c_str(), 24, 324, 90, 22,
       BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, IDC_SWIPE_H);
    mk(L"Button", tr(L"上下平移", L"Vertical").c_str(), 120, 324, 90, 22,
       BS_AUTORADIOBUTTON | WS_TABSTOP, IDC_SWIPE_V);
    mk(L"Static", tr(L"设定范围（30-600像素）：", L"Distance (30-600 px):").c_str(),
       224, 324, 180, 22, SS_LEFT, 0);
    mk(L"Edit", L"", 406, 322, 40, 22, WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, IDC_SWIPE_DIST);
    mk(L"Button", tr(L"选中则鼠标随窗口一起移动", L"Move the cursor with the window").c_str(),
       24, 354, client_w - 50, 24, BS_AUTOCHECKBOX | WS_TABSTOP, IDC_FOLLOW);

    // 第三部分：白名单功能
    mk_head(tr(L"白名单功能（纳入白名单的程序不生效任何行为）",
               L"Whitelist (gestures are ignored for listed programs)").c_str(),
            20, 390, client_w - 30, 22);
    mk(L"Button", tr(L"启用白名单", L"Enable whitelist").c_str(), 24, 418, client_w - 50, 24,
       BS_AUTOCHECKBOX | WS_TABSTOP, IDC_WL_ENABLE);
    mk(L"Edit", L"", 24, 448, client_w - 180, 24, WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP,
       IDC_WL_EDIT);
    mk(L"Button", tr(L"手动添加", L"Add").c_str(), client_w - 144, 448, 110, 24,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_WL_ADD);
    mk(L"ListBox", L"", 24, 478, client_w - 180, 108,
       LBS_NOTIFY | WS_BORDER | WS_VSCROLL | WS_TABSTOP, IDC_WL_LIST);
    mk(L"Button", tr(L"浏览 exe…", L"Browse exe…").c_str(), client_w - 144, 478, 110, 24,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_WL_BROWSE);
    mk(L"Button", tr(L"移除", L"Remove").c_str(), client_w - 144, 508, 110, 24,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_WL_REMOVE);

    // 第四部分：运行权限
    mk_head(tr(L"运行权限（以管理员权限运行的程序窗口，需要本软件提权至管理员运行）",
               L"Run privileges (administrator windows require elevating this app to administrator)")
                .c_str(),
            20, 600, client_w - 30, 22);
    int mode = autostart_mode();
    std::wstring mode_text = tr(L"未开启", L"Off");
    if (mode == 1) mode_text = tr(L"任务计划程序（免 UAC 管理员）", L"Task Scheduler (UAC-free admin)");
    else if (mode == 2) mode_text = tr(L"注册表（普通权限）", L"Registry (standard)");
    std::wstring admin_text = tr(L"运行权限：", L"Privileges: ") +
                              (is_admin() ? tr(L"管理员", L"Administrator")
                                          : tr(L"普通用户", L"Standard user"));
    mk(L"Static", admin_text.c_str(), 24, 628, 300, 20, SS_LEFT, IDC_ADMIN_STATUS);
    std::wstring auto_text = tr(L"自启动方式：", L"Autostart: ") + mode_text;
    mk(L"Static", auto_text.c_str(), 24, 650, client_w - 50, 20, SS_LEFT, IDC_AUTOSTART_STATUS);
    std::wstring elevate_text = is_admin()
        ? tr(L"恢复普通权限", L"Return to standard privileges")
        : tr(L"以管理员运行（免重复 UAC）", L"Run as administrator (no repeated UAC)");
    mk(L"Button", elevate_text.c_str(), 24, 676, client_w - 50, 26,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_ELEVATE);
    mk(L"Button", tr(L"保存", L"Save").c_str(), client_w - 220, 716, 100, 32,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_SAVE);
    mk(L"Button", tr(L"取消", L"Cancel").c_str(), client_w - 110, 716, 100, 32,
       BS_PUSHBUTTON | WS_TABSTOP, IDC_CANCEL);

    HWND chk = GetDlgItem(hwnd, (int)IDC_FOLLOW);
    if (chk)
        SendMessageW(chk, BM_SETCHECK, g_cursor_follow ? BST_CHECKED : BST_UNCHECKED, 0);
    HWND distEdit = GetDlgItem(hwnd, (int)IDC_SWIPE_DIST);
    if (distEdit) {
        SetWindowTextW(distEdit, std::to_wstring(g_swipe_distance).c_str());
        SendMessageW(distEdit, EM_LIMITTEXT, 3, 0);  // 最多 3 位数字
    }
    SendMessageW(GetDlgItem(hwnd, (int)IDC_SWIPE_H), BM_SETCHECK,
                 g_swipe_vertical ? BST_UNCHECKED : BST_CHECKED, 0);
    SendMessageW(GetDlgItem(hwnd, (int)IDC_SWIPE_V), BM_SETCHECK,
                 g_swipe_vertical ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(hwnd, (int)IDC_JUMP_ENABLE), BM_SETCHECK,
                 g_jump_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(hwnd, (int)IDC_COMBO_ENABLE), BM_SETCHECK,
                 g_combo_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(hwnd, (int)IDC_SWIPE_ENABLE), BM_SETCHECK,
                 g_swipe_enabled ? BST_CHECKED : BST_UNCHECKED, 0);
    HWND wlchk = GetDlgItem(hwnd, (int)IDC_WL_ENABLE);
    if (wlchk)
        SendMessageW(wlchk, BM_SETCHECK, g_whitelist_enabled ? BST_CHECKED : BST_UNCHECKED, 0);

    settings_refresh_list(hwnd, 0);
    settings_refresh_whitelist_list(hwnd, 0);

    ShowWindow(hwnd, SW_SHOW);
    // 让设置窗口浮到最上并获得焦点：先临时置顶再取消，绕过 Windows 前台锁定限制，
    // 否则从托盘回调打开的窗口会落在其他已打开窗口后面。
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetForegroundWindow(hwnd);
    BringWindowToTop(hwnd);
    UpdateWindow(hwnd);
    log_msg(L"settings window opened");

    MSG msg;
    while (IsWindow(hwnd)) {
        BOOL r = GetMessageW(&msg, NULL, 0, 0);
        if (r <= 0) {
            // 外部 WM_QUIT：重新投递，让外层主循环也能退出
            if (r == 0) PostQuitMessage(0);
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    log_msg(L"settings window closed");
    g_settings_hwnd = nullptr;
    clear_gesture_state();
    trim_working_set();
}

// ---------- 托盘 ----------
static void show_tray_menu(HWND hwnd) {
    HMENU hmenu = CreatePopupMenu();
    if (!hmenu) return;
    int mode = autostart_mode();
    std::wstring text;
    if (mode == 1)
        text = tr(L"开机自启动：已开启（免 UAC 管理员）", L"Start with Windows: On (UAC-free admin)");
    else if (mode == 2)
        text = tr(L"开机自启动：已开启", L"Start with Windows: On");
    else
        text = tr(L"开机自启动：已关闭", L"Start with Windows: Off");
    AppendMenuW(hmenu, MF_STRING, 1, text.c_str());
    AppendMenuW(hmenu, MF_STRING, 2, tr(L"设置…", L"Settings…").c_str());
    AppendMenuW(hmenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(hmenu, MF_STRING, 3, tr(L"退出", L"Exit").c_str());

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    int cmd = (int)TrackPopupMenuEx(hmenu,
                                    TPM_LEFTALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
                                    pt.x, pt.y, hwnd, NULL);
    DestroyMenu(hmenu);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    log_msg(L"tray menu cmd=" + std::to_wstring(cmd));

    if (cmd == 1) {
        set_autostart(mode == 0);
    } else if (cmd == 2) {
        HINSTANCE hmod = GetModuleHandleW(NULL);
        show_settings_dialog(hmod);
    } else if (cmd == 3) {
        log_msg(L"exit via tray menu");
        g_running = false;
    }
}

static void tray_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result) {
    *result = 0;
    if (msg == TRAY_MSG) {
        if (lParam == WM_RBUTTONUP) {
            try {
                show_tray_menu(hwnd);
            } catch (...) {
                log_msg(L"tray menu failed");
            }
            return;
        } else if (lParam == WM_LBUTTONDBLCLK) {
            try {
                show_settings_dialog(GetModuleHandleW(NULL));
            } catch (...) {
                log_msg(L"settings dialog (dblclick) failed");
            }
            return;
        }
    } else if (msg == ACTION_JUMP_MSG) {
        refresh_foreground_process();
        if (foreground_blocked()) {
            log_msg(L"jump skipped: foreground whitelisted");
            return;
        }
        try {
            jump_to_next_monitor();
        } catch (...) {
            log_msg(L"jump (main thread) failed");
        }
        return;
    } else if (msg == ACTION_MOVE_MSG) {
        refresh_foreground_process();
        if (foreground_blocked()) {
            log_msg(L"window move skipped: foreground whitelisted");
            return;
        }
        try {
            move_active_window_to_next_monitor();
        } catch (...) {
            log_msg(L"window move (main thread) failed");
        }
        return;
    } else if (msg == ACTION_SWIPE_PREV_MSG || msg == ACTION_SWIPE_NEXT_MSG) {
        refresh_foreground_process();
        if (foreground_blocked()) {
            log_msg(L"swipe move skipped: foreground whitelisted");
            return;
        }
        try {
            move_active_window_to_monitor(msg == ACTION_SWIPE_NEXT_MSG ? 1 : -1);
        } catch (...) {
            log_msg(L"swipe move (main thread) failed");
        }
        return;
    }
    *result = DefWindowProcW(hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK tray_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT r = 0;
    tray_wnd_proc(hwnd, msg, wParam, lParam, &r);
    return r;
}

static bool create_tray_icon(HINSTANCE hmod, DWORD& err_out) {
    auto icon = load_mouse_icon(16);
    HICON hicon = icon.first;
    g_tray_hicon = hicon;
    g_tray_icon_owned = icon.second;

    WNDCLASSW wc{};
    wc.style = 0;
    wc.lpfnWndProc = tray_proc;
    wc.cbClsExtra = 0;
    wc.cbWndExtra = 0;
    wc.hInstance = hmod;
    wc.hIcon = hicon;
    wc.hCursor = NULL;
    wc.hbrBackground = NULL;
    wc.lpszMenuName = NULL;
    wc.lpszClassName = TRAY_CLASS_NAME;
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(0, TRAY_CLASS_NAME, L"MouseCycle", WS_POPUP, 0, 0, 0, 0,
                                NULL, NULL, hmod, NULL);
    if (!hwnd) {
        err_out = GetLastError();
        return false;
    }
    g_tray_hwnd = hwnd;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = TRAY_MSG;
    nid.hIcon = hicon;
    const wchar_t* tip = is_en()
        ? L"Double-click to open Settings; right-click to toggle start with Windows"
        : L"双击进入设置界面；点击右键选择是否随Windows启动";
    wcsncpy(nid.szTip, tip, 127);
    nid.szTip[127] = L'\0';

    if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
        err_out = GetLastError();
        return false;
    }
    g_tray_nid = nid;
    g_tray_added = true;
    log_msg(L"tray icon added");
    return true;
}

static void destroy_tray_icon() {
    if (g_tray_added) {
        Shell_NotifyIconW(NIM_DELETE, &g_tray_nid);
        g_tray_added = false;
        ZeroMemory(&g_tray_nid, sizeof(g_tray_nid));
    }
    if (g_tray_hwnd) {
        DestroyWindow(g_tray_hwnd);
        g_tray_hwnd = nullptr;
    }
    if (g_tray_icon_owned && g_tray_hicon) DestroyIcon(g_tray_hicon);
    g_tray_hicon = nullptr;
    g_tray_icon_owned = false;
    log_msg(L"tray icon removed");
}

// ---------- 鼠标钩子 ----------
static void clear_gesture_state() {
    g_gesture_active = false;
    g_left_down = false;
    g_right_down = false;
    g_left_swallow = false;
    g_combo_triggered = false;
    g_swipe_tracking = false;
    g_combo_start_set = false;
}

// 组合移窗“原地”判定：当前点与第一个按键按下点的横、竖位移都不超过容差。
static bool combo_in_place(const POINT& pt) {
    if (!g_combo_start_set) return true;  // 未记录起点时保持原行为
    long dx = pt.x - g_combo_start.x;
    long dy = pt.y - g_combo_start.y;
    long adx = dx < 0 ? -dx : dx;
    long ady = dy < 0 ? -dy : dy;
    return adx <= CLICK_TOLERANCE_PX && ady <= CLICK_TOLERANCE_PX;
}

static bool cursor_in_settings_window() {
    if (!g_settings_hwnd || !IsWindow(g_settings_hwnd)) return false;
    POINT pt{};
    if (!GetCursorPos(&pt)) return false;
    RECT rc{};
    if (!GetWindowRect(g_settings_hwnd, &rc)) return false;
    return rc.left <= pt.x && pt.x < rc.right && rc.top <= pt.y && pt.y < rc.bottom;
}

static LRESULT CALLBACK low_level_mouse_proc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0) {
        if (g_ui_modal) return CallNextHookEx(g_hook, nCode, wParam, lParam);

        // 健壮性：本钩子只处理四种按键事件。高频事件（尤其 WM_MOUSEMOVE）
        // 直接放行，避免回调内做重操作触发 LowLevelHooksTimeout 被系统静默摘钩。
        // 前台进程/白名单的真实判定在 ACTION_* 主线程处理中仍会执行，语义不变。
        if (wParam != WM_LBUTTONDOWN && wParam != WM_RBUTTONDOWN &&
            wParam != WM_LBUTTONUP && wParam != WM_RBUTTONUP)
            return CallNextHookEx(g_hook, nCode, wParam, lParam);

        refresh_foreground_process();

        if (foreground_blocked()) {
            if (g_gesture_active || g_left_down || g_right_down) clear_gesture_state();
            return CallNextHookEx(g_hook, nCode, wParam, lParam);
        }

        if (cursor_in_settings_window()) {
            if (g_gesture_active) clear_gesture_state();
            return CallNextHookEx(g_hook, nCode, wParam, lParam);
        }

        bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;

        const MSLLHOOKSTRUCT* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        POINT cur{};
        if (ms) cur = ms->pt; else GetCursorPos(&cur);

        if (wParam == WM_LBUTTONDOWN) {
            if (ctrl) {
                g_gesture_active = true;
                if (g_right_down && !g_combo_triggered) {
                    // 右键先按下、左键后按下：组合键成立。判定两键按下点是否“原地”。
                    g_combo_triggered = true;
                    g_swipe_tracking = false;  // 组合键优先，取消滑动识别
                    g_left_down = true;
                    if (combo_in_place(cur)) {
                        g_left_swallow = true;
                        if (g_combo_enabled) {
                            post_action(ACTION_MOVE_MSG);
                            log_msg(L"combo move (in place)");
                        } else {
                            log_msg(L"combo move disabled by settings");
                        }
                    } else {
                        // 鼠标已移动超过容差：不是原地组合按，丢弃、不执行移窗。
                        g_left_swallow = false;
                        long ddx = cur.x - g_combo_start.x;
                        long ddy = cur.y - g_combo_start.y;
                        log_msg(std::wstring(L"combo move discarded (pointer moved) dx=") +
                                std::to_wstring(ddx) + L" dy=" + std::to_wstring(ddy));
                    }
                    return 1;
                }
                g_left_down = true;
                g_left_swallow = false;
                // 左键先按下：记录组合起点（等待右键在 5px 内按下）
                g_combo_start = cur;
                g_combo_start_set = true;
            }
        } else if (wParam == WM_RBUTTONDOWN) {
            if (ctrl) {
                g_gesture_active = true;
                g_right_down = true;
                // 右键按下起点：滑动总位移、组合原地判定都用它
                g_swipe_start = cur;
                // 若左键尚未按下，则右键是第一个键，记录组合起点
                if (!g_left_down) {
                    g_combo_start = cur;
                    g_combo_start_set = true;
                }
                g_swipe_tracking = true;
                if (g_left_down && !g_combo_triggered) {
                    // 左键先按下、右键后按下：组合键成立，判定是否“原地”。
                    g_combo_triggered = true;
                    g_swipe_tracking = false;
                    if (combo_in_place(cur)) {
                        g_left_swallow = true;
                        if (g_combo_enabled) {
                            post_action(ACTION_MOVE_MSG);
                            log_msg(L"combo move (in place)");
                        } else {
                            log_msg(L"combo move disabled by settings");
                        }
                    } else {
                        g_left_swallow = false;
                        long ddx = cur.x - g_combo_start.x;
                        long ddy = cur.y - g_combo_start.y;
                        log_msg(std::wstring(L"combo move discarded (pointer moved) dx=") +
                                std::to_wstring(ddx) + L" dy=" + std::to_wstring(ddy));
                    }
                }
                return 1;
            }
        } else if (wParam == WM_LBUTTONUP) {
            if (g_left_down) {
                bool swallow = g_left_swallow;
                g_left_down = false;
                g_left_swallow = false;
                if (!g_left_down && !g_right_down) clear_gesture_state();
                if (swallow) return 1;
            }
        } else if (wParam == WM_RBUTTONUP) {
            if (g_right_down) {
                g_right_down = false;
                if (!g_combo_triggered && g_swipe_tracking) {
                    long dx = cur.x - g_swipe_start.x;
                    long dy = cur.y - g_swipe_start.y;
                    long adx = dx < 0 ? -dx : dx;
                    long ady = dy < 0 ? -dy : dy;
                    // 1) 原地右键单击：上下、左右位移都很小（<= 容差）才算，执行跳屏。
                    if (adx <= CLICK_TOLERANCE_PX && ady <= CLICK_TOLERANCE_PX) {
                        if (g_jump_enabled) {
                            post_action(ACTION_JUMP_MSG);
                            log_msg(std::wstring(L"right-click jump (in place) dx=") +
                                    std::to_wstring(dx) + L" dy=" + std::to_wstring(dy));
                        } else {
                            log_msg(L"right-click jump disabled by settings");
                        }
                    }
                    // 2) 滑动：主轴（水平=dx，垂直=dy）位移必须落在 [设定距离, 600] 区间内。
                    //    低于设定距离或超过 600 都直接废弃；太斜也废弃，均不收敛为边界值。
                    else if (g_swipe_enabled) {
                        long main_disp = g_swipe_vertical ? dy : dx;      // 主轴有符号位移
                        long cross_disp = g_swipe_vertical ? dx : dy;     // 副轴有符号位移
                        long amain = g_swipe_vertical ? ady : adx;        // 主轴位移绝对值
                        long across = g_swipe_vertical ? adx : ady;       // 副轴位移绝对值
                        if (amain >= g_swipe_distance && amain <= SWIPE_MAX_DISTANCE) {
                            // 倾斜度：副轴 <= 主轴*0.5（约 26.6°）
                            if ((double)across <= (double)amain * SWIPE_SLOPE) {
                                // 方向按切换顺序：水平左=上一个/右=下一个；垂直上=上一个/下=下一个。
                                // 屏幕坐标 y 向下为正，故垂直时 main_disp<0（上滑）=prev。
                                UINT action = main_disp < 0 ? ACTION_SWIPE_PREV_MSG
                                                            : ACTION_SWIPE_NEXT_MSG;
                                post_action(action);
                                log_msg(std::wstring(L"swipe ") +
                                        (g_swipe_vertical ? L"(vertical) " : L"(horizontal) ") +
                                        (main_disp < 0 ? L"prev" : L"next") +
                                        L" dx=" + std::to_wstring(dx) +
                                        L" dy=" + std::to_wstring(dy) +
                                        L" main=" + std::to_wstring(amain) +
                                        L" dist=" + std::to_wstring(g_swipe_distance));
                            } else {
                                // 太斜（夹角 > 26.6°）：判为斜划，忽略不触发
                                log_msg(std::wstring(L"swipe ignored (too steep) dx=") +
                                        std::to_wstring(dx) + L" dy=" + std::to_wstring(dy));
                            }
                        } else {
                            // 超出原地点击容差，又不在滑动有效区间：废弃，不触发任何操作。
                            log_msg(std::wstring(L"gesture discarded dx=") + std::to_wstring(dx) +
                                    L" dy=" + std::to_wstring(dy) + L" dist=" +
                                    std::to_wstring(g_swipe_distance));
                        }
                    } else {
                        // 位移超过原地容差，但滑动移窗已在设置里关闭：废弃，不触发任何操作。
                        log_msg(std::wstring(L"swipe disabled by settings, discarded dx=") +
                                std::to_wstring(dx) + L" dy=" + std::to_wstring(dy));
                    }
                } else if (!g_combo_triggered) {
                    // 未跟踪到起点时的防御性兜底：仍按原“短按跳屏”处理。
                    if (g_jump_enabled) post_action(ACTION_JUMP_MSG);
                }
                g_swipe_tracking = false;
                if (!g_left_down) clear_gesture_state();
                return 1;
            }
        }
    }
    return CallNextHookEx(g_hook, nCode, wParam, lParam);
}

// ---------- 入口 ----------
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int) {
    apply_language_setting();  // 先按系统语言给出默认值；load_config 后按 config 的 lang 修正
    g_exe_path = get_exe_path();
    g_app_dir = dirname_of(g_exe_path);
    // H1：配置/日志移到 %APPDATA%\MouseCycle，exe 可放受保护目录。
    {
        std::wstring data_dir = app_data_dir();
        migrate_legacy_config(data_dir);
        g_config_path = data_dir + L"\\config.json";
        g_log_path = data_dir + L"\\mouse_cycle.log";
    }

    consume_restart_flags();
    set_dpi_awareness();

    if (!acquire_single_instance()) {
        say(tr(L"MouseCycle 已在运行，本次启动退出。",
               L"MouseCycle is already running; exiting this instance."));
        log_msg(L"another instance running, exit");
        stop_log_thread();
        return 0;
    }

    load_config();
    if (g_log_enabled) start_log_thread();
    g_running = true;
    log_msg(L"starting v" + std::wstring(APP_VERSION) +
            L" (admin=" + (is_admin() ? L"True" : L"False") +
            L" takeover=" + (g_pending_takeover ? L"True" : L"False") +
            L" setup_task=" + (g_pending_setup_task ? L"True" : L"False") +
            L" cursor_follow=" + (g_cursor_follow ? L"True" : L"False") +
            L" swipe_distance=" + std::to_wstring(g_swipe_distance) +
            L" axis=" + std::wstring(g_swipe_vertical ? L"vertical" : L"horizontal") +
            L" order_count=" + std::to_wstring(g_order.size()) + L")");

    if (is_admin()) {
        try {
            resetup_task_if_needed();
        } catch (...) {
            log_msg(L"resetup task failed");
        }
    }

    HINSTANCE hmod = GetModuleHandleW(NULL);
    g_hook = SetWindowsHookExW(WH_MOUSE_LL, low_level_mouse_proc, hmod, 0);
    if (!g_hook) {
        DWORD e = GetLastError();
        say(tr(L"安装鼠标钩子失败，错误码: ", L"Failed to install mouse hook, error code: ") +
            std::to_wstring(e));
        log_msg(L"SetWindowsHookEx failed: " + std::to_wstring(e));
        stop_log_thread();
        return 1;
    }

    DWORD tray_err = 0;
    bool tray_ok = create_tray_icon(hmod, tray_err);
    if (!tray_ok) {
        say(tr(L"托盘图标创建失败，错误码: ", L"Failed to create tray icon, error code: ") +
            std::to_wstring(tray_err) + tr(L"（热键仍可用）", L" (gestures still work)"));
        log_msg(L"tray icon failed: " + std::to_wstring(tray_err));
    }

    say(tr(L"已启动：Ctrl+右键松开=光标跳下一屏；Ctrl+右键",
           L"Started: Ctrl + right-click release = jump cursor to next screen; Ctrl + right-click ") +
        tr(g_swipe_vertical ? L"上下" : L"左右",
           g_swipe_vertical ? L"up/down" : L"left/right") +
        tr(L"滑动=活动窗口切到上/下一屏（上/左=上一个，下/右=下一个）；Ctrl+左键+右键原地=移窗。",
           L" swipe = move active window to prev/next screen (up/left = prev, down/right = next); "
           L"Ctrl + left + right in place = move window."));
    say(tr(L"托盘图标右键菜单：开机自启动 / 设置 / 退出；双击图标打开设置。",
           L"Tray menu: Start with Windows / Settings / Exit; double-click the icon to open Settings."));
    if (g_log_enabled) say(tr(L"日志文件: ", L"Log file: ") + g_log_path);
    trim_working_set();

    // 阻塞式消息循环：平时 0 唤醒，不再每 10ms 轮询；低级鼠标钩子回调仍由本线程消息泵驱动。
    MSG msg;
    while (g_running) {
        BOOL r = GetMessageW(&msg, NULL, 0, 0);
        if (r <= 0) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    destroy_tray_icon();
    if (g_hook) {
        UnhookWindowsHookEx(g_hook);
        g_hook = nullptr;
    }
    if (g_mutex) {
        CloseHandle(g_mutex);
        g_mutex = nullptr;
    }
    log_msg(L"stopped");
    say(tr(L"已退出。", L"Exited."));
    stop_log_thread();
    return 0;
}
