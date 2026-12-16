# -*- coding: utf-8 -*-
"""v3.5.1 提权/降权重启流程回归测试（不触发真实 UAC 或计划任务）。"""

import ctypes
import importlib.util
import os
import sys
from contextlib import contextmanager
from ctypes import wintypes

HERE = os.path.dirname(os.path.abspath(__file__))
MODULE_PATH = os.path.normpath(os.path.join(HERE, "..", "mouse_cycle.py"))

spec = importlib.util.spec_from_file_location("mouse_cycle_under_test", MODULE_PATH)
mc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mc)


@contextmanager
def preserve_state():
    env = dict(os.environ)
    argv = list(sys.argv)
    attrs = ("kernel32", "advapi32", "shell32", "user32",
             "_is_admin", "_running", "_pending_takeover", "_pending_setup_task",
             "_spawn_normal_self", "_spawn_normal_by_task", "_run_schtasks")
    saved = {name: getattr(mc, name) for name in attrs}
    try:
        yield
    finally:
        os.environ.clear()
        os.environ.update(env)
        sys.argv[:] = argv
        for name, value in saved.items():
            setattr(mc, name, value)


class FakeKernel32:
    def __init__(self):
        self.closed = []

    def CreateToolhelp32Snapshot(self, *_args):
        return 11

    def Process32FirstW(self, _snapshot, entry):
        entry._obj.szExeFile = "explorer.exe"
        return True

    def Process32NextW(self, *_args):
        return False

    def CloseHandle(self, handle):
        self.closed.append(handle)
        return True

    def GetCurrentProcess(self):
        return 100

    def OpenProcess(self, *_args):
        return 101


class FakeAdvapi32:
    def __init__(self):
        self.calls = []

    def OpenProcessToken(self, _process, _access, token):
        token._obj.value = 201
        return True

    def LookupPrivilegeValueW(self, _system, name, luid):
        self.calls.append(("lookup", name))
        luid._obj.LowPart = 1
        luid._obj.HighPart = 0
        return True

    def AdjustTokenPrivileges(self, *_args):
        self.calls.append(("adjust",))
        return True

    def DuplicateTokenEx(self, _source, _access, _security, _level, _type, token):
        token._obj.value = 202
        return True

    def CreateProcessWithTokenW(self, token, flags, exe, cmdline, creation,
                                env_block, cwd, startup, info):
        self.calls.append(("create", token, flags, exe, cmdline, env_block, cwd))
        info._obj.dwProcessId = 777
        info._obj.hProcess = 301
        info._obj.hThread = 302
        return True


def test_restart_flags_and_target():
    with preserve_state():
        mc.sys.frozen = True
        mc.sys.executable = r"C:\Apps\MouseCycle\MouseCycle.exe"
        exe, args, cwd = mc._elevation_target(True, True)
        assert exe == r"C:\Apps\MouseCycle\MouseCycle.exe"
        assert args == "--mousecycle-takeover --mousecycle-setup-task", args
        assert cwd == r"C:\Apps\MouseCycle"

        exe, args, _cwd = mc._elevation_target(True, False)
        assert args == "--mousecycle-takeover", args


def test_consume_restart_flags_command_line_priority():
    with preserve_state():
        sys.argv[:] = ["prog", mc.ARG_TAKEOVER, mc.ARG_SETUP_TASK]
        os.environ[mc.ENV_TAKEOVER] = ""
        os.environ[mc.ENV_SETUP_TASK] = ""
        mc._consume_restart_flags()
        assert mc._pending_takeover is True
        assert mc._pending_setup_task is True
        assert mc.ENV_TAKEOVER not in os.environ
        assert mc.ENV_SETUP_TASK not in os.environ


def test_consume_restart_flags_env_fallback():
    with preserve_state():
        sys.argv[:] = ["prog"]
        os.environ[mc.ENV_TAKEOVER] = "1"
        os.environ[mc.ENV_SETUP_TASK] = "1"
        mc._consume_restart_flags()
        assert mc._pending_takeover is True
        assert mc._pending_setup_task is True


def test_child_env_block_is_clean():
    with preserve_state():
        os.environ["_PYI_ARCHIVE_FILE"] = r"C:\Apps\MouseCycle\MouseCycle.exe"
        os.environ[mc.ENV_TAKEOVER] = "1"
        os.environ["KEEP_ME"] = "yes"
        block = mc._child_env_block()
        assert block.endswith("\x00\x00")
        assert "PYINSTALLER_RESET_ENVIRONMENT=1" in block
        assert "_PYI_ARCHIVE_FILE" not in block
        assert "MOUSECYCLE_TAKEOVER=1" not in block
        assert "KEEP_ME=yes" in block


def test_elevated_restart_resets_pyi_environment():
    with preserve_state():
        os.environ["_PYI_ARCHIVE_FILE"] = "old"
        os.environ[mc.PYI_RESET_ENV] = "0"

        observed = {}

        class FakeShell32:
            def ShellExecuteW(self, hwnd, verb, exe, args, cwd, show):
                observed["verb"] = verb
                observed["pyi_reset"] = os.environ.get(mc.PYI_RESET_ENV)
                observed["archive_present"] = "_PYI_ARCHIVE_FILE" in os.environ
                observed["args"] = args
                return 42

        mc.shell32 = FakeShell32()
        mc._is_admin = lambda: False
        mc._is_run_autostart_enabled = lambda: True
        mc._elevation_target = lambda take, setup: (
            "C:\\MouseCycle.exe", "--mousecycle-takeover --mousecycle-setup-task", "C:\\")

        class FakeUser32:
            def MessageBoxW(self, *_args):
                return 0

            def DestroyWindow(self, _hwnd):
                return True

        mc.user32 = FakeUser32()
        mc._running = True
        mc._restart_as_admin(None)

        assert observed["pyi_reset"] == "1"
        assert observed["archive_present"] is False
        assert "--mousecycle-takeover" in observed["args"]
        assert "--mousecycle-setup-task" in observed["args"]
        assert mc._running is False
        # 临时改动必须恢复，避免污染当前进程
        assert os.environ["_PYI_ARCHIVE_FILE"] == "old"
        assert os.environ[mc.PYI_RESET_ENV] == "0"


def test_drop_to_normal_uses_medium_token_and_cli_takeover():
    with preserve_state():
        kernel = FakeKernel32()
        advapi = FakeAdvapi32()
        mc.kernel32 = kernel
        mc.advapi32 = advapi
        os.environ["_PYI_ARCHIVE_FILE"] = "old"
        os.environ[mc.ENV_TAKEOVER] = "1"

        pid = mc._spawn_normal_self(
            r"C:\Apps\MouseCycle\MouseCycle.exe",
            "--mousecycle-takeover",
            r"C:\Apps\MouseCycle",
        )
        assert pid == 777
        create = [c for c in advapi.calls if c[0] == "create"][0]
        assert create[3] == r"C:\Apps\MouseCycle\MouseCycle.exe"
        assert "--mousecycle-takeover" in create[4]
        assert "PYINSTALLER_RESET_ENVIRONMENT=1" in create[5]
        assert "_PYI_ARCHIVE_FILE" not in create[5]
        assert "MOUSECYCLE_TAKEOVER=1" not in create[5]
        assert ("lookup", "SeImpersonatePrivilege") in advapi.calls
        assert 301 in kernel.closed and 302 in kernel.closed


def test_drop_to_normal_exits_old_instance_on_success():
    with preserve_state():
        mc._is_admin = lambda: True
        mc._task_exists = lambda: False
        mc._spawn_normal_self = lambda *args: 777

        class FakeUser32:
            def MessageBoxW(self, *_args):
                return 0

            def DestroyWindow(self, _hwnd):
                return True

        mc.user32 = FakeUser32()
        mc._running = True
        mc._drop_to_normal(None)
        assert mc._running is False


def test_limited_task_command_uses_cli_takeover():
    with preserve_state():
        calls = []

        def fake_run(args):
            calls.append(list(args))
            return True, ""

        mc._run_schtasks = fake_run
        result = mc._spawn_normal_by_task(
            r"C:\Apps\MouseCycle\MouseCycle.exe",
            "--mousecycle-takeover",
            r"C:\Apps\MouseCycle",
        )
        assert result is True
        create = calls[0]
        assert create[0] == "/Create"
        assert create[create.index("/RL") + 1] == "LIMITED"
        assert "/IT" in create
        command = create[create.index("/TR") + 1]
        assert "--mousecycle-takeover" in command
        assert calls[1][0] == "/Run"
        assert calls[2][0] == "/Delete"


def test_drop_to_normal_falls_back_to_limited_task():
    with preserve_state():
        mc._is_admin = lambda: True
        mc._task_exists = lambda: False

        def fail_token(*_args):
            raise PermissionError(5, "拒绝访问。")

        mc._spawn_normal_self = fail_token
        mc._spawn_normal_by_task = lambda *args: True

        class FakeUser32:
            def MessageBoxW(self, *_args):
                return 0

            def DestroyWindow(self, _hwnd):
                return True

        mc.user32 = FakeUser32()
        mc._running = True
        mc._drop_to_normal(None)
        assert mc._running is False


def main():
    tests = [
        test_restart_flags_and_target,
        test_consume_restart_flags_command_line_priority,
        test_consume_restart_flags_env_fallback,
        test_child_env_block_is_clean,
        test_elevated_restart_resets_pyi_environment,
        test_drop_to_normal_uses_medium_token_and_cli_takeover,
        test_drop_to_normal_exits_old_instance_on_success,
        test_limited_task_command_uses_cli_takeover,
        test_drop_to_normal_falls_back_to_limited_task,
    ]
    for test in tests:
        test()
        print("PASS", test.__name__)
    print("ALL PASS (%d)" % len(tests))


if __name__ == "__main__":
    main()
