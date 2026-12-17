# -*- coding: utf-8 -*-
"""Patch RT_ICON / RT_GROUP_ICON / RT_MANIFEST / RT_VERSION into a PE exe."""
import ctypes, struct, sys
from ctypes import wintypes

exe, ico = sys.argv[1], sys.argv[2]
k32 = ctypes.WinDLL('kernel32', use_last_error=True)
k32.BeginUpdateResourceW.argtypes = [wintypes.LPCWSTR, wintypes.BOOL]
k32.BeginUpdateResourceW.restype = wintypes.HANDLE
k32.UpdateResourceW.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                wintypes.WORD, ctypes.c_void_p, wintypes.DWORD]
k32.UpdateResourceW.restype = wintypes.BOOL
k32.EndUpdateResourceW.argtypes = [wintypes.HANDLE, wintypes.BOOL]
k32.EndUpdateResourceW.restype = wintypes.BOOL

LANG = 0x0409
RT_ICON, RT_GROUP_ICON, RT_VERSION, RT_MANIFEST = 3, 14, 16, 24


def upd(h, rtype, rid, data, lang=LANG):
    buf = ctypes.create_string_buffer(data, len(data))
    ok = k32.UpdateResourceW(h, ctypes.c_void_p(rtype), ctypes.c_void_p(rid),
                             lang, buf, len(data))
    if not ok:
        raise OSError('UpdateResource failed type=%s id=%s err=%d' % (rtype, rid, ctypes.get_last_error()))


d = open(ico, 'rb').read()
reserved, typ, cnt = struct.unpack('<HHH', d[:6])
imgs = []
for i in range(cnt):
    w, h, cc, rsv, planes, bc, sz, off = struct.unpack('<BBBBHHII', d[6 + i * 16:22 + i * 16])
    imgs.append((w, h, cc, planes, bc, d[off:off + sz]))

grp = struct.pack('<HHH', 0, 1, len(imgs))
for i, (w, h, cc, planes, bc, data) in enumerate(imgs, start=1):
    grp += struct.pack('<BBBBHHIH', w, h, cc, 0, planes, bc, len(data), i)

manifest = (
    '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>\r\n'
    '<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">\r\n'
    '  <assemblyIdentity type="win32" name="MouseCycle" version="3.5.2.0" processorArchitecture="amd64"/>\r\n'
    '  <description>MouseCycle</description>\r\n'
    '  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">\r\n'
    '    <security>\r\n'
    '      <requestedPrivileges>\r\n'
    '        <requestedExecutionLevel level="asInvoker" uiAccess="false"/>\r\n'
    '      </requestedPrivileges>\r\n'
    '    </security>\r\n'
    '  </trustInfo>\r\n'
    '  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">\r\n'
    '    <application>\r\n'
    '      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>\r\n'
    '    </application>\r\n'
    '  </compatibility>\r\n'
    '  <application xmlns="urn:schemas-microsoft-com:asm.v3">\r\n'
    '    <windowsSettings>\r\n'
    '      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>\r\n'
    '      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>\r\n'
    '    </windowsSettings>\r\n'
    '  </application>\r\n'
    '</assembly>\r\n'
).encode('utf-8')


def pad4(b):
    return b + b'\x00' * ((4 - len(b) % 4) % 4)


def wstr(s):
    return s.encode('utf-16le') + b'\x00\x00'


def node(key, value, wtype, value_len, children=b'', text_value=False):
    kb = wstr(key)
    body = struct.pack('<HHH', 0, value_len, wtype) + kb
    body = pad4(body)
    body += value
    body = pad4(body)
    body += children
    body = pad4(body)
    return struct.pack('<H', len(body)) + body[2:]


def s_node(key, val):
    return node(key, wstr(val), 1, len(val) + 1)


ffi = struct.pack('<13I',
                  0xFEEF04BD, 0x00010000,
                  (3 << 16) | 5, (2 << 16) | 0,
                  (3 << 16) | 5, (2 << 16) | 0,
                  0x3F, 0, 0x40004, 1, 0, 0, 0)

strings = b''.join([
    s_node('FileDescription', 'MouseCycle - Multi-Monitor Mouse & Window Switcher'),
    s_node('FileVersion', '3.5.2.0'),
    s_node('OriginalFilename', 'MouseCycle.exe'),
    s_node('ProductName', 'MouseCycle'),
    s_node('ProductVersion', '3.5.2.0'),
])
string_table = node('040904b0', b'', 1, 0, strings)
string_file_info = node('StringFileInfo', b'', 1, 0, string_table)
var = node('Translation', struct.pack('<HH', 0x0409, 1200), 0, 4)
var_file_info = node('VarFileInfo', b'', 1, 0, var)
version = node('VS_VERSION_INFO', ffi, 0, len(ffi), string_file_info + var_file_info)

h = k32.BeginUpdateResourceW(exe, False)
if not h:
    raise OSError('BeginUpdateResource failed: %d' % ctypes.get_last_error())
try:
    for i, (w, hh, cc, planes, bc, data) in enumerate(imgs, start=1):
        upd(h, RT_ICON, i, data)
    upd(h, RT_GROUP_ICON, 1, grp)
    upd(h, RT_MANIFEST, 1, manifest)
    upd(h, RT_VERSION, 1, version)
finally:
    if not k32.EndUpdateResourceW(h, False):
        raise OSError('EndUpdateResource failed: %d' % ctypes.get_last_error())
print('resources embedded:', len(imgs), 'icon images; manifest', len(manifest), 'bytes; version', len(version), 'bytes')
