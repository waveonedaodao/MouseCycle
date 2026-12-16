# -*- mode: python ; coding: utf-8 -*-
# onedir 目录版：无 _MEI 临时目录，规避 onefile 重启时的 temp 清理报错。
# 产物：dist/MouseCycle/MouseCycle.exe + 同目录 _internal/

a = Analysis(
    ['C:/Users/waveo/WorkBuddy/2026-12-14-22-25-13/mouse_cycle/mouse_cycle.py'],
    pathex=[],
    binaries=[],
    datas=[('C:/Users/waveo/WorkBuddy/2026-12-14-22-25-13/mouse_cycle/mouse.ico', '.')],
    hiddenimports=[],
    hookspath=[],
    hooksconfig={},
    runtime_hooks=[],
    excludes=[],
    noarchive=False,
    optimize=0,
)
pyz = PYZ(a.pure)

exe = EXE(
    pyz,
    a.scripts,
    [],
    exclude_binaries=True,
    name='MouseCycle',
    debug=False,
    bootloader_ignore_signals=False,
    strip=False,
    upx=True,
    upx_exclude=[],
    console=False,
    uac_admin=False,
    disable_windowed_traceback=False,
    argv_emulation=False,
    target_arch=None,
    codesign_identity=None,
    entitlements_file=None,
)

coll = COLLECT(
    exe,
    a.binaries,
    a.datas,
    strip=False,
    upx=True,
    upx_exclude=[],
    name='MouseCycle',
)
