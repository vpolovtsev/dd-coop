"""Windows live-game automation harness for DD1 (DDDA) and DD2.

Provides CLI subcommands that emit JSON to stdout for launching, inspecting,
screenshotting, sending hardware-scancode keys / mouse clicks, waiting on files,
gracefully/forcefully closing the game, verifying saves, and self-testing.
"""

from __future__ import annotations

import argparse
import ctypes
from ctypes import wintypes
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import math
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from typing import Any
import uuid

import numpy as np
from PIL import Image, ImageGrab
import win32api
import win32con
import win32gui
import win32process


# ---------------------------------------------------------------------------
# Configuration
# ---------------------------------------------------------------------------

REPO_ROOT = Path(__file__).resolve().parents[2]
SAVE_GUARD_CLI = REPO_ROOT / "build" / "x64" / "save_guard_cli.exe"


@dataclass(frozen=True)
class GameConfig:
    name: str
    appid: str
    exe_name: str
    direct_exe: Path
    save_dir: Path
    manifest: Path


def _discover_steam_save_dir(appid: str, env_var: str) -> Path:
    override = os.environ.get(env_var, "").strip()
    if override:
        return Path(override)
    for steam_root in (Path(r"C:\Program Files (x86)\Steam"), Path(r"C:\Program Files\Steam")):
        userdata = steam_root / "userdata"
        if not userdata.is_dir():
            continue
        candidates = [
            acct / appid
            for acct in sorted(userdata.iterdir())
            if acct.is_dir() and acct.name != "0" and (acct / appid).is_dir()
        ]
        if len(candidates) == 1:
            return candidates[0]
    return Path(r"C:\Program Files (x86)\Steam\userdata") / "<STEAM_ID>" / appid


def _discover_active_manifest(default_rel: Path, config_path: Path, env_var: str) -> Path:
    override = os.environ.get(env_var, "").strip()
    if override:
        return Path(override)
    if config_path.is_file():
        try:
            data = json.loads(config_path.read_text(encoding="utf-8"))
            val = str(data.get("backupManifestPath", "")).strip()
            if val and Path(val).is_file():
                return Path(val)
        except Exception:
            pass
    return REPO_ROOT / default_rel


_DD1_EXE = Path(os.environ.get("DDCOOP_DD1_EXE", r"M:\SteamLibrary\steamapps\common\DDDA\DDDA.exe"))
_DD2_EXE = Path(os.environ.get("DDCOOP_DD2_EXE", r"L:\SteamLibrary\steamapps\common\Dragons Dogma 2\DD2.exe"))

GAMES: dict[str, GameConfig] = {
    "dd1": GameConfig(
        name="dd1",
        appid="367500",
        exe_name="DDDA.exe",
        direct_exe=_DD1_EXE,
        save_dir=_discover_steam_save_dir("367500", "DDCOOP_DD1_SAVE_DIR"),
        manifest=_discover_active_manifest(
            Path("backups/initial_vanilla/dd1_367500/manifest.json"),
            _DD1_EXE.parent / "dd1_coop_config.json",
            "DDCOOP_DD1_MANIFEST",
        ),
    ),
    "dd2": GameConfig(
        name="dd2",
        appid="2054970",
        exe_name="DD2.exe",
        direct_exe=_DD2_EXE,
        save_dir=_discover_steam_save_dir("2054970", "DDCOOP_DD2_SAVE_DIR"),
        manifest=_discover_active_manifest(
            Path("backups/initial_vanilla/dd2_2054970/manifest.json"),
            _DD2_EXE.parent / "reframework" / "data" / "dd2_coop_config.json",
            "DDCOOP_DD2_MANIFEST",
        ),
    ),
}


@dataclass(frozen=True)
class KeySpec:
    vk: int
    scancode: int
    extended: bool = False


KEY_MAP: dict[str, KeySpec] = {
    "esc": KeySpec(vk=0x1B, scancode=0x01),
    "1": KeySpec(vk=ord("1"), scancode=0x02),
    "2": KeySpec(vk=ord("2"), scancode=0x03),
    "3": KeySpec(vk=ord("3"), scancode=0x04),
    "4": KeySpec(vk=ord("4"), scancode=0x05),
    "backspace": KeySpec(vk=0x08, scancode=0x0E),
    "tab": KeySpec(vk=0x09, scancode=0x0F),
    "q": KeySpec(vk=ord("Q"), scancode=0x10),
    "w": KeySpec(vk=ord("W"), scancode=0x11),
    "e": KeySpec(vk=ord("E"), scancode=0x12),
    "r": KeySpec(vk=ord("R"), scancode=0x13),
    "enter": KeySpec(vk=0x0D, scancode=0x1C),
    "a": KeySpec(vk=ord("A"), scancode=0x1E),
    "s": KeySpec(vk=ord("S"), scancode=0x1F),
    "d": KeySpec(vk=ord("D"), scancode=0x20),
    "f": KeySpec(vk=ord("F"), scancode=0x21),
    "space": KeySpec(vk=0x20, scancode=0x39),
    "f11": KeySpec(vk=0x7A, scancode=0x57),
    "f4": KeySpec(vk=0x73, scancode=0x3E),
    "alt": KeySpec(vk=0x12, scancode=0x38),
    "ctrl": KeySpec(vk=0x11, scancode=0x1D),
    "shift": KeySpec(vk=0x10, scancode=0x2A),
    "up": KeySpec(vk=0x26, scancode=0x48, extended=True),
    "left": KeySpec(vk=0x25, scancode=0x4B, extended=True),
    "right": KeySpec(vk=0x27, scancode=0x4D, extended=True),
    "down": KeySpec(vk=0x28, scancode=0x50, extended=True),
    "insert": KeySpec(vk=0x2D, scancode=0x52, extended=True),
}


# ---------------------------------------------------------------------------
# Win32 DPI & SendInput structures (64-bit safe, sizeof(INPUT) == 40)
# ---------------------------------------------------------------------------

INPUT_MOUSE = 0
INPUT_KEYBOARD = 1

KEYEVENTF_EXTENDEDKEY = 0x0001
KEYEVENTF_KEYUP = 0x0002
KEYEVENTF_SCANCODE = 0x0008

MOUSEEVENTF_MOVE = 0x0001
MOUSEEVENTF_LEFTDOWN = 0x0002
MOUSEEVENTF_LEFTUP = 0x0004
MOUSEEVENTF_RIGHTDOWN = 0x0008
MOUSEEVENTF_RIGHTUP = 0x0010

MOUSE_BUTTON_EVENTS: dict[str, tuple[int, int]] = {
    "lmb": (MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP),
    "rmb": (MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP),
}

ULONG_PTR = ctypes.c_size_t


class MOUSEINPUT(ctypes.Structure):
    _fields_ = [
        ("dx", wintypes.LONG),
        ("dy", wintypes.LONG),
        ("mouseData", wintypes.DWORD),
        ("dwFlags", wintypes.DWORD),
        ("time", wintypes.DWORD),
        ("dwExtraInfo", ULONG_PTR),
    ]


class KEYBDINPUT(ctypes.Structure):
    _fields_ = [
        ("wVk", wintypes.WORD),
        ("wScan", wintypes.WORD),
        ("dwFlags", wintypes.DWORD),
        ("time", wintypes.DWORD),
        ("dwExtraInfo", ULONG_PTR),
    ]


class HARDWAREINPUT(ctypes.Structure):
    _fields_ = [
        ("uMsg", wintypes.DWORD),
        ("wParamL", wintypes.WORD),
        ("wParamH", wintypes.WORD),
    ]


class _INPUT_UNION(ctypes.Union):
    _fields_ = [
        ("mi", MOUSEINPUT),
        ("ki", KEYBDINPUT),
        ("hi", HARDWAREINPUT),
    ]


class INPUT(ctypes.Structure):
    _fields_ = [
        ("type", wintypes.DWORD),
        ("_union", _INPUT_UNION),
    ]


user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

user32.SendInput.argtypes = (wintypes.UINT, ctypes.POINTER(INPUT), ctypes.c_int)
user32.SendInput.restype = wintypes.UINT
user32.SetCursorPos.argtypes = (ctypes.c_int, ctypes.c_int)
user32.SetCursorPos.restype = wintypes.BOOL
user32.MapVirtualKeyW.argtypes = (wintypes.UINT, wintypes.UINT)
user32.MapVirtualKeyW.restype = wintypes.UINT


def enable_dpi_awareness() -> None:
    """Ensure GetWindowRect, cursor positions, and ImageGrab share physical pixels."""
    try:
        # DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 == -4
        if user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4)):
            return
    except Exception:
        pass
    try:
        shcore = ctypes.WinDLL("shcore")
        shcore.SetProcessDpiAwareness(2)
        return
    except Exception:
        pass
    try:
        user32.SetProcessDPIAware()
    except Exception:
        pass


# ---------------------------------------------------------------------------
# Process & window helpers
# ---------------------------------------------------------------------------

TH32CS_SNAPPROCESS = 0x00000002
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value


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


# ---------------------------------------------------------------------------
# Secondary 60 Hz monitor detection & placement + WASAPI per-PID audio mute
# ---------------------------------------------------------------------------

DISPLAY_DEVICE_ATTACHED_TO_DESKTOP = 0x00000001
DISPLAY_DEVICE_PRIMARY_DEVICE = 0x00000004
ENUM_CURRENT_SETTINGS = -1
SWP_NOZORDER = 0x0004
SWP_NOACTIVATE = 0x0010


class DISPLAY_DEVICEW(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("DeviceName", wintypes.WCHAR * 32),
        ("DeviceString", wintypes.WCHAR * 128),
        ("StateFlags", wintypes.DWORD),
        ("DeviceID", wintypes.WCHAR * 128),
        ("DeviceKey", wintypes.WCHAR * 128),
    ]


class POINTL(ctypes.Structure):
    _fields_ = [
        ("x", wintypes.LONG),
        ("y", wintypes.LONG),
    ]


class _DEVMODEW_UNION(ctypes.Union):
    _fields_ = [
        ("dmPosition", POINTL),
        ("_pad", ctypes.c_byte * 16),
    ]


class DEVMODEW(ctypes.Structure):
    _fields_ = [
        ("dmDeviceName", wintypes.WCHAR * 32),
        ("dmSpecVersion", wintypes.WORD),
        ("dmDriverVersion", wintypes.WORD),
        ("dmSize", wintypes.WORD),
        ("dmDriverExtra", wintypes.WORD),
        ("dmFields", wintypes.DWORD),
        ("_u", _DEVMODEW_UNION),
        ("dmColor", ctypes.c_short),
        ("dmDuplex", ctypes.c_short),
        ("dmYResolution", ctypes.c_short),
        ("dmTTOption", ctypes.c_short),
        ("dmCollate", ctypes.c_short),
        ("dmFormName", wintypes.WCHAR * 32),
        ("dmLogPixels", wintypes.WORD),
        ("dmBitsPerPel", wintypes.DWORD),
        ("dmPelsWidth", wintypes.DWORD),
        ("dmPelsHeight", wintypes.DWORD),
        ("dmDisplayFlags", wintypes.DWORD),
        ("dmDisplayFrequency", wintypes.DWORD),
        ("dmICMMethod", wintypes.DWORD),
        ("dmICMIntent", wintypes.DWORD),
        ("dmMediaType", wintypes.DWORD),
        ("dmDitherType", wintypes.DWORD),
        ("dmReserved1", wintypes.DWORD),
        ("dmReserved2", wintypes.DWORD),
        ("dmPanningWidth", wintypes.DWORD),
        ("dmPanningHeight", wintypes.DWORD),
    ]


user32.EnumDisplayDevicesW.argtypes = (
    wintypes.LPCWSTR,
    wintypes.DWORD,
    ctypes.POINTER(DISPLAY_DEVICEW),
    wintypes.DWORD,
)
user32.EnumDisplayDevicesW.restype = wintypes.BOOL
user32.EnumDisplaySettingsW.argtypes = (
    wintypes.LPCWSTR,
    wintypes.DWORD,
    ctypes.POINTER(DEVMODEW),
)
user32.EnumDisplaySettingsW.restype = wintypes.BOOL
user32.SetWindowPos.argtypes = (
    wintypes.HWND,
    wintypes.HWND,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_int,
    wintypes.UINT,
)
user32.SetWindowPos.restype = wintypes.BOOL


def enumerate_monitors() -> list[dict[str, Any]]:
    """Enumerate all active desktop display devices via Win32 EnumDisplayDevicesW/EnumDisplaySettingsW."""
    monitors: list[dict[str, Any]] = []
    idx = 0
    while True:
        dd = DISPLAY_DEVICEW()
        dd.cb = ctypes.sizeof(DISPLAY_DEVICEW)
        if not user32.EnumDisplayDevicesW(None, idx, ctypes.byref(dd), 0):
            break
        idx += 1
        if not (dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP):
            continue
        dm = DEVMODEW()
        dm.dmSize = ctypes.sizeof(DEVMODEW)
        if not user32.EnumDisplaySettingsW(dd.DeviceName, ctypes.c_uint32(ENUM_CURRENT_SETTINGS).value, ctypes.byref(dm)):
            continue
        monitors.append(
            {
                "device": dd.DeviceName,
                "description": dd.DeviceString,
                "primary": bool(dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE),
                "x": int(dm._u.dmPosition.x),
                "y": int(dm._u.dmPosition.y),
                "width": int(dm.dmPelsWidth),
                "height": int(dm.dmPelsHeight),
                "refresh_hz": int(dm.dmDisplayFrequency),
            }
        )
    return monitors


def detect_secondary_60hz_monitor() -> dict[str, Any]:
    """Select secondary ~60 Hz monitor (with env overrides and (-3840, 0) fallback)."""
    monitors = enumerate_monitors()
    env_dev = os.environ.get("DDCOOP_MONITOR_DEVICE", "").strip()
    env_pos = os.environ.get("DDCOOP_MONITOR_POS", "").strip()

    chosen: dict[str, Any] | None = None
    if env_dev:
        for m in monitors:
            if m["device"].lower() == env_dev.lower():
                chosen = dict(m)
                break
    if chosen is None:
        non_primary = [m for m in monitors if not m["primary"]]
        hz60 = [m for m in non_primary if 55 <= int(m["refresh_hz"]) <= 65]
        if hz60:
            hz60.sort(key=lambda m: abs(int(m["refresh_hz"]) - 60))
            chosen = dict(hz60[0])
        elif non_primary:
            chosen = dict(non_primary[0])
        elif len(monitors) == 1 and 55 <= int(monitors[0]["refresh_hz"]) <= 65:
            # Single active 60 Hz display (e.g. LG HDR 4K when the high-refresh monitor is off).
            chosen = dict(monitors[0])
            chosen["single_60hz_monitor"] = True

    if chosen is None:
        chosen = {
            "device": r"\\.\DISPLAY1",
            "description": "Fallback Secondary 60Hz",
            "primary": False,
            "x": -3840,
            "y": 0,
            "width": 3840,
            "height": 2160,
            "refresh_hz": 60,
            "fallback": True,
        }
    else:
        chosen["fallback"] = False

    if env_pos and "," in env_pos:
        try:
            px, py = env_pos.split(",", 1)
            chosen["x"] = int(px.strip())
            chosen["y"] = int(py.strip())
            chosen["env_pos_override"] = True
        except ValueError:
            pass

    chosen["all_monitors"] = monitors
    return chosen


def move_window_to_secondary_60hz(hwnd: int, width: int = 1920, height: int = 1080) -> dict[str, Any]:
    """Move and size hwnd onto the detected secondary 60 Hz monitor."""
    mon = detect_secondary_60hz_monitor()
    sec_x = int(mon["x"])
    sec_y = int(mon["y"])
    target_w = min(int(width), int(mon.get("width", width) or width)) if width > 0 else 1920
    target_h = min(int(height), int(mon.get("height", height) or height)) if height > 0 else 1080
    try:
        if win32gui.IsIconic(hwnd):
            win32gui.ShowWindow(hwnd, win32con.SW_RESTORE)
    except Exception:
        pass
    ok = bool(user32.SetWindowPos(hwnd, 0, sec_x, sec_y, target_w, target_h, SWP_NOZORDER | SWP_NOACTIVATE))
    err = 0 if ok else int(ctypes.get_last_error())
    rect = None
    try:
        rect = get_window_rect(hwnd)
    except Exception:
        pass
    return {
        "ok": ok,
        "error": err if not ok else None,
        "device": mon["device"],
        "x": sec_x,
        "y": sec_y,
        "width": target_w,
        "height": target_h,
        "refresh_hz": mon["refresh_hz"],
        "fallback": mon.get("fallback", False),
        "rect": rect,
    }


class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_ubyte * 8),
    ]

    @classmethod
    def from_str(cls, text: str) -> "GUID":
        u = uuid.UUID(text)
        b = u.bytes_le
        g = cls()
        ctypes.memmove(ctypes.byref(g), b, 16)
        return g


CLSID_MMDeviceEnumerator = GUID.from_str("BCDE0395-E52F-467C-8E3D-C4579291692E")
IID_IMMDeviceEnumerator = GUID.from_str("A95664D2-9614-4F35-A746-DE8DB63617E6")
IID_IAudioSessionManager2 = GUID.from_str("77AA99A0-1BD6-484F-8BC7-2C654C9A9B6F")
IID_IAudioSessionControl2 = GUID.from_str("BFB7FF88-7239-4FC9-8FA2-07C950BE9C6D")
IID_ISimpleAudioVolume = GUID.from_str("87CE5498-68D6-44E5-9215-6DA47EF883D8")

COINIT_MULTITHREADED = 0x0
CLSCTX_ALL = 0x17
E_RENDER = 0
E_CONSOLE = 0
S_OK = 0
S_FALSE = 1
RPC_E_CHANGED_MODE = -2147417850  # 0x80010106

ole32 = ctypes.WinDLL("ole32", use_last_error=False)
ole32.CoInitializeEx.argtypes = (ctypes.c_void_p, wintypes.DWORD)
ole32.CoInitializeEx.restype = ctypes.c_long
ole32.CoUninitialize.argtypes = ()
ole32.CoUninitialize.restype = None
ole32.CoCreateInstance.argtypes = (
    ctypes.POINTER(GUID),
    ctypes.c_void_p,
    wintypes.DWORD,
    ctypes.POINTER(GUID),
    ctypes.POINTER(ctypes.c_void_p),
)
ole32.CoCreateInstance.restype = ctypes.c_long


def _com_vtbl(ptr: ctypes.c_void_p) -> Any:
    return ctypes.cast(ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents


def _com_call(ptr: ctypes.c_void_p, index: int, restype: Any, argtypes: tuple[Any, ...], *args: Any) -> Any:
    vtbl = _com_vtbl(ptr)
    fn = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)(vtbl[index])
    return fn(ptr, *args)


def _com_release(ptr: ctypes.c_void_p | None) -> None:
    if ptr:
        try:
            _com_call(ptr, 2, wintypes.ULONG, ())
        except Exception:
            pass


def _with_wasapi_sessions(target_pids: set[int] | None, mute_matches: bool) -> dict[str, Any]:
    """Enumerate (and optionally mute target PIDs in) the default render endpoint's WASAPI sessions."""
    hr_init = int(ole32.CoInitializeEx(None, COINIT_MULTITHREADED))
    should_uninit = hr_init in (S_OK, S_FALSE)
    if hr_init not in (S_OK, S_FALSE, RPC_E_CHANGED_MODE) and hr_init < 0:
        return {"ok": False, "error": f"CoInitializeEx failed: HRESULT=0x{hr_init & 0xFFFFFFFF:08X}", "sessions": []}

    enumerator = ctypes.c_void_p()
    device = ctypes.c_void_p()
    mgr2 = ctypes.c_void_p()
    sess_enum = ctypes.c_void_p()
    sessions: list[dict[str, Any]] = []
    muted_pids: list[int] = []
    matched_sessions = 0

    try:
        hr = int(
            ole32.CoCreateInstance(
                ctypes.byref(CLSID_MMDeviceEnumerator),
                None,
                CLSCTX_ALL,
                ctypes.byref(IID_IMMDeviceEnumerator),
                ctypes.byref(enumerator),
            )
        )
        if hr < 0 or not enumerator.value:
            return {"ok": False, "error": f"CoCreateInstance(MMDeviceEnumerator) failed: 0x{hr & 0xFFFFFFFF:08X}", "sessions": []}

        # IMMDeviceEnumerator::GetDefaultAudioEndpoint (vtbl 4)
        hr = int(
            _com_call(
                enumerator,
                4,
                ctypes.c_long,
                (ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)),
                E_RENDER,
                E_CONSOLE,
                ctypes.byref(device),
            )
        )
        if hr < 0 or not device.value:
            return {"ok": False, "error": f"GetDefaultAudioEndpoint failed: 0x{hr & 0xFFFFFFFF:08X}", "sessions": []}

        # IMMDevice::Activate (vtbl 3)
        hr = int(
            _com_call(
                device,
                3,
                ctypes.c_long,
                (ctypes.POINTER(GUID), wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)),
                ctypes.byref(IID_IAudioSessionManager2),
                CLSCTX_ALL,
                None,
                ctypes.byref(mgr2),
            )
        )
        if hr < 0 or not mgr2.value:
            return {"ok": False, "error": f"IMMDevice::Activate(IAudioSessionManager2) failed: 0x{hr & 0xFFFFFFFF:08X}", "sessions": []}

        # IAudioSessionManager2::GetSessionEnumerator (vtbl 5)
        hr = int(
            _com_call(
                mgr2,
                5,
                ctypes.c_long,
                (ctypes.POINTER(ctypes.c_void_p),),
                ctypes.byref(sess_enum),
            )
        )
        if hr < 0 or not sess_enum.value:
            return {"ok": False, "error": f"GetSessionEnumerator failed: 0x{hr & 0xFFFFFFFF:08X}", "sessions": []}

        # IAudioSessionEnumerator::GetCount (vtbl 3)
        count = ctypes.c_int(0)
        hr = int(_com_call(sess_enum, 3, ctypes.c_long, (ctypes.POINTER(ctypes.c_int),), ctypes.byref(count)))
        if hr < 0:
            return {"ok": False, "error": f"GetCount failed: 0x{hr & 0xFFFFFFFF:08X}", "sessions": []}

        for i in range(int(count.value)):
            ctrl = ctypes.c_void_p()
            ctrl2 = ctypes.c_void_p()
            vol = ctypes.c_void_p()
            try:
                # IAudioSessionEnumerator::GetSession (vtbl 4)
                hr_s = int(
                    _com_call(
                        sess_enum,
                        4,
                        ctypes.c_long,
                        (ctypes.c_int, ctypes.POINTER(ctypes.c_void_p)),
                        i,
                        ctypes.byref(ctrl),
                    )
                )
                if hr_s < 0 or not ctrl.value:
                    continue

                # IUnknown::QueryInterface -> IAudioSessionControl2 (vtbl 0)
                hr_q2 = int(
                    _com_call(
                        ctrl,
                        0,
                        ctypes.c_long,
                        (ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p)),
                        ctypes.byref(IID_IAudioSessionControl2),
                        ctypes.byref(ctrl2),
                    )
                )
                if hr_q2 < 0 or not ctrl2.value:
                    continue

                pid_val = wintypes.DWORD(0)
                hr_pid = int(
                    _com_call(ctrl2, 14, ctypes.c_long, (ctypes.POINTER(wintypes.DWORD),), ctypes.byref(pid_val))
                )
                if hr_pid < 0:
                    continue
                sess_pid = int(pid_val.value)
                is_sys = int(_com_call(ctrl2, 15, ctypes.c_long, ())) == S_OK

                # IUnknown::QueryInterface -> ISimpleAudioVolume (vtbl 0)
                hr_vol = int(
                    _com_call(
                        ctrl,
                        0,
                        ctypes.c_long,
                        (ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p)),
                        ctypes.byref(IID_ISimpleAudioVolume),
                        ctypes.byref(vol),
                    )
                )
                muted_state = None
                if hr_vol >= 0 and vol.value:
                    mute_flag = wintypes.BOOL(0)
                    if int(_com_call(vol, 6, ctypes.c_long, (ctypes.POINTER(wintypes.BOOL),), ctypes.byref(mute_flag))) >= 0:
                        muted_state = bool(mute_flag.value)

                    if mute_matches and target_pids and sess_pid in target_pids:
                        matched_sessions += 1
                        hr_set = int(
                            _com_call(
                                vol,
                                5,
                                ctypes.c_long,
                                (wintypes.BOOL, ctypes.c_void_p),
                                wintypes.BOOL(1),
                                None,
                            )
                        )
                        if hr_set >= 0:
                            verify_flag = wintypes.BOOL(0)
                            if (
                                int(
                                    _com_call(
                                        vol,
                                        6,
                                        ctypes.c_long,
                                        (ctypes.POINTER(wintypes.BOOL),),
                                        ctypes.byref(verify_flag),
                                    )
                                )
                                >= 0
                                and bool(verify_flag.value)
                            ):
                                muted_state = True
                                if sess_pid not in muted_pids:
                                    muted_pids.append(sess_pid)

                sessions.append({"pid": sess_pid, "is_system_sounds": is_sys, "muted": muted_state})
            finally:
                _com_release(vol)
                _com_release(ctrl2)
                _com_release(ctrl)

        return {
            "ok": True,
            "coinit_hr": hr_init,
            "session_count": int(count.value),
            "sessions": sessions,
            "matched_sessions": matched_sessions,
            "muted_pids": muted_pids,
        }
    finally:
        _com_release(sess_enum)
        _com_release(mgr2)
        _com_release(device)
        _com_release(enumerator)
        if should_uninit:
            ole32.CoUninitialize()


def enumerate_audio_sessions() -> dict[str, Any]:
    """Safely enumerate active WASAPI audio sessions without mutating any volume or mute state."""
    return _with_wasapi_sessions(target_pids=None, mute_matches=False)


def mute_process_audio(pid: int | list[int] | set[int], timeout_sec: float = 10.0) -> dict[str, Any]:
    """Mute ONLY the WASAPI audio session(s) belonging to target PID(s), never master volume."""
    if isinstance(pid, int):
        target_pids = {int(pid)} if pid > 0 else set()
    else:
        target_pids = {int(p) for p in pid if int(p) > 0}
    if not target_pids:
        return {"muted": False, "target_pids": [], "error": "no_target_pids"}

    deadline = time.monotonic() + max(0.1, float(timeout_sec))
    attempts = 0
    last_res: dict[str, Any] = {}
    while True:
        attempts += 1
        last_res = _with_wasapi_sessions(target_pids=target_pids, mute_matches=True)
        muted_pids = last_res.get("muted_pids", [])
        if last_res.get("ok") and muted_pids:
            return {
                "muted": True,
                "target_pids": sorted(target_pids),
                "muted_pids": muted_pids,
                "matched_sessions": last_res.get("matched_sessions", 0),
                "attempts": attempts,
            }
        if time.monotonic() >= deadline:
            return {
                "muted": False,
                "target_pids": sorted(target_pids),
                "muted_pids": muted_pids,
                "matched_sessions": last_res.get("matched_sessions", 0),
                "attempts": attempts,
                "error": last_res.get("error") or "audio_session_not_found_for_pid",
            }
        time.sleep(0.25)


def find_pids_by_exe(exe_name: str) -> list[int]:
    """Return all active PIDs whose executable name matches exe_name (case-insensitive)."""
    target = exe_name.lower()
    snap = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if snap == INVALID_HANDLE_VALUE or not snap:
        return []
    pids: list[int] = []
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        ok = kernel32.Process32FirstW(snap, ctypes.byref(entry))
        while ok:
            if entry.szExeFile.lower() == target:
                pids.append(int(entry.th32ProcessID))
            ok = kernel32.Process32NextW(snap, ctypes.byref(entry))
    finally:
        kernel32.CloseHandle(snap)
    return pids


@dataclass
class WindowInfo:
    pid: int
    hwnd: int
    title: str
    rect: list[int]  # [left, top, right, bottom]
    unowned: bool

    @property
    def area(self) -> int:
        return max(0, self.rect[2] - self.rect[0]) * max(0, self.rect[3] - self.rect[1])


def find_game_window(pids: list[int]) -> WindowInfo | None:
    """Find the primary visible non-tool top-level window for any PID in pids."""
    if not pids:
        return None
    pid_set = set(pids)
    candidates: list[WindowInfo] = []

    def enum_cb(hwnd: int, _lparam: int) -> bool:
        try:
            if not win32gui.IsWindowVisible(hwnd):
                return True
            _, win_pid = win32process.GetWindowThreadProcessId(hwnd)
            if win_pid not in pid_set:
                return True
            ex_style = win32gui.GetWindowLong(hwnd, win32con.GWL_EXSTYLE)
            if ex_style & win32con.WS_EX_TOOLWINDOW:
                return True
            left, top, right, bottom = win32gui.GetWindowRect(hwnd)
            if right - left <= 0 or bottom - top <= 0:
                return True
            title = win32gui.GetWindowText(hwnd) or ""
            owner = win32gui.GetWindow(hwnd, win32con.GW_OWNER)
            candidates.append(
                WindowInfo(
                    pid=int(win_pid),
                    hwnd=int(hwnd),
                    title=title,
                    rect=[int(left), int(top), int(right), int(bottom)],
                    unowned=(owner == 0),
                )
            )
        except Exception:
            pass
        return True

    win32gui.EnumWindows(enum_cb, 0)
    if not candidates:
        return None
    candidates.sort(key=lambda w: (w.unowned, w.area), reverse=True)
    return candidates[0]


def get_window_rect(hwnd: int) -> list[int]:
    left, top, right, bottom = win32gui.GetWindowRect(hwnd)
    return [int(left), int(top), int(right), int(bottom)]


def focus_window(hwnd: int) -> bool:
    """Bring hwnd to foreground cleanly, handling Windows foreground lock."""
    try:
        if win32gui.IsIconic(hwnd):
            win32gui.ShowWindow(hwnd, win32con.SW_RESTORE)
    except Exception:
        pass

    try:
        if win32gui.GetForegroundWindow() == hwnd:
            return True
    except Exception:
        pass

    # Attempt 1: AttachThreadInput between current/foreground thread and target thread.
    attached_fg = False
    attached_target = False
    cur_tid = win32api.GetCurrentThreadId()
    fg_hwnd = 0
    fg_tid = 0
    target_tid = 0
    try:
        fg_hwnd = win32gui.GetForegroundWindow()
        fg_tid = win32process.GetWindowThreadProcessId(fg_hwnd)[0] if fg_hwnd else 0
        target_tid = win32process.GetWindowThreadProcessId(hwnd)[0]

        if fg_tid and fg_tid != cur_tid:
            attached_fg = bool(user32.AttachThreadInput(cur_tid, fg_tid, True))
        if target_tid and target_tid != cur_tid and target_tid != fg_tid:
            attached_target = bool(user32.AttachThreadInput(cur_tid, target_tid, True))

        try:
            win32gui.BringWindowToTop(hwnd)
        except Exception:
            pass
        try:
            win32gui.SetForegroundWindow(hwnd)
        except Exception:
            pass
    except Exception:
        pass
    finally:
        if attached_target and target_tid:
            try:
                user32.AttachThreadInput(cur_tid, target_tid, False)
            except Exception:
                pass
        if attached_fg and fg_tid:
            try:
                user32.AttachThreadInput(cur_tid, fg_tid, False)
            except Exception:
                pass

    try:
        if win32gui.GetForegroundWindow() == hwnd:
            return True
    except Exception:
        pass

    # Attempt 2: Brief Alt tap fallback to satisfy Windows foreground lock heuristic.
    try:
        alt_down = INPUT(type=INPUT_KEYBOARD)
        alt_down._union.ki = KEYBDINPUT(wVk=0x12, wScan=0x38, dwFlags=0, time=0, dwExtraInfo=0)
        alt_up = INPUT(type=INPUT_KEYBOARD)
        alt_up._union.ki = KEYBDINPUT(
            wVk=0x12, wScan=0x38, dwFlags=KEYEVENTF_KEYUP, time=0, dwExtraInfo=0
        )
        user32.SendInput(1, ctypes.byref(alt_down), ctypes.sizeof(INPUT))
        user32.SendInput(1, ctypes.byref(alt_up), ctypes.sizeof(INPUT))
        win32gui.BringWindowToTop(hwnd)
        win32gui.SetForegroundWindow(hwnd)
    except Exception:
        pass

    try:
        return win32gui.GetForegroundWindow() == hwnd
    except Exception:
        return False


def require_game_window(cfg: GameConfig) -> WindowInfo:
    pids = find_pids_by_exe(cfg.exe_name)
    if not pids:
        raise RuntimeError(f"{cfg.name} process ({cfg.exe_name}) is not running")
    win = find_game_window(pids)
    if win is None:
        raise RuntimeError(f"{cfg.name} is running (pids={pids}) but has no visible top-level window")
    return win


# ---------------------------------------------------------------------------
# SendInput helpers
# ---------------------------------------------------------------------------


def send_single_input(inp: INPUT) -> None:
    sent = user32.SendInput(1, ctypes.byref(inp), ctypes.sizeof(INPUT))
    if sent != 1:
        err = ctypes.get_last_error()
        raise OSError(f"SendInput returned {sent} (expected 1), GetLastError={err}")


def require_foreground_window(target_hwnd: int) -> None:
    """Abort immediately if target_hwnd is invalid or not the current foreground window."""
    if not target_hwnd or not win32gui.IsWindow(target_hwnd):
        raise RuntimeError(f"Focus guard aborted input: invalid target_hwnd={target_hwnd}")
    fg_hwnd = int(win32gui.GetForegroundWindow() or 0)
    if fg_hwnd != int(target_hwnd):
        raise RuntimeError(
            f"Focus guard aborted input: GetForegroundWindow()={fg_hwnd} != target_hwnd={target_hwnd}"
        )


def ensure_target_foreground(target_hwnd: int, settle_sec: float = 0.05) -> bool:
    """Focus target_hwnd and verify GetForegroundWindow() == target_hwnd before sending input."""
    if not target_hwnd or not win32gui.IsWindow(target_hwnd):
        raise RuntimeError(f"Focus guard aborted input: invalid target_hwnd={target_hwnd}")
    focused = focus_window(target_hwnd)
    if settle_sec > 0:
        time.sleep(settle_sec)
    require_foreground_window(target_hwnd)
    return focused


def _send_key_event(spec: KeySpec, key_up: bool) -> None:
    flags = KEYEVENTF_EXTENDEDKEY if spec.extended else 0
    if key_up:
        flags |= KEYEVENTF_KEYUP
    inp = INPUT(type=INPUT_KEYBOARD)
    inp._union.ki = KEYBDINPUT(wVk=spec.vk, wScan=spec.scancode, dwFlags=flags, time=0, dwExtraInfo=0)
    send_single_input(inp)


def _send_mouse_button_event(button_token: str, up: bool) -> None:
    down_flag, up_flag = MOUSE_BUTTON_EVENTS[button_token]
    inp = INPUT(type=INPUT_MOUSE)
    inp._union.mi = MOUSEINPUT(
        dx=0, dy=0, mouseData=0, dwFlags=(up_flag if up else down_flag), time=0, dwExtraInfo=0
    )
    send_single_input(inp)


def send_key_scancode(spec: KeySpec, hold_ms: int, target_hwnd: int) -> None:
    # Include both wVk and wScan (no KEYEVENTF_SCANCODE override clearing wVk) so
    # both ImGui/REFramework (VK_*) and DirectInput/RE Engine receive the event.
    require_foreground_window(target_hwnd)
    pressed = False
    try:
        _send_key_event(spec, key_up=False)
        pressed = True
        remaining_ms = max(0, int(hold_ms))
        while remaining_ms > 0:
            require_foreground_window(target_hwnd)
            chunk = min(50, remaining_ms)
            time.sleep(chunk / 1000.0)
            remaining_ms -= chunk
    finally:
        if pressed:
            try:
                _send_key_event(spec, key_up=True)
            except Exception:
                pass


def send_key_combo(specs: list[KeySpec], hold_ms: int, target_hwnd: int) -> None:
    pressed: list[KeySpec] = []
    try:
        for spec in specs:
            require_foreground_window(target_hwnd)
            _send_key_event(spec, key_up=False)
            pressed.append(spec)
            time.sleep(0.03)
        remaining_ms = max(0, int(hold_ms))
        while remaining_ms > 0:
            require_foreground_window(target_hwnd)
            chunk = min(50, remaining_ms)
            time.sleep(chunk / 1000.0)
            remaining_ms -= chunk
    finally:
        for spec in reversed(pressed):
            try:
                _send_key_event(spec, key_up=True)
                time.sleep(0.02)
            except Exception:
                pass


def send_mouse_move_relative(
    dx: int,
    dy: int,
    target_hwnd: int,
    steps: int = 8,
    step_delay_ms: int = 12,
) -> None:
    if steps < 1:
        raise ValueError(f"--steps must be >= 1, got {steps}")
    require_foreground_window(target_hwnd)
    acc_x = 0
    acc_y = 0
    for i in range(1, steps + 1):
        require_foreground_window(target_hwnd)
        next_x = int(round(dx * i / steps))
        next_y = int(round(dy * i / steps))
        step_dx = next_x - acc_x
        step_dy = next_y - acc_y
        acc_x = next_x
        acc_y = next_y
        if step_dx != 0 or step_dy != 0:
            mv = INPUT(type=INPUT_MOUSE)
            mv._union.mi = MOUSEINPUT(
                dx=step_dx, dy=step_dy, mouseData=0, dwFlags=MOUSEEVENTF_MOVE, time=0, dwExtraInfo=0
            )
            send_single_input(mv)
        if i < steps and step_delay_ms > 0:
            time.sleep(step_delay_ms / 1000.0)


def hold_inputs(tokens: list[str], duration_ms: int, target_hwnd: int) -> None:
    """Hold overlapping keys (KEY_MAP) and/or mouse buttons (lmb/rmb), always releasing in finally:."""
    normalized = [t.strip().lower() for t in tokens if t.strip()]
    if not normalized:
        raise ValueError("Empty input token list")
    for tok in normalized:
        if tok not in KEY_MAP and tok not in MOUSE_BUTTON_EVENTS:
            raise ValueError(f"Unsupported key/button '{tok}'")

    pressed: list[str] = []
    try:
        for tok in normalized:
            require_foreground_window(target_hwnd)
            if tok in MOUSE_BUTTON_EVENTS:
                _send_mouse_button_event(tok, up=False)
            else:
                _send_key_event(KEY_MAP[tok], key_up=False)
            pressed.append(tok)
            time.sleep(0.015)

        remaining_ms = max(0, int(duration_ms))
        while remaining_ms > 0:
            require_foreground_window(target_hwnd)
            chunk = min(50, remaining_ms)
            time.sleep(chunk / 1000.0)
            remaining_ms -= chunk
    finally:
        for tok in reversed(pressed):
            try:
                if tok in MOUSE_BUTTON_EVENTS:
                    _send_mouse_button_event(tok, up=True)
                else:
                    _send_key_event(KEY_MAP[tok], key_up=True)
                time.sleep(0.015)
            except Exception:
                pass


def cmd_send_combo(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    parts = [p.strip().lower() for p in args.keys.split("+") if p.strip()]
    if not parts:
        emit({"error": "Empty --keys combo"})
        return 2
    specs: list[KeySpec] = []
    for p in parts:
        if p not in KEY_MAP:
            emit({"error": f"Unknown key '{p}' in combo"})
            return 2
        specs.append(KEY_MAP[p])
    win = require_game_window(cfg)
    focused = ensure_target_foreground(win.hwnd, settle_sec=0.08)
    send_key_combo(specs, args.hold_ms, win.hwnd)
    emit({"ok": True, "game": cfg.name, "hwnd": win.hwnd, "focused": focused, "keys": parts})
    return 0


def cmd_move_mouse(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    if args.steps < 1:
        emit({"error": "--steps must be >= 1"})
        return 2
    win = require_game_window(cfg)
    focused = ensure_target_foreground(win.hwnd, settle_sec=0.05)
    send_mouse_move_relative(args.dx, args.dy, win.hwnd, steps=args.steps)
    emit(
        {
            "ok": True,
            "game": cfg.name,
            "hwnd": win.hwnd,
            "focused": focused,
            "dx": int(args.dx),
            "dy": int(args.dy),
            "steps": int(args.steps),
        }
    )
    return 0


def cmd_hold_keys(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    parts = [p.strip().lower() for p in args.keys.split("+") if p.strip()]
    if not parts:
        emit({"error": "Empty --keys list"})
        return 2
    for p in parts:
        if p not in KEY_MAP and p not in MOUSE_BUTTON_EVENTS:
            emit({"error": f"Unsupported key/button '{p}'"})
            return 2
    if args.duration_ms < 0:
        emit({"error": "--duration-ms must be >= 0"})
        return 2
    win = require_game_window(cfg)
    focused = ensure_target_foreground(win.hwnd, settle_sec=0.05)
    hold_inputs(parts, args.duration_ms, win.hwnd)
    emit(
        {
            "ok": True,
            "game": cfg.name,
            "hwnd": win.hwnd,
            "focused": focused,
            "keys": parts,
            "duration_ms": int(args.duration_ms),
        }
    )
    return 0


def send_mouse_click(x: int, y: int, button: str, target_hwnd: int) -> None:
    require_foreground_window(target_hwnd)
    if not user32.SetCursorPos(int(x), int(y)):
        err = ctypes.get_last_error()
        raise OSError(f"SetCursorPos({x}, {y}) failed, GetLastError={err}")
    time.sleep(0.02)

    if button == "left":
        down_flag, up_flag = MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP
    elif button == "right":
        down_flag, up_flag = MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP
    else:
        raise ValueError(f"Unsupported mouse button: {button}")

    require_foreground_window(target_hwnd)
    pressed = False
    try:
        down = INPUT(type=INPUT_MOUSE)
        down._union.mi = MOUSEINPUT(dx=0, dy=0, mouseData=0, dwFlags=down_flag, time=0, dwExtraInfo=0)
        send_single_input(down)
        pressed = True
        time.sleep(0.04)
    finally:
        if pressed:
            try:
                up = INPUT(type=INPUT_MOUSE)
                up._union.mi = MOUSEINPUT(dx=0, dy=0, mouseData=0, dwFlags=up_flag, time=0, dwExtraInfo=0)
                send_single_input(up)
            except Exception:
                pass


# ---------------------------------------------------------------------------
# Subcommand implementations
# ---------------------------------------------------------------------------


def emit(data: dict[str, Any]) -> None:
    print(json.dumps(data, ensure_ascii=False))


def cmd_launch(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    if args.direct:
        if not cfg.direct_exe.is_file():
            emit({"error": f"Executable not found: {cfg.direct_exe}"})
            return 1
        subprocess.Popen([str(cfg.direct_exe)], cwd=str(cfg.direct_exe.parent))
    else:
        os.startfile(f"steam://rungameid/{cfg.appid}")

    deadline = time.monotonic() + max(0.0, float(args.wait_window_sec))
    last_pids: list[int] = []
    while True:
        last_pids = find_pids_by_exe(cfg.exe_name)
        win = find_game_window(last_pids)
        if win is not None:
            emit(
                {
                    "pid": win.pid,
                    "hwnd": win.hwnd,
                    "title": win.title,
                    "rect": win.rect,
                }
            )
            return 0
        if time.monotonic() >= deadline:
            emit(
                {
                    "error": f"Timed out waiting for {cfg.name} window after {args.wait_window_sec}s",
                    "pids": last_pids,
                }
            )
            return 1
        time.sleep(0.5)


def cmd_status(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    pids = find_pids_by_exe(cfg.exe_name)
    win = find_game_window(pids)
    fg_hwnd = 0
    try:
        fg_hwnd = int(win32gui.GetForegroundWindow())
    except Exception:
        fg_hwnd = 0

    if win is not None:
        emit(
            {
                "running": True,
                "pid": win.pid,
                "hwnd": win.hwnd,
                "title": win.title,
                "rect": win.rect,
                "foreground": (fg_hwnd == win.hwnd),
            }
        )
    else:
        emit(
            {
                "running": bool(pids),
                "pid": pids[0] if pids else None,
                "hwnd": None,
                "title": None,
                "rect": None,
                "foreground": False,
            }
        )
    return 0


def capture_rect_screenshot(
    rect: list[int] | None,
    out_path: Path,
    expected_monitor: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Strictly capture bbox to out_path (no primary-screen fallback) and return metrics."""
    if not rect or len(rect) != 4 or rect[2] <= rect[0] or rect[3] <= rect[1]:
        raise ValueError(f"Invalid capture rect (no primary-screen fallback): {rect}")
    r_left, r_top, r_right, r_bottom = int(rect[0]), int(rect[1]), int(rect[2]), int(rect[3])
    if expected_monitor is not None:
        mx = int(expected_monitor["x"])
        my = int(expected_monitor["y"])
        mw = int(expected_monitor.get("width", 0) or 0)
        mh = int(expected_monitor.get("height", 0) or 0)
        if mw > 0 and mh > 0:
            cx = (r_left + r_right) * 0.5
            cy = (r_top + r_bottom) * 0.5
            if not (mx <= cx < mx + mw and my <= cy < my + mh):
                raise RuntimeError(
                    f"Game window rect {[r_left, r_top, r_right, r_bottom]} is off-target monitor "
                    f"{expected_monitor.get('device')} ({mx},{my} {mw}x{mh})"
                )

    img = ImageGrab.grab(bbox=(r_left, r_top, r_right, r_bottom), all_screens=True)
    if img is None or img.width <= 0 or img.height <= 0:
        raise RuntimeError(f"ImageGrab.grab failed for rect {[r_left, r_top, r_right, r_bottom]}")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    img.save(out_path, format="PNG")
    luma_arr = np.asarray(img.convert("L"), dtype=np.float32)
    mean_luma = round(float(luma_arr.mean()), 4)
    return {
        "out": str(out_path),
        "width": int(img.width),
        "height": int(img.height),
        "mean_luma": mean_luma,
        "rect": [r_left, r_top, r_right, r_bottom],
    }


def _validated_game_capture_rect(
    win: WindowInfo,
    require_secondary: bool = True,
) -> tuple[list[int], dict[str, Any] | None]:
    if not win.hwnd or not win32gui.IsWindow(win.hwnd) or win32gui.IsIconic(win.hwnd):
        raise RuntimeError(f"Game window hwnd={win.hwnd} is invalid or minimized")
    rect = get_window_rect(win.hwnd)
    if (rect[2] - rect[0]) < 64 or (rect[3] - rect[1]) < 64:
        raise RuntimeError(f"Game window rect too small or invalid: {rect}")
    expected_mon: dict[str, Any] | None = None
    if require_secondary:
        mon = detect_secondary_60hz_monitor()
        if not mon.get("fallback"):
            expected_mon = mon
            mx = int(mon["x"])
            my = int(mon["y"])
            mw = int(mon.get("width", 0) or 0)
            mh = int(mon.get("height", 0) or 0)
            if mw > 0 and mh > 0:
                cx = (rect[0] + rect[2]) * 0.5
                cy = (rect[1] + rect[3]) * 0.5
                if not (mx <= cx < mx + mw and my <= cy < my + mh):
                    raise RuntimeError(
                        f"Game window rect {rect} is off-target secondary monitor {mon.get('device')} ({mx},{my} {mw}x{mh})"
                    )
    return rect, expected_mon


def burst_capture_window(
    cfg: GameConfig,
    out_dir: Path,
    count: int = 8,
    interval_ms: int = 300,
    max_width: int = 1280,
    require_secondary: bool = True,
    start_index: int = 1,
    tag: str = "",
) -> dict[str, Any]:
    """Capture a burst of timestamped, crisply resized JPEGs strictly from the game window rect."""
    if count < 1:
        raise ValueError(f"--count must be >= 1, got {count}")
    if interval_ms < 0:
        raise ValueError(f"--interval-ms must be >= 0, got {interval_ms}")
    if max_width < 0:
        raise ValueError(f"--max-width must be >= 0, got {max_width}")

    win = require_game_window(cfg)
    rect, expected_mon = _validated_game_capture_rect(
        win, require_secondary=require_secondary
    )
    out_dir.mkdir(parents=True, exist_ok=True)
    resample = Image.Resampling.LANCZOS if hasattr(Image, "Resampling") else Image.LANCZOS
    frames: list[dict[str, Any]] = []
    t0 = time.monotonic()

    for idx in range(count):
        seq = start_index + idx
        cur_win = find_game_window(find_pids_by_exe(cfg.exe_name)) or win
        rect, expected_mon = _validated_game_capture_rect(cur_win, require_secondary=require_secondary)
        img = ImageGrab.grab(bbox=(rect[0], rect[1], rect[2], rect[3]), all_screens=True)
        if img is None or img.width <= 0 or img.height <= 0:
            raise RuntimeError(f"ImageGrab.grab failed on burst frame {seq} for rect {rect}")
        if max_width > 0 and img.width > max_width:
            new_h = max(1, int(round(img.height * (max_width / float(img.width)))))
            img = img.resize((max_width, new_h), resample=resample)
        if img.mode != "RGB":
            img = img.convert("RGB")
        ts_epoch_ms = int(time.time() * 1000)
        elapsed_ms = int(round((time.monotonic() - t0) * 1000.0))
        suffix = f"_{tag}" if tag else ""
        frame_path = out_dir / f"burst_{seq:03d}{suffix}_{ts_epoch_ms}.jpg"
        img.save(frame_path, format="JPEG", quality=90, subsampling=0)
        luma_arr = np.asarray(img.convert("L"), dtype=np.float32)
        frames.append(
            {
                "index": seq,
                "tag": tag or None,
                "path": str(frame_path),
                "timestamp_ms": ts_epoch_ms,
                "elapsed_ms": elapsed_ms,
                "width": int(img.width),
                "height": int(img.height),
                "mean_luma": round(float(luma_arr.mean()), 4),
            }
        )
        if idx < count - 1 and interval_ms > 0:
            next_t = t0 + ((idx + 1) * interval_ms) / 1000.0
            sleep_s = next_t - time.monotonic()
            if sleep_s > 0:
                time.sleep(sleep_s)

    return {
        "ok": True,
        "game": cfg.name,
        "hwnd": win.hwnd,
        "out_dir": str(out_dir),
        "count": len(frames),
        "interval_ms": int(interval_ms),
        "max_width": int(max_width),
        "rect": rect,
        "expected_monitor": expected_mon.get("device") if expected_mon else None,
        "frames": frames,
    }


def cmd_burst_capture(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    result = burst_capture_window(
        cfg,
        Path(args.out_dir),
        count=int(args.count),
        interval_ms=int(args.interval_ms),
        max_width=int(args.max_width),
        require_secondary=True,
    )
    emit(result)
    return 0


def cmd_screenshot(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    win = require_game_window(cfg)
    focus_window(win.hwnd)
    time.sleep(0.15)
    rect, expected_mon = _validated_game_capture_rect(win, require_secondary=True)
    result = capture_rect_screenshot(rect, Path(args.out), expected_monitor=expected_mon)
    emit(result)
    return 0


def cmd_send_key(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    key_name = args.key.lower()
    if key_name not in KEY_MAP:
        emit({"error": f"Unsupported key: {args.key}", "supported": sorted(KEY_MAP.keys())})
        return 1
    if args.repeat < 1:
        emit({"error": "--repeat must be >= 1"})
        return 1

    spec = KEY_MAP[key_name]
    win = require_game_window(cfg)
    focused = ensure_target_foreground(win.hwnd, settle_sec=0.05)

    for i in range(args.repeat):
        send_key_scancode(spec, args.hold_ms, win.hwnd)
        if i < args.repeat - 1:
            time.sleep(max(0, args.delay_ms) / 1000.0)

    emit(
        {
            "ok": True,
            "game": cfg.name,
            "hwnd": win.hwnd,
            "focused": focused,
            "key": key_name,
            "scancode": hex(spec.scancode),
            "extended": spec.extended,
            "hold_ms": args.hold_ms,
            "repeat": args.repeat,
            "delay_ms": args.delay_ms,
        }
    )
    return 0


def cmd_send_click(args: argparse.Namespace) -> int:
    cfg = GAMES[args.game]
    if not (0.0 <= args.rx <= 1.0 and 0.0 <= args.ry <= 1.0):
        emit({"error": f"rx and ry must be within [0, 1], got rx={args.rx}, ry={args.ry}"})
        return 1

    win = require_game_window(cfg)
    focused = ensure_target_foreground(win.hwnd, settle_sec=0.05)
    rect = get_window_rect(win.hwnd)
    width = rect[2] - rect[0]
    height = rect[3] - rect[1]
    if width <= 0 or height <= 0:
        emit({"error": f"Invalid window rect for click: {rect}"})
        return 1

    x = int(round(rect[0] + args.rx * width))
    y = int(round(rect[1] + args.ry * height))
    x = max(rect[0], min(rect[2] - 1, x))
    y = max(rect[1], min(rect[3] - 1, y))

    send_mouse_click(x, y, args.button, win.hwnd)
    emit(
        {
            "ok": True,
            "game": cfg.name,
            "hwnd": win.hwnd,
            "focused": focused,
            "button": args.button,
            "rx": args.rx,
            "ry": args.ry,
            "x": x,
            "y": y,
            "rect": rect,
        }
    )
    return 0


def cmd_wait_file(args: argparse.Namespace) -> int:
    target = Path(args.path)
    deadline = time.monotonic() + max(0.0, float(args.timeout_sec))
    while True:
        if target.is_file():
            size = target.stat().st_size
            if args.contains is None:
                emit({"found": True, "path": str(target), "size": size})
                return 0
            try:
                content = target.read_text(encoding="utf-8", errors="replace")
            except OSError:
                content = ""
            if args.contains in content:
                emit({"found": True, "path": str(target), "size": size})
                return 0

        if time.monotonic() >= deadline:
            emit({"found": False, "path": str(target), "error": "timeout"})
            return 1
        time.sleep(0.5)


def harness_paths(game: str) -> tuple[Path, Path]:
    if game == "dd1":
        root = GAMES["dd1"].direct_exe.parent
        return (root / "dd_coop_test_harness.enabled", root / "dd1_coop_cmd.txt")
    data_dir = GAMES["dd2"].direct_exe.parent / "reframework" / "data"
    return (data_dir / "dd_coop_test_harness.enabled", data_dir / "dd2_coop_cmd.txt")


def status_file_path(game: str) -> Path:
    if game == "dd1":
        return GAMES["dd1"].direct_exe.parent / "dd1_coop_status.json"
    return GAMES["dd2"].direct_exe.parent / "reframework" / "data" / "dd2_coop_status.json"


def write_harness_cmd(game: str, cmd: str) -> Path:
    enabled_path, cmd_path = harness_paths(game)
    if not enabled_path.is_file():
        raise RuntimeError(f"Test harness is not enabled for {game} (missing {enabled_path})")
    cmd_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = cmd_path.with_suffix(".tmp")
    tmp_path.write_text(cmd.strip() + "\n", encoding="utf-8")
    os.replace(tmp_path, cmd_path)
    return cmd_path


def send_cmd_and_wait_consumed(game: str, cmd: str, timeout_sec: float = 10.0) -> bool:
    cmd_path = write_harness_cmd(game, cmd)
    deadline = time.monotonic() + max(0.2, float(timeout_sec))
    while time.monotonic() < deadline:
        if not cmd_path.exists():
            return True
        time.sleep(0.05)
    raise TimeoutError(f"Timed out waiting for {game} to consume command '{cmd}' ({timeout_sec}s)")


def wait_for_status(
    game: str,
    timeout_sec: float,
    since_mtime: float | None = None,
) -> tuple[dict[str, Any], float]:
    st_path = status_file_path(game)
    _, cmd_path = harness_paths(game)
    baseline = (
        float(since_mtime)
        if since_mtime is not None
        else (st_path.stat().st_mtime if st_path.is_file() else 0.0)
    )
    if not cmd_path.exists():
        write_harness_cmd(game, "status")
    deadline = time.monotonic() + max(0.1, float(timeout_sec))
    while True:
        if st_path.is_file():
            try:
                st = st_path.stat()
                if st.st_mtime > baseline:
                    raw = st_path.read_text(encoding="utf-8")
                    data = json.loads(raw)
                    if isinstance(data, dict):
                        return data, st.st_mtime
            except (OSError, json.JSONDecodeError):
                pass
        if time.monotonic() >= deadline:
            raise TimeoutError(
                f"Timed out waiting for status JSON update at {st_path} after {timeout_sec}s"
            )
        time.sleep(0.1)


def cmd_send_cmd(args: argparse.Namespace) -> int:
    cmd_path = write_harness_cmd(args.game, args.cmd)
    emit({"ok": True, "game": args.game, "cmd": args.cmd, "cmd_path": str(cmd_path)})
    return 0


def cmd_wait_status(args: argparse.Namespace) -> int:
    data, _ = wait_for_status(args.game, args.timeout_sec, args.since_mtime)
    emit(data)
    return 0


def cmd_enable_harness(args: argparse.Namespace) -> int:
    enabled_path, cmd_path = harness_paths(args.game)
    enabled_path.parent.mkdir(parents=True, exist_ok=True)
    if cmd_path.exists():
        cmd_path.unlink(missing_ok=True)
    enabled_path.write_text("enabled\n", encoding="utf-8")
    emit({"ok": True, "game": args.game, "enabled": True, "flag_path": str(enabled_path)})
    return 0


def cmd_disable_harness(args: argparse.Namespace) -> int:
    enabled_path, cmd_path = harness_paths(args.game)
    enabled_path.unlink(missing_ok=True)
    cmd_path.unlink(missing_ok=True)
    emit({"ok": True, "game": args.game, "enabled": False, "flag_path": str(enabled_path)})
    return 0


def log_reports_save_active_abort(game: str, log_offset: int) -> bool:
    log_path = GAMES[game].direct_exe.parent / (f"{game}_coop.log")
    if not log_path.is_file():
        return False
    try:
        with log_path.open("rb") as fh:
            size = fh.seek(0, os.SEEK_END)
            start = max(0, min(log_offset, size))
            fh.seek(start)
            tail = fh.read().decode("utf-8", errors="replace")
        return (
            "harness_exit_fallback_aborted_save_active" in tail
            or "harness_quit_deferred_save_active" in tail
        )
    except OSError:
        return False


def _can_taskkill_safely(game: str) -> tuple[bool, str]:
    enabled_path, _ = harness_paths(game)
    if not enabled_path.is_file():
        return False, "aborted_save_status_unknown"
    try:
        fresh_status, _ = wait_for_status(game, 5.0, None)
    except Exception:
        return False, "aborted_save_status_unknown"
    if not isinstance(fresh_status, dict):
        return False, "aborted_save_status_unknown"
    save_active = fresh_status.get("saveWriteInProgress")
    if save_active is True:
        return False, "aborted_save_active"
    if save_active is not False:
        return False, "aborted_save_status_unknown"
    if game == "dd1":
        crunch_busy = fresh_status.get("crunchWorkerBusy")
        if crunch_busy is True:
            return False, "aborted_save_active"
        if crunch_busy is not False:
            return False, "aborted_save_status_unknown"
    elif game == "dd2":
        save_mgr_busy = fresh_status.get("saveManagerBusy")
        if save_mgr_busy is True:
            return False, "aborted_save_active"
        if save_mgr_busy is not False:
            return False, "aborted_save_status_unknown"
    return True, ""


def _close_game_impl(game: str, grace_sec: float) -> dict[str, Any]:
    cfg = GAMES[game]
    pids = find_pids_by_exe(cfg.exe_name)
    if not pids:
        return {"closed": True, "was_running": False, "game": cfg.name, "method": "not_running"}

    log_path = cfg.direct_exe.parent / f"{cfg.name}_coop.log"
    log_offset = log_path.stat().st_size if log_path.is_file() else 0

    enabled_path, _ = harness_paths(game)
    harness_enabled = enabled_path.is_file()
    method = "wm_close"
    if harness_enabled:
        method = "in_process_harness_quit"
        try:
            if grace_sec > 0:
                send_cmd_and_wait_consumed(game, "quit", timeout_sec=min(10.0, max(1.0, float(grace_sec))))
            else:
                write_harness_cmd(game, "quit")
        except Exception:
            pass
    else:
        win = find_game_window(pids)
        if win is not None:
            try:
                win32gui.PostMessage(win.hwnd, win32con.WM_CLOSE, 0, 0)
            except Exception:
                pass

    deadline = time.monotonic() + max(0.0, float(grace_sec))
    remaining = pids
    while remaining and time.monotonic() < deadline:
        time.sleep(0.25)
        remaining = find_pids_by_exe(cfg.exe_name)

    if remaining and log_reports_save_active_abort(game, log_offset):
        return {
            "closed": False,
            "was_running": True,
            "game": cfg.name,
            "pids": pids,
            "method": "aborted_save_active",
            "remaining_pids": remaining,
        }

    if remaining and method == "in_process_harness_quit":
        method = "wm_close_fallback"
        win = find_game_window(remaining)
        if win is not None:
            try:
                win32gui.PostMessage(win.hwnd, win32con.WM_CLOSE, 0, 0)
            except Exception:
                pass
        sec_deadline = time.monotonic() + 3.0
        while remaining and time.monotonic() < sec_deadline:
            time.sleep(0.25)
            remaining = find_pids_by_exe(cfg.exe_name)

    if remaining and log_reports_save_active_abort(game, log_offset):
        return {
            "closed": False,
            "was_running": True,
            "game": cfg.name,
            "pids": pids,
            "method": "aborted_save_active",
            "remaining_pids": remaining,
        }

    if remaining:
        safe_to_kill, abort_method = _can_taskkill_safely(game)
        if not safe_to_kill:
            return {
                "closed": False,
                "was_running": True,
                "game": cfg.name,
                "pids": pids,
                "method": abort_method,
                "remaining_pids": remaining,
            }
        method = "taskkill"
        for pid in remaining:
            subprocess.run(
                ["taskkill", "/PID", str(pid), "/F"],
                capture_output=True,
                text=True,
                check=False,
            )
        kill_deadline = time.monotonic() + 5.0
        while time.monotonic() < kill_deadline:
            remaining = find_pids_by_exe(cfg.exe_name)
            if not remaining:
                break
            time.sleep(0.25)

    return {
        "closed": not bool(remaining),
        "was_running": True,
        "game": cfg.name,
        "pids": pids,
        "method": method,
        "remaining_pids": remaining,
    }


def cmd_close(args: argparse.Namespace) -> int:
    result = _close_game_impl(args.game, float(args.grace_sec))
    emit(result)
    return 0 if result.get("closed") else 1


def _redact_steam_ids(text: str) -> str:
    return re.sub(r"(userdata[\\/]+)\d+", r"\1<STEAM_ID>", text, flags=re.IGNORECASE)


def _redact_json_strings(value: Any) -> Any:
    if isinstance(value, str):
        return _redact_steam_ids(value)
    if isinstance(value, list):
        return [_redact_json_strings(item) for item in value]
    if isinstance(value, dict):
        return {k: _redact_json_strings(v) for k, v in value.items()}
    return value


def run_check_saves(game: str) -> dict[str, Any]:
    cfg = GAMES[game]
    if not SAVE_GUARD_CLI.is_file():
        return {
            "game": cfg.name,
            "ok": False,
            "output": f"save_guard_cli.exe not found at {SAVE_GUARD_CLI}",
        }
    proc = subprocess.run(
        [
            str(SAVE_GUARD_CLI),
            "verify",
            "--game",
            cfg.name,
            "--strict",
            "--ignore-steam-cloud-meta",
            "--source",
            str(cfg.save_dir),
            "--manifest",
            str(cfg.manifest),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    output = _redact_steam_ids(
        (proc.stdout + ("\n" + proc.stderr if proc.stderr else "")).strip()
    )
    return {
        "game": cfg.name,
        "ok": proc.returncode == 0,
        "output": output,
    }


def run_restore_saves(game: str) -> dict[str, Any]:
    cfg = GAMES[game]
    if not SAVE_GUARD_CLI.is_file():
        return {
            "game": cfg.name,
            "ok": False,
            "output": f"save_guard_cli.exe not found at {SAVE_GUARD_CLI}",
        }
    proc = subprocess.run(
        [
            str(SAVE_GUARD_CLI),
            "restore",
            "--ignore-steam-cloud-meta",
            "--manifest",
            str(cfg.manifest),
            "--target",
            str(cfg.save_dir),
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    output = _redact_steam_ids(
        (proc.stdout + ("\n" + proc.stderr if proc.stderr else "")).strip()
    )
    return {
        "game": cfg.name,
        "ok": proc.returncode == 0,
        "output": output,
    }


def cmd_check_saves(args: argparse.Namespace) -> int:
    result = run_check_saves(args.game)
    emit(result)
    return 0 if result["ok"] else 1


def cmd_self_test(_args: argparse.Namespace) -> int:
    pointer_bytes = struct.calcsize("P")
    input_size = ctypes.sizeof(INPUT)
    input_struct_ok = (pointer_bytes == 8) and (input_size == 40)

    expected_keys = {
        "enter",
        "space",
        "esc",
        "tab",
        "up",
        "down",
        "left",
        "right",
        "f11",
        "f4",
        "alt",
        "ctrl",
        "shift",
        "insert",
        "w",
        "a",
        "s",
        "d",
        "f",
        "e",
        "q",
        "r",
        "backspace",
        "1",
        "2",
        "3",
        "4",
    }
    expected_extended = {"up", "down", "left", "right", "insert"}
    scancode_errors: list[str] = []
    if set(KEY_MAP.keys()) != expected_keys:
        scancode_errors.append(f"key set mismatch: {sorted(KEY_MAP.keys())}")
    for name, spec in KEY_MAP.items():
        if spec.scancode <= 0:
            scancode_errors.append(f"{name}: non-positive scancode {spec.scancode}")
        if spec.extended != (name in expected_extended):
            scancode_errors.append(f"{name}: extended={spec.extended}")
        mapped = user32.MapVirtualKeyW(spec.vk, 0) & 0xFF
        if mapped != spec.scancode:
            scancode_errors.append(
                f"{name}: MapVirtualKeyW({hex(spec.vk)})={hex(mapped)} != {hex(spec.scancode)}"
            )
    scancodes_ok = len(scancode_errors) == 0

    monitor_info = detect_secondary_60hz_monitor()
    audio_info = enumerate_audio_sessions()
    monitor_ok = bool(monitor_info.get("device")) and isinstance(monitor_info.get("x"), int)
    audio_ok = bool(audio_info.get("ok"))

    focus_guard_ok = False
    focus_guard_error: str | None = None
    try:
        require_foreground_window(0)
        focus_guard_error = "require_foreground_window(0) unexpectedly succeeded"
    except RuntimeError:
        try:
            require_foreground_window(0x00DEAD01)
            focus_guard_error = "require_foreground_window(0x00DEAD01) unexpectedly succeeded"
        except RuntimeError:
            focus_guard_ok = True

    screenshot_info: dict[str, Any] = {}
    screenshot_ok = False
    strict_no_fallback_ok = False
    tmp_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(
            prefix="game_pilot_selftest_", suffix=".png", delete=False
        ) as tf:
            tmp_path = Path(tf.name)
        try:
            capture_rect_screenshot(None, tmp_path)
            strict_no_fallback_ok = False
        except ValueError:
            strict_no_fallback_ok = True

        test_rect = [
            int(monitor_info["x"]),
            int(monitor_info["y"]),
            int(monitor_info["x"]) + 320,
            int(monitor_info["y"]) + 240,
        ]
        if monitor_info.get("fallback"):
            test_rect = [0, 0, 320, 240]
            expected_mon = None
        else:
            expected_mon = monitor_info
        screenshot_info = capture_rect_screenshot(test_rect, tmp_path, expected_monitor=expected_mon)
        screenshot_ok = (
            strict_no_fallback_ok
            and tmp_path.is_file()
            and tmp_path.stat().st_size > 0
            and screenshot_info.get("width", 0) == 320
            and screenshot_info.get("height", 0) == 240
        )
    except Exception as exc:
        screenshot_info = {"error": str(exc)}
        screenshot_ok = False
    finally:
        if tmp_path is not None and tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass
        screenshot_info["cleaned_up"] = tmp_path is not None and not tmp_path.exists()
        screenshot_info["strict_no_fallback_ok"] = strict_no_fallback_ok

    dd1_saves = run_check_saves("dd1")
    dd2_saves = run_check_saves("dd2")

    all_ok = (
        input_struct_ok
        and scancodes_ok
        and focus_guard_ok
        and screenshot_ok
        and bool(screenshot_info.get("cleaned_up"))
        and monitor_ok
        and audio_ok
        and dd1_saves["ok"]
        and dd2_saves["ok"]
    )
    emit(
        {
            "ok": all_ok,
            "pointer_bytes": pointer_bytes,
            "sizeof_input": input_size,
            "input_struct_ok": input_struct_ok,
            "scancodes_ok": scancodes_ok,
            "scancode_count": len(KEY_MAP),
            "scancode_errors": scancode_errors,
            "focus_guard_ok": focus_guard_ok,
            "focus_guard_error": focus_guard_error,
            "screenshot_ok": screenshot_ok,
            "screenshot": screenshot_info,
            "monitor_ok": monitor_ok,
            "monitor": monitor_info,
            "audio_sessions_ok": audio_ok,
            "audio_sessions": audio_info,
            "saves": {
                "dd1": dd1_saves,
                "dd2": dd2_saves,
            },
        }
    )
    return 0 if all_ok else 1


def poll_status_until(
    game: str,
    timeout_sec: float,
    predicate: Any,
    interval_sec: float = 0.5,
) -> tuple[bool, dict[str, Any] | None]:
    deadline = time.monotonic() + max(0.5, float(timeout_sec))
    last_status: dict[str, Any] | None = None
    while time.monotonic() < deadline:
        remaining = max(0.5, deadline - time.monotonic())
        per_try = min(4.0, remaining)
        try:
            data, _ = wait_for_status(game, per_try, None)
            last_status = data
            if predicate(data):
                return True, data
        except (TimeoutError, RuntimeError, OSError):
            pass
        if time.monotonic() < deadline:
            time.sleep(min(interval_sec, max(0.05, deadline - time.monotonic())))
    return False, last_status


def close_game_cleanly(game: str, grace_sec: float = 25.0) -> dict[str, Any]:
    return _close_game_impl(game, grace_sec)


def _assert_clean_stop_status(stop_status: dict[str, Any] | None, errors: list[str]) -> None:
    if not stop_status:
        errors.append("stop_coop did not return a valid status object")
        return
    if int(stop_status.get("rejectedSpoofs", 0)) != 0:
        errors.append(f"stop_coop reported non-zero rejectedSpoofs: {stop_status.get('rejectedSpoofs')}")
    if int(stop_status.get("retiredLatePackets", 0)) != 0:
        errors.append(f"stop_coop reported non-zero retiredLatePackets: {stop_status.get('retiredLatePackets')}")
    if int(stop_status.get("packetsRetransmitted", 0)) != 0:
        errors.append(f"stop_coop reported non-zero packetsRetransmitted: {stop_status.get('packetsRetransmitted')}")
    if stop_status.get("errors"):
        errors.append(f"stop_coop reported errors: {stop_status.get('errors')}")


def _parse_vec3(pos: Any) -> tuple[float, float, float] | None:
    """Parse a 3D vector ([x,y,z] or {x,y,z}) into finite floats, or return None."""
    if isinstance(pos, (list, tuple)) and len(pos) >= 3:
        coords = pos[:3]
    elif isinstance(pos, dict) and all(k in pos for k in ("x", "y", "z")):
        coords = (pos["x"], pos["y"], pos["z"])
    else:
        return None
    try:
        vals = (float(coords[0]), float(coords[1]), float(coords[2]))
    except (TypeError, ValueError):
        return None
    if not all(math.isfinite(v) for v in vals):
        return None
    return vals


def _is_nonzero_pos(pos: Any) -> bool:
    """Return True if pos encodes a finite non-zero 3D vector ([x,y,z] or {x,y,z})."""
    vals = _parse_vec3(pos)
    return vals is not None and (abs(vals[0]) + abs(vals[1]) + abs(vals[2])) > 0.01


def _hash_save_dir(save_dir: Path) -> dict[str, dict[str, Any]]:
    """Return {relative_posix_path: {size, sha256}} for every file under save_dir."""
    result: dict[str, dict[str, Any]] = {}
    if not save_dir.is_dir():
        return result
    for p in sorted(save_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(save_dir).as_posix()
        h = hashlib.sha256()
        with p.open("rb") as fh:
            while True:
                chunk = fh.read(65536)
                if not chunk:
                    break
                h.update(chunk)
        result[rel] = {"size": p.stat().st_size, "sha256": h.hexdigest()}
    return result


def _replace_ini_kv(raw_text: str, updates: dict[str, str]) -> str:
    """Replace existing INI key=value lines verbatim where found while preserving line endings."""
    lines = raw_text.splitlines(keepends=True)
    out: list[str] = []
    seen: set[str] = set()
    for line in lines:
        eol = "\r\n" if line.endswith("\r\n") else ("\n" if line.endswith("\n") else "")
        body = line[: len(line) - len(eol)] if eol else line
        if "=" in body and not body.lstrip().startswith(("[", ";", "#")):
            k, _v = body.split("=", 1)
            key = k.strip()
            if key in updates:
                out.append(f"{key}={updates[key]}{eol}")
                seen.add(key)
                continue
        out.append(line)
    return "".join(out)


def _backup_dd1_config_windowed(summary: dict[str, Any]) -> tuple[Path | None, Path | None, bytes | None]:
    local_app = os.environ.get("LOCALAPPDATA", "")
    if not local_app:
        return None, None, None
    cand_cfg = Path(local_app) / "CAPCOM" / "DRAGONS DOGMA DARK ARISEN" / "config.ini"
    if not cand_cfg.is_file():
        return None, None, None
    raw = cand_cfg.read_bytes()
    if os.environ.get("DDCOOP_DD1_KEEP_FULLSCREEN", "").strip() == "1":
        summary["dd1_keep_fullscreen"] = True
        return None, None, None
    mon = detect_secondary_60hz_monitor()
    sec_x = int(mon["x"])
    sec_y = int(mon["y"])
    bak_cfg = cand_cfg.with_name(cand_cfg.name + ".ddcoop_bak")
    bak_cfg.write_bytes(raw)
    text = raw.decode("utf-8", errors="surrogateescape")
    updated = _replace_ini_kv(
        text,
        {
            "FullScreen": "OFF",
            "Resolution": "1920x1080",
            "RefreshRate": "60.00Hz",
            "MainX": str(sec_x),
            "MainY": str(sec_y),
        },
    )
    cand_cfg.write_bytes(updated.encode("utf-8", errors="surrogateescape"))
    summary["dd1_config_temp_windowed"] = True
    summary["dd1_config_target_monitor"] = {
        "device": mon["device"],
        "x": sec_x,
        "y": sec_y,
        "resolution": "1920x1080",
        "refresh_rate": "60.00Hz",
    }
    return cand_cfg, bak_cfg, raw


def _detect_secondary_monitor_friendly_name(mon_device: str) -> tuple[str | None, int]:
    """Resolve WMI friendly monitor name (e.g. 'LG HDR 4K') and non-primary DXGI index."""
    hw_id = ""
    try:
        disp = win32api.EnumDisplayDevices(mon_device, 0)
        parts = str(getattr(disp, "DeviceID", "") or "").split("\\")
        if len(parts) >= 2:
            hw_id = parts[1].strip().upper()
    except Exception:
        pass
    friendly: str | None = None
    try:
        ps_cmd = (
            "Get-CimInstance -Namespace root\\wmi -ClassName WmiMonitorID | "
            "ForEach-Object { "
            "$n = ($_.UserFriendlyName | Where-Object { $_ -ne 0 } | ForEach-Object { [char]$_ }) -join ''; "
            "\"$($_.InstanceName)|$n\" }"
        )
        proc = subprocess.run(
            ["powershell", "-NoProfile", "-Command", ps_cmd],
            capture_output=True,
            text=True,
            timeout=5,
            check=False,
        )
        if proc.returncode == 0:
            for line in proc.stdout.splitlines():
                if "|" not in line:
                    continue
                inst, name = line.split("|", 1)
                name = name.strip()
                if name and hw_id and hw_id in inst.upper():
                    friendly = name
                    break
    except Exception:
        pass
    # On Windows DXGI, primary adapter output is index 0; secondary non-primary is index 1.
    return friendly, 1


def _dd2_window_rect_path(cfg: GameConfig) -> Path:
    return cfg.direct_exe.parent / "reframework" / "data" / "dd2_coop_window_rect.txt"


def _backup_dd2_config_windowed(
    cfg: GameConfig,
    summary: dict[str, Any],
) -> tuple[Path | None, Path | None, bytes | None]:
    mon = detect_secondary_60hz_monitor()
    sec_x = int(mon["x"])
    sec_y = int(mon["y"])
    friendly, dxgi_idx = _detect_secondary_monitor_friendly_name(str(mon["device"]))
    rect_path = _dd2_window_rect_path(cfg)
    try:
        rect_path.parent.mkdir(parents=True, exist_ok=True)
        rect_path.write_text(f"{sec_x} {sec_y} 1920 1080\n", encoding="utf-8")
    except OSError:
        pass

    cand_cfg = cfg.direct_exe.parent / "config.ini"
    if not cand_cfg.is_file():
        return None, None, None
    raw = cand_cfg.read_bytes()
    bak_cfg = cand_cfg.with_name(cand_cfg.name + ".ddcoop_bak")
    bak_cfg.write_bytes(raw)
    text = raw.decode("utf-8", errors="surrogateescape")
    updates: dict[str, str] = {
        "WindowMode": "Windowed",
        "FullScreenMode": "false",
        "DeviceInstanceName": str(mon["device"]),
    }
    if friendly:
        updates["TargetDisplay"] = f"{dxgi_idx}:{friendly}"
        updates["DisplayName"] = friendly
    updated = _replace_ini_kv(text, updates)
    cand_cfg.write_bytes(updated.encode("utf-8", errors="surrogateescape"))
    summary["dd2_config_temp_windowed"] = True
    summary["dd2_config_target_monitor"] = {
        "device": mon["device"],
        "friendly_name": friendly,
        "dxgi_index": dxgi_idx,
        "x": sec_x,
        "y": sec_y,
    }
    return cand_cfg, bak_cfg, raw


def _restore_ini_config(
    config_path: Path | None,
    config_bak_path: Path | None,
    config_orig_bytes: bytes | None,
    label: str,
    summary: dict[str, Any],
    errors: list[str],
) -> None:
    if label == "dd2":
        try:
            _dd2_window_rect_path(GAMES["dd2"]).unlink(missing_ok=True)
        except OSError:
            pass
    if config_path is None or config_orig_bytes is None:
        return
    key = f"{label}_config_restored"
    try:
        config_path.write_bytes(config_orig_bytes)
        if config_path.read_bytes() == config_orig_bytes:
            if config_bak_path is not None:
                config_bak_path.unlink(missing_ok=True)
            summary[key] = True
        else:
            errors.append(f"{label.upper()} config.ini restore verification failed")
            summary[key] = False
    except OSError as exc:
        errors.append(f"Failed to restore {label.upper()} config.ini: {exc}")
        summary[key] = False


def _prepare_game_temp_config(
    game: str,
    cfg: GameConfig,
    summary: dict[str, Any],
) -> tuple[Path | None, Path | None, bytes | None]:
    if game == "dd1":
        return _backup_dd1_config_windowed(summary)
    if game == "dd2":
        return _backup_dd2_config_windowed(cfg, summary)
    return None, None, None


def _place_and_mute_launched_game(
    game: str,
    cfg: GameConfig,
    win: WindowInfo,
    summary: dict[str, Any],
) -> None:
    keep_dd1_fs = (game == "dd1") and (os.environ.get("DDCOOP_DD1_KEEP_FULLSCREEN", "").strip() == "1")
    if not keep_dd1_fs:
        if game == "dd1":
            mon = detect_secondary_60hz_monitor()
            mx, my = int(mon["x"]), int(mon["y"])
            mw, mh = int(mon.get("width", 0) or 0), int(mon.get("height", 0) or 0)
            cx = (win.rect[0] + win.rect[2]) * 0.5
            cy = (win.rect[1] + win.rect[3]) * 0.5
            if mw > 0 and mh > 0 and mx <= cx < mx + mw and my <= cy < my + mh:
                res = {
                    "ok": True,
                    "error": None,
                    "already_on_target_monitor": True,
                    "device": mon["device"],
                    "x": mx,
                    "y": my,
                    "width": win.rect[2] - win.rect[0],
                    "height": win.rect[3] - win.rect[1],
                    "refresh_hz": mon["refresh_hz"],
                    "fallback": mon.get("fallback", False),
                    "rect": win.rect,
                }
            else:
                ok_move = bool(user32.SetWindowPos(win.hwnd, 0, mx, my, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE | 0x0001))
                err_move = 0 if ok_move else int(ctypes.get_last_error())
                res = {
                    "ok": ok_move,
                    "error": err_move if not ok_move else None,
                    "swp_nosize": True,
                    "device": mon["device"],
                    "x": mx,
                    "y": my,
                    "refresh_hz": mon["refresh_hz"],
                    "fallback": mon.get("fallback", False),
                    "rect": get_window_rect(win.hwnd),
                }
        else:
            res = move_window_to_secondary_60hz(win.hwnd, width=1920, height=1080)
        if not res.get("ok") and game == "dd2":
            try:
                send_cmd_and_wait_consumed(
                    game,
                    f"move_window {int(res['x'])} {int(res['y'])} 1920 1080",
                    timeout_sec=5.0,
                )
                time.sleep(0.3)
                rect = get_window_rect(win.hwnd)
                res["in_process_move"] = True
                res["rect"] = rect
                res["ok"] = rect[0] < 0
            except Exception as exc:
                res["in_process_error"] = str(exc)
        summary["monitor_placement"] = res
    pids = find_pids_by_exe(cfg.exe_name) or [win.pid]
    mute_res = mute_process_audio(pids, timeout_sec=10.0)
    summary["audio_mute"] = mute_res
    summary["muted"] = bool(mute_res.get("muted", False))


def _refresh_place_and_mute(
    game: str,
    cfg: GameConfig,
    win: WindowInfo,
    summary: dict[str, Any],
) -> None:
    keep_dd1_fs = (game == "dd1") and (os.environ.get("DDCOOP_DD1_KEEP_FULLSCREEN", "").strip() == "1")
    if not keep_dd1_fs:
        cur_win = find_game_window(find_pids_by_exe(cfg.exe_name)) or win
        res = move_window_to_secondary_60hz(cur_win.hwnd, width=1920, height=1080)
        if not res.get("ok") and game == "dd2":
            try:
                send_cmd_and_wait_consumed(
                    game,
                    f"move_window {int(res['x'])} {int(res['y'])} 1920 1080",
                    timeout_sec=5.0,
                )
                time.sleep(0.3)
                rect = get_window_rect(cur_win.hwnd)
                res["in_process_move"] = True
                res["rect"] = rect
                res["ok"] = rect[0] < 0
            except Exception as exc:
                res["in_process_error"] = str(exc)
        summary["monitor_placement"] = res
    if not summary.get("muted"):
        pids = find_pids_by_exe(cfg.exe_name) or [win.pid]
        mute_res = mute_process_audio(pids, timeout_sec=8.0)
        summary["audio_mute"] = mute_res
        summary["muted"] = bool(mute_res.get("muted", False))


def _extract_milestone_f_metrics(status: dict[str, Any] | None) -> dict[str, Any]:
    if not isinstance(status, dict):
        return {}
    keys = (
        "maxTickUs",
        "avgTickUs",
        "slowTicksOver5ms",
        "profilesReceived",
        "profilesApplied",
        "profilesRejected",
        "itemPickupsApplied",
        "rewardDupsApplied",
        "worldStatesApplied",
        "dialogueEventsApplied",
        "enemyDeathsApplied",
        "enemySnapshotsSent",
        "enemySnapshotsReceived",
        "hitsApplied",
        "lootDropsApplied",
        "questsSynced",
        "rewardsApplied",
        "voiceGrantsApplied",
        "snapshotsSent",
        "snapshotsReceived",
        "remotePuppets",
        "remoteActors",
        "subtitles",
        "dialogueLines",
        "hostWorldTime",
        "hostWeather",
        "hasHostPose",
        "safeWarpCount",
    )
    return {k: status.get(k) for k in keys if k in status}


def _launch_via_steam_wait_window(cfg: GameConfig, timeout_sec: float = 120.0) -> WindowInfo | None:
    os.startfile(f"steam://rungameid/{cfg.appid}")
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        pids = find_pids_by_exe(cfg.exe_name)
        win = find_game_window(pids)
        if win is not None:
            return win
        time.sleep(0.5)
    return None


def _spawn_live_peer_bot(
    bot_exe: Path,
    game: str,
    port: int,
    pid_num: int,
    tmp_dir: Path,
    duration_ms: int = 120000,
    scenario: str = "live_peer",
) -> dict[str, Any]:
    ready_p = tmp_dir / f"bot_{pid_num}_ready.json"
    status_p = tmp_dir / f"bot_{pid_num}_status.json"
    result_p = tmp_dir / f"bot_{pid_num}_result.json"
    stop_p = tmp_dir / f"bot_{pid_num}_stop.flag"
    cmd = [
        str(bot_exe),
        "--role",
        "guest",
        "--scenario",
        scenario,
        "--game",
        game,
        "--port",
        "0",
        "--host-port",
        str(port),
        "--player-id",
        str(pid_num),
        "--name",
        f"LiveBot{pid_num}",
        "--pawn-name",
        f"BotPawn{pid_num}",
        "--pawn-voice",
        str(10 + pid_num),
        "--duration-ms",
        str(duration_ms),
        "--ready-file",
        str(ready_p),
        "--status-file",
        str(status_p),
        "--result-file",
        str(result_p),
        "--stop-file",
        str(stop_p),
    ]
    proc = subprocess.Popen(cmd)
    return {
        "player_id": pid_num,
        "scenario": scenario,
        "proc": proc,
        "ready_file": ready_p,
        "status_file": status_p,
        "result_file": result_p,
        "stop_file": stop_p,
    }


def _spawn_friend_host_bot(
    bot_exe: Path,
    game: str,
    port: int,
    tmp_dir: Path,
    duration_ms: int = 240000,
    sim_peers: int = 0,
) -> dict[str, Any]:
    ready_p = tmp_dir / "host_bot_ready.json"
    status_p = tmp_dir / "host_bot_status.json"
    result_p = tmp_dir / "host_bot_result.json"
    stop_p = tmp_dir / "host_bot_stop.flag"
    cmd = [
        str(bot_exe),
        "--role",
        "host",
        "--scenario",
        "friend_host",
        "--game",
        game,
        "--port",
        str(port),
        "--player-id",
        "1",
        "--name",
        "FakeFriendHost",
        "--pawn-name",
        "FakeFriendPawn",
        "--pawn-voice",
        "11",
        "--sim-peers",
        str(sim_peers),
        "--duration-ms",
        str(duration_ms),
        "--ready-file",
        str(ready_p),
        "--status-file",
        str(status_p),
        "--result-file",
        str(result_p),
        "--stop-file",
        str(stop_p),
    ]
    proc = subprocess.Popen(cmd)
    return {
        "player_id": 1,
        "scenario": "friend_host",
        "proc": proc,
        "ready_file": ready_p,
        "status_file": status_p,
        "result_file": result_p,
        "stop_file": stop_p,
    }


def _wait_bot_ready(bot_rec: dict[str, Any], timeout_sec: float = 10.0) -> bool:
    ready_p = bot_rec["ready_file"]
    proc = bot_rec["proc"]
    deadline = time.monotonic() + timeout_sec
    while not ready_p.is_file() and time.monotonic() < deadline:
        if proc.poll() is not None:
            break
        time.sleep(0.05)
    return ready_p.is_file()


def _stop_bot_and_wait(bot_rec: dict[str, Any], errors: list[str], timeout_sec: float = 10.0) -> None:
    bot_rec["stop_file"].write_text("stop\n", encoding="utf-8")
    try:
        bot_rec["proc"].wait(timeout=timeout_sec)
    except subprocess.TimeoutExpired:
        bot_rec["proc"].terminate()
        errors.append(f"Bot {bot_rec['player_id']} timed out on stop-file exit")


def _collect_bot_results(
    spawned_bots: list[dict[str, Any]],
    summary: dict[str, Any],
    errors: list[str],
    require_host_anchor: bool = False,
) -> None:
    for bot_rec in spawned_bots:
        rc = bot_rec["proc"].returncode
        res_data: dict[str, Any] | None = None
        if bot_rec["result_file"].is_file():
            try:
                res_data = json.loads(bot_rec["result_file"].read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as exc:
                errors.append(f"Bot {bot_rec['player_id']} invalid result JSON: {exc}")
        else:
            errors.append(f"Bot {bot_rec['player_id']} missing result file")
        summary["bot_results"].append({"player_id": bot_rec["player_id"], "returncode": rc, "result": res_data})
        if rc != 0:
            errors.append(f"Bot {bot_rec['player_id']} exited with code {rc}")
        if res_data is not None:
            if not res_data.get("welcomeReceived"):
                errors.append(f"Bot {bot_rec['player_id']} never received WelcomeMsg")
            if require_host_anchor and res_data.get("hasHostAnchorPos") is not True:
                errors.append(f"Bot {bot_rec['player_id']} did not observe hostAnchorPos")
            if res_data.get("errors"):
                errors.append(f"Bot {bot_rec['player_id']} reported errors: {res_data['errors']}")


def _terminate_lingering_bots(spawned_bots: list[dict[str, Any]]) -> None:
    for bot_rec in spawned_bots:
        proc = bot_rec["proc"]
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=3.0)
            except Exception:
                try:
                    proc.kill()
                except Exception:
                    pass


def cmd_live_coop_test(args: argparse.Namespace) -> int:
    game = args.game
    cfg = GAMES[game]
    bots_count = int(args.bots)
    port = int(args.port)
    bot_exe = Path(args.bot_exe) if args.bot_exe else (REPO_ROOT / "build" / "x64" / "ddcoop_bot.exe")

    summary: dict[str, Any] = {
        "ok": False,
        "game": game,
        "port": port,
        "bots": bots_count,
        "bot_exe": str(bot_exe),
        "errors": [],
        "join_progression": [],
        "bot_results": [],
    }
    errors: list[str] = summary["errors"]

    def write_result(exit_code: int) -> int:
        summary["ok"] = (exit_code == 0) and (len(errors) == 0)
        redacted = _redact_json_strings(summary)
        final_rc = 0 if redacted["ok"] else (exit_code or 1)
        if args.out_json:
            out_p = Path(args.out_json)
            out_p.parent.mkdir(parents=True, exist_ok=True)
            out_p.write_text(json.dumps(redacted, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        emit(redacted)
        return final_rc

    if bots_count < 1 or bots_count > 3:
        errors.append(f"--bots must be between 1 and 3, got {bots_count}")
        return write_result(2)
    if not bot_exe.is_file():
        errors.append(f"ddcoop_bot.exe not found at {bot_exe}")
        return write_result(1)

    # 1. Verify vanilla saves BEFORE launch
    pre_saves = run_check_saves(game)
    summary["pre_saves"] = pre_saves
    if not pre_saves["ok"]:
        errors.append(f"Pre-launch save verification failed: {pre_saves['output']}")
        return write_result(1)

    enabled_path, cmd_path = harness_paths(game)
    st_path = status_file_path(game)
    tmp_dir = Path(tempfile.mkdtemp(prefix=f"ddcoop_live_{game}_"))
    spawned_bots: list[dict[str, Any]] = []
    cfg_path: Path | None = None
    cfg_bak_path: Path | None = None
    cfg_orig_bytes: bytes | None = None
    exit_code = 1

    class _EarlyExit(Exception):
        pass

    def finish(rc: int) -> int:
        nonlocal exit_code
        exit_code = rc
        raise _EarlyExit()

    try:
        # 2. Enable harness & clear stale command/status files
        enabled_path.parent.mkdir(parents=True, exist_ok=True)
        cmd_path.unlink(missing_ok=True)
        st_path.unlink(missing_ok=True)
        enabled_path.write_text("enabled\n", encoding="utf-8")

        # Temporarily force windowed mode on secondary 60 Hz monitor with an on-disk backup first.
        cfg_path, cfg_bak_path, cfg_orig_bytes = _prepare_game_temp_config(game, cfg, summary)

        # 3. Launch game via Steam, move to secondary 60 Hz monitor, mute per-PID audio
        win = _launch_via_steam_wait_window(cfg, timeout_sec=120.0)
        if win is None:
            errors.append(f"Timed out waiting for {cfg.name} window after 120s")
            return finish(1)
        summary["launch"] = {"pid": win.pid, "hwnd": win.hwnd, "title": win.title, "rect": win.rect}
        _place_and_mute_launched_game(game, cfg, win, summary)

        # 4. Poll status until verified == true and hooksArmed == true
        ok_init, init_status = poll_status_until(
            game,
            120.0,
            lambda d: d.get("verified") is True and d.get("hooksArmed") is True,
            interval_sec=1.0,
        )
        summary["initial_status"] = init_status
        _refresh_place_and_mute(game, cfg, win, summary)
        if not ok_init:
            errors.append(f"Plugin did not report verified==true && hooksArmed==true within 120s: {init_status}")
            return finish(1)

        # 5. Send test_gates and confirm hooksArmed == true
        send_cmd_and_wait_consumed(game, "test_gates", timeout_sec=10.0)
        ok_gates, gates_status = poll_status_until(
            game,
            15.0,
            lambda d: d.get("hooksArmed") is True,
            interval_sec=0.5,
        )
        summary["test_gates_status"] = gates_status
        if not ok_gates:
            errors.append(f"test_gates did not confirm hooksArmed==true: {gates_status}")
            return finish(1)

        # 5b. Verify real backup manifest & save directory
        send_cmd_and_wait_consumed(
            game,
            f'verify_backup "{cfg.manifest}" "{cfg.save_dir}"',
            timeout_sec=10.0,
        )
        ok_bkp, backup_verify_status = poll_status_until(
            game,
            20.0,
            lambda d: d.get("backupVerifiedReal") is True,
            interval_sec=0.5,
        )
        summary["backup_verify_status"] = backup_verify_status
        if not ok_bkp:
            errors.append(
                f"verify_backup did not confirm backupVerifiedReal==true within 20s: {backup_verify_status}"
            )
            return finish(1)

        # 6. Send host_udp <port> and wait for Active 1P host + upload block + sanitized save mode
        send_cmd_and_wait_consumed(game, f"host_udp {port}", timeout_sec=10.0)
        ok_host, host_status = poll_status_until(
            game,
            25.0,
            lambda d: (
                d.get("state") == "Active"
                and d.get("riftUploadsBlocked") is True
                and d.get("saveMode") == "CoopIndividualSanitized"
            ),
            interval_sec=0.5,
        )
        summary["host_status"] = host_status
        if not ok_host:
            errors.append(f"host_udp {port} did not reach Active/blocked/sanitized state: {host_status}")
            return finish(1)

        # 7. Spawn bots sequentially (staggered ~3s apart), checking live activeHumanCount -> 2, 3, 4
        for idx in range(bots_count):
            pid_num = idx + 2
            expected_humans = idx + 2
            bot_rec = _spawn_live_peer_bot(bot_exe, game, port, pid_num, tmp_dir, duration_ms=120000)
            spawned_bots.append(bot_rec)

            if not _wait_bot_ready(bot_rec, timeout_sec=10.0):
                errors.append(f"Bot {pid_num} failed to bind and write ready file")
                return finish(1)

            ok_join, join_status = poll_status_until(
                game,
                25.0,
                lambda d, target=expected_humans: int(d.get("activeHumanCount", 0)) >= target,
                interval_sec=0.4,
            )
            summary["join_progression"].append(
                {
                    "player_id": pid_num,
                    "expected_humans": expected_humans,
                    "ok": ok_join,
                    "status": join_status,
                }
            )
            if not ok_join:
                errors.append(
                    f"Live game activeHumanCount did not reach {expected_humans} after joining bot {pid_num}: {join_status}"
                )
                return finish(1)
            if idx + 1 < bots_count:
                time.sleep(3.0)

        # 8. Wait past any prior bot voice line, then send CriticalWarning voice_test 8
        #    and verify voiceGrantsApplied INCREMENTS (proving Host P1 spoke in 4P!).
        time.sleep(3.5)
        ok_pre_v, pre_voice_status = poll_status_until(
            game, 10.0, lambda d: int(d.get("activeHumanCount", 0)) >= 1 + bots_count, interval_sec=0.4
        )
        before_grants = int((pre_voice_status or {}).get("voiceGrantsApplied", 0))
        send_cmd_and_wait_consumed(game, "voice_test 8", timeout_sec=10.0)
        ok_voice, voice_status = poll_status_until(
            game,
            15.0,
            lambda d, prev=before_grants: int(d.get("voiceGrantsApplied", 0)) > prev,
            interval_sec=0.4,
        )
        summary["voice_before_grants"] = before_grants
        summary["voice_status"] = voice_status
        summary["milestone_f"] = _extract_milestone_f_metrics(voice_status)
        if not ok_voice:
            errors.append(f"voice_test 8 did not increment voiceGrantsApplied past {before_grants}: {voice_status}")
            return finish(1)
        if voice_status and voice_status.get("errors"):
            errors.append(f"voice_status reported errors: {voice_status.get('errors')}")

        # 9. Let one bot exit cleanly, verify activeHumanCount drops (e.g. 4 -> 3), then stop remaining bots
        _stop_bot_and_wait(spawned_bots[-1], errors, timeout_sec=10.0)

        expected_after_leave = bots_count  # (1 + bots_count) - 1 == bots_count
        ok_leave, post_leave_status = poll_status_until(
            game,
            25.0,
            lambda d, target=expected_after_leave: int(d.get("activeHumanCount", -1)) == target,
            interval_sec=0.4,
        )
        summary["post_leave_status"] = post_leave_status
        if not ok_leave:
            errors.append(
                f"Live game activeHumanCount did not drop to {expected_after_leave} after bot exit: {post_leave_status}"
            )

        for bot_rec in spawned_bots[:-1]:
            bot_rec["stop_file"].write_text("stop\n", encoding="utf-8")
        for bot_rec in spawned_bots[:-1]:
            try:
                bot_rec["proc"].wait(timeout=10.0)
            except subprocess.TimeoutExpired:
                bot_rec["proc"].terminate()
                errors.append(f"Bot {bot_rec['player_id']} timed out on stop-file exit")

        _collect_bot_results(spawned_bots, summary, errors, require_host_anchor=False)

        # 10. Send stop_coop and wait for state == Solo and riftUploadsBlocked == false
        send_cmd_and_wait_consumed(game, "stop_coop", timeout_sec=10.0)
        ok_stop, stop_status = poll_status_until(
            game,
            20.0,
            lambda d: d.get("state") == "Solo" and d.get("riftUploadsBlocked") is False,
            interval_sec=0.4,
        )
        summary["stop_coop_status"] = stop_status
        if not ok_stop:
            errors.append(f"stop_coop did not restore state==Solo && riftUploadsBlocked==false: {stop_status}")
        if stop_status is not None:
            _assert_clean_stop_status(stop_status, errors)

        # 11. Clean in-process exit (unless --keep-open)
        if args.keep_open:
            summary["close"] = {"skipped": True, "reason": "--keep-open"}
        else:
            close_info = close_game_cleanly(game, grace_sec=25.0)
            summary["close"] = close_info
            if not close_info.get("closed"):
                errors.append(f"Game did not close cleanly: {close_info}")
            elif close_info.get("method") == "taskkill":
                errors.append(f"Game required taskkill instead of clean in-process quit: {close_info}")

            # 12. Disable harness flag & verify vanilla saves AFTER exit
            enabled_path.unlink(missing_ok=True)
            cmd_path.unlink(missing_ok=True)
            post_saves = run_check_saves(game)
            summary["post_saves"] = post_saves
            if not post_saves["ok"] or "0 mismatches, ALL VERIFIED" not in post_saves["output"]:
                errors.append(f"Post-exit save verification failed: {post_saves}")

        exit_code = 0 if len(errors) == 0 else 1
    except _EarlyExit:
        pass
    except Exception as exc:
        errors.append(f"Unhandled live-coop-test exception: {exc}")
        exit_code = 1
    finally:
        _terminate_lingering_bots(spawned_bots)
        try:
            if summary.get("launch") and not args.keep_open and find_pids_by_exe(cfg.exe_name):
                cleanup_close = close_game_cleanly(game, grace_sec=25.0)
                summary.setdefault("close", cleanup_close)
        except Exception as exc:
            errors.append(f"Cleanup close failed: {exc}")
        finally:
            _restore_ini_config(
                cfg_path, cfg_bak_path, cfg_orig_bytes, game, summary, errors
            )
        if not args.keep_open and not find_pids_by_exe(cfg.exe_name):
            enabled_path.unlink(missing_ok=True)
            cmd_path.unlink(missing_ok=True)
            pre_restore_saves = run_check_saves(game)
            if not pre_restore_saves["ok"]:
                restore_res = run_restore_saves(game)
                summary["save_restore"] = restore_res
                if not restore_res["ok"]:
                    errors.append(f"Save restore failed: {restore_res}")
                post_saves = run_check_saves(game)
            else:
                post_saves = pre_restore_saves
            summary["post_saves"] = post_saves
            if not post_saves["ok"] or "0 mismatches, ALL VERIFIED" not in post_saves["output"]:
                errors.append(f"Post-exit save verification failed: {post_saves}")
        elif not args.keep_open:
            errors.append(f"Post-exit save verification skipped: {cfg.exe_name} is still running")
        shutil.rmtree(tmp_dir, ignore_errors=True)
    return write_result(exit_code)


def _capture_title_diag(win: WindowInfo, out_path: Path) -> bool:
    try:
        rect = get_window_rect(win.hwnd)
        capture_rect_screenshot(rect, out_path)
        return True
    except Exception:
        return False


def _save_title_diag_screenshots(game: str, tmp_dir: Path, summary: dict[str, Any]) -> None:
    diag_files = sorted(tmp_dir.glob(f"{game}_title_*.png"))
    if not diag_files:
        return
    dest_dir = REPO_ROOT / "docs" / "re" / game / "diag_title"
    dest_dir.mkdir(parents=True, exist_ok=True)
    saved: list[str] = []
    for src in diag_files:
        dst = dest_dir / src.name
        try:
            shutil.copy2(src, dst)
            saved.append(str(dst))
        except OSError:
            pass
    if saved:
        summary["title_diag_screenshots"] = saved


def _enter_world_via_title_menu(
    game: str,
    win: WindowInfo,
    summary: dict[str, Any],
    errors: list[str],
    tmp_dir: Path,
) -> tuple[bool, dict[str, Any] | None]:
    steps: list[dict[str, Any]] = []
    summary["title_entry_steps"] = steps

    if game == "dd2":
        ok_title, title_status = poll_status_until(
            game,
            90.0,
            lambda d: d.get("titleMenu") is True or d.get("inGame") is True,
            interval_sec=0.5,
        )
        summary["title_menu_status"] = title_status
        if (
            title_status
            and title_status.get("inGame") is True
            and title_status.get("manualPlayerPresent") is True
            and _is_nonzero_pos(title_status.get("localPos"))
        ):
            return True, title_status
        if not ok_title or not title_status or title_status.get("titleMenu") is not True:
            if not (title_status and title_status.get("inGame") is True):
                errors.append(f"dd2 did not reach titleMenu within 90s: {title_status}")
                _capture_title_diag(win, tmp_dir / "dd2_title_0.png")
                _save_title_diag_screenshots(game, tmp_dir, summary)
                return False, title_status

        if not (title_status and title_status.get("inGame") is True):
            ok_env, env_status = poll_status_until(
                game,
                12.0,
                lambda d: d.get("titleEnvComplete") is True or d.get("inGame") is True,
                interval_sec=0.5,
            )
            summary["title_env_status"] = env_status
            steps.append(
                {
                    "step": "wait_title_env",
                    "ok": ok_env,
                    "titleEnvComplete": env_status.get("titleEnvComplete") if env_status else None,
                    "flowPhase": env_status.get("flowPhase") if env_status else None,
                }
            )
            if not (env_status and env_status.get("inGame") is True):
                time.sleep(3.0)
                send_cmd_and_wait_consumed(game, "start_latest", timeout_sec=10.0)
                steps.append({"step": "start_latest_sent"})

        ok_inworld, inworld_status = poll_status_until(
            game,
            90.0,
            lambda d: (
                d.get("inGame") is True
                and d.get("manualPlayerPresent") is True
                and _is_nonzero_pos(d.get("localPos"))
            ),
            interval_sec=1.0,
        )
        if not ok_inworld:
            errors.append(
                f"dd2 did not enter live world (inGame && manualPlayerPresent && nonzero localPos) within 90s: {inworld_status}"
            )
            _capture_title_diag(win, tmp_dir / "dd2_title_timeout.png")
            _save_title_diag_screenshots(game, tmp_dir, summary)
        return ok_inworld, inworld_status

    # DD1 (DDDA):
    #   Phase 1 (t=5..32s): send ONLY Return (DIK 28) every 2.0s to pass Title ->
    #     Checking saved data -> Main Menu (Load Game is default-highlighted) -> Confirm.
    #   Phase 2 (t=32..95s): if still not worldActive, send Esc (DIK 1) + 0.6s + Return (DIK 28)
    #     every 3.0s to trigger "Skip Cutscene?" -> Yes on prologue/opening cutscenes.
    dd1_start = time.monotonic()
    dd1_deadline = dd1_start + 95.0
    last_dd1_status: dict[str, Any] | None = None
    diag_marks = [20, 32, 42, 60]
    diag_taken: set[int] = set()
    time.sleep(5.0)

    def _check_dd1(wait_sec: float) -> tuple[bool, dict[str, Any] | None]:
        nonlocal last_dd1_status
        ok_w, cur = poll_status_until(
            game,
            max(0.35, wait_sec),
            lambda d: d.get("worldActive") is True and _is_nonzero_pos(d.get("localPos")),
            interval_sec=0.35,
        )
        if cur is not None:
            last_dd1_status = cur
            summary["dd1_dinput_keyboard_seen"] = cur.get("dinputKeyboardSeen")
            summary["dd1_skeyboard_seen"] = cur.get("sKeyboardSeen")
            summary["dd1_sapp_active"] = cur.get("sAppActive")
        return ok_w, cur

    def _send_dd1_key(label: str, dik_code: int) -> None:
        try:
            send_cmd_and_wait_consumed(game, f"inject_key {dik_code} 150", timeout_sec=5.0)
            steps.append({"step": f"inject_key_{label}", "dik": dik_code})
        except Exception as exc:
            steps.append(
                {"step": f"inject_key_{label}_error", "dik": dik_code, "error": _redact_steam_ids(str(exc))}
            )

    while time.monotonic() < dd1_deadline:
        elapsed = time.monotonic() - dd1_start
        for mark in diag_marks:
            if mark not in diag_taken and elapsed >= mark:
                diag_taken.add(mark)
                _capture_title_diag(win, tmp_dir / f"dd1_title_t{mark}s.png")

        if elapsed < 32.0:
            _send_dd1_key("return", 28)
            ok_inworld, cur_status = _check_dd1(min(2.0, max(0.35, dd1_deadline - time.monotonic())))
            if ok_inworld:
                return True, cur_status
        else:
            _send_dd1_key("esc_skip", 1)
            time.sleep(min(0.6, max(0.0, dd1_deadline - time.monotonic())))
            if time.monotonic() >= dd1_deadline:
                break
            _send_dd1_key("return_skip", 28)
            ok_inworld, cur_status = _check_dd1(min(2.4, max(0.35, dd1_deadline - time.monotonic())))
            if ok_inworld:
                return True, cur_status

    seen = last_dd1_status.get("dinputKeyboardSeen") if last_dd1_status else None
    sseen = last_dd1_status.get("sKeyboardSeen") if last_dd1_status else None
    sactive = last_dd1_status.get("sAppActive") if last_dd1_status else None
    summary["dd1_dinput_keyboard_seen"] = seen
    summary["dd1_skeyboard_seen"] = sseen
    summary["dd1_sapp_active"] = sactive
    errors.append(
        f"dd1 did not enter live world (worldActive && nonzero localPos) within 95s (dinputKeyboardSeen={seen}, sKeyboardSeen={sseen}, sAppActive={sactive}): {last_dd1_status}"
    )
    _capture_title_diag(win, tmp_dir / "dd1_title_timeout.png")
    _save_title_diag_screenshots(game, tmp_dir, summary)
    return False, last_dd1_status


def _run_dd2_vanilla_reload(
    cfg: GameConfig,
    tmp_dir: Path,
    expected_post_coop_ids: list[Any],
    differs_check: bool,
    summary: dict[str, Any],
    errors: list[str],
    allow_unmodded_boot: bool = False,
) -> tuple[Path, Path]:
    """Run Phase 2C DD2 unmodded boot + Solo read-only save reload verification."""
    game = cfg.name
    enabled_path, cmd_path = harness_paths(game)
    st_path = status_file_path(game)
    dd2_plugin_dll = cfg.direct_exe.parent / "reframework" / "plugins" / "dd2_coop.dll"
    dd2_plugin_bak = tmp_dir / "dd2_coop.dll.bak"

    live_hashes = _hash_save_dir(cfg.save_dir)
    diff_check = run_check_saves(game)
    differs_from_vanilla = not diff_check["ok"]
    vanilla_info: dict[str, Any] = {
        "post_coop_live_hashes": live_hashes,
        "differs_from_vanilla": differs_from_vanilla,
        "expected_post_coop_ids": expected_post_coop_ids,
        "unmodded_boot_ok": False,
        "solo_reload_ok": False,
    }
    summary["vanilla_reload"] = vanilla_info

    if differs_check and not differs_from_vanilla:
        errors.append("DD2 live save dir did not differ from vanilla backup after --test-save")

    if not allow_unmodded_boot:
        vanilla_info["unmodded_boot_skipped"] = "requires_--allow-unmodded-boot"
    else:
        if not dd2_plugin_dll.is_file():
            errors.append(f"dd2_coop.dll not found at {dd2_plugin_dll}")
            return dd2_plugin_dll, dd2_plugin_bak

        # Step 2-4: Temporarily move dd2_coop.dll, launch unmodded DD2, wait 18s, close cleanly via WM_CLOSE, restore DLL
        shutil.move(str(dd2_plugin_dll), str(dd2_plugin_bak))
        try:
            cmd_path.unlink(missing_ok=True)
            st_path.unlink(missing_ok=True)
            unmodded_win = _launch_via_steam_wait_window(cfg, timeout_sec=120.0)
            if unmodded_win is None:
                errors.append("Unmodded DD2 did not open window within 120s")
                return dd2_plugin_dll, dd2_plugin_bak

            unmodded_pid = unmodded_win.pid
            crashed = False
            alive_deadline = time.monotonic() + 18.0
            while time.monotonic() < alive_deadline:
                if unmodded_pid not in find_pids_by_exe(cfg.exe_name):
                    crashed = True
                    break
                time.sleep(0.5)

            cur_win = find_game_window(find_pids_by_exe(cfg.exe_name)) or unmodded_win
            try:
                win32gui.PostMessage(cur_win.hwnd, win32con.WM_CLOSE, 0, 0)
            except Exception:
                pass

            close_deadline = time.monotonic() + 25.0
            re_sent_wm_close = False
            remaining_unmodded = find_pids_by_exe(cfg.exe_name)
            while remaining_unmodded and time.monotonic() < close_deadline:
                if not re_sent_wm_close and (close_deadline - time.monotonic()) < 15.0:
                    w2 = find_game_window(remaining_unmodded)
                    if w2 is not None:
                        try:
                            win32gui.PostMessage(w2.hwnd, win32con.WM_CLOSE, 0, 0)
                        except Exception:
                            pass
                    re_sent_wm_close = True
                time.sleep(0.25)
                remaining_unmodded = find_pids_by_exe(cfg.exe_name)

            unmodded_clean_exit = not bool(remaining_unmodded)
            unmodded_boot_ok = (not crashed) and unmodded_clean_exit
            vanilla_info["unmodded_pid"] = unmodded_pid
            vanilla_info["unmodded_crashed"] = crashed
            vanilla_info["unmodded_clean_exit"] = unmodded_clean_exit
            vanilla_info["unmodded_boot_ok"] = unmodded_boot_ok
            if not unmodded_boot_ok:
                errors.append(
                    f"Unmodded DD2 boot/exit failed (crashed={crashed}, clean_exit={unmodded_clean_exit}, remaining={remaining_unmodded})"
                )
                return dd2_plugin_dll, dd2_plugin_bak
        finally:
            if dd2_plugin_bak.is_file() and not dd2_plugin_dll.exists():
                dd2_plugin_dll.parent.mkdir(parents=True, exist_ok=True)
                shutil.move(str(dd2_plugin_bak), str(dd2_plugin_dll))

        if not dd2_plugin_dll.is_file():
            errors.append(f"Failed to restore dd2_coop.dll to {dd2_plugin_dll}")
            return dd2_plugin_dll, dd2_plugin_bak

    # Step 5-7: Launch DD2 in Solo read-only mode (NO host_udp) and verify post-coop save loads cleanly
    time.sleep(1.5)
    enabled_path.parent.mkdir(parents=True, exist_ok=True)
    cmd_path.unlink(missing_ok=True)
    st_path.unlink(missing_ok=True)
    enabled_path.write_text("enabled\n", encoding="utf-8")

    solo_win = _launch_via_steam_wait_window(cfg, timeout_sec=120.0)
    if solo_win is None:
        errors.append("DD2 Solo reload launch timed out waiting for window after 120s")
        return dd2_plugin_dll, dd2_plugin_bak

    ok_init, init_status = poll_status_until(
        game,
        120.0,
        lambda d: d.get("verified") is True and d.get("hooksArmed") is True,
        interval_sec=1.0,
    )
    if not ok_init:
        errors.append(f"DD2 Solo reload did not confirm verified && hooksArmed within 120s: {init_status}")
        return dd2_plugin_dll, dd2_plugin_bak

    ok_title, title_status = poll_status_until(
        game,
        90.0,
        lambda d: d.get("titleMenu") is True or d.get("inGame") is True,
        interval_sec=0.5,
    )
    if not ok_title:
        errors.append(f"DD2 Solo reload did not reach titleMenu within 90s: {title_status}")
        return dd2_plugin_dll, dd2_plugin_bak

    if not (title_status and title_status.get("inGame") is True):
        poll_status_until(
            game,
            12.0,
            lambda d: d.get("titleEnvComplete") is True or d.get("inGame") is True,
            interval_sec=0.5,
        )
        time.sleep(3.0)
        send_cmd_and_wait_consumed(game, "start_latest", timeout_sec=10.0)

    ok_world, reload_status = poll_status_until(
        game,
        90.0,
        lambda d: d.get("inGame") is True and d.get("flowPhase") == 27,
        interval_sec=0.5,
    )
    if ok_world:
        ok_party, party_status = poll_status_until(
            game,
            15.0,
            lambda d: (
                d.get("inGame") is True
                and d.get("flowPhase") == 27
                and d.get("mainPawnPresent") is True
                and float(d.get("localHp", 0.0)) > 0.0
            ),
            interval_sec=0.5,
        )
        if party_status is not None:
            reload_status = party_status

    vanilla_info["reload_status"] = reload_status
    actual_ids = list((reload_status or {}).get("canonicalRentalIds", []))
    reload_errors = (reload_status or {}).get("errors")
    solo_reload_ok = bool(
        ok_world
        and reload_status is not None
        and reload_status.get("mainPawnPresent") is True
        and float(reload_status.get("localHp", 0.0)) > 0.0
        and actual_ids == expected_post_coop_ids
        and not reload_errors
    )
    vanilla_info["actual_post_coop_ids"] = actual_ids
    vanilla_info["solo_reload_ok"] = solo_reload_ok
    if not solo_reload_ok:
        errors.append(
            f"DD2 Solo read-only save reload verification failed (ok_world={ok_world}, expected_ids={expected_post_coop_ids}, actual_ids={actual_ids}): {reload_status}"
        )

    reload_close = close_game_cleanly(game, grace_sec=25.0)
    vanilla_info["reload_close"] = reload_close
    if not reload_close.get("closed"):
        errors.append(f"DD2 Solo reload did not close cleanly: {reload_close}")
    elif reload_close.get("method") == "taskkill":
        errors.append(f"DD2 Solo reload required taskkill instead of clean in-process quit: {reload_close}")

    return dd2_plugin_dll, dd2_plugin_bak


def cmd_live_inworld_test(args: argparse.Namespace) -> int:
    game = args.game
    cfg = GAMES[game]
    bots_count = int(args.bots)
    port = int(args.port)
    bot_exe = Path(args.bot_exe) if args.bot_exe else (REPO_ROOT / "build" / "x64" / "ddcoop_bot.exe")

    test_ai_resume = bool(getattr(args, "test_ai_resume", False))
    test_rental_dismiss = bool(getattr(args, "test_rental_dismiss", False))
    test_vanilla_reload = bool(getattr(args, "test_vanilla_reload", False))
    bot_scenario = str(getattr(args, "bot_scenario", "friend_guest") or "friend_guest")

    summary: dict[str, Any] = {
        "ok": False,
        "game": game,
        "port": port,
        "bots": bots_count,
        "bot_scenario": bot_scenario,
        "test_save": bool(args.test_save),
        "test_ai_resume": test_ai_resume,
        "test_rental_dismiss": test_rental_dismiss,
        "test_vanilla_reload": test_vanilla_reload,
        "bot_exe": str(bot_exe),
        "errors": [],
        "join_progression": [],
        "bot_results": [],
    }
    errors: list[str] = summary["errors"]

    def write_result(exit_code: int) -> int:
        summary["ok"] = (exit_code == 0) and (len(errors) == 0)
        redacted = _redact_json_strings(summary)
        final_rc = 0 if redacted["ok"] else (exit_code or 1)
        if args.out_json:
            out_p = Path(args.out_json)
            out_p.parent.mkdir(parents=True, exist_ok=True)
            out_p.write_text(json.dumps(redacted, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        emit(redacted)
        return final_rc

    if bots_count < 1 or bots_count > 3:
        errors.append(f"--bots must be between 1 and 3, got {bots_count}")
        return write_result(2)
    if game != "dd2" and (test_ai_resume or test_rental_dismiss or test_vanilla_reload):
        errors.append("--test-ai-resume, --test-rental-dismiss, and --test-vanilla-reload are only supported on dd2")
        return write_result(2)
    if test_vanilla_reload and args.keep_open:
        errors.append("--test-vanilla-reload cannot be combined with --keep-open")
        return write_result(2)
    if not bot_exe.is_file():
        errors.append(f"ddcoop_bot.exe not found at {bot_exe}")
        return write_result(1)

    # 1. Verify vanilla saves BEFORE launch
    pre_saves = run_check_saves(game)
    summary["pre_saves"] = pre_saves
    if not pre_saves["ok"]:
        errors.append(f"Pre-launch save verification failed: {pre_saves['output']}")
        return write_result(1)

    enabled_path, cmd_path = harness_paths(game)
    st_path = status_file_path(game)
    tmp_dir = Path(tempfile.mkdtemp(prefix=f"ddcoop_inworld_{game}_"))
    spawned_bots: list[dict[str, Any]] = []
    cfg_path: Path | None = None
    cfg_bak_path: Path | None = None
    cfg_orig_bytes: bytes | None = None
    exit_code = 1
    inworld_loaded = False
    main_pawn_was_parked = False
    dd2_plugin_dll_guard: Path | None = None
    dd2_plugin_bak_guard: Path | None = None

    class _EarlyExit(Exception):
        pass

    def finish(rc: int) -> int:
        nonlocal exit_code
        exit_code = rc
        raise _EarlyExit()

    try:
        # 2. Enable harness & clear stale command/status files; handle DD1/DD2 temp windowed config
        enabled_path.parent.mkdir(parents=True, exist_ok=True)
        cmd_path.unlink(missing_ok=True)
        st_path.unlink(missing_ok=True)
        enabled_path.write_text("enabled\n", encoding="utf-8")

        cfg_path, cfg_bak_path, cfg_orig_bytes = _prepare_game_temp_config(game, cfg, summary)

        # 3. Launch game via Steam, move to secondary 60 Hz monitor, mute per-PID audio
        win = _launch_via_steam_wait_window(cfg, timeout_sec=120.0)
        if win is None:
            errors.append(f"Timed out waiting for {cfg.name} window after 120s")
            return finish(1)
        summary["launch"] = {"pid": win.pid, "hwnd": win.hwnd, "title": win.title, "rect": win.rect}
        _place_and_mute_launched_game(game, cfg, win, summary)

        ok_init, init_status = poll_status_until(
            game,
            120.0,
            lambda d: d.get("verified") is True and d.get("hooksArmed") is True,
            interval_sec=1.0,
        )
        summary["initial_status"] = init_status
        _refresh_place_and_mute(game, cfg, win, summary)
        if not ok_init:
            errors.append(f"Plugin did not report verified==true && hooksArmed==true within 120s: {init_status}")
            return finish(1)

        # 4. Send verify_backup "{cfg.manifest}" "{cfg.save_dir}", wait for backupVerifiedReal == True
        send_cmd_and_wait_consumed(
            game,
            f'verify_backup "{cfg.manifest}" "{cfg.save_dir}"',
            timeout_sec=10.0,
        )
        ok_bkp, backup_verify_status = poll_status_until(
            game,
            20.0,
            lambda d: d.get("backupVerifiedReal") is True,
            interval_sec=0.5,
        )
        summary["backup_verify_status"] = backup_verify_status
        if not ok_bkp:
            errors.append(
                f"verify_backup did not confirm backupVerifiedReal==true within 20s: {backup_verify_status}"
            )
            return finish(1)

        # 5. For DD2: wait for titleMenu FIRST (so startup CheckNetwork phase=4
        #    finishes before Rift uploads are blocked!), THEN verify_backup +
        #    host_udp BEFORE start_latest triggers DD2's post-load data00-1.bin save.
        if game == "dd2":
            ok_title, title_status = poll_status_until(
                game,
                90.0,
                lambda d: d.get("titleMenu") is True or d.get("inGame") is True,
                interval_sec=0.5,
            )
            summary["title_menu_status"] = title_status
            if not ok_title:
                errors.append(f"dd2 did not reach titleMenu before host_udp within 90s: {title_status}")
                return finish(1)
            send_cmd_and_wait_consumed(
                game,
                f'verify_backup "{cfg.manifest}" "{cfg.save_dir}"',
                timeout_sec=10.0,
            )
            ok_bkp2, backup_verify2 = poll_status_until(
                game,
                20.0,
                lambda d: d.get("backupVerifiedReal") is True,
                interval_sec=0.5,
            )
            summary["backup_verify_pre_host_status"] = backup_verify2
            if not ok_bkp2:
                errors.append(f"pre-host verify_backup failed at titleMenu: {backup_verify2}")
                return finish(1)

        send_cmd_and_wait_consumed(game, "test_gates", timeout_sec=10.0)
        ok_gates, gates_status = poll_status_until(
            game,
            15.0,
            lambda d: d.get("hooksArmed") is True,
            interval_sec=0.5,
        )
        summary["test_gates_status"] = gates_status
        if not ok_gates:
            errors.append(f"test_gates did not confirm hooksArmed==true: {gates_status}")
            return finish(1)

        if game == "dd2":
            send_cmd_and_wait_consumed(game, f"host_udp {port}", timeout_sec=10.0)
            ok_host, host_status = poll_status_until(
                game,
                25.0,
                lambda d: (
                    d.get("state") == "Active"
                    and d.get("riftUploadsBlocked") is True
                    and d.get("saveMode") == "CoopIndividualSanitized"
                ),
                interval_sec=0.5,
            )
            summary["host_status"] = host_status
            if not ok_host:
                errors.append(f"host_udp {port} did not reach Active/blocked/sanitized state: {host_status}")
                return finish(1)

        # 6. Enter live world via title menu (real UI flow)
        ok_inworld, inworld_status = _enter_world_via_title_menu(game, win, summary, errors, tmp_dir)
        summary["inworld_status"] = inworld_status
        inworld_loaded = ok_inworld
        summary["inworld_loaded"] = inworld_loaded
        if not ok_inworld:
            return finish(1)

        if game != "dd2":
            send_cmd_and_wait_consumed(game, f"host_udp {port}", timeout_sec=10.0)
            ok_host, host_status = poll_status_until(
                game,
                25.0,
                lambda d: (
                    d.get("state") == "Active"
                    and d.get("riftUploadsBlocked") is True
                    and d.get("saveMode") == "CoopIndividualSanitized"
                ),
                interval_sec=0.5,
            )
            summary["host_status"] = host_status
            if not ok_host:
                errors.append(f"host_udp {port} did not reach Active/blocked/sanitized state: {host_status}")
                return finish(1)

        # 7. Spawn bots sequentially (staggered ~3s apart), checking activeHumanCount -> 2, 3, 4
        for idx in range(bots_count):
            pid_num = idx + 2
            expected_humans = idx + 2
            bot_rec = _spawn_live_peer_bot(
                bot_exe, game, port, pid_num, tmp_dir, duration_ms=180000, scenario=bot_scenario
            )
            spawned_bots.append(bot_rec)

            if not _wait_bot_ready(bot_rec, timeout_sec=10.0):
                errors.append(f"Bot {pid_num} failed to bind and write ready file")
                return finish(1)

            ok_join, join_status = poll_status_until(
                game,
                25.0,
                lambda d, target=expected_humans: int(d.get("activeHumanCount", 0)) >= target,
                interval_sec=0.4,
            )
            summary["join_progression"].append(
                {
                    "player_id": pid_num,
                    "expected_humans": expected_humans,
                    "ok": ok_join,
                    "status": join_status,
                }
            )
            if not ok_join:
                errors.append(
                    f"Live game activeHumanCount did not reach {expected_humans} after joining bot {pid_num}: {join_status}"
                )
                return finish(1)
            if idx + 1 < bots_count:
                time.sleep(3.0)

        if inworld_loaded:
            time.sleep(1.5)
            if game == "dd2":
                ok_live, live_status = poll_status_until(
                    game,
                    10.0,
                    lambda d: (
                        int(d.get("activeHumanCount", 0)) >= 1 + bots_count
                        and d.get("mainPawnPresent") is True
                        and int(d.get("supportPawnsCount", 0)) > 0
                        and float(d.get("localHp", 0.0)) > 0.0
                        and ((1 + bots_count < 4) or (d.get("mainPawnParkedLive") is True))
                        and int(d.get("liveTransformWrites", 0)) > 0
                    ),
                    interval_sec=0.4,
                )
            else:
                ok_live, live_status = poll_status_until(
                    game,
                    10.0,
                    lambda d: (
                        int(d.get("activeHumanCount", 0)) >= 1 + bots_count
                        and d.get("mainPawnPresent") is True
                        and int(d.get("supportPawnsCount", 0)) > 0
                        and int(d.get("liveTransformWrites", 0)) > 0
                        and ((1 + bots_count < 4) or (d.get("mainPawnParkedLive") is True))
                    ),
                    interval_sec=0.4,
                )
            summary[f"{game}_inworld_live_status"] = live_status
            if not ok_live:
                errors.append(f"{game} in-world 4P pawn parking / liveTransformWrites check failed: {live_status}")
            if live_status and live_status.get("mainPawnParkedLive") is True:
                main_pawn_was_parked = True

            if test_ai_resume and game == "dd2":
                if not main_pawn_was_parked:
                    errors.append("--test-ai-resume requires 4P parking (mainPawnParkedLive==true)")
                else:
                    send_cmd_and_wait_consumed(game, "nudge_main_pawn 8.0 -6.0", timeout_sec=10.0)
                    time.sleep(0.8)

        # 8. On dd2: send trigger_online_test, wait 2s, assert blockedOnlinePlay increased AND updateTicks increased
        if game == "dd2":
            pre_online_status, _ = wait_for_status(game, 10.0, None)
            before_ticks = int(pre_online_status.get("updateTicks", 0))
            before_online = int(pre_online_status.get("blockedOnlinePlay", 0))
            send_cmd_and_wait_consumed(game, "trigger_online_test", timeout_sec=10.0)
            time.sleep(2.0)
            ok_online, online_status = poll_status_until(
                game,
                10.0,
                lambda d, prev_t=before_ticks, prev_o=before_online: (
                    int(d.get("blockedOnlinePlay", 0)) > prev_o and int(d.get("updateTicks", 0)) > prev_t
                ),
                interval_sec=0.4,
            )
            summary["online_test_before_ticks"] = before_ticks
            summary["online_test_before_online"] = before_online
            summary["online_test_status"] = online_status
            if not ok_online:
                errors.append(
                    f"trigger_online_test did not confirm blockedOnlinePlay > {before_online} and updateTicks > {before_ticks}: {online_status}"
                )

        # 8b. If --test-rental-dismiss on dd2 (after online_test, BEFORE --test-save):
        if test_rental_dismiss and game == "dd2":
            pre_dismiss_status, _ = wait_for_status(game, 10.0, None)
            before_ids = list(pre_dismiss_status.get("canonicalRentalIds", []))
            if len(before_ids) <= 0:
                summary["rental_dismiss"] = {
                    "before_ids": before_ids,
                    "after_ids": before_ids,
                    "ok": False,
                }
                errors.append(
                    f"--test-rental-dismiss requires len(canonicalRentalIds) > 0, got: {pre_dismiss_status}"
                )
            else:
                send_cmd_and_wait_consumed(game, "test_dismiss_pawn", timeout_sec=10.0)
                ok_dismiss, dismiss_status = poll_status_until(
                    game,
                    5.0,
                    lambda d, target_len=len(before_ids) - 1: (
                        isinstance(d.get("canonicalRentalIds"), list)
                        and len(d.get("canonicalRentalIds", [])) == target_len
                    ),
                    interval_sec=0.4,
                )
                after_ids = list((dismiss_status or {}).get("canonicalRentalIds", []))
                summary["rental_dismiss"] = {
                    "before_ids": before_ids,
                    "after_ids": after_ids,
                    "ok": ok_dismiss,
                }
                if not ok_dismiss:
                    errors.append(
                        f"test_dismiss_pawn did not reduce canonicalRentalIds from {before_ids} within 5s: {dismiss_status}"
                    )

        # 9. If --test-save on dd2: trigger_autosave, wait up to 20s, assert sanitizer not Faulted and vetoedSaves == 0
        if args.test_save and game == "dd2":
            pre_save_status, _ = wait_for_status(game, 10.0, None)
            before_saves = int(pre_save_status.get("saveObserveCount", 0))
            send_cmd_and_wait_consumed(game, "trigger_autosave", timeout_sec=10.0)
            ok_save, save_status = poll_status_until(
                game,
                20.0,
                lambda d, prev=before_saves: (
                    int(d.get("saveObserveCount", 0)) > prev and d.get("saveWriteInProgress") is False
                ),
                interval_sec=0.4,
            )
            summary["autosave_before_count"] = before_saves
            summary["autosave_status"] = save_status
            summary["post_save_status"] = save_status
            if not ok_save:
                errors.append(
                    f"trigger_autosave did not complete (saveObserveCount > {before_saves} && saveWriteInProgress==false): {save_status}"
                )
            if save_status is not None:
                if save_status.get("saveSanitizerPhase") == "Faulted":
                    errors.append(f"autosave faulted saveSanitizerPhase: {save_status}")
                if int(save_status.get("vetoedSaves", 0)) != 0:
                    errors.append(f"autosave reported non-zero vetoedSaves: {save_status}")

        # 10. Wait 3.5s, read before_grants, send voice_test 8, verify voiceGrantsApplied > before_grants
        time.sleep(3.5)
        _, pre_voice_status = poll_status_until(
            game, 10.0, lambda d: int(d.get("activeHumanCount", 0)) >= 1 + bots_count, interval_sec=0.4
        )
        before_grants = int((pre_voice_status or {}).get("voiceGrantsApplied", 0))
        send_cmd_and_wait_consumed(game, "voice_test 8", timeout_sec=10.0)
        ok_voice, voice_status = poll_status_until(
            game,
            15.0,
            lambda d, prev=before_grants: int(d.get("voiceGrantsApplied", 0)) > prev,
            interval_sec=0.4,
        )
        summary["voice_before_grants"] = before_grants
        summary["voice_status"] = voice_status
        summary["milestone_f"] = _extract_milestone_f_metrics(voice_status)
        if not ok_voice:
            errors.append(f"voice_test 8 did not increment voiceGrantsApplied past {before_grants}: {voice_status}")
            return finish(1)
        if voice_status and voice_status.get("errors"):
            errors.append(f"voice_status reported errors: {voice_status.get('errors')}")

        # 11. Stop leaving bot (4P -> 3P), verify activeHumanCount == bots_count (and unpark on dd2), stop rest, stop_coop
        _stop_bot_and_wait(spawned_bots[-1], errors, timeout_sec=10.0)

        expected_after_leave = bots_count
        ok_leave, post_leave_status = poll_status_until(
            game,
            25.0,
            lambda d, target=expected_after_leave: (
                int(d.get("activeHumanCount", -1)) == target
                and (
                    not main_pawn_was_parked
                    or d.get("mainPawnParkedLive") is False
                )
            ),
            interval_sec=0.4,
        )
        summary["post_leave_status"] = post_leave_status
        if not ok_leave:
            errors.append(
                f"Live game did not drop to {expected_after_leave} (and unpark main pawn if parked) after bot exit: {post_leave_status}"
            )

        for bot_rec in spawned_bots[:-1]:
            bot_rec["stop_file"].write_text("stop\n", encoding="utf-8")
        for bot_rec in spawned_bots[:-1]:
            try:
                bot_rec["proc"].wait(timeout=10.0)
            except subprocess.TimeoutExpired:
                bot_rec["proc"].terminate()
                errors.append(f"Bot {bot_rec['player_id']} timed out on stop-file exit")

        _collect_bot_results(
            spawned_bots,
            summary,
            errors,
            require_host_anchor=inworld_loaded,
        )

        send_cmd_and_wait_consumed(game, "stop_coop", timeout_sec=10.0)
        ok_stop, stop_status = poll_status_until(
            game,
            20.0,
            lambda d: (
                d.get("state") == "Solo"
                and d.get("riftUploadsBlocked") is False
                and (not inworld_loaded or d.get("mainPawnParkedLive") is False)
            ),
            interval_sec=0.4,
        )
        summary["stop_coop_status"] = stop_status
        if not ok_stop:
            errors.append(f"stop_coop did not restore state==Solo && riftUploadsBlocked==false: {stop_status}")
        if stop_status is not None:
            _assert_clean_stop_status(stop_status, errors)

        expected_post_coop_ids = list((stop_status or {}).get("canonicalRentalIds", []))

        if test_ai_resume and game == "dd2":
            before_pos = stop_status.get("mainPawnPos") if stop_status else None
            before_vec = _parse_vec3(before_pos)
            after_pos = before_pos
            max_moved = 0.0
            if before_vec is None or not (stop_status and stop_status.get("mainPawnParkedLive") is False):
                summary["ai_resume"] = {
                    "before_pos": before_pos,
                    "after_pos": None,
                    "distance_m": 0.0,
                    "ok": False,
                }
                errors.append(f"--test-ai-resume could not read valid before_pos after unpark: {stop_status}")
            else:
                ai_deadline = time.monotonic() + 10.0
                while time.monotonic() < ai_deadline:
                    time.sleep(0.5)
                    try:
                        cur_status, _ = wait_for_status(game, 2.0, None)
                    except Exception:
                        continue
                    cur_pos = cur_status.get("mainPawnPos")
                    cur_vec = _parse_vec3(cur_pos)
                    if cur_vec is not None:
                        dist = math.sqrt(
                            (cur_vec[0] - before_vec[0]) ** 2
                            + (cur_vec[1] - before_vec[1]) ** 2
                            + (cur_vec[2] - before_vec[2]) ** 2
                        )
                        if dist > max_moved:
                            max_moved = dist
                            after_pos = cur_pos
                        if max_moved >= 0.4:
                            break
                ok_ai = max_moved >= 0.4
                summary["ai_resume"] = {
                    "before_pos": before_pos,
                    "after_pos": after_pos,
                    "distance_m": round(max_moved, 4),
                    "ok": ok_ai,
                }
                if not ok_ai:
                    errors.append(
                        f"DD2 main pawn AI resume distance {max_moved:.4f}m < 0.4m (before={before_pos}, after={after_pos})"
                    )

        # 12. Clean in-process exit (unless --keep-open)
        if args.keep_open:
            summary["close"] = {"skipped": True, "reason": "--keep-open"}
        else:
            close_info = close_game_cleanly(game, grace_sec=25.0)
            summary["close"] = close_info
            if not close_info.get("closed"):
                errors.append(f"Game did not close cleanly: {close_info}")
            elif close_info.get("method") == "taskkill":
                errors.append(f"Game required taskkill instead of clean in-process quit: {close_info}")

            if test_vanilla_reload and game == "dd2":
                save_ok = (
                    (not args.test_save)
                    or (
                        summary.get("autosave_status") is not None
                        and int(summary["autosave_status"].get("saveObserveCount", 0))
                        > int(summary.get("autosave_before_count", 0))
                        and summary["autosave_status"].get("saveSanitizerPhase") != "Faulted"
                        and int(summary["autosave_status"].get("vetoedSaves", 0)) == 0
                    )
                )
                if save_ok and close_info.get("closed") and not find_pids_by_exe(cfg.exe_name):
                    dd2_plugin_dll_guard, dd2_plugin_bak_guard = _run_dd2_vanilla_reload(
                        cfg,
                        tmp_dir,
                        expected_post_coop_ids,
                        bool(args.test_save),
                        summary,
                        errors,
                        allow_unmodded_boot=bool(getattr(args, "allow_unmodded_boot", False)),
                    )
                else:
                    summary["vanilla_reload"] = {
                        "skipped": True,
                        "reason": "save_failed_or_game_still_running",
                    }

        exit_code = 0 if len(errors) == 0 else 1
    except _EarlyExit:
        pass
    except Exception as exc:
        errors.append(f"Unhandled live-inworld-test exception: {exc}")
        exit_code = 1
    finally:
        _terminate_lingering_bots(spawned_bots)
        try:
            if summary.get("launch") and not args.keep_open and find_pids_by_exe(cfg.exe_name):
                cleanup_close = close_game_cleanly(game, grace_sec=25.0)
                summary.setdefault("close", cleanup_close)
        except Exception as exc:
            errors.append(f"Cleanup close failed: {exc}")
        finally:
            if (
                dd2_plugin_bak_guard is not None
                and dd2_plugin_dll_guard is not None
                and dd2_plugin_bak_guard.is_file()
                and not dd2_plugin_dll_guard.exists()
            ):
                try:
                    dd2_plugin_dll_guard.parent.mkdir(parents=True, exist_ok=True)
                    shutil.move(str(dd2_plugin_bak_guard), str(dd2_plugin_dll_guard))
                except OSError as exc:
                    errors.append(f"Failed to restore dd2_coop.dll in cleanup: {exc}")
            _restore_ini_config(
                cfg_path, cfg_bak_path, cfg_orig_bytes, game, summary, errors
            )
        # 13. AFTER game has exited (never while running!): restore saves if --test-save or mismatch, then verify
        if not args.keep_open and not find_pids_by_exe(cfg.exe_name):
            enabled_path.unlink(missing_ok=True)
            cmd_path.unlink(missing_ok=True)
            pre_restore_saves = run_check_saves(game)
            if args.test_save or not pre_restore_saves["ok"]:
                restore_res = run_restore_saves(game)
                summary["save_restore"] = restore_res
                if not restore_res["ok"]:
                    errors.append(f"Save restore failed: {restore_res}")
                post_saves = run_check_saves(game)
            else:
                post_saves = pre_restore_saves
            summary["post_saves"] = post_saves
            if not post_saves["ok"] or "0 mismatches, ALL VERIFIED" not in post_saves["output"]:
                errors.append(f"Post-exit save verification failed: {post_saves}")
        shutil.rmtree(tmp_dir, ignore_errors=True)
    # 14. Write JSON summary AFTER all finally: cleanup completes
    return write_result(exit_code)


def cmd_live_guest_test(args: argparse.Namespace) -> int:
    game = args.game
    cfg = GAMES[game]
    port = int(args.port)
    sim_peers = int(getattr(args, "sim_peers", 0) or 0)
    bot_exe = Path(args.bot_exe) if args.bot_exe else (REPO_ROOT / "build" / "x64" / "ddcoop_bot.exe")

    summary: dict[str, Any] = {
        "ok": False,
        "game": game,
        "port": port,
        "sim_peers": sim_peers,
        "bot_exe": str(bot_exe),
        "muted": False,
        "errors": [],
    }
    errors: list[str] = summary["errors"]

    def write_result(exit_code: int) -> int:
        summary["ok"] = (exit_code == 0) and (len(errors) == 0)
        redacted = _redact_json_strings(summary)
        final_rc = 0 if redacted["ok"] else (exit_code or 1)
        if args.out_json:
            out_p = Path(args.out_json)
            out_p.parent.mkdir(parents=True, exist_ok=True)
            out_p.write_text(json.dumps(redacted, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        emit(redacted)
        return final_rc

    if sim_peers < 0 or sim_peers > 2:
        errors.append(f"--sim-peers must be between 0 and 2, got {sim_peers}")
        return write_result(2)
    if not bot_exe.is_file():
        errors.append(f"ddcoop_bot.exe not found at {bot_exe}")
        return write_result(1)

    # 1. Verify vanilla saves BEFORE launch (against active manifest from _discover_active_manifest)
    pre_saves = run_check_saves(game)
    summary["pre_saves"] = pre_saves
    if not pre_saves["ok"]:
        errors.append(f"Pre-launch save verification failed: {pre_saves['output']}")
        return write_result(1)

    enabled_path, cmd_path = harness_paths(game)
    st_path = status_file_path(game)
    tmp_dir = Path(tempfile.mkdtemp(prefix=f"ddcoop_guest_{game}_"))
    host_bot: dict[str, Any] | None = None
    cfg_path: Path | None = None
    cfg_bak_path: Path | None = None
    cfg_orig_bytes: bytes | None = None
    exit_code = 1
    inworld_loaded = False

    class _EarlyExit(Exception):
        pass

    def finish(rc: int) -> int:
        nonlocal exit_code
        exit_code = rc
        raise _EarlyExit()

    try:
        # 2. Launch Fake Host bot (ddcoop_bot --role host --scenario friend_host)
        host_bot = _spawn_friend_host_bot(
            bot_exe,
            game,
            port,
            tmp_dir,
            duration_ms=240000,
            sim_peers=sim_peers,
        )
        if not _wait_bot_ready(host_bot, timeout_sec=10.0):
            errors.append("Fake host bot failed to bind and write ready file")
            return finish(1)
        try:
            summary["host_bot_ready"] = json.loads(host_bot["ready_file"].read_text(encoding="utf-8"))
        except Exception:
            pass

        # 3. Enable harness & prepare temp config for secondary 60 Hz monitor
        enabled_path.parent.mkdir(parents=True, exist_ok=True)
        cmd_path.unlink(missing_ok=True)
        st_path.unlink(missing_ok=True)
        enabled_path.write_text("enabled\n", encoding="utf-8")

        cfg_path, cfg_bak_path, cfg_orig_bytes = _prepare_game_temp_config(game, cfg, summary)

        # 4. Launch game via Steam, move to secondary 60 Hz monitor, mute per-PID audio
        win = _launch_via_steam_wait_window(cfg, timeout_sec=120.0)
        if win is None:
            errors.append(f"Timed out waiting for {cfg.name} window after 120s")
            return finish(1)
        summary["launch"] = {"pid": win.pid, "hwnd": win.hwnd, "title": win.title, "rect": win.rect}
        _place_and_mute_launched_game(game, cfg, win, summary)

        ok_init, init_status = poll_status_until(
            game,
            120.0,
            lambda d: d.get("verified") is True and d.get("hooksArmed") is True,
            interval_sec=1.0,
        )
        summary["initial_status"] = init_status
        _refresh_place_and_mute(game, cfg, win, summary)
        if not ok_init:
            errors.append(f"Plugin did not report verified==true && hooksArmed==true within 120s: {init_status}")
            return finish(1)

        # 5. Verify active backup manifest & gates
        send_cmd_and_wait_consumed(
            game,
            f'verify_backup "{cfg.manifest}" "{cfg.save_dir}"',
            timeout_sec=10.0,
        )
        ok_bkp, backup_verify_status = poll_status_until(
            game,
            20.0,
            lambda d: d.get("backupVerifiedReal") is True,
            interval_sec=0.5,
        )
        summary["backup_verify_status"] = backup_verify_status
        if not ok_bkp:
            errors.append(f"verify_backup did not confirm backupVerifiedReal==true within 20s: {backup_verify_status}")
            return finish(1)

        send_cmd_and_wait_consumed(game, "test_gates", timeout_sec=10.0)
        ok_gates, gates_status = poll_status_until(
            game,
            15.0,
            lambda d: d.get("hooksArmed") is True,
            interval_sec=0.5,
        )
        summary["test_gates_status"] = gates_status
        if not ok_gates:
            errors.append(f"test_gates did not confirm hooksArmed==true: {gates_status}")
            return finish(1)

        if game == "dd2":
            ok_title, title_status = poll_status_until(
                game,
                90.0,
                lambda d: d.get("titleMenu") is True or d.get("inGame") is True,
                interval_sec=0.5,
            )
            summary["title_menu_status"] = title_status
            if not ok_title:
                errors.append(f"dd2 did not reach titleMenu within 90s: {title_status}")
                return finish(1)

        # 6. Enter live world via title menu
        ok_inworld, inworld_status = _enter_world_via_title_menu(game, win, summary, errors, tmp_dir)
        summary["inworld_status"] = inworld_status
        inworld_loaded = ok_inworld
        summary["inworld_loaded"] = inworld_loaded
        if not ok_inworld:
            return finish(1)

        # 7. Join Fake Host via join_udp <port> 2 and wait for state == Active && isHost == False
        send_cmd_and_wait_consumed(game, f"join_udp {port} 2", timeout_sec=10.0)
        ok_guest, guest_status = poll_status_until(
            game,
            25.0,
            lambda d: (
                d.get("state") == "Active"
                and d.get("isHost") is False
                and d.get("riftUploadsBlocked") is True
                and d.get("saveMode") == "CoopIndividualSanitized"
            ),
            interval_sec=0.4,
        )
        summary["guest_active_status"] = guest_status
        if not ok_guest:
            errors.append(f"join_udp {port} 2 did not reach Active guest state: {guest_status}")
            return finish(1)

        # 8. Collect host world/dialogue/loot/reward/profile/puppet updates for ~9 seconds
        collect_samples: list[dict[str, Any]] = []
        collect_deadline = time.monotonic() + 9.0
        latest_guest_status: dict[str, Any] | None = guest_status
        while time.monotonic() < collect_deadline:
            time.sleep(1.0)
            try:
                cur_st, _ = wait_for_status(game, 4.0, None)
                latest_guest_status = cur_st
                collect_samples.append(_extract_milestone_f_metrics(cur_st))
            except Exception:
                pass
        summary["collected_status"] = latest_guest_status
        summary["milestone_f"] = _extract_milestone_f_metrics(latest_guest_status)
        summary["collect_samples"] = collect_samples

        # 9. On DD2, test warp_to_host and record whether it succeeded or errored
        if game == "dd2":
            pre_warp_status = latest_guest_status
            try:
                pre_warp_status, _ = wait_for_status(game, 4.0, None)
            except Exception:
                pass
            before_warps = int((pre_warp_status or {}).get("safeWarpCount", 0))
            before_pos = (pre_warp_status or {}).get("localPos")
            before_err_count = len((pre_warp_status or {}).get("errors") or [])
            send_cmd_and_wait_consumed(game, "warp_to_host", timeout_sec=10.0)
            ok_warp, warp_status = poll_status_until(
                game,
                3.0,
                lambda d, prev_e=before_err_count, prev_p=before_pos: (
                    len(d.get("errors") or []) > prev_e
                    or (d.get("localPos") is not None and d.get("localPos") != prev_p)
                ),
                interval_sec=0.35,
            )
            after_warps = int((warp_status or {}).get("safeWarpCount", 0))
            after_pos = (warp_status or {}).get("localPos")
            warp_errors = list((warp_status or {}).get("errors") or [])
            new_warp_errors = warp_errors[before_err_count:]
            warp_succeeded = len(new_warp_errors) == 0
            summary["warp_to_host"] = {
                "attempted": True,
                "ok": warp_succeeded,
                "polled": ok_warp,
                "before_pos": before_pos,
                "after_pos": after_pos,
                "before_safe_warp_count": before_warps,
                "after_safe_warp_count": after_warps,
                "errors": new_warp_errors,
            }
            if not warp_succeeded:
                errors.append(
                    f"DD2 warp_to_host reported error(s): {new_warp_errors}"
                )

        # 10. Send stop_coop and verify clean return to Solo (riftUploadsBlocked == false)
        send_cmd_and_wait_consumed(game, "stop_coop", timeout_sec=10.0)
        ok_stop, stop_status = poll_status_until(
            game,
            20.0,
            lambda d: (
                d.get("state") == "Solo"
                and d.get("riftUploadsBlocked") is False
                and (not inworld_loaded or d.get("mainPawnParkedLive") is False)
            ),
            interval_sec=0.4,
        )
        summary["stop_coop_status"] = stop_status
        if not ok_stop:
            errors.append(f"stop_coop did not restore state==Solo && riftUploadsBlocked==false: {stop_status}")
        if stop_status is not None:
            _assert_clean_stop_status(stop_status, errors)

        # 11. Stop Fake Host bot cleanly and collect its result JSON
        _stop_bot_and_wait(host_bot, errors, timeout_sec=10.0)
        host_rc = host_bot["proc"].returncode
        host_res: dict[str, Any] | None = None
        if host_bot["result_file"].is_file():
            try:
                host_res = json.loads(host_bot["result_file"].read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as exc:
                errors.append(f"Fake host bot invalid result JSON: {exc}")
        else:
            errors.append("Fake host bot missing result file")
        summary["host_bot_result"] = {"returncode": host_rc, "result": host_res}
        if host_rc != 0:
            errors.append(f"Fake host bot exited with code {host_rc}")
        if host_res is not None and host_res.get("errors"):
            errors.append(f"Fake host bot reported errors: {host_res['errors']}")

        # 12. Close game cleanly (unless --keep-open)
        if args.keep_open:
            summary["close"] = {"skipped": True, "reason": "--keep-open"}
        else:
            close_info = close_game_cleanly(game, grace_sec=25.0)
            summary["close"] = close_info
            if not close_info.get("closed"):
                errors.append(f"Game did not close cleanly: {close_info}")
            elif close_info.get("method") == "taskkill":
                errors.append(f"Game required taskkill instead of clean in-process quit: {close_info}")

        exit_code = 0 if len(errors) == 0 else 1
    except _EarlyExit:
        pass
    except Exception as exc:
        errors.append(f"Unhandled live-guest-test exception: {exc}")
        exit_code = 1
    finally:
        if host_bot is not None:
            _terminate_lingering_bots([host_bot])
        try:
            if summary.get("launch") and not args.keep_open and find_pids_by_exe(cfg.exe_name):
                cleanup_close = close_game_cleanly(game, grace_sec=25.0)
                summary.setdefault("close", cleanup_close)
        except Exception as exc:
            errors.append(f"Cleanup close failed: {exc}")
        finally:
            _restore_ini_config(
                cfg_path, cfg_bak_path, cfg_orig_bytes, game, summary, errors
            )
        if not args.keep_open and not find_pids_by_exe(cfg.exe_name):
            enabled_path.unlink(missing_ok=True)
            cmd_path.unlink(missing_ok=True)
            pre_restore_saves = run_check_saves(game)
            if not pre_restore_saves["ok"]:
                restore_res = run_restore_saves(game)
                summary["save_restore"] = restore_res
                if not restore_res["ok"]:
                    errors.append(f"Save restore failed: {restore_res}")
                post_saves = run_check_saves(game)
            else:
                post_saves = pre_restore_saves
            summary["post_saves"] = post_saves
            if not post_saves["ok"] or "0 mismatches, ALL VERIFIED" not in post_saves["output"]:
                errors.append(f"Post-exit save verification failed: {post_saves}")
        elif not args.keep_open:
            errors.append(f"Post-exit save verification skipped: {cfg.exe_name} is still running")
        shutil.rmtree(tmp_dir, ignore_errors=True)
    return write_result(exit_code)


MIRROR_TELEMETRY_KEYS: tuple[str, ...] = (
    "motionFsmState",
    "bankHitRate",
    "poseJitterCm",
    "motionHardSeeks",
    "fallbackFlips",
    "visualSwapActive",
    "nameplateLive",
    "nameplateFallback",
    "liveTransformWrites",
    "liveMotionWrites",
    "avgTickUs",
    "maxTickUs",
    "slowTicksOver5ms",
    "profilesReceived",
    "profilesApplied",
    "profilesRejected",
    "snapshotsSent",
    "snapshotsReceived",
    "actorSnapshotsSent",
    "actorSnapshotsReceived",
    "snapshotsWithoutPuppet",
    "snapshotsInvalidSample",
    "enemySnapshotsSent",
    "enemySnapshotsReceived",
    "hitsApplied",
    "remotePuppets",
    "remoteActors",
)


def _extract_mirror_telemetry(status: dict[str, Any] | None) -> dict[str, Any]:
    if not isinstance(status, dict):
        return {}
    return {k: status.get(k) for k in MIRROR_TELEMETRY_KEYS}


def _enable_dd1_flags_temp(
    cfg: GameConfig,
    summary: dict[str, Any],
) -> tuple[Path, bool, bytes | None]:
    dd1_cfg_path = cfg.direct_exe.parent / "dd1_coop_config.json"
    existed = dd1_cfg_path.is_file()
    orig_bytes = dd1_cfg_path.read_bytes() if existed else None
    data: dict[str, Any] = {}
    if existed and orig_bytes is not None:
        try:
            parsed = json.loads(orig_bytes.decode("utf-8"))
            if isinstance(parsed, dict):
                data = parsed
        except Exception:
            data = {}
    for flag in ("nativeMotionWrites", "nativeAppearanceWrites", "enemySyncEnabled", "combatSyncEnabled"):
        data[flag] = True
    dd1_cfg_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = dd1_cfg_path.with_suffix(".json.tmp")
    tmp_path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    os.replace(tmp_path, dd1_cfg_path)
    summary["dd1_flags_temp_enabled"] = True
    summary["dd1_coop_config_path"] = str(dd1_cfg_path)
    return dd1_cfg_path, existed, orig_bytes


def _restore_dd1_flags(
    dd1_cfg_path: Path | None,
    existed: bool,
    orig_bytes: bytes | None,
    summary: dict[str, Any],
    errors: list[str],
) -> None:
    if dd1_cfg_path is None:
        return
    try:
        if existed and orig_bytes is not None:
            dd1_cfg_path.write_bytes(orig_bytes)
            if dd1_cfg_path.read_bytes() == orig_bytes:
                summary["dd1_flags_restored"] = True
            else:
                summary["dd1_flags_restored"] = False
                errors.append("dd1_coop_config.json restore verification failed")
        else:
            dd1_cfg_path.unlink(missing_ok=True)
            summary["dd1_flags_restored"] = not dd1_cfg_path.exists()
    except OSError as exc:
        summary["dd1_flags_restored"] = False
        errors.append(f"Failed to restore dd1_coop_config.json: {exc}")


def _spawn_mirror_trail_bot(
    bot_exe: Path,
    game: str,
    port: int,
    tmp_dir: Path,
    trail_delay_ms: int = 850,
    lateral_offset: float = 0.0,
    record_clip: str | None = None,
    replay_clip: str | None = None,
    combat_mirror: bool = False,
    duration_ms: int = 240000,
) -> dict[str, Any]:
    pid_num = 2
    ready_p = tmp_dir / "mirror_bot_ready.json"
    status_p = tmp_dir / "mirror_bot_status.json"
    result_p = tmp_dir / "mirror_bot_result.json"
    stop_p = tmp_dir / "mirror_bot_stop.flag"
    cmd = [
        str(bot_exe),
        "--role",
        "guest",
        "--scenario",
        "mirror_trail",
        "--game",
        game,
        "--port",
        "0",
        "--host-port",
        str(port),
        "--player-id",
        str(pid_num),
        "--name",
        "MirrorBot",
        "--pawn-name",
        "MirrorPawn",
        "--pawn-voice",
        "12",
        "--trail-delay-ms",
        str(int(trail_delay_ms)),
        "--lateral-offset",
        str(float(lateral_offset)),
        "--duration-ms",
        str(int(duration_ms)),
        "--ready-file",
        str(ready_p),
        "--status-file",
        str(status_p),
        "--result-file",
        str(result_p),
        "--stop-file",
        str(stop_p),
    ]
    if record_clip:
        cmd.extend(["--record-clip", str(record_clip)])
    if replay_clip:
        cmd.extend(["--replay-clip", str(replay_clip)])
    if combat_mirror:
        cmd.append("--combat-mirror")
    proc = subprocess.Popen(cmd)
    return {
        "player_id": pid_num,
        "scenario": "mirror_trail",
        "proc": proc,
        "ready_file": ready_p,
        "status_file": status_p,
        "result_file": result_p,
        "stop_file": stop_p,
    }


def cmd_live_mirror_test(args: argparse.Namespace) -> int:
    game = args.game
    cfg = GAMES[game]
    port = int(args.port)
    trail_delay_ms = int(args.trail_delay_ms)
    lateral_offset = float(args.lateral_offset)
    burst_dir = Path(args.burst_dir) if args.burst_dir else None
    record_clip = str(args.record_clip) if args.record_clip else None
    replay_clip = str(args.replay_clip) if args.replay_clip else None
    enable_dd1_flags = bool(getattr(args, "enable_dd1_flags", False))
    combat_mirror = bool(getattr(args, "combat_mirror", False))
    bot_exe = Path(args.bot_exe) if getattr(args, "bot_exe", None) else (REPO_ROOT / "build" / "x64" / "ddcoop_bot.exe")

    summary: dict[str, Any] = {
        "ok": False,
        "game": game,
        "port": port,
        "trail_delay_ms": trail_delay_ms,
        "lateral_offset": lateral_offset,
        "burst_dir": str(burst_dir) if burst_dir else None,
        "record_clip": record_clip,
        "replay_clip": replay_clip,
        "enable_dd1_flags": enable_dd1_flags,
        "combat_mirror": combat_mirror,
        "bot_exe": str(bot_exe),
        "errors": [],
        "macro_steps": [],
        "bot_results": [],
    }
    errors: list[str] = summary["errors"]

    def write_result(exit_code: int) -> int:
        summary["ok"] = (exit_code == 0) and (len(errors) == 0)
        redacted = _redact_json_strings(summary)
        final_rc = 0 if redacted["ok"] else (exit_code or 1)
        if args.out_json:
            out_p = Path(args.out_json)
            out_p.parent.mkdir(parents=True, exist_ok=True)
            out_p.write_text(json.dumps(redacted, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        emit(redacted)
        return final_rc

    if not bot_exe.is_file():
        errors.append(f"ddcoop_bot.exe not found at {bot_exe}")
        return write_result(1)
    if replay_clip and not Path(replay_clip).is_file():
        errors.append(f"--replay-clip file not found: {replay_clip}")
        return write_result(2)

    pre_saves = run_check_saves(game)
    summary["pre_saves"] = pre_saves
    if not pre_saves["ok"]:
        errors.append(f"Pre-launch save verification failed: {pre_saves['output']}")
        return write_result(1)

    enabled_path, cmd_path = harness_paths(game)
    st_path = status_file_path(game)
    tmp_dir = Path(tempfile.mkdtemp(prefix=f"ddcoop_mirror_{game}_"))
    mirror_bot: dict[str, Any] | None = None
    cfg_path: Path | None = None
    cfg_bak_path: Path | None = None
    cfg_orig_bytes: bytes | None = None
    dd1_flags_path: Path | None = None
    dd1_flags_existed = False
    dd1_flags_orig_bytes: bytes | None = None
    exit_code = 1
    inworld_loaded = False

    class _EarlyExit(Exception):
        pass

    def finish(rc: int) -> int:
        nonlocal exit_code
        exit_code = rc
        raise _EarlyExit()

    try:
        enabled_path.parent.mkdir(parents=True, exist_ok=True)
        cmd_path.unlink(missing_ok=True)
        st_path.unlink(missing_ok=True)
        enabled_path.write_text("enabled\n", encoding="utf-8")

        if enable_dd1_flags:
            if game == "dd1":
                dd1_flags_path, dd1_flags_existed, dd1_flags_orig_bytes = _enable_dd1_flags_temp(cfg, summary)
            else:
                summary["dd1_flags_skipped"] = "only_applies_to_dd1"

        cfg_path, cfg_bak_path, cfg_orig_bytes = _prepare_game_temp_config(game, cfg, summary)

        # 1. Launch game muted on secondary 60 Hz monitor (LG HDR 4K (-3840, 0))
        win = _launch_via_steam_wait_window(cfg, timeout_sec=120.0)
        if win is None:
            errors.append(f"Timed out waiting for {cfg.name} window after 120s")
            return finish(1)
        summary["launch"] = {"pid": win.pid, "hwnd": win.hwnd, "title": win.title, "rect": win.rect}
        _place_and_mute_launched_game(game, cfg, win, summary)

        ok_init, init_status = poll_status_until(
            game,
            120.0,
            lambda d: d.get("verified") is True and d.get("hooksArmed") is True,
            interval_sec=1.0,
        )
        summary["initial_status"] = init_status
        _refresh_place_and_mute(game, cfg, win, summary)
        if not ok_init:
            errors.append(f"Plugin did not report verified==true && hooksArmed==true within 120s: {init_status}")
            return finish(1)

        send_cmd_and_wait_consumed(
            game,
            f'verify_backup "{cfg.manifest}" "{cfg.save_dir}"',
            timeout_sec=10.0,
        )
        ok_bkp, backup_verify_status = poll_status_until(
            game,
            20.0,
            lambda d: d.get("backupVerifiedReal") is True,
            interval_sec=0.5,
        )
        summary["backup_verify_status"] = backup_verify_status
        if not ok_bkp:
            errors.append(
                f"verify_backup did not confirm backupVerifiedReal==true within 20s: {backup_verify_status}"
            )
            return finish(1)

        if game == "dd2":
            ok_title, title_status = poll_status_until(
                game,
                90.0,
                lambda d: d.get("titleMenu") is True or d.get("inGame") is True,
                interval_sec=0.5,
            )
            summary["title_menu_status"] = title_status
            if not ok_title:
                errors.append(f"dd2 did not reach titleMenu before host_udp within 90s: {title_status}")
                return finish(1)
            send_cmd_and_wait_consumed(
                game,
                f'verify_backup "{cfg.manifest}" "{cfg.save_dir}"',
                timeout_sec=10.0,
            )
            ok_bkp2, backup_verify2 = poll_status_until(
                game,
                20.0,
                lambda d: d.get("backupVerifiedReal") is True,
                interval_sec=0.5,
            )
            summary["backup_verify_pre_host_status"] = backup_verify2
            if not ok_bkp2:
                errors.append(f"pre-host verify_backup failed at titleMenu: {backup_verify2}")
                return finish(1)

        send_cmd_and_wait_consumed(game, "test_gates", timeout_sec=10.0)
        ok_gates, gates_status = poll_status_until(
            game,
            15.0,
            lambda d: d.get("hooksArmed") is True,
            interval_sec=0.5,
        )
        summary["test_gates_status"] = gates_status
        if not ok_gates:
            errors.append(f"test_gates did not confirm hooksArmed==true: {gates_status}")
            return finish(1)

        if game == "dd2":
            send_cmd_and_wait_consumed(game, f"host_udp {port}", timeout_sec=10.0)
            ok_host, host_status = poll_status_until(
                game,
                25.0,
                lambda d: (
                    d.get("state") == "Active"
                    and d.get("riftUploadsBlocked") is True
                    and d.get("saveMode") == "CoopIndividualSanitized"
                ),
                interval_sec=0.5,
            )
            summary["host_status"] = host_status
            if not ok_host:
                errors.append(f"host_udp {port} did not reach Active/blocked/sanitized state: {host_status}")
                return finish(1)

        # 2. Enter live world
        ok_inworld, inworld_status = _enter_world_via_title_menu(game, win, summary, errors, tmp_dir)
        summary["inworld_status"] = inworld_status
        inworld_loaded = ok_inworld
        summary["inworld_loaded"] = inworld_loaded
        if not ok_inworld:
            return finish(1)

        if game != "dd2":
            send_cmd_and_wait_consumed(game, f"host_udp {port}", timeout_sec=10.0)
            ok_host, host_status = poll_status_until(
                game,
                25.0,
                lambda d: (
                    d.get("state") == "Active"
                    and d.get("riftUploadsBlocked") is True
                    and d.get("saveMode") == "CoopIndividualSanitized"
                ),
                interval_sec=0.5,
            )
            summary["host_status"] = host_status
            if not ok_host:
                errors.append(f"host_udp {port} did not reach Active/blocked/sanitized state: {host_status}")
                return finish(1)

        # 3. Spawn mirror_trail bot and wait for P2 mirror join + real profile echo
        mirror_bot = _spawn_mirror_trail_bot(
            bot_exe,
            game,
            port,
            tmp_dir,
            trail_delay_ms=trail_delay_ms,
            lateral_offset=lateral_offset,
            record_clip=record_clip,
            replay_clip=replay_clip,
            combat_mirror=combat_mirror,
            duration_ms=240000,
        )
        if not _wait_bot_ready(mirror_bot, timeout_sec=10.0):
            errors.append("mirror_trail bot failed to bind and write ready file")
            return finish(1)

        ok_join, join_status = poll_status_until(
            game,
            25.0,
            lambda d: int(d.get("activeHumanCount", 0)) >= 2,
            interval_sec=0.4,
        )
        summary["join_status"] = join_status
        if not ok_join:
            errors.append(f"Live game activeHumanCount did not reach 2 after mirror_trail join: {join_status}")
            return finish(1)

        # Wait for bot to echo P1's genuine CharacterProfileMsg
        bot_echo_status: dict[str, Any] | None = None
        echo_deadline = time.monotonic() + 15.0
        while time.monotonic() < echo_deadline:
            if mirror_bot["status_file"].is_file():
                try:
                    st_data = json.loads(mirror_bot["status_file"].read_text(encoding="utf-8"))
                    bot_echo_status = st_data
                    if st_data.get("mirrorProfileSent") is True and int(st_data.get("mirroredSnapshotsSent", 0)) > 0:
                        break
                except (OSError, json.JSONDecodeError):
                    pass
            if mirror_bot["proc"].poll() is not None:
                break
            time.sleep(0.25)
        summary["bot_echo_status"] = bot_echo_status

        ok_puppet, puppet_status = poll_status_until(
            game,
            10.0,
            lambda d: (
                int(d.get("activeHumanCount", 0)) >= 2
                and int(d.get("profilesApplied", 0)) >= 1
                and int(d.get("liveTransformWrites", 0)) > 0
            ),
            interval_sec=0.4,
        )
        summary["pre_macro_status"] = puppet_status
        if not ok_puppet:
            errors.append(f"Mirror puppet binding / profile apply did not settle cleanly: {puppet_status}")

        # 4. Run repeatable locomotion + action macro with strict focus guard
        cur_win = find_game_window(find_pids_by_exe(cfg.exe_name)) or win
        ensure_target_foreground(cur_win.hwnd, settle_sec=0.1)

        burst_frames: list[dict[str, Any]] = []
        burst_meta: dict[str, Any] | None = None

        def _capture_phase(tag: str, count: int = 2, interval_ms: int = 250) -> None:
            nonlocal burst_meta
            if burst_dir is None:
                return
            res = burst_capture_window(
                cfg,
                burst_dir,
                count=count,
                interval_ms=interval_ms,
                max_width=1280,
                require_secondary=True,
                start_index=len(burst_frames) + 1,
                tag=tag,
            )
            if burst_meta is None:
                burst_meta = dict(res)
            burst_frames.extend(res.get("frames", []))

        # Step 4a: Idle baseline
        time.sleep(1.0)
        summary["macro_steps"].append({"step": "idle", "duration_ms": 1000, "ok": True})

        # Step 4b: Walk forward
        hold_inputs(["w"], 1200, cur_win.hwnd)
        summary["macro_steps"].append({"step": "walk_forward", "keys": ["w"], "duration_ms": 1200, "ok": True})
        _capture_phase("walk", count=2, interval_ms=200)

        # Step 4c: Jog / Sprint
        hold_inputs(["w", "shift"], 1500, cur_win.hwnd)
        summary["macro_steps"].append({"step": "sprint", "keys": ["w", "shift"], "duration_ms": 1500, "ok": True})
        _capture_phase("sprint", count=2, interval_ms=200)

        # Step 4d: Turn + walk
        send_mouse_move_relative(360, 0, cur_win.hwnd, steps=12, step_delay_ms=12)
        summary["macro_steps"].append({"step": "turn", "dx": 360, "dy": 0, "steps": 12, "ok": True})
        hold_inputs(["w"], 900, cur_win.hwnd)
        summary["macro_steps"].append({"step": "walk_after_turn", "keys": ["w"], "duration_ms": 900, "ok": True})

        # Step 4e: Draw weapon / attack
        send_key_scancode(KEY_MAP["f"], 120, cur_win.hwnd)
        time.sleep(0.25)
        hold_inputs(["lmb"], 180, cur_win.hwnd)
        time.sleep(0.30)
        hold_inputs(["lmb"], 180, cur_win.hwnd)
        summary["macro_steps"].append({"step": "draw_and_attack", "actions": ["f", "lmb", "lmb"], "ok": True})
        _capture_phase("attack", count=2, interval_ms=250)

        # Step 4f: Wait for delayed mirror to finish locomotion & attack, capture final pair
        if burst_dir is not None:
            time.sleep(max(0.5, trail_delay_ms / 1000.0))
            _capture_phase("trail", count=2, interval_ms=300)
            burst_res = dict(burst_meta or {})
            burst_res["count"] = len(burst_frames)
            burst_res["frames"] = burst_frames
            summary["burst_capture"] = burst_res
            if burst_frames and max(float(f.get("mean_luma", 0.0)) for f in burst_frames) < 0.5:
                errors.append("burst_capture returned all-black frames (max mean_luma < 0.5)")
        else:
            time.sleep(max(0.8, trail_delay_ms / 1000.0 + 0.3))

        # 5. Extract all animation, appearance, nameplate, and combat telemetry
        final_status, _ = wait_for_status(game, 10.0, None)
        summary["final_status"] = final_status
        summary["mirror_telemetry"] = _extract_mirror_telemetry(final_status)
        if final_status and final_status.get("errors"):
            errors.append(f"final_status reported errors: {final_status.get('errors')}")

        # 6. Stop mirror_trail bot and collect result
        _stop_bot_and_wait(mirror_bot, errors, timeout_sec=10.0)
        _collect_bot_results([mirror_bot], summary, errors, require_host_anchor=inworld_loaded)
        if summary["bot_results"]:
            bot_res = summary["bot_results"][0].get("result") or {}
            if bot_res.get("p1ProfileReceived") is not True:
                errors.append("mirror_trail bot did not receive P1 CharacterProfileMsg")
            if bot_res.get("mirrorProfileSent") is not True:
                errors.append("mirror_trail bot did not send mirrored CharacterProfileMsg")
            if int(bot_res.get("mirroredSnapshotsSent", 0)) <= 0:
                errors.append("mirror_trail bot sent 0 mirrored ActorSnapshotMsg packets")

        if record_clip:
            clip_p = Path(record_clip)
            if not clip_p.is_file():
                errors.append(f"--record-clip file was not written: {clip_p}")
            else:
                try:
                    clip_data = json.loads(clip_p.read_text(encoding="utf-8"))
                    summary["recorded_clip_summary"] = {
                        "path": str(clip_p),
                        "actor_frames": len(clip_data.get("actorFrames", [])),
                        "enemy_frames": len(clip_data.get("enemyFrames", [])),
                        "has_profile": clip_data.get("profile") is not None,
                    }
                except Exception as exc:
                    errors.append(f"--record-clip JSON invalid: {exc}")

        # 7. Stop co-op cleanly
        send_cmd_and_wait_consumed(game, "stop_coop", timeout_sec=10.0)
        ok_stop, stop_status = poll_status_until(
            game,
            20.0,
            lambda d: (
                d.get("state") == "Solo"
                and d.get("riftUploadsBlocked") is False
                and (not inworld_loaded or d.get("mainPawnParkedLive") is False)
            ),
            interval_sec=0.4,
        )
        summary["stop_coop_status"] = stop_status
        if not ok_stop:
            errors.append(f"stop_coop did not restore state==Solo && riftUploadsBlocked==false: {stop_status}")
        if stop_status is not None:
            _assert_clean_stop_status(stop_status, errors)

        # 8. Close game cleanly unless --keep-open
        if args.keep_open:
            summary["close"] = {"skipped": True, "reason": "--keep-open"}
        else:
            close_info = close_game_cleanly(game, grace_sec=25.0)
            summary["close"] = close_info
            if not close_info.get("closed"):
                errors.append(f"Game did not close cleanly: {close_info}")
            elif close_info.get("method") == "taskkill":
                errors.append(f"Game required taskkill instead of clean in-process quit: {close_info}")

        exit_code = 0 if len(errors) == 0 else 1
    except _EarlyExit:
        pass
    except Exception as exc:
        errors.append(f"Unhandled live-mirror-test exception: {exc}")
        exit_code = 1
    finally:
        if mirror_bot is not None:
            _terminate_lingering_bots([mirror_bot])
        try:
            if summary.get("launch") and not args.keep_open and find_pids_by_exe(cfg.exe_name):
                cleanup_close = close_game_cleanly(game, grace_sec=25.0)
                summary.setdefault("close", cleanup_close)
        except Exception as exc:
            errors.append(f"Cleanup close failed: {exc}")
        finally:
            _restore_ini_config(
                cfg_path, cfg_bak_path, cfg_orig_bytes, game, summary, errors
            )
            _restore_dd1_flags(
                dd1_flags_path, dd1_flags_existed, dd1_flags_orig_bytes, summary, errors
            )
        if not args.keep_open and not find_pids_by_exe(cfg.exe_name):
            enabled_path.unlink(missing_ok=True)
            cmd_path.unlink(missing_ok=True)
            pre_restore_saves = run_check_saves(game)
            if not pre_restore_saves["ok"]:
                restore_res = run_restore_saves(game)
                summary["save_restore"] = restore_res
                if not restore_res["ok"]:
                    errors.append(f"Save restore failed: {restore_res}")
                post_saves = run_check_saves(game)
            else:
                post_saves = pre_restore_saves
            summary["post_saves"] = post_saves
            if not post_saves["ok"] or "0 mismatches, ALL VERIFIED" not in post_saves["output"]:
                errors.append(f"Post-exit save verification failed: {post_saves}")
        elif not args.keep_open:
            errors.append(f"Post-exit save verification skipped: {cfg.exe_name} is still running")
        shutil.rmtree(tmp_dir, ignore_errors=True)
    return write_result(exit_code)


# ---------------------------------------------------------------------------
# CLI parser
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description="Live-game automation harness for DD1/DD2.")
    sub = parser.add_subparsers(dest="command", required=True)

    p_launch = sub.add_parser("launch", help="Launch DD1 or DD2 and wait for window.")
    p_launch.add_argument("--game", choices=("dd1", "dd2"), required=True)
    launch_mode = p_launch.add_mutually_exclusive_group()
    launch_mode.add_argument("--steam-url", action="store_true", help="Launch via steam://rungameid (default).")
    launch_mode.add_argument("--direct", action="store_true", help="Launch game exe directly.")
    p_launch.add_argument("--wait-window-sec", type=float, default=120.0)
    p_launch.set_defaults(func=cmd_launch)

    p_status = sub.add_parser("status", help="Inspect running process and window state.")
    p_status.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_status.set_defaults(func=cmd_status)

    p_shot = sub.add_parser("screenshot", help="Focus game window and save PNG screenshot.")
    p_shot.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_shot.add_argument("--out", required=True)
    p_shot.set_defaults(func=cmd_screenshot)

    p_key = sub.add_parser("send-key", help="Send Win32 SendInput hardware scancode key.")
    p_key.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_key.add_argument("--key", required=True)
    p_key.add_argument("--hold-ms", type=int, default=120)
    p_key.add_argument("--repeat", type=int, default=1)
    p_key.add_argument("--delay-ms", type=int, default=400)
    p_key.set_defaults(func=cmd_send_key)

    p_combo = sub.add_parser("send-combo", help="Send Win32 SendInput key combo (e.g. alt+f4).")
    p_combo.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_combo.add_argument("--keys", required=True)
    p_combo.add_argument("--hold-ms", type=int, default=120)
    p_combo.set_defaults(func=cmd_send_combo)

    p_click = sub.add_parser("send-click", help="Send Win32 SendInput mouse click at relative coords.")
    p_click.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_click.add_argument("--rx", type=float, required=True)
    p_click.add_argument("--ry", type=float, required=True)
    p_click.add_argument("--button", choices=("left", "right"), default="left")
    p_click.set_defaults(func=cmd_send_click)

    p_mm = sub.add_parser("move-mouse", help="Send relative Win32 MOUSEEVENTF_MOVE steps.")
    p_mm.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_mm.add_argument("--dx", type=int, required=True)
    p_mm.add_argument("--dy", type=int, required=True)
    p_mm.add_argument("--steps", type=int, default=8)
    p_mm.set_defaults(func=cmd_move_mouse)

    p_hk = sub.add_parser("hold-keys", help="Hold overlapping keys/mouse buttons (e.g. w+shift, lmb).")
    p_hk.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_hk.add_argument("--keys", required=True)
    p_hk.add_argument("--duration-ms", type=int, default=1500)
    p_hk.set_defaults(func=cmd_hold_keys)

    p_burst = sub.add_parser("burst-capture", help="Capture burst of timestamped resized JPEGs of game window.")
    p_burst.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_burst.add_argument("--out-dir", required=True)
    p_burst.add_argument("--count", type=int, default=8)
    p_burst.add_argument("--interval-ms", type=int, default=300)
    p_burst.add_argument("--max-width", type=int, default=1280)
    p_burst.set_defaults(func=cmd_burst_capture)

    p_wait = sub.add_parser("wait-file", help="Poll until a file exists (and optionally contains text).")
    p_wait.add_argument("--path", required=True)
    p_wait.add_argument("--timeout-sec", type=float, required=True)
    p_wait.add_argument("--contains", default=None)
    p_wait.set_defaults(func=cmd_wait_file)

    p_close = sub.add_parser("close", help="Close game via in-process harness quit, WM_CLOSE, or taskkill.")
    p_close.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_close.add_argument("--grace-sec", type=float, default=12.0)
    p_close.set_defaults(func=cmd_close)

    p_en = sub.add_parser("enable-harness", help="Enable opt-in in-process test harness command file.")
    p_en.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_en.set_defaults(func=cmd_enable_harness)

    p_dis = sub.add_parser("disable-harness", help="Disable opt-in in-process test harness command file.")
    p_dis.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_dis.set_defaults(func=cmd_disable_harness)

    p_cmd = sub.add_parser("send-cmd", help="Write a command atomically to the opt-in test harness command file.")
    p_cmd.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_cmd.add_argument("--cmd", required=True)
    p_cmd.set_defaults(func=cmd_send_cmd)

    p_ws = sub.add_parser("wait-status", help="Send 'status' command and wait for updated status JSON.")
    p_ws.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_ws.add_argument("--timeout-sec", type=float, default=20.0)
    p_ws.add_argument("--since-mtime", type=float, default=None)
    p_ws.set_defaults(func=cmd_wait_status)

    p_live = sub.add_parser("live-coop-test", help="Run full automated live-game co-op test with ddcoop_bot peers.")
    p_live.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_live.add_argument("--bots", type=int, default=3)
    p_live.add_argument("--port", type=int, default=47710)
    p_live.add_argument("--bot-exe", default=None)
    p_live.add_argument("--out-json", default=None)
    p_live.add_argument("--keep-open", action="store_true")
    p_live.set_defaults(func=cmd_live_coop_test)

    p_inworld = sub.add_parser(
        "live-inworld-test",
        help="Run automated live in-world co-op test (load_save, orbit, online-block, autosave, voice, save-restore).",
    )
    p_inworld.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_inworld.add_argument("--bots", type=int, default=3)
    p_inworld.add_argument("--port", type=int, default=47722)
    p_inworld.add_argument("--bot-scenario", choices=("friend_guest", "live_peer"), default="friend_guest")
    p_inworld.add_argument("--bot-exe", default=None)
    p_inworld.add_argument("--out-json", default=None)
    p_inworld.add_argument("--test-save", action="store_true")
    p_inworld.add_argument("--test-ai-resume", action="store_true")
    p_inworld.add_argument("--test-rental-dismiss", action="store_true")
    p_inworld.add_argument("--test-vanilla-reload", action="store_true")
    p_inworld.add_argument("--allow-unmodded-boot", action="store_true")
    p_inworld.add_argument("--keep-open", action="store_true")
    p_inworld.set_defaults(func=cmd_live_inworld_test)

    p_guest = sub.add_parser(
        "live-guest-test",
        help="Run automated live-guest co-op test against ddcoop_bot fake host (friend_host).",
    )
    p_guest.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_guest.add_argument("--port", type=int, default=47733)
    p_guest.add_argument("--sim-peers", type=int, default=0)
    p_guest.add_argument("--bot-exe", default=None)
    p_guest.add_argument("--out-json", default=None)
    p_guest.add_argument("--keep-open", action="store_true")
    p_guest.set_defaults(func=cmd_live_guest_test)

    p_mirror = sub.add_parser(
        "live-mirror-test",
        help="Run automated live mirror-trail co-op test with locomotion/combat macro and telemetry extraction.",
    )
    p_mirror.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_mirror.add_argument("--port", type=int, default=47722)
    p_mirror.add_argument("--trail-delay-ms", type=int, default=850)
    p_mirror.add_argument("--lateral-offset", type=float, default=0.0)
    p_mirror.add_argument("--burst-dir", default=None)
    p_mirror.add_argument("--record-clip", default=None)
    p_mirror.add_argument("--replay-clip", default=None)
    p_mirror.add_argument("--enable-dd1-flags", action="store_true")
    p_mirror.add_argument("--combat-mirror", action="store_true")
    p_mirror.add_argument("--bot-exe", default=None)
    p_mirror.add_argument("--keep-open", action="store_true")
    p_mirror.add_argument("--out-json", default=None)
    p_mirror.set_defaults(func=cmd_live_mirror_test)

    p_saves = sub.add_parser("check-saves", help="Verify saves against vanilla manifest.")
    p_saves.add_argument("--game", choices=("dd1", "dd2"), required=True)
    p_saves.set_defaults(func=cmd_check_saves)

    p_self = sub.add_parser("self-test", help="Run harness self-tests without launching games.")
    p_self.set_defaults(func=cmd_self_test)

    return parser


def main(argv: list[str] | None = None) -> int:
    enable_dpi_awareness()
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args))
    except Exception as exc:
        emit({"error": str(exc)})
        return 1


if __name__ == "__main__":
    sys.exit(main())
