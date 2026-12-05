#!/usr/bin/env python3
"""DS-ORCA MK3 (USB\\VID_0D8C&PID_0270&REV_0104) & generic UAC2 hardware recon and descriptor probe.

Supports:
  --self-test           Run unit tests on the UAC2 descriptor parser and topology validator.
  --list                Enumerate connected USB Audio devices and their porting compatibility.
  --vid ID              Target USB Vendor ID (hex or decimal, default: 0x0D8C).
  --pid ID              Target USB Product ID (hex or decimal, default: 0x0270).
  --check-compat        Run the UAC2 porting compatibility gate for --vid/--pid.
  --report PATH         Run live non-destructive USB/WASAPI/KS recon and write Markdown report.
  --drift-seconds N     Duration for simultaneous playback/capture clock drift test (default: 15).
  --winusb              Attempt direct WinUSB UAC2 class control transfers (e.g., inside VM).
"""

from __future__ import annotations

import argparse
import contextlib
import ctypes
from ctypes import wintypes
import dataclasses
import datetime
import struct
import sys
import time
import unittest
import uuid
import winreg
from typing import Any


TARGET_VID = 0x0D8C
TARGET_PID = 0x0270
TARGET_RATES = (44100, 48000, 88200, 96000, 176400, 192000)


class Uac2ParseError(ValueError):
    """Raised when a USB/UAC2 descriptor blob is malformed or truncated."""


@dataclasses.dataclass
class ParsedUac2Config:
    total_length: int
    num_interfaces: int
    ac_total_length: int = 0
    ac_bcd_adc: int = 0
    ac_category: int = 0
    iads: list[dict[str, int]] = dataclasses.field(default_factory=list)
    clock_sources: dict[int, dict[str, int]] = dataclasses.field(default_factory=dict)
    input_terminals: dict[int, dict[str, int]] = dataclasses.field(default_factory=dict)
    output_terminals: dict[int, dict[str, int]] = dataclasses.field(default_factory=dict)
    mixer_units: dict[int, dict[str, Any]] = dataclasses.field(default_factory=dict)
    feature_units: dict[int, dict[str, Any]] = dataclasses.field(default_factory=dict)
    interfaces: list[dict[str, Any]] = dataclasses.field(default_factory=list)
    endpoints: list[dict[str, Any]] = dataclasses.field(default_factory=list)
    as_formats: list[dict[str, Any]] = dataclasses.field(default_factory=list)


def parse_uac2_config_descriptor(data: bytes) -> ParsedUac2Config:
    """Parse a raw USB Configuration Descriptor into UAC2 topology and endpoints."""
    if len(data) < 9:
        raise Uac2ParseError(f"Configuration descriptor too short ({len(data)} bytes)")
    b_len, b_type, w_total, b_num_if = struct.unpack_from("<BBHB", data, 0)
    if b_len < 9 or b_type != 0x02:
        raise Uac2ParseError(f"Invalid configuration header (bLength={b_len}, bDescriptorType=0x{b_type:02X})")
    if w_total != len(data):
        raise Uac2ParseError(f"Configuration wTotalLength={w_total} != buffer len={len(data)}")

    cfg = ParsedUac2Config(total_length=w_total, num_interfaces=b_num_if)
    cur_if: dict[str, Any] | None = None
    offset = b_len

    while offset < len(data):
        d_len = data[offset]
        if d_len < 2:
            raise Uac2ParseError(f"Descriptor at offset {offset} has invalid bLength={d_len}")
        if offset + d_len > len(data):
            raise Uac2ParseError(f"Descriptor at offset {offset} (bLength={d_len}) exceeds buffer ({len(data)})")
        desc = data[offset : offset + d_len]
        d_type = desc[1]

        if d_type == 0x0B and d_len >= 8:
            cfg.iads.append(
                {
                    "first_if": desc[2],
                    "if_count": desc[3],
                    "class": desc[4],
                    "subclass": desc[5],
                    "protocol": desc[6],
                    "iFunction": desc[7],
                }
            )
        elif d_type == 0x04 and d_len >= 9:
            cur_if = {
                "if_num": desc[2],
                "alt": desc[3],
                "num_eps": desc[4],
                "class": desc[5],
                "subclass": desc[6],
                "protocol": desc[7],
                "iInterface": desc[8],
                "as_general": None,
                "format": None,
            }
            cfg.interfaces.append(cur_if)
        elif d_type == 0x05 and d_len >= 7:
            ep_addr, bm_attr, w_mps, b_interval = struct.unpack_from("<BBHB", desc, 2)
            cfg.endpoints.append(
                {
                    "if_num": cur_if["if_num"] if cur_if else -1,
                    "alt": cur_if["alt"] if cur_if else -1,
                    "address": ep_addr,
                    "bmAttributes": bm_attr,
                    "wMaxPacketSize": w_mps,
                    "bInterval": b_interval,
                }
            )
        elif d_type == 0x24 and d_len >= 3 and cur_if is not None:
            sub = desc[2]
            if cur_if["class"] == 0x01 and cur_if["subclass"] == 0x01:  # Audio Control
                if sub == 0x01 and d_len >= 9:
                    bcd_adc, cat, ac_tot, bm_ctrl = struct.unpack_from("<HBHB", desc, 3)
                    cfg.ac_bcd_adc = bcd_adc
                    cfg.ac_category = cat
                    cfg.ac_total_length = ac_tot
                elif sub == 0x0A and d_len >= 8:
                    clk_id, bm_attr, bm_ctrl, assoc_t, i_clk = struct.unpack_from("<BBBBB", desc, 3)
                    cfg.clock_sources[clk_id] = {
                        "id": clk_id,
                        "bmAttributes": bm_attr,
                        "bmControls": bm_ctrl,
                        "bAssocTerminal": assoc_t,
                        "iClockSource": i_clk,
                    }
                elif sub == 0x02 and d_len >= 17:
                    tid, ttype, assoc, csrc, nch, chcfg, ich, ctrl, iterm = struct.unpack_from("<BHBBBIBHB", desc, 3)
                    cfg.input_terminals[tid] = {
                        "id": tid,
                        "wTerminalType": ttype,
                        "bCSourceID": csrc,
                        "bNrChannels": nch,
                        "bmChannelConfig": chcfg,
                        "bmControls": ctrl,
                        "iTerminal": iterm,
                    }
                elif sub == 0x03 and d_len >= 12:
                    tid, ttype, assoc, src, csrc, ctrl, iterm = struct.unpack_from("<BHBBBHB", desc, 3)
                    cfg.output_terminals[tid] = {
                        "id": tid,
                        "wTerminalType": ttype,
                        "bSourceID": src,
                        "bCSourceID": csrc,
                        "bmControls": ctrl,
                        "iTerminal": iterm,
                    }
                elif sub == 0x04 and d_len >= 13:
                    uid = desc[3]
                    nr_in = desc[4]
                    if d_len < 5 + nr_in + 8:
                        raise Uac2ParseError(f"Mixer unit {uid} truncated")
                    sources = list(desc[5 : 5 + nr_in])
                    nch = desc[5 + nr_in]
                    chcfg = struct.unpack_from("<I", desc, 6 + nr_in)[0]
                    cfg.mixer_units[uid] = {
                        "id": uid,
                        "sources": sources,
                        "bNrChannels": nch,
                        "bmChannelConfig": chcfg,
                        "iMixer": desc[-1],
                    }
                elif sub == 0x06 and d_len >= 10:
                    uid = desc[3]
                    src = desc[4]
                    ctrl_bytes = desc[5:-1]
                    bma_controls = [
                        struct.unpack_from("<I", ctrl_bytes, i)[0]
                        for i in range(0, len(ctrl_bytes) - (len(ctrl_bytes) % 4), 4)
                    ]
                    cfg.feature_units[uid] = {
                        "id": uid,
                        "bSourceID": src,
                        "bmaControls": bma_controls,
                        "iFeature": desc[-1],
                    }
            elif cur_if["class"] == 0x01 and cur_if["subclass"] == 0x02:  # Audio Streaming
                if sub == 0x01 and d_len >= 16:
                    tlink, bm_ctrl, fmt_type, bm_fmts, nch, chcfg, ich = struct.unpack_from("<BBBIBIB", desc, 3)
                    cur_if["as_general"] = {
                        "bTerminalLink": tlink,
                        "bmControls": bm_ctrl,
                        "bFormatType": fmt_type,
                        "bmFormats": bm_fmts,
                        "bNrChannels": nch,
                        "bmChannelConfig": chcfg,
                    }
                elif sub == 0x02 and d_len >= 6:
                    fmt_type, subslot, bitres = struct.unpack_from("<BBB", desc, 3)
                    fmt_info = {
                        "if_num": cur_if["if_num"],
                        "alt": cur_if["alt"],
                        "bFormatType": fmt_type,
                        "bSubslotSize": subslot,
                        "bBitResolution": bitres,
                    }
                    cur_if["format"] = fmt_info
                    cfg.as_formats.append(fmt_info)

        offset += d_len

    return cfg


def validate_ds_orca_topology(cfg: ParsedUac2Config) -> list[str]:
    """Verify DS-ORCA MK3 hardware topology invariants against parsed descriptors."""
    errors: list[str] = []
    if cfg.ac_bcd_adc != 0x0200:
        errors.append(f"Expected AC bcdADC=0x0200, got 0x{cfg.ac_bcd_adc:04X}")

    if_nums = {i["if_num"] for i in cfg.interfaces}
    for expected_if in (0, 1, 2, 3):
        if expected_if not in if_nums:
            errors.append(f"Missing interface IF {expected_if}")

    cs_d = cfg.clock_sources.get(0x0D)
    if not cs_d or cs_d["bmAttributes"] != 0x07 or cs_d["bmControls"] != 0x07:
        errors.append(f"CS 0x0D mismatch: {cs_d}")

    cs_f = cfg.clock_sources.get(0x0F)
    if not cs_f or cs_f["bmAttributes"] != 0x03 or cs_f["bmControls"] != 0x07:
        errors.append(f"CS 0x0F mismatch: {cs_f}")

    for fu_id, expected_src in ((0x09, 0x12), (0x0B, 0x03), (0x11, 0x03)):
        fu = cfg.feature_units.get(fu_id)
        if not fu or fu["bSourceID"] != expected_src:
            errors.append(f"FU 0x{fu_id:02X} mismatch: {fu}")

    mx = cfg.mixer_units.get(0x12)
    if not mx or mx["sources"] != [0x01, 0x11]:
        errors.append(f"MIXER 0x12 mismatch: {mx}")

    def find_ep(if_num: int, alt: int, addr: int) -> dict[str, Any] | None:
        for ep in cfg.endpoints:
            if ep["if_num"] == if_num and ep["alt"] == alt and ep["address"] == addr:
                return ep
        return None

    def find_fmt(if_num: int, alt: int) -> dict[str, Any] | None:
        for f in cfg.as_formats:
            if f["if_num"] == if_num and f["alt"] == alt:
                return f
        return None

    ep_8f = find_ep(0, 0, 0x8F)
    if not ep_8f or ep_8f["bmAttributes"] != 0x03 or ep_8f["wMaxPacketSize"] != 6:
        errors.append(f"EP 0x8F mismatch: {ep_8f}")

    for alt, expected_mps, expected_subslot, expected_bits in ((1, 104, 2, 16), (2, 156, 3, 24)):
        ep_03 = find_ep(1, alt, 0x03)
        fmt_1 = find_fmt(1, alt)
        if not ep_03 or ep_03["bmAttributes"] != 0x0D or ep_03["wMaxPacketSize"] != expected_mps:
            errors.append(f"EP 0x03 Alt {alt} mismatch: {ep_03}")
        if not fmt_1 or fmt_1["bSubslotSize"] != expected_subslot or fmt_1["bBitResolution"] != expected_bits:
            errors.append(f"IF 1 Alt {alt} format mismatch: {fmt_1}")

        ep_81 = find_ep(2, alt, 0x81)
        fmt_2 = find_fmt(2, alt)
        if not ep_81 or ep_81["bmAttributes"] != 0x05 or ep_81["wMaxPacketSize"] != expected_mps:
            errors.append(f"EP 0x81 Alt {alt} mismatch: {ep_81}")
        if not fmt_2 or fmt_2["bSubslotSize"] != expected_subslot or fmt_2["bBitResolution"] != expected_bits:
            errors.append(f"IF 2 Alt {alt} format mismatch: {fmt_2}")

    ep_84 = find_ep(3, 0, 0x84)
    if not ep_84 or ep_84["bmAttributes"] != 0x03 or ep_84["wMaxPacketSize"] != 16:
        errors.append(f"EP 0x84 mismatch: {ep_84}")

    return errors


def parse_usb_id(raw: str) -> int:
    """Parse a USB VID/PID from hex (0x..., a-f, or 4 hex digits) or decimal into 0..0xFFFF."""
    s = raw.strip()
    if not s:
        raise argparse.ArgumentTypeError("USB ID must not be empty")
    is_four_hex = len(s) == 4 and all(c in "0123456789abcdefABCDEF" for c in s)
    has_hex_chars = s.lower().startswith("0x") or any(c in "abcdefABCDEF" for c in s)
    base = 16 if (has_hex_chars or is_four_hex) else 10
    try:
        val = int(s, base)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"Invalid USB ID {raw!r}: {exc}") from exc
    if not (0 <= val <= 0xFFFF):
        raise argparse.ArgumentTypeError(f"USB ID {raw!r} out of range 0x0000..0xFFFF")
    return val


_ISOC_SYNC_MAP = {0: "None", 1: "Asynchronous", 2: "Adaptive", 3: "Synchronous"}


def classify_porting_compatibility(cfg: ParsedUac2Config, speed: str) -> dict[str, Any]:
    """Evaluate whether a parsed USB Audio configuration matches this driver's UAC2 porting envelope."""
    reasons: list[str] = []
    if speed != "HighSpeed":
        reasons.append(f"Expected USB HighSpeed, got {speed}")
    if cfg.ac_bcd_adc != 0x0200:
        reasons.append(f"Expected UAC 2.0 (bcdADC=0x0200), got 0x{cfg.ac_bcd_adc:04X}")

    playback_channels = 0
    capture_channels = 0
    out_sync_types: list[str] = []
    has_feedback_ep = False
    has_playback_ep = False
    has_capture_ep = False
    missing_pb_as_general = False
    missing_cap_as_general = False

    for iface in cfg.interfaces:
        if iface["class"] != 0x01 or iface["subclass"] != 0x02 or iface["alt"] <= 0:
            continue
        if_num, alt = iface["if_num"], iface["alt"]
        as_gen = iface.get("as_general")
        nch = as_gen["bNrChannels"] if as_gen else 0
        isoch_eps = [
            ep for ep in cfg.endpoints
            if ep["if_num"] == if_num and ep["alt"] == alt and (ep["bmAttributes"] & 0x03) == 0x01
        ]
        iface_has_out = any((ep["address"] & 0x80) == 0 for ep in isoch_eps)
        for ep in isoch_eps:
            addr = ep["address"]
            bm_attr = ep["bmAttributes"]
            if (addr & 0x80) == 0:
                has_playback_ep = True
                out_sync_types.append(_ISOC_SYNC_MAP[(bm_attr >> 2) & 0x03])
                if as_gen is None or nch == 0:
                    missing_pb_as_general = True
                playback_channels = max(playback_channels, nch)
            else:
                usage = bm_attr & 0x30
                if usage == 0x10 and iface_has_out:
                    has_feedback_ep = True
                elif usage == 0x00:
                    has_capture_ep = True
                    if as_gen is None or nch == 0:
                        missing_cap_as_general = True
                    capture_channels = max(capture_channels, nch)

    if not out_sync_types:
        out_sync_type = "None"
    elif len(set(out_sync_types)) == 1:
        out_sync_type = out_sync_types[0]
    else:
        out_sync_type = next((s for s in out_sync_types if s != "Synchronous"), out_sync_types[0])

    if has_playback_ep and missing_pb_as_general:
        reasons.append("Playback streaming interface missing AS_GENERAL channel descriptor")
    if has_capture_ep and missing_cap_as_general:
        reasons.append("Capture streaming interface missing AS_GENERAL channel descriptor")
    if not has_playback_ep:
        reasons.append("Missing UAC2 playback isochronous OUT endpoint")
    elif out_sync_type != "Synchronous":
        reasons.append(
            f"Playback OUT endpoint synchronization is {out_sync_type} (expected Synchronous)"
        )
    if has_feedback_ep:
        reasons.append("Playback interface exposes an explicit feedback IN endpoint (unsupported)")
    if not has_capture_ep:
        reasons.append("Missing UAC2 capture isochronous IN endpoint")

    if reasons:
        verdict = "incompatible"
    elif playback_channels > 2 or capture_channels > 2:
        verdict = "compatible_extra_channels"
    else:
        verdict = "compatible_same"

    return {
        "verdict": verdict,
        "reasons": reasons,
        "speed": speed,
        "ac_bcd_adc": cfg.ac_bcd_adc,
        "playback_channels": playback_channels,
        "capture_channels": capture_channels,
        "out_sync_type": out_sync_type,
        "has_feedback_ep": has_feedback_ep,
    }


# ---------------------------------------------------------------------------
# Windows ctypes SetupAPI + USB Hub IOCTL recon
# ---------------------------------------------------------------------------

class GUID(ctypes.Structure):
    _fields_ = [
        ("Data1", wintypes.DWORD),
        ("Data2", wintypes.WORD),
        ("Data3", wintypes.WORD),
        ("Data4", ctypes.c_ubyte * 8),
    ]

    @classmethod
    def from_str(cls, s: str) -> "GUID":
        u = uuid.UUID(s)
        d4 = (ctypes.c_ubyte * 8)(*u.bytes[8:])
        return cls(u.time_low, u.time_mid, u.time_hi_version, d4)

    def to_str(self) -> str:
        b = struct.pack(">IHH", self.Data1, self.Data2, self.Data3) + bytes(self.Data4)
        return str(uuid.UUID(bytes=b)).upper()


GUID_DEVINTERFACE_USB_HUB = GUID.from_str("{f18a0e88-c30c-11d0-8815-00a0c906bed8}")
GUID_KSCATEGORY_AUDIO = GUID.from_str("{6994AD04-93EF-11D0-A3CC-00A0C9223196}")
GUID_KSCATEGORY_RENDER = GUID.from_str("{65E8773E-8F56-11D0-A3B9-00A0C9223196}")
GUID_KSCATEGORY_CAPTURE = GUID.from_str("{65E8773D-8F56-11D0-A3B9-00A0C9223196}")
GUID_WINUSB_DEV = GUID.from_str("{A5DCBF10-6530-11D2-901F-00C04FB951ED}")

DIGCF_PRESENT = 0x00000002
DIGCF_ALLCLASSES = 0x00000004
DIGCF_DEVICEINTERFACE = 0x00000010
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value
GENERIC_READ = 0x80000000
GENERIC_WRITE = 0x40000000
FILE_SHARE_READ = 0x00000001
FILE_SHARE_WRITE = 0x00000002
OPEN_EXISTING = 3

IOCTL_USB_GET_NODE_INFORMATION = 0x00220408
IOCTL_USB_GET_DESCRIPTOR_FROM_NODE_CONNECTION = 0x00220410
IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX = 0x00220448
IOCTL_KS_PROPERTY = 0x002F0003


class SP_DEVINFO_DATA(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.DWORD),
        ("ClassGuid", GUID),
        ("DevInst", wintypes.DWORD),
        ("Reserved", ctypes.c_size_t),
    ]


class SP_DEVICE_INTERFACE_DATA(ctypes.Structure):
    _fields_ = [
        ("cbSize", wintypes.DWORD),
        ("InterfaceClassGuid", GUID),
        ("Flags", wintypes.DWORD),
        ("Reserved", ctypes.c_size_t),
    ]


class USB_DEVICE_DESCRIPTOR(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("bLength", ctypes.c_uint8),
        ("bDescriptorType", ctypes.c_uint8),
        ("bcdUSB", ctypes.c_uint16),
        ("bDeviceClass", ctypes.c_uint8),
        ("bDeviceSubClass", ctypes.c_uint8),
        ("bDeviceProtocol", ctypes.c_uint8),
        ("bMaxPacketSize0", ctypes.c_uint8),
        ("idVendor", ctypes.c_uint16),
        ("idProduct", ctypes.c_uint16),
        ("bcdDevice", ctypes.c_uint16),
        ("iManufacturer", ctypes.c_uint8),
        ("iProduct", ctypes.c_uint8),
        ("iSerialNumber", ctypes.c_uint8),
        ("bNumConfigurations", ctypes.c_uint8),
    ]


class USB_NODE_INFORMATION(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("NodeType", ctypes.c_uint32),
        ("HubDescriptor", ctypes.c_ubyte * 71),
        ("HubIsBusPowered", ctypes.c_uint8),
    ]


class USB_NODE_CONNECTION_INFORMATION_EX_HDR(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("ConnectionIndex", ctypes.c_uint32),
        ("DeviceDescriptor", USB_DEVICE_DESCRIPTOR),
        ("CurrentConfigurationValue", ctypes.c_uint8),
        ("Speed", ctypes.c_uint8),
        ("DeviceIsHub", ctypes.c_uint8),
        ("DeviceAddress", ctypes.c_uint16),
        ("NumberOfOpenPipes", ctypes.c_uint32),
        ("ConnectionStatus", ctypes.c_uint32),
    ]


class USB_SETUP_PACKET_PACKED(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("bmRequest", ctypes.c_uint8),
        ("bRequest", ctypes.c_uint8),
        ("wValue", ctypes.c_uint16),
        ("wIndex", ctypes.c_uint16),
        ("wLength", ctypes.c_uint16),
    ]


class USB_DESCRIPTOR_REQUEST_HDR(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("ConnectionIndex", ctypes.c_uint32),
        ("SetupPacket", USB_SETUP_PACKET_PACKED),
    ]


def _setup_win32_apis() -> tuple[Any, Any]:
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    setupapi = ctypes.WinDLL("setupapi", use_last_error=True)

    k32.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
        wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
    ]
    k32.CreateFileW.restype = wintypes.HANDLE
    k32.DeviceIoControl.argtypes = [
        wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
        ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
    ]
    k32.DeviceIoControl.restype = wintypes.BOOL
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    k32.CloseHandle.restype = wintypes.BOOL

    setupapi.SetupDiGetClassDevsW.argtypes = [ctypes.POINTER(GUID), wintypes.LPCWSTR, wintypes.HWND, wintypes.DWORD]
    setupapi.SetupDiGetClassDevsW.restype = ctypes.c_void_p
    setupapi.SetupDiEnumDeviceInterfaces.argtypes = [
        ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(GUID), wintypes.DWORD, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA),
    ]
    setupapi.SetupDiEnumDeviceInterfaces.restype = wintypes.BOOL
    setupapi.SetupDiGetDeviceInterfaceDetailW.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(SP_DEVICE_INTERFACE_DATA), ctypes.c_void_p,
        wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(SP_DEVINFO_DATA),
    ]
    setupapi.SetupDiGetDeviceInterfaceDetailW.restype = wintypes.BOOL
    setupapi.SetupDiGetDeviceInstanceIdW.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(SP_DEVINFO_DATA), wintypes.LPWSTR,
        wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
    ]
    setupapi.SetupDiGetDeviceInstanceIdW.restype = wintypes.BOOL
    setupapi.SetupDiDestroyDeviceInfoList.argtypes = [ctypes.c_void_p]
    setupapi.SetupDiDestroyDeviceInfoList.restype = wintypes.BOOL
    return k32, setupapi


def enum_device_interfaces(guid: GUID) -> list[tuple[str, str]]:
    """Return list of (device_path, instance_id) for present interfaces matching guid."""
    _, setupapi = _setup_win32_apis()
    hdev = setupapi.SetupDiGetClassDevsW(ctypes.byref(guid), None, None, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE)
    if hdev == INVALID_HANDLE_VALUE or not hdev:
        return []
    results: list[tuple[str, str]] = []
    try:
        idx = 0
        while True:
            if_data = SP_DEVICE_INTERFACE_DATA()
            if_data.cbSize = ctypes.sizeof(SP_DEVICE_INTERFACE_DATA)
            if not setupapi.SetupDiEnumDeviceInterfaces(hdev, None, ctypes.byref(guid), idx, ctypes.byref(if_data)):
                break
            idx += 1
            req_size = wintypes.DWORD(0)
            setupapi.SetupDiGetDeviceInterfaceDetailW(hdev, ctypes.byref(if_data), None, 0, ctypes.byref(req_size), None)
            if req_size.value == 0:
                continue
            buf = ctypes.create_string_buffer(req_size.value)
            cb_detail = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6
            ctypes.memmove(buf, ctypes.byref(wintypes.DWORD(cb_detail)), 4)
            dev_info = SP_DEVINFO_DATA()
            dev_info.cbSize = ctypes.sizeof(SP_DEVINFO_DATA)
            if not setupapi.SetupDiGetDeviceInterfaceDetailW(
                hdev, ctypes.byref(if_data), buf, req_size.value, None, ctypes.byref(dev_info)
            ):
                continue
            path = ctypes.wstring_at(ctypes.addressof(buf) + 4)
            id_buf = ctypes.create_unicode_buffer(512)
            inst_id = ""
            if setupapi.SetupDiGetDeviceInstanceIdW(hdev, ctypes.byref(dev_info), id_buf, 512, None):
                inst_id = id_buf.value
            results.append((path, inst_id))
    finally:
        setupapi.SetupDiDestroyDeviceInfoList(hdev)
    return results


def _lookup_registry_interface_guids(vid: int = TARGET_VID, pid: int = TARGET_PID) -> list[str]:
    """Scan HKLM\\SYSTEM\\CurrentControlSet\\Enum\\USB for DeviceInterfaceGUIDs on VID/PID (incl. MI_00)."""
    guids: list[str] = []
    seen: set[str] = set()
    usb_root = r"SYSTEM\CurrentControlSet\Enum\USB"
    prefix = f"VID_{vid:04X}&PID_{pid:04X}"
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, usb_root) as h_usb:
            i = 0
            while True:
                try:
                    sub_name = winreg.EnumKey(h_usb, i)
                except OSError:
                    break
                i += 1
                if prefix not in sub_name.upper():
                    continue
                with winreg.OpenKey(h_usb, sub_name) as h_dev:
                    j = 0
                    while True:
                        try:
                            inst_name = winreg.EnumKey(h_dev, j)
                        except OSError:
                            break
                        j += 1
                        for rel_sub in ("Device Parameters",):
                            try:
                                with winreg.OpenKey(h_dev, f"{inst_name}\\{rel_sub}") as h_dp:
                                    for val_name in ("DeviceInterfaceGUIDs", "DeviceInterfaceGUID"):
                                        try:
                                            val, _ = winreg.QueryValueEx(h_dp, val_name)
                                            items = val if isinstance(val, list) else [val]
                                            for g_str in items:
                                                g_norm = str(g_str).strip()
                                                if g_norm and g_norm.upper() not in seen:
                                                    seen.add(g_norm.upper())
                                                    guids.append(g_norm)
                                        except OSError:
                                            pass
                            except OSError:
                                pass
    except OSError:
        pass
    return guids


def _hub_get_descriptor(k32: Any, h_hub: int, port: int, desc_type: int, desc_idx: int, lang: int, max_len: int) -> bytes | None:
    hdr_size = ctypes.sizeof(USB_DESCRIPTOR_REQUEST_HDR)
    buf = ctypes.create_string_buffer(hdr_size + max_len)
    req = USB_DESCRIPTOR_REQUEST_HDR.from_buffer(buf)
    req.ConnectionIndex = port
    req.SetupPacket.bmRequest = 0x80
    req.SetupPacket.bRequest = 0x06
    req.SetupPacket.wValue = (desc_type << 8) | (desc_idx & 0xFF)
    req.SetupPacket.wIndex = lang
    req.SetupPacket.wLength = max_len
    ret = wintypes.DWORD(0)
    ok = k32.DeviceIoControl(
        h_hub, IOCTL_USB_GET_DESCRIPTOR_FROM_NODE_CONNECTION,
        buf, hdr_size + max_len, buf, hdr_size + max_len, ctypes.byref(ret), None,
    )
    if not ok or ret.value <= hdr_size:
        return None
    return buf.raw[hdr_size : ret.value]


_USB_SPEED_MAP = {0: "LowSpeed", 1: "FullSpeed", 2: "HighSpeed", 3: "SuperSpeed"}


def _iter_connected_usb_ports() -> Any:
    """Yield (k32, hub_path, hub_inst, h_hub, port, conn) for connected USB hub ports."""
    k32, _ = _setup_win32_apis()
    hubs = enum_device_interfaces(GUID_DEVINTERFACE_USB_HUB)
    for hub_path, hub_inst in hubs:
        h_hub = k32.CreateFileW(
            hub_path, GENERIC_WRITE | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, None, OPEN_EXISTING, 0, None
        )
        if h_hub == INVALID_HANDLE_VALUE:
            h_hub = k32.CreateFileW(hub_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, None, OPEN_EXISTING, 0, None)
        if h_hub == INVALID_HANDLE_VALUE:
            continue
        try:
            node_info = USB_NODE_INFORMATION()
            ret = wintypes.DWORD(0)
            if not k32.DeviceIoControl(
                h_hub, IOCTL_USB_GET_NODE_INFORMATION,
                ctypes.byref(node_info), ctypes.sizeof(node_info),
                ctypes.byref(node_info), ctypes.sizeof(node_info),
                ctypes.byref(ret), None,
            ):
                continue
            num_ports = node_info.HubDescriptor[2]  # USB_HUB_DESCRIPTOR.bNumberOfPorts at offset 2
            for port in range(1, num_ports + 1):
                conn_buf = ctypes.create_string_buffer(2048)
                conn = USB_NODE_CONNECTION_INFORMATION_EX_HDR.from_buffer(conn_buf)
                conn.ConnectionIndex = port
                if not k32.DeviceIoControl(
                    h_hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX,
                    conn_buf, len(conn_buf), conn_buf, len(conn_buf), ctypes.byref(ret), None,
                ):
                    continue
                if conn.ConnectionStatus != 1:
                    continue
                yield k32, hub_path, hub_inst, h_hub, port, conn
        finally:
            k32.CloseHandle(h_hub)


def _read_usb_config_raw(k32: Any, h_hub: int, port: int) -> bytes:
    """Read the full USB Configuration Descriptor 0 from a hub port."""
    cfg_hdr = _hub_get_descriptor(k32, h_hub, port, 0x02, 0, 0, 9)
    if not cfg_hdr or len(cfg_hdr) < 4:
        raise RuntimeError("Failed to read USB configuration descriptor header from hub")
    total_len = struct.unpack_from("<H", cfg_hdr, 2)[0]
    cfg_raw = _hub_get_descriptor(k32, h_hub, port, 0x02, 0, 0, total_len)
    if not cfg_raw or len(cfg_raw) != total_len:
        raise RuntimeError(f"Expected {total_len}-byte config descriptor, got {len(cfg_raw or b'')}")
    return cfg_raw


def _read_usb_strings(k32: Any, h_hub: int, port: int, indices: Any) -> dict[int, str]:
    """Read USB string descriptors for the requested non-zero indices."""
    strings: dict[int, str] = {}
    wanted = sorted({idx for idx in indices if idx > 0})
    if not wanted:
        return strings
    lang_id = 0x0409
    lang_raw = _hub_get_descriptor(k32, h_hub, port, 0x03, 0, 0, 64)
    if lang_raw and len(lang_raw) >= 4:
        lang_id = struct.unpack_from("<H", lang_raw, 2)[0]
    for idx in wanted:
        s_raw = _hub_get_descriptor(k32, h_hub, port, 0x03, idx, lang_id, 255)
        if s_raw and len(s_raw) >= 2 and s_raw[1] == 0x03:
            s_len = min(s_raw[0], len(s_raw))
            if s_len > 2:
                strings[idx] = s_raw[2:s_len].decode("utf-16-le", errors="replace")
    return strings


def _raw_config_has_audio_interface(cfg_raw: bytes) -> bool:
    """Return True if any interface descriptor in cfg_raw has bInterfaceClass == 0x01 (Audio)."""
    offset = cfg_raw[0] if cfg_raw else 0
    while offset < len(cfg_raw):
        d_len = cfg_raw[offset]
        if d_len < 2 or offset + d_len > len(cfg_raw):
            break
        if cfg_raw[offset + 1] == 0x04 and d_len >= 9 and cfg_raw[offset + 5] == 0x01:
            return True
        offset += d_len
    return False


def _make_parse_error_compat(exc: Uac2ParseError, speed: str) -> dict[str, Any]:
    """Build an incompatible compatibility summary when UAC2 descriptor parsing fails."""
    return {
        "verdict": "incompatible",
        "reasons": [f"Non-UAC2 or malformed audio descriptor: {exc}"],
        "speed": speed,
        "ac_bcd_adc": 0,
        "playback_channels": 0,
        "capture_channels": 0,
        "out_sync_type": "None",
        "has_feedback_ep": False,
    }


def _parse_live_usb_config(
    cfg_raw: bytes, speed: str
) -> tuple[ParsedUac2Config | None, list[str], dict[str, Any]]:
    """Parse a USB config descriptor, converting Uac2ParseError into an incompatible result."""
    try:
        parsed = parse_uac2_config_descriptor(cfg_raw)
    except Uac2ParseError as exc:
        return None, [str(exc)], _make_parse_error_compat(exc, speed)
    return parsed, validate_ds_orca_topology(parsed), classify_porting_compatibility(parsed, speed)


def list_usb_audio_devices() -> list[dict[str, Any]]:
    """Enumerate connected USB devices exposing at least one Audio class (0x01) interface."""
    devices: list[dict[str, Any]] = []
    with contextlib.closing(_iter_connected_usb_ports()) as ports:
        for k32, hub_path, hub_inst, h_hub, port, conn in ports:
            if conn.DeviceIsHub:
                continue
            try:
                cfg_raw = _read_usb_config_raw(k32, h_hub, port)
            except RuntimeError:
                continue
            speed = _USB_SPEED_MAP.get(conn.Speed, f"Unknown({conn.Speed})")
            try:
                parsed = parse_uac2_config_descriptor(cfg_raw)
            except Uac2ParseError as exc:
                if not _raw_config_has_audio_interface(cfg_raw):
                    continue
                compat = _make_parse_error_compat(exc, speed)
                bcd_adc = 0
            else:
                if not any(iface["class"] == 0x01 for iface in parsed.interfaces):
                    continue
                compat = classify_porting_compatibility(parsed, speed)
                bcd_adc = parsed.ac_bcd_adc

            dd = conn.DeviceDescriptor
            strings = _read_usb_strings(k32, h_hub, port, (dd.iManufacturer, dd.iProduct, dd.iSerialNumber))
            devices.append(
                {
                    "vid": dd.idVendor,
                    "pid": dd.idProduct,
                    "vid_hex": f"0x{dd.idVendor:04X}",
                    "pid_hex": f"0x{dd.idProduct:04X}",
                    "bcd_device": f"0x{dd.bcdDevice:04X}",
                    "speed": speed,
                    "hub_path": hub_path,
                    "hub_instance": hub_inst,
                    "port": port,
                    "manufacturer": strings.get(dd.iManufacturer, ""),
                    "product": strings.get(dd.iProduct, ""),
                    "serial": strings.get(dd.iSerialNumber, ""),
                    "bcd_adc": bcd_adc,
                    "compatibility": compat,
                }
            )
    return devices


def probe_live_usb_descriptors(vid: int = TARGET_VID, pid: int = TARGET_PID) -> dict[str, Any]:
    """Scan all Windows USB hubs and retrieve Device, Config, and String descriptors."""
    with contextlib.closing(_iter_connected_usb_ports()) as ports:
        for k32, hub_path, hub_inst, h_hub, port, conn in ports:
            dd = conn.DeviceDescriptor
            if dd.idVendor != vid or dd.idProduct != pid:
                continue

            dev_desc_raw = _hub_get_descriptor(k32, h_hub, port, 0x01, 0, 0, 18) or bytes(dd)
            cfg_raw = _read_usb_config_raw(k32, h_hub, port)
            strings = _read_usb_strings(k32, h_hub, port, range(1, 20))
            speed = _USB_SPEED_MAP.get(conn.Speed, f"Unknown({conn.Speed})")
            parsed, topo_errors, compat = _parse_live_usb_config(cfg_raw, speed)
            return {
                "hub_path": hub_path,
                "hub_instance": hub_inst,
                "port": port,
                "speed": speed,
                "device_address": conn.DeviceAddress,
                "device_descriptor": {
                    "bcdUSB": f"0x{dd.bcdUSB:04X}",
                    "bDeviceClass": f"0x{dd.bDeviceClass:02X}",
                    "bDeviceSubClass": f"0x{dd.bDeviceSubClass:02X}",
                    "bDeviceProtocol": f"0x{dd.bDeviceProtocol:02X}",
                    "bMaxPacketSize0": dd.bMaxPacketSize0,
                    "idVendor": f"0x{dd.idVendor:04X}",
                    "idProduct": f"0x{dd.idProduct:04X}",
                    "bcdDevice": f"0x{dd.bcdDevice:04X}",
                    "iManufacturer": dd.iManufacturer,
                    "iProduct": dd.iProduct,
                    "iSerialNumber": dd.iSerialNumber,
                    "raw_hex": dev_desc_raw.hex(),
                },
                "config_raw": cfg_raw,
                "parsed": parsed,
                "topology_errors": topo_errors,
                "compatibility": compat,
                "strings": strings,
            }
    raise RuntimeError(f"USB device VID_{vid:04X}&PID_{pid:04X} not found on any connected USB hub port")


# ---------------------------------------------------------------------------
# KS Filter / Property Probing (usbaudio2.sys topology, data ranges, FU dB)
# ---------------------------------------------------------------------------

class KSIDENTIFIER(ctypes.Structure):
    _fields_ = [
        ("Set", GUID),
        ("Id", ctypes.c_uint32),
        ("Flags", ctypes.c_uint32),
    ]


class KSPROPERTY_DESCRIPTION(ctypes.Structure):
    _fields_ = [
        ("AccessFlags", ctypes.c_uint32),
        ("DescriptionSize", ctypes.c_uint32),
        ("PropTypeSet", KSIDENTIFIER),
        ("MembersListCount", ctypes.c_uint32),
        ("Reserved", ctypes.c_uint32),
    ]


class KSPROPERTY_MEMBERSHEADER(ctypes.Structure):
    _fields_ = [
        ("MembersFlags", ctypes.c_uint32),
        ("MembersSize", ctypes.c_uint32),
        ("MembersCount", ctypes.c_uint32),
        ("Flags", ctypes.c_uint32),
    ]


class KSPROPERTY_STEPPING_LONG(ctypes.Structure):
    _fields_ = [
        ("SteppingDelta", ctypes.c_uint32),
        ("Minimum", ctypes.c_int32),
        ("Maximum", ctypes.c_int32),
    ]


class KSNODEPROPERTY(ctypes.Structure):
    _fields_ = [
        ("Property", KSIDENTIFIER),
        ("NodeId", ctypes.c_uint32),
        ("Reserved", ctypes.c_uint32),
    ]


class KSNODEPROPERTY_AUDIO_CHANNEL(ctypes.Structure):
    _fields_ = [
        ("NodeProperty", KSNODEPROPERTY),
        ("Channel", ctypes.c_int32),
        ("Reserved", ctypes.c_uint32),
    ]


KSPROPSETID_Topology = GUID.from_str("{720D4AC0-7533-11D0-A5D6-28DB04C10000}")
KSPROPSETID_Audio = GUID.from_str("{45FFAAA0-6E1B-11D0-BCF2-444553540000}")
KSPROPSETID_Pin = GUID.from_str("{8C134960-51AD-11CF-878A-94F801C10000}")

KSPROPERTY_TYPE_GET = 0x00000001
KSPROPERTY_TYPE_BASICSUPPORT = 0x00000200
KSPROPERTY_TYPE_TOPOLOGY = 0x10000000

KSPROPERTY_TOPOLOGY_NODES = 1
KSPROPERTY_TOPOLOGY_NAME = 3
KSPROPERTY_PIN_CTYPES = 0
KSPROPERTY_PIN_DATARANGES = 1
KSPROPERTY_AUDIO_VOLUMELEVEL = 1
KSPROPERTY_AUDIO_MUTE = 2

KSNODETYPE_VOLUME = "3A5ACC00-C557-11D0-8A2B-00A0C9255AC1"
KSNODETYPE_MUTE = "02B223C0-C557-11D0-8A2B-00A0C9255AC1"


class KSP_PIN(ctypes.Structure):
    _fields_ = [("Property", KSIDENTIFIER), ("PinId", ctypes.c_uint32), ("Reserved", ctypes.c_uint32)]


def parse_ks_stepping_long_range(raw_bs: bytes) -> dict[str, float] | None:
    """Parse KSPROPERTY_DESCRIPTION + KSPROPERTY_MEMBERSHEADER + KSPROPERTY_STEPPING_LONG (68B+)."""
    hdr_sz = ctypes.sizeof(KSPROPERTY_DESCRIPTION)
    mem_sz = ctypes.sizeof(KSPROPERTY_MEMBERSHEADER)
    step_sz = ctypes.sizeof(KSPROPERTY_STEPPING_LONG)
    if len(raw_bs) < hdr_sz + mem_sz + step_sz:
        return None
    step = KSPROPERTY_STEPPING_LONG.from_buffer_copy(raw_bs, hdr_sz + mem_sz)
    return {
        "min_db": round(step.Minimum / 65536.0, 3),
        "max_db": round(step.Maximum / 65536.0, 3),
        "step_db": round(step.SteppingDelta / 65536.0, 4),
    }


def _ks_ioctl(k32: Any, h: int, prop_buf: ctypes.Structure, out_size: int = 4096) -> bytes | None:
    out_buf = ctypes.create_string_buffer(out_size)
    ret = wintypes.DWORD(0)
    ok = k32.DeviceIoControl(
        h, IOCTL_KS_PROPERTY,
        ctypes.byref(prop_buf), ctypes.sizeof(prop_buf),
        out_buf, out_size,
        ctypes.byref(ret), None,
    )
    if not ok:
        return None
    return out_buf.raw[: ret.value]


def probe_ks_properties(vid_pid_substr: str = "VID_0D8C&PID_0270") -> list[dict[str, Any]]:
    """Inspect KS topology nodes, volume/mute ranges, and pin data ranges on usbaudio2.sys."""
    k32, _ = _setup_win32_apis()
    seen_paths: set[str] = set()
    filters: list[dict[str, Any]] = []

    for cat_guid in (GUID_KSCATEGORY_AUDIO, GUID_KSCATEGORY_RENDER, GUID_KSCATEGORY_CAPTURE):
        for path, inst_id in enum_device_interfaces(cat_guid):
            if vid_pid_substr.upper() not in inst_id.upper() or path.lower() in seen_paths:
                continue
            seen_paths.add(path.lower())
            h = k32.CreateFileW(
                path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, None, OPEN_EXISTING, 0, None
            )
            if h == INVALID_HANDLE_VALUE:
                h = k32.CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, None, OPEN_EXISTING, 0, None)
            if h == INVALID_HANDLE_VALUE:
                continue
            try:
                f_info: dict[str, Any] = {"path": path, "instance_id": inst_id, "nodes": [], "pins": []}
                # Topology nodes
                p_nodes = KSIDENTIFIER(KSPROPSETID_Topology, KSPROPERTY_TOPOLOGY_NODES, KSPROPERTY_TYPE_GET)
                raw_nodes = _ks_ioctl(k32, h, p_nodes, 4096)
                if raw_nodes and len(raw_nodes) >= 8:
                    _, count = struct.unpack_from("<II", raw_nodes, 0)
                    for n_idx in range(count):
                        off = 8 + n_idx * 16
                        if off + 16 > len(raw_nodes):
                            break
                        g = GUID.from_buffer_copy(raw_nodes[off : off + 16]).to_str()
                        node_entry: dict[str, Any] = {"node_id": n_idx, "type_guid": g}
                        if g == KSNODETYPE_VOLUME:
                            node_entry["kind"] = "VOLUME"
                            np = KSNODEPROPERTY_AUDIO_CHANNEL()
                            np.NodeProperty.Property = KSIDENTIFIER(
                                KSPROPSETID_Audio, KSPROPERTY_AUDIO_VOLUMELEVEL,
                                KSPROPERTY_TYPE_BASICSUPPORT | KSPROPERTY_TYPE_TOPOLOGY,
                            )
                            np.NodeProperty.NodeId = n_idx
                            np.Channel = 0
                            raw_bs = _ks_ioctl(k32, h, np, 1024)
                            if raw_bs:
                                parsed_rng = parse_ks_stepping_long_range(raw_bs)
                                if parsed_rng:
                                    node_entry.update(parsed_rng)
                            np_cur = KSNODEPROPERTY_AUDIO_CHANNEL()
                            np_cur.NodeProperty.Property = KSIDENTIFIER(
                                KSPROPSETID_Audio, KSPROPERTY_AUDIO_VOLUMELEVEL,
                                KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_TOPOLOGY,
                            )
                            np_cur.NodeProperty.NodeId = n_idx
                            np_cur.Channel = 0
                            raw_cur = _ks_ioctl(k32, h, np_cur, 64)
                            if raw_cur and len(raw_cur) >= 4:
                                node_entry["cur_db"] = round(struct.unpack_from("<i", raw_cur, 0)[0] / 65536.0, 3)
                        elif g == KSNODETYPE_MUTE:
                            node_entry["kind"] = "MUTE"
                            np_m = KSNODEPROPERTY_AUDIO_CHANNEL()
                            np_m.NodeProperty.Property = KSIDENTIFIER(
                                KSPROPSETID_Audio, KSPROPERTY_AUDIO_MUTE,
                                KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_TOPOLOGY,
                            )
                            np_m.NodeProperty.NodeId = n_idx
                            np_m.Channel = 0
                            raw_m = _ks_ioctl(k32, h, np_m, 64)
                            if raw_m and len(raw_m) >= 4:
                                node_entry["cur_mute"] = bool(struct.unpack_from("<i", raw_m, 0)[0])
                        f_info["nodes"].append(node_entry)

                # Pin data ranges
                p_ctypes = KSIDENTIFIER(KSPROPSETID_Pin, KSPROPERTY_PIN_CTYPES, KSPROPERTY_TYPE_GET)
                raw_ct = _ks_ioctl(k32, h, p_ctypes, 16)
                if raw_ct and len(raw_ct) >= 4:
                    pin_count = struct.unpack_from("<I", raw_ct, 0)[0]
                    for pin_id in range(pin_count):
                        kp = KSP_PIN(KSIDENTIFIER(KSPROPSETID_Pin, KSPROPERTY_PIN_DATARANGES, KSPROPERTY_TYPE_GET), pin_id, 0)
                        raw_dr = _ks_ioctl(k32, h, kp, 8192)
                        ranges: list[dict[str, Any]] = []
                        if raw_dr and len(raw_dr) >= 8:
                            _, r_cnt = struct.unpack_from("<II", raw_dr, 0)
                            off = 8
                            for _ in range(r_cnt):
                                if off + 64 > len(raw_dr):
                                    break
                                fmt_size = struct.unpack_from("<I", raw_dr, off)[0]
                                if fmt_size < 64 or off + fmt_size > len(raw_dr):
                                    break
                                if fmt_size >= 88:  # KSDATARANGE_AUDIO
                                    max_ch, min_bits, max_bits, min_sr, max_sr = struct.unpack_from("<IIIII", raw_dr, off + 64)
                                    ranges.append(
                                        {
                                            "max_ch": max_ch,
                                            "min_bits": min_bits,
                                            "max_bits": max_bits,
                                            "min_sr": min_sr,
                                            "max_sr": max_sr,
                                        }
                                    )
                                off += (fmt_size + 7) & ~7
                        f_info["pins"].append({"pin_id": pin_id, "audio_ranges": ranges})
                filters.append(f_info)
            finally:
                k32.CloseHandle(h)
    return filters


# ---------------------------------------------------------------------------
# WASAPI COM Probe + Rate Switch Latency + Simultaneous Drift Measurement
# ---------------------------------------------------------------------------

CLSCTX_ALL = 23
COINIT_MULTITHREADED = 0x0
STGM_READ = 0x0
DEVICE_STATE_ACTIVE = 0x00000001
eRender = 0
eCapture = 1
AUDCLNT_SHAREMODE_SHARED = 0
AUDCLNT_SHAREMODE_EXCLUSIVE = 1
AUDCLNT_STREAMFLAGS_NOPERSIST = 0x00080000
AUDCLNT_BUFFERFLAGS_SILENT = 0x2

CLSID_MMDeviceEnumerator = GUID.from_str("{BCDE0395-E52F-467C-8E3D-C4579291692E}")
IID_IMMDeviceEnumerator = GUID.from_str("{A95664D2-9614-4F35-A746-DE8DB63617E6}")
IID_IAudioClient = GUID.from_str("{1CB9AD4C-DBFA-4C32-B178-C2F568A703B2}")
IID_IAudioRenderClient = GUID.from_str("{F294ACFC-3146-4483-A7BF-ADDCA7C260E2}")
IID_IAudioCaptureClient = GUID.from_str("{C8ADBD64-E71E-48A0-A4DE-185C395CD317}")
IID_IAudioClock = GUID.from_str("{CD63314F-3FBA-4A1B-812C-EF96358728E7}")
IID_IAudioEndpointVolume = GUID.from_str("{5CDF2C82-841E-4546-9722-0CF74078229A}")
AUDCLNT_STREAMFLAGS_EVENTCALLBACK = 0x00040000

KSDATAFORMAT_SUBTYPE_PCM = GUID.from_str("{00000001-0000-0010-8000-00AA00389B71}")
KSDATAFORMAT_SUBTYPE_IEEE_FLOAT = GUID.from_str("{00000003-0000-0010-8000-00AA00389B71}")


class PROPERTYKEY(ctypes.Structure):
    _fields_ = [("fmtid", GUID), ("pid", wintypes.DWORD)]


PKEY_Device_FriendlyName = PROPERTYKEY(GUID.from_str("{A45C254E-DF1C-4EFD-8020-67D146A850E0}"), 14)
PKEY_AudioEngine_DeviceFormat = PROPERTYKEY(GUID.from_str("{F19F064D-082C-4E27-BC73-6882A1BB8E4C}"), 0)


class PROPVARIANT(ctypes.Structure):
    _fields_ = [
        ("vt", ctypes.c_uint16),
        ("wReserved1", ctypes.c_uint16),
        ("wReserved2", ctypes.c_uint16),
        ("wReserved3", ctypes.c_uint16),
        ("ptr_or_val", ctypes.c_uint64),
        ("extra", ctypes.c_uint64),
    ]


class WAVEFORMATEX(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("wFormatTag", ctypes.c_uint16),
        ("nChannels", ctypes.c_uint16),
        ("nSamplesPerSec", ctypes.c_uint32),
        ("nAvgBytesPerSec", ctypes.c_uint32),
        ("nBlockAlign", ctypes.c_uint16),
        ("wBitsPerSec_or_BitsPerSample", ctypes.c_uint16),
        ("cbSize", ctypes.c_uint16),
    ]


class WAVEFORMATEXTENSIBLE(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("Format", WAVEFORMATEX),
        ("wValidBitsPerSample", ctypes.c_uint16),
        ("dwChannelMask", ctypes.c_uint32),
        ("SubFormat", GUID),
    ]


def _make_waveformat(sr: int, container_bits: int, valid_bits: int, is_float: bool = False) -> WAVEFORMATEXTENSIBLE:
    ch = 2
    block_align = ch * (container_bits // 8)
    wf = WAVEFORMATEXTENSIBLE()
    wf.Format.wFormatTag = 0xFFFE  # WAVE_FORMAT_EXTENSIBLE
    wf.Format.nChannels = ch
    wf.Format.nSamplesPerSec = sr
    wf.Format.nBlockAlign = block_align
    wf.Format.nAvgBytesPerSec = sr * block_align
    wf.Format.wBitsPerSec_or_BitsPerSample = container_bits
    wf.Format.cbSize = 22
    wf.wValidBitsPerSample = valid_bits
    wf.dwChannelMask = 0x3  # SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT
    wf.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT if is_float else KSDATAFORMAT_SUBTYPE_PCM
    return wf


def _com_vtable_fn(obj_ptr: ctypes.c_void_p, slot: int, restype: Any, *argtypes: Any) -> Any:
    vtbl = ctypes.cast(obj_ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
    fn_addr = vtbl[slot]
    proto = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)
    return proto(fn_addr)


def _com_release(obj_ptr: ctypes.c_void_p | None) -> None:
    if obj_ptr and obj_ptr.value:
        rel = _com_vtable_fn(obj_ptr, 2, ctypes.c_ulong)
        rel(obj_ptr)


def _find_wasapi_endpoint(enum_ptr: ctypes.c_void_p, data_flow: int, substr: str) -> tuple[ctypes.c_void_p, str, dict[str, Any]]:
    ole32 = ctypes.WinDLL("ole32")
    enum_endpoints = _com_vtable_fn(
        enum_ptr, 3, ctypes.c_long, ctypes.c_int, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p)
    )
    coll_ptr = ctypes.c_void_p()
    hr = enum_endpoints(enum_ptr, data_flow, DEVICE_STATE_ACTIVE, ctypes.byref(coll_ptr))
    if hr != 0:
        raise OSError(f"EnumAudioEndpoints failed: 0x{hr & 0xFFFFFFFF:08X}")
    try:
        get_count = _com_vtable_fn(coll_ptr, 3, ctypes.c_long, ctypes.POINTER(wintypes.UINT))
        item_fn = _com_vtable_fn(coll_ptr, 4, ctypes.c_long, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p))
        cnt = wintypes.UINT(0)
        get_count(coll_ptr, ctypes.byref(cnt))
        for i in range(cnt.value):
            dev_ptr = ctypes.c_void_p()
            if item_fn(coll_ptr, i, ctypes.byref(dev_ptr)) != 0:
                continue
            open_ps = _com_vtable_fn(dev_ptr, 4, ctypes.c_long, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p))
            ps_ptr = ctypes.c_void_p()
            name = ""
            dev_fmt: dict[str, Any] = {}
            if open_ps(dev_ptr, STGM_READ, ctypes.byref(ps_ptr)) == 0:
                try:
                    get_val = _com_vtable_fn(
                        ps_ptr, 5, ctypes.c_long, ctypes.POINTER(PROPERTYKEY), ctypes.POINTER(PROPVARIANT)
                    )
                    pv = PROPVARIANT()
                    if get_val(ps_ptr, ctypes.byref(PKEY_Device_FriendlyName), ctypes.byref(pv)) == 0:
                        if pv.vt == 31 and pv.ptr_or_val:
                            name = ctypes.wstring_at(pv.ptr_or_val)
                        ole32.PropVariantClear(ctypes.byref(pv))
                    pv_fmt = PROPVARIANT()
                    if get_val(ps_ptr, ctypes.byref(PKEY_AudioEngine_DeviceFormat), ctypes.byref(pv_fmt)) == 0:
                        if pv_fmt.vt == 65 and pv_fmt.extra:  # VT_BLOB: ptr_or_val=cbSize, extra=pBlobData
                            wf = WAVEFORMATEX.from_address(pv_fmt.extra)
                            dev_fmt = {
                                "rate": wf.nSamplesPerSec,
                                "channels": wf.nChannels,
                                "bits": wf.wBitsPerSec_or_BitsPerSample,
                                "tag": f"0x{wf.wFormatTag:04X}",
                            }
                        ole32.PropVariantClear(ctypes.byref(pv_fmt))
                finally:
                    _com_release(ps_ptr)
            if substr.lower() in name.lower():
                return dev_ptr, name, dev_fmt
            _com_release(dev_ptr)
    finally:
        _com_release(coll_ptr)
    raise RuntimeError(f"Active WASAPI endpoint matching '{substr}' (flow={data_flow}) not found")


def _activate_audio_client(dev_ptr: ctypes.c_void_p) -> ctypes.c_void_p:
    activate = _com_vtable_fn(
        dev_ptr, 3, ctypes.c_long, ctypes.POINTER(GUID), wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)
    )
    ac_ptr = ctypes.c_void_p()
    hr = activate(dev_ptr, ctypes.byref(IID_IAudioClient), CLSCTX_ALL, None, ctypes.byref(ac_ptr))
    if hr != 0:
        raise OSError(f"IMMDevice::Activate(IAudioClient) failed: 0x{hr & 0xFFFFFFFF:08X}")
    return ac_ptr


def _is_format_supported(ac_ptr: ctypes.c_void_p, share_mode: int, wf: WAVEFORMATEXTENSIBLE) -> tuple[bool, str]:
    ole32 = ctypes.WinDLL("ole32")
    is_sup = _com_vtable_fn(
        ac_ptr, 7, ctypes.c_long, ctypes.c_int, ctypes.POINTER(WAVEFORMATEXTENSIBLE), ctypes.POINTER(ctypes.c_void_p)
    )
    closest = ctypes.c_void_p()
    hr = is_sup(ac_ptr, share_mode, ctypes.byref(wf), ctypes.byref(closest) if share_mode == AUDCLNT_SHAREMODE_SHARED else None)
    if closest.value:
        ole32.CoTaskMemFree(closest)
    if hr == 0:
        return True, "S_OK"
    if hr == 1:
        return False, "S_FALSE(ClosestMatch)"
    return False, f"0x{hr & 0xFFFFFFFF:08X}"


def _query_endpoint_volume(dev_ptr: ctypes.c_void_p) -> dict[str, Any]:
    activate = _com_vtable_fn(
        dev_ptr, 3, ctypes.c_long, ctypes.POINTER(GUID), wintypes.DWORD, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p)
    )
    epv_ptr = ctypes.c_void_p()
    hr = activate(dev_ptr, ctypes.byref(IID_IAudioEndpointVolume), CLSCTX_ALL, None, ctypes.byref(epv_ptr))
    if hr != 0:
        return {"ok": False, "hr": f"0x{hr & 0xFFFFFFFF:08X}"}
    try:
        mute = wintypes.BOOL(0)
        cur = ctypes.c_float(0.0)
        mn, mx, step = ctypes.c_float(0.0), ctypes.c_float(0.0), ctypes.c_float(0.0)
        _com_vtable_fn(epv_ptr, 15, ctypes.c_long, ctypes.POINTER(wintypes.BOOL))(epv_ptr, ctypes.byref(mute))
        _com_vtable_fn(epv_ptr, 8, ctypes.c_long, ctypes.POINTER(ctypes.c_float))(epv_ptr, ctypes.byref(cur))
        _com_vtable_fn(
            epv_ptr, 20, ctypes.c_long, ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float), ctypes.POINTER(ctypes.c_float),
        )(epv_ptr, ctypes.byref(mn), ctypes.byref(mx), ctypes.byref(step))
        return {
            "ok": True,
            "mute": bool(mute.value),
            "cur_db": round(cur.value, 2),
            "min_db": round(mn.value, 2),
            "max_db": round(mx.value, 2),
            "step_db": round(step.value, 3),
        }
    finally:
        _com_release(epv_ptr)


def probe_wasapi_and_drift(drift_seconds: float = 15.0, endpoint_substr: str | None = None) -> dict[str, Any]:
    """Probe WASAPI formats, rate-switch latency, and simultaneous playback/capture clock drift."""
    substr = endpoint_substr or "DS-ORCA MK3"
    ole32 = ctypes.WinDLL("ole32")
    hr_init = ole32.CoInitializeEx(None, COINIT_MULTITHREADED)
    must_uninit = hr_init in (0, 1)
    enum_ptr = ctypes.c_void_p()
    try:
        hr = ole32.CoCreateInstance(
            ctypes.byref(CLSID_MMDeviceEnumerator), None, CLSCTX_ALL,
            ctypes.byref(IID_IMMDeviceEnumerator), ctypes.byref(enum_ptr),
        )
        if hr != 0:
            raise OSError(f"CoCreateInstance(MMDeviceEnumerator) failed: 0x{hr & 0xFFFFFFFF:08X}")

        pb_dev, pb_name, pb_dev_fmt = _find_wasapi_endpoint(enum_ptr, eRender, substr)
        cap_dev, cap_name, cap_dev_fmt = _find_wasapi_endpoint(enum_ptr, eCapture, substr)
        try:
            pb_vol = _query_endpoint_volume(pb_dev)
            cap_vol = _query_endpoint_volume(cap_dev)
            pb_ac = _activate_audio_client(pb_dev)
            cap_ac = _activate_audio_client(cap_dev)
            try:
                # 1. IsFormatSupported matrix
                fmt_specs = [
                    ("PCM16", 16, 16, False),
                    ("PCM24_packed", 24, 24, False),
                    ("PCM24_in_32", 32, 24, False),
                    ("PCM32", 32, 32, False),
                ]
                matrix: dict[str, dict[int, dict[str, Any]]] = {"playback": {}, "capture": {}}
                for side, ac_ptr in (("playback", pb_ac), ("capture", cap_ac)):
                    for sr in TARGET_RATES:
                        row: dict[str, Any] = {}
                        for label, cbits, vbits, is_flt in fmt_specs:
                            wf = _make_waveformat(sr, cbits, vbits, is_flt)
                            ok_ex, code_ex = _is_format_supported(ac_ptr, AUDCLNT_SHAREMODE_EXCLUSIVE, wf)
                            ok_sh, code_sh = _is_format_supported(ac_ptr, AUDCLNT_SHAREMODE_SHARED, wf)
                            row[label] = {"excl": ok_ex, "excl_hr": code_ex, "shared": ok_sh}
                        matrix[side][sr] = row

                # 2. Measure Exclusive Mode rate-switch settle latency on Playback (24-bit packed Alt 2)
                switch_latencies: list[dict[str, Any]] = []
                for sr in (44100, 48000, 96000, 192000, 44100):
                    test_ac = _activate_audio_client(pb_dev)
                    try:
                        wf = _make_waveformat(sr, 24, 24, False)
                        ok_ex, _ = _is_format_supported(test_ac, AUDCLNT_SHAREMODE_EXCLUSIVE, wf)
                        if not ok_ex:
                            wf = _make_waveformat(sr, 16, 16, False)
                        init_fn = _com_vtable_fn(
                            test_ac, 3, ctypes.c_long, ctypes.c_int, wintypes.DWORD,
                            ctypes.c_int64, ctypes.c_int64, ctypes.POINTER(WAVEFORMATEXTENSIBLE), ctypes.c_void_p,
                        )
                        get_period = _com_vtable_fn(
                            test_ac, 9, ctypes.c_long, ctypes.POINTER(ctypes.c_int64), ctypes.POINTER(ctypes.c_int64)
                        )
                        def_p, min_p = ctypes.c_int64(0), ctypes.c_int64(0)
                        get_period(test_ac, ctypes.byref(def_p), ctypes.byref(min_p))
                        dur = max(def_p.value, 100000)
                        t0 = time.perf_counter()
                        hr_i = init_fn(
                            test_ac, AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_NOPERSIST,
                            dur, dur, ctypes.byref(wf), None,
                        )
                        if hr_i == 0:
                            start_fn = _com_vtable_fn(test_ac, 10, ctypes.c_long)
                            stop_fn = _com_vtable_fn(test_ac, 11, ctypes.c_long)
                            hr_s = start_fn(test_ac)
                            t1 = time.perf_counter()
                            stop_fn(test_ac)
                            switch_latencies.append({"rate": sr, "ok": hr_s == 0, "ms": round((t1 - t0) * 1000.0, 2)})
                        else:
                            switch_latencies.append({"rate": sr, "ok": False, "hr": f"0x{hr_i & 0xFFFFFFFF:08X}"})
                    finally:
                        _com_release(test_ac)

                # 3. Simultaneous Playback + Capture clock drift measurement
                drift_res = _measure_simultaneous_drift(pb_dev, cap_dev, drift_seconds)
                return {
                    "playback_name": pb_name,
                    "playback_mix_format": pb_dev_fmt,
                    "playback_volume": pb_vol,
                    "capture_name": cap_name,
                    "capture_mix_format": cap_dev_fmt,
                    "capture_volume": cap_vol,
                    "format_matrix": matrix,
                    "rate_switch_latencies": switch_latencies,
                    "drift": drift_res,
                }
            finally:
                _com_release(pb_ac)
                _com_release(cap_ac)
        finally:
            _com_release(pb_dev)
            _com_release(cap_dev)
    finally:
        _com_release(enum_ptr)
        if must_uninit:
            ole32.CoUninitialize()


def _measure_simultaneous_drift(pb_dev: ctypes.c_void_p, cap_dev: ctypes.c_void_p, duration_s: float) -> dict[str, Any]:
    """Run silent full-duplex event-driven WASAPI stream and measure GetPosition QPC rate on both clocks."""
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    pb_ac = _activate_audio_client(pb_dev)
    cap_ac = _activate_audio_client(cap_dev)
    pb_render = ctypes.c_void_p()
    cap_client = ctypes.c_void_p()
    pb_clk = ctypes.c_void_p()
    cap_clk = ctypes.c_void_p()
    pb_ev = k32.CreateEventW(None, False, False, None)
    cap_ev = k32.CreateEventW(None, False, False, None)
    try:
        target_sr = 48000
        mode_used = "Exclusive(EventCallback, 24-bit packed)"
        wf_pb = _make_waveformat(target_sr, 24, 24, False)
        if not _is_format_supported(pb_ac, AUDCLNT_SHAREMODE_EXCLUSIVE, wf_pb)[0]:
            wf_pb = _make_waveformat(target_sr, 16, 16, False)
        wf_cap = _make_waveformat(target_sr, 24, 24, False)
        if not _is_format_supported(cap_ac, AUDCLNT_SHAREMODE_EXCLUSIVE, wf_cap)[0]:
            wf_cap = _make_waveformat(target_sr, 16, 16, False)

        init_pb = _com_vtable_fn(
            pb_ac, 3, ctypes.c_long, ctypes.c_int, wintypes.DWORD, ctypes.c_int64,
            ctypes.c_int64, ctypes.POINTER(WAVEFORMATEXTENSIBLE), ctypes.c_void_p,
        )
        init_cap = _com_vtable_fn(
            cap_ac, 3, ctypes.c_long, ctypes.c_int, wintypes.DWORD, ctypes.c_int64,
            ctypes.c_int64, ctypes.POINTER(WAVEFORMATEXTENSIBLE), ctypes.c_void_p,
        )
        flags_ex = AUDCLNT_STREAMFLAGS_NOPERSIST | AUDCLNT_STREAMFLAGS_EVENTCALLBACK
        hr_pb = init_pb(pb_ac, AUDCLNT_SHAREMODE_EXCLUSIVE, flags_ex, 100000, 100000, ctypes.byref(wf_pb), None)
        hr_cap = init_cap(cap_ac, AUDCLNT_SHAREMODE_EXCLUSIVE, flags_ex, 100000, 100000, ctypes.byref(wf_cap), None)

        if hr_pb != 0 or hr_cap != 0:
            return {"ok": False, "error": f"Exclusive EventCallback Init failed pb=0x{hr_pb & 0xFFFFFFFF:08X} cap=0x{hr_cap & 0xFFFFFFFF:08X}"}

        _com_vtable_fn(pb_ac, 13, ctypes.c_long, wintypes.HANDLE)(pb_ac, pb_ev)
        _com_vtable_fn(cap_ac, 13, ctypes.c_long, wintypes.HANDLE)(cap_ac, cap_ev)

        get_buf_sz = lambda ac: _com_vtable_fn(ac, 4, ctypes.c_long, ctypes.POINTER(wintypes.UINT))
        get_svc = lambda ac, iid, out: _com_vtable_fn(
            ac, 14, ctypes.c_long, ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p)
        )(ac, ctypes.byref(iid), ctypes.byref(out))

        pb_buf_frames = wintypes.UINT(0)
        get_buf_sz(pb_ac)(pb_ac, ctypes.byref(pb_buf_frames))
        get_svc(pb_ac, IID_IAudioRenderClient, pb_render)
        get_svc(cap_ac, IID_IAudioCaptureClient, cap_client)
        get_svc(pb_ac, IID_IAudioClock, pb_clk)
        get_svc(cap_ac, IID_IAudioClock, cap_clk)

        pb_get_buf = _com_vtable_fn(pb_render, 3, ctypes.c_long, wintypes.UINT, ctypes.POINTER(ctypes.c_void_p))
        pb_rel_buf = _com_vtable_fn(pb_render, 4, ctypes.c_long, wintypes.UINT, wintypes.DWORD)
        cap_next_pkt = _com_vtable_fn(cap_client, 5, ctypes.c_long, ctypes.POINTER(wintypes.UINT))
        cap_get_buf = _com_vtable_fn(
            cap_client, 3, ctypes.c_long, ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(wintypes.UINT), ctypes.POINTER(wintypes.DWORD),
            ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(ctypes.c_uint64),
        )
        cap_rel_buf = _com_vtable_fn(cap_client, 4, ctypes.c_long, wintypes.UINT)

        clk_freq_fn = lambda c, pf: _com_vtable_fn(c, 3, ctypes.c_long, ctypes.POINTER(ctypes.c_uint64))(c, pf)
        clk_pos_fn = lambda c, pp, pq: _com_vtable_fn(
            c, 4, ctypes.c_long, ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(ctypes.c_uint64)
        )(c, pp, pq)

        pb_freq = ctypes.c_uint64(0)
        cap_freq = ctypes.c_uint64(0)
        clk_freq_fn(pb_clk, ctypes.byref(pb_freq))
        clk_freq_fn(cap_clk, ctypes.byref(cap_freq))

        data_ptr = ctypes.c_void_p()
        if pb_get_buf(pb_render, pb_buf_frames.value, ctypes.byref(data_ptr)) == 0:
            pb_rel_buf(pb_render, pb_buf_frames.value, AUDCLNT_BUFFERFLAGS_SILENT)

        _com_vtable_fn(pb_ac, 10, ctypes.c_long)(pb_ac)
        _com_vtable_fn(cap_ac, 10, ctypes.c_long)(cap_ac)

        t_start = time.perf_counter()
        samples: list[tuple[int, int, int, int]] = []
        warmup_done = False
        cap_pkts = 0
        cap_frames = 0
        cap_nonzero = 0
        while True:
            k32.WaitForSingleObject(pb_ev, 50)
            now = time.perf_counter()
            elapsed = now - t_start
            if pb_get_buf(pb_render, pb_buf_frames.value, ctypes.byref(data_ptr)) == 0:
                pb_rel_buf(pb_render, pb_buf_frames.value, AUDCLNT_BUFFERFLAGS_SILENT)
            while True:
                pkt = wintypes.UINT(0)
                if cap_next_pkt(cap_client, ctypes.byref(pkt)) != 0 or pkt.value == 0:
                    break
                c_ptr = ctypes.c_void_p()
                c_frames = wintypes.UINT(0)
                c_flags = wintypes.DWORD(0)
                if cap_get_buf(cap_client, ctypes.byref(c_ptr), ctypes.byref(c_frames), ctypes.byref(c_flags), None, None) == 0:
                    cap_pkts += 1
                    cap_frames += c_frames.value
                    raw = (ctypes.c_ubyte * (c_frames.value * wf_cap.Format.nBlockAlign)).from_address(c_ptr.value)
                    if any(raw):
                        cap_nonzero += 1
                    cap_rel_buf(cap_client, c_frames.value)
                else:
                    break

            if not warmup_done and elapsed >= 1.0:
                warmup_done = True
                p_pos, p_qpc = ctypes.c_uint64(0), ctypes.c_uint64(0)
                c_pos, c_qpc = ctypes.c_uint64(0), ctypes.c_uint64(0)
                clk_pos_fn(pb_clk, ctypes.byref(p_pos), ctypes.byref(p_qpc))
                clk_pos_fn(cap_clk, ctypes.byref(c_pos), ctypes.byref(c_qpc))
                samples.append((p_pos.value, p_qpc.value, c_pos.value, c_qpc.value))
            elif warmup_done and elapsed >= 1.0 + duration_s:
                p_pos, p_qpc = ctypes.c_uint64(0), ctypes.c_uint64(0)
                c_pos, c_qpc = ctypes.c_uint64(0), ctypes.c_uint64(0)
                clk_pos_fn(pb_clk, ctypes.byref(p_pos), ctypes.byref(p_qpc))
                clk_pos_fn(cap_clk, ctypes.byref(c_pos), ctypes.byref(c_qpc))
                samples.append((p_pos.value, p_qpc.value, c_pos.value, c_qpc.value))
                break

        _com_vtable_fn(pb_ac, 11, ctypes.c_long)(pb_ac)
        _com_vtable_fn(cap_ac, 11, ctypes.c_long)(cap_ac)

        if len(samples) < 2:
            return {"ok": False, "error": "Insufficient GetPosition samples collected"}
        p0, pq0, c0, cq0 = samples[0]
        p1, pq1, c1, cq1 = samples[-1]
        pb_dt_s = (pq1 - pq0) / 1e7
        pb_actual_hz = ((p1 - p0) / pb_freq.value) * target_sr / pb_dt_s
        pb_ppm = (pb_actual_hz - target_sr) / target_sr * 1e6

        cap_dt_s = (cq1 - cq0) / 1e7 if cq1 > cq0 else 0.0
        cap_stalled = (c1 == c0) or (cap_dt_s <= 0.0) or (cap_pkts == 0)
        res: dict[str, Any] = {
            "ok": True,
            "mode": mode_used,
            "nominal_hz": target_sr,
            "measured_seconds": round(pb_dt_s, 3),
            "pb_freq": pb_freq.value,
            "pb_actual_hz": round(pb_actual_hz, 4),
            "pb_ppm_vs_qpc": round(pb_ppm, 2),
            "cap_freq": cap_freq.value,
            "cap_pkts": cap_pkts,
            "cap_frames": cap_frames,
            "cap_nonzero_pkts": cap_nonzero,
            "cap_stalled": cap_stalled,
        }
        if not cap_stalled:
            cap_actual_hz = ((c1 - c0) / cap_freq.value) * target_sr / cap_dt_s
            cap_ppm = (cap_actual_hz - target_sr) / target_sr * 1e6
            rel_ppm = (cap_actual_hz - pb_actual_hz) / target_sr * 1e6
            res.update({
                "cap_actual_hz": round(cap_actual_hz, 4),
                "cap_ppm_vs_qpc": round(cap_ppm, 2),
                "rel_drift_ppm": round(rel_ppm, 2),
                "drift_samples_per_min": round((cap_actual_hz - pb_actual_hz) * 60.0, 2),
            })
        else:
            res["cap_note"] = (
                "usbaudio2.sys Capture (Line / EP 0x81) stalled at pos=0 (0 packets) in EventCallback mode "
                "(shared/WinMM waveIn also stalled at 0 bytes); CS 0x0F vs CS 0x0D drift must be measured "
                "under WinUSB or custom ds_orca_uac2.sys in the Windows 8.1 VM."
            )
        return res
    finally:
        k32.CloseHandle(pb_ev)
        k32.CloseHandle(cap_ev)
        _com_release(pb_clk)
        _com_release(cap_clk)
        _com_release(pb_render)
        _com_release(cap_client)
        _com_release(pb_ac)
        _com_release(cap_ac)


# ---------------------------------------------------------------------------
# Optional WinUSB Direct UAC2 Class Control Transfers (for VM / WinUSB mode)
# ---------------------------------------------------------------------------

class WINUSB_SETUP_PACKET(ctypes.Structure):
    _pack_ = 1
    _fields_ = [
        ("RequestType", ctypes.c_uint8),
        ("Request", ctypes.c_uint8),
        ("Value", ctypes.c_uint16),
        ("Index", ctypes.c_uint16),
        ("Length", ctypes.c_uint16),
    ]


def parse_uac2_s16_range(raw: bytes | None) -> list[dict[str, float]]:
    """Parse UAC2 2-byte signed Layout 2 RANGE response (1/256 dB subranges)."""
    if not raw or len(raw) < 2:
        return []
    num = struct.unpack_from("<H", raw, 0)[0]
    ranges: list[dict[str, float]] = []
    for i in range(num):
        if 2 + (i + 1) * 6 > len(raw):
            break
        mn, mx, res = struct.unpack_from("<hhH", raw, 2 + i * 6)
        ranges.append({
            "min_db": round(mn / 256.0, 3),
            "max_db": round(mx / 256.0, 3),
            "res_db": round(res / 256.0, 4),
        })
    return ranges


def encode_mixer_control_wvalue(mcn: int) -> int:
    """Encode UAC2 §5.2.5.4.1 MU_MIXER_CONTROL (CS=0x01) wValue for linear Mixer Control Number MCN."""
    return 0x0100 | (mcn & 0xFF)


def find_winusb_candidate_paths(
    vid: int = TARGET_VID,
    pid: int = TARGET_PID,
    winusb_guid: str | None = None,
) -> list[tuple[str, str]]:
    """Find candidate WinUSB device interface paths for VID/PID (custom GUID, registry MI_00 GUIDs, USB device GUID)."""
    guid_strs: list[str] = []
    if winusb_guid:
        guid_strs.append(winusb_guid)
    guid_strs.extend(_lookup_registry_interface_guids(vid, pid))
    guid_strs.append("{A5DCBF10-6530-11D2-901F-00C04FB951ED}")  # GUID_DEVINTERFACE_USB_DEVICE

    target_substr = f"VID_{vid:04X}&PID_{pid:04X}"
    seen_paths: set[str] = set()
    matches: list[tuple[str, str]] = []
    for g_str in guid_strs:
        try:
            g = GUID.from_str(g_str)
        except ValueError:
            continue
        for p, inst in enum_device_interfaces(g):
            if target_substr in inst.upper() and p.lower() not in seen_paths:
                seen_paths.add(p.lower())
                matches.append((p, inst))
    # Prefer MI_00 interfaces ahead of parent composite root
    matches.sort(key=lambda item: (0 if "MI_00" in item[1].upper() else 1, item[1]))
    return matches


def probe_winusb_uac2_controls(
    winusb_guid: str | None = None,
    vid: int = TARGET_VID,
    pid: int = TARGET_PID,
) -> dict[str, Any]:
    """Query UAC2 CS 0x0D/0x0F, FU 0x09/0x0B/0x11, and MIXER 0x12 directly when MI_00 is bound to WinUSB."""
    k32, _ = _setup_win32_apis()
    try:
        winusb = ctypes.WinDLL("winusb", use_last_error=True)
    except OSError as exc:
        return {"available": False, "reason": f"winusb.dll load failed: {exc}"}

    winusb.WinUsb_Initialize.argtypes = [wintypes.HANDLE, ctypes.POINTER(ctypes.c_void_p)]
    winusb.WinUsb_Initialize.restype = wintypes.BOOL
    winusb.WinUsb_Free.argtypes = [ctypes.c_void_p]
    winusb.WinUsb_Free.restype = wintypes.BOOL
    winusb.WinUsb_ControlTransfer.argtypes = [
        ctypes.c_void_p, WINUSB_SETUP_PACKET, ctypes.c_void_p, wintypes.ULONG,
        ctypes.POINTER(wintypes.ULONG), ctypes.c_void_p,
    ]
    winusb.WinUsb_ControlTransfer.restype = wintypes.BOOL

    matches = find_winusb_candidate_paths(vid, pid, winusb_guid=winusb_guid)
    if not matches:
        return {
            "available": False,
            "reason": f"No WinUSB interface found for VID_{vid:04X}&PID_{pid:04X} (expected on Win11 inbox usbaudio2.sys; use WinUSB in VM or pass --winusb-guid).",
        }

    for path, inst in matches:
        h = k32.CreateFileW(
            path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, None, OPEN_EXISTING, 0x40000000, None
        )
        if h == INVALID_HANDLE_VALUE:
            continue
        wusb_h = ctypes.c_void_p()
        try:
            if not winusb.WinUsb_Initialize(h, ctypes.byref(wusb_h)):
                continue

            def ctrl_in(req_code: int, wval: int, entity_id: int, length: int = 256) -> bytes | None:
                pkt = WINUSB_SETUP_PACKET(0xA1, req_code, wval, (entity_id << 8) | 0x00, length)
                buf = ctypes.create_string_buffer(length)
                xfer = wintypes.ULONG(0)
                if not winusb.WinUsb_ControlTransfer(wusb_h, pkt, buf, length, ctypes.byref(xfer), None):
                    return None
                return buf.raw[: xfer.value]

            out: dict[str, Any] = {
                "available": True,
                "path": path,
                "instance_id": inst,
                "clocks": {},
                "fus": {},
                "mixer": {},
            }
            for cs in (0x0D, 0x0F):
                cur_sr = ctrl_in(0x01, 0x0100, cs, 4)
                rng_sr = ctrl_in(0x02, 0x0100, cs, 256)
                clk_val = ctrl_in(0x01, 0x0200, cs, 1)
                ranges = []
                if rng_sr and len(rng_sr) >= 2:
                    num = struct.unpack_from("<H", rng_sr, 0)[0]
                    for i in range(num):
                        if 2 + (i + 1) * 12 <= len(rng_sr):
                            mn, mx, res = struct.unpack_from("<III", rng_sr, 2 + i * 12)
                            ranges.append({"min": mn, "max": mx, "res": res})
                out["clocks"][f"0x{cs:02X}"] = {
                    "cur_hz": struct.unpack_from("<I", cur_sr, 0)[0] if cur_sr and len(cur_sr) >= 4 else None,
                    "clk_valid": bool(clk_val[0]) if clk_val else None,
                    "ranges": ranges,
                }

            # FU 0x09: Master Mute (CN=0), Volume R/W on CN=1, CN=2 (bmaControls=[0x03, 0x0C, 0x0C])
            fu9_mute = ctrl_in(0x01, 0x0100, 0x09, 1)
            fu9_info: dict[str, Any] = {"mute_cn0": bool(fu9_mute[0]) if fu9_mute else None}
            for cn in (1, 2):
                v_cur = ctrl_in(0x01, 0x0200 | cn, 0x09, 2)
                v_rng = ctrl_in(0x02, 0x0200 | cn, 0x09, 64)
                fu9_info[f"vol_cn{cn}_cur_db"] = (
                    round(struct.unpack_from("<h", v_cur, 0)[0] / 256.0, 3) if v_cur and len(v_cur) >= 2 else None
                )
                fu9_info[f"vol_cn{cn}_range"] = parse_uac2_s16_range(v_rng)
            out["fus"]["0x09"] = fu9_info

            # FU 0x0B & FU 0x11: Master Mute + Volume on CN=0 (bmaControls=[0x0F, 0x00, 0x00])
            for fu in (0x0B, 0x11):
                mute = ctrl_in(0x01, 0x0100, fu, 1)
                vol_cur = ctrl_in(0x01, 0x0200, fu, 2)
                vol_rng = ctrl_in(0x02, 0x0200, fu, 64)
                out["fus"][f"0x{fu:02X}"] = {
                    "mute_cn0": bool(mute[0]) if mute else None,
                    "vol_cn0_cur_db": (
                        round(struct.unpack_from("<h", vol_cur, 0)[0] / 256.0, 3)
                        if vol_cur and len(vol_cur) >= 2
                        else None
                    ),
                    "vol_cn0_range": parse_uac2_s16_range(vol_rng),
                }

            # MIXER 0x12: MU_MIXER_CONTROL (CS=0x01, linear MCN 0..7 + 0xFF) and MU_CLUSTER_CONTROL (CS=0x02)
            mixer_entries: dict[str, Any] = {}
            for mcn in (0, 1, 2, 3, 4, 5, 6, 7, 0xFF):
                wval = encode_mixer_control_wvalue(mcn)
                m_cur = ctrl_in(0x01, wval, 0x12, 64)
                m_rng = ctrl_in(0x02, wval, 0x12, 64)
                if m_cur is not None or m_rng is not None:
                    mixer_entries[f"mcn_{mcn}"] = {
                        "cur_hex": m_cur.hex() if m_cur else None,
                        "cur_db": round(struct.unpack_from("<h", m_cur, 0)[0] / 256.0, 3) if m_cur and len(m_cur) == 2 else None,
                        "range": parse_uac2_s16_range(m_rng),
                    }
            cluster_cur = ctrl_in(0x01, 0x0200, 0x12, 16)
            if cluster_cur is not None:
                mixer_entries["cluster_cur_hex"] = cluster_cur.hex()
            out["mixer"]["0x12"] = mixer_entries
            return out
        finally:
            if wusb_h.value:
                winusb.WinUsb_Free(wusb_h)
            k32.CloseHandle(h)

    return {
        "available": False,
        "candidate_count": len(matches),
        "reason": "Found candidate device node(s) but WinUsb_Initialize failed (MI_00 owned by usbaudio2.sys).",
    }


# ---------------------------------------------------------------------------
# Report Generation
# ---------------------------------------------------------------------------

def render_markdown_report(
    usb_info: dict[str, Any],
    ks_info: list[dict[str, Any]],
    wasapi_info: dict[str, Any],
    winusb_info: dict[str, Any] | None,
) -> str:
    cfg: ParsedUac2Config = usb_info["parsed"]
    dd = usb_info["device_descriptor"]
    compat = usb_info.get("compatibility") or classify_porting_compatibility(cfg, usb_info["speed"])
    is_ds_orca = (
        dd.get("idVendor") == f"0x{TARGET_VID:04X}"
        and dd.get("idProduct") == f"0x{TARGET_PID:04X}"
    )
    prod_str = usb_info["strings"].get(dd.get("iProduct", 0), "").strip()
    title = (
        "# DS-ORCA MK3 Pre-Kernel Hardware Recon Report"
        if is_ds_orca
        else f"# {prod_str or 'USB Audio'} ({dd['idVendor']}:{dd['idProduct']}) Pre-Kernel Hardware Recon Report"
    )
    compat_reasons = "; ".join(compat["reasons"]) if compat["reasons"] else "None"
    lines: list[str] = [
        title,
        "",
        f"- **Generated:** {datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%d %H:%M:%S UTC')}",
        f"- **USB Path:** Hub `{usb_info['hub_instance']}`, Port `{usb_info['port']}`, Address `{usb_info['device_address']}`, Speed `{usb_info['speed']}`",
        f"- **Device Descriptor:** `VID={dd['idVendor']}`, `PID={dd['idProduct']}`, `bcdDevice={dd['bcdDevice']}`, `bcdUSB={dd['bcdUSB']}`, `Class={dd['bDeviceClass']}/{dd['bDeviceSubClass']}/{dd['bDeviceProtocol']}`",
        f"- **Porting Compatibility:** `{compat['verdict']}` (`PB={compat['playback_channels']}ch`, `CAP={compat['capture_channels']}ch`, `OUT_sync={compat['out_sync_type']}`, `feedback_ep={compat['has_feedback_ep']}`, reasons: {compat_reasons})",
        f"- **Configuration Descriptor:** `{len(usb_info['config_raw'])}` bytes, `bNumInterfaces={cfg.num_interfaces}`, DS-ORCA Topology Check: **{'PASS (0 errors)' if not usb_info['topology_errors'] else 'FAIL: ' + '; '.join(usb_info['topology_errors'])}**",
        "",
        "## 1. USB String Descriptors (ROM)",
        "",
        "| Index | String |",
        "|---|---|",
    ]
    for idx, val in sorted(usb_info["strings"].items()):
        lines.append(f"| `{idx}` | `{val}` |")

    lines.extend([
        "",
        "## 2. Live UAC2 Audio Control Topology (`IF 0`, `AC wTotalLength={}` bytes)".format(cfg.ac_total_length),
        "",
        f"- **Clock Sources:**",
    ])
    for cid, c in sorted(cfg.clock_sources.items()):
        lines.append(f"  - `CS 0x{cid:02X}`: `bmAttributes=0x{c['bmAttributes']:02X}`, `bmControls=0x{c['bmControls']:02X}`, `bAssocTerminal={c['bAssocTerminal']}`")
    lines.append("- **Terminals & Units:**")
    for tid, t in sorted(cfg.input_terminals.items()):
        lines.append(f"  - `IT 0x{tid:02X}`: `wTerminalType=0x{t['wTerminalType']:04X}`, `clk=0x{t['bCSourceID']:02X}`, `ch={t['bNrChannels']}`, `chCfg=0x{t['bmChannelConfig']:08X}`")
    for tid, t in sorted(cfg.output_terminals.items()):
        lines.append(f"  - `OT 0x{tid:02X}`: `wTerminalType=0x{t['wTerminalType']:04X}`, `src=0x{t['bSourceID']:02X}`, `clk=0x{t['bCSourceID']:02X}`")
    for uid, m in sorted(cfg.mixer_units.items()):
        srcs = ", ".join(f"0x{s:02X}" for s in m["sources"])
        lines.append(f"  - `MIXER 0x{uid:02X}`: `sources=[{srcs}]`, `ch={m['bNrChannels']}`, `chCfg=0x{m['bmChannelConfig']:08X}`")
    for uid, f in sorted(cfg.feature_units.items()):
        ctrls = ", ".join(f"0x{x:08X}" for x in f["bmaControls"])
        lines.append(f"  - `FU 0x{uid:02X}`: `src=0x{f['bSourceID']:02X}`, `bmaControls=[{ctrls}]`")

    lines.extend([
        "",
        "## 3. Streaming Interfaces & Endpoints (`IF 0`–`IF 3`)",
        "",
        "| IF | Alt | Class/Sub/Proto | Endpoint | bmAttr | MaxPacket | bInterval | Subslot / Bits |",
        "|---|---|---|---|---|---|---|---|",
    ])
    for iface in cfg.interfaces:
        ifn, alt = iface["if_num"], iface["alt"]
        eps = [e for e in cfg.endpoints if e["if_num"] == ifn and e["alt"] == alt]
        fmt = iface["format"]
        fmt_str = f"{fmt['bSubslotSize']}B / {fmt['bBitResolution']}-bit" if fmt else "-"
        if not eps:
            lines.append(f"| `{ifn}` | `{alt}` | `{iface['class']:02X}/{iface['subclass']:02X}/{iface['protocol']:02X}` | `-` | `-` | `-` | `-` | {fmt_str} |")
        else:
            for e in eps:
                lines.append(
                    f"| `{ifn}` | `{alt}` | `{iface['class']:02X}/{iface['subclass']:02X}/{iface['protocol']:02X}` | "
                    f"`0x{e['address']:02X}` | `0x{e['bmAttributes']:02X}` | `{e['wMaxPacketSize']}` | `{e['bInterval']}` | {fmt_str} |"
                )

    lines.extend([
        "",
        "## 4. Windows `usbaudio2.sys` WASAPI Format Matrix",
        "",
        f"- **Render Endpoint:** `{wasapi_info['playback_name']}` (Shared Mix Format: `{wasapi_info['playback_mix_format']}`)",
        f"- **Capture Endpoint:** `{wasapi_info['capture_name']}` (Shared Mix Format: `{wasapi_info['capture_mix_format']}`)",
        "",
        "| Side | Rate (Hz) | PCM16 Excl | PCM24_packed Excl | PCM24_in_32 Excl | PCM32 Excl | Shared (Any) |",
        "|---|---|---|---|---|---|---|",
    ])
    for side in ("playback", "capture"):
        for sr in TARGET_RATES:
            r = wasapi_info["format_matrix"][side][sr]
            sh_any = any(v["shared"] for v in r.values())
            lines.append(
                f"| {side} | `{sr}` | {r['PCM16']['excl']} ({r['PCM16']['excl_hr']}) | "
                f"{r['PCM24_packed']['excl']} ({r['PCM24_packed']['excl_hr']}) | "
                f"{r['PCM24_in_32']['excl']} ({r['PCM24_in_32']['excl_hr']}) | "
                f"{r['PCM32']['excl']} ({r['PCM32']['excl_hr']}) | {sh_any} |"
            )

    lines.extend([
        "",
        "## 5. Exclusive-Mode Rate-Switch Latency (`usbaudio2.sys`)",
        "",
        "| Target Rate (Hz) | Status | Init+Start Time (ms) |",
        "|---|---|---|",
    ])
    for item in wasapi_info["rate_switch_latencies"]:
        lines.append(f"| `{item['rate']}` | {'OK' if item['ok'] else item.get('hr', 'FAIL')} | `{item.get('ms', '-')}` |")

    lines.extend([
        "",
        "## 6. Feature Unit (`FU 0x09` / `FU 0x0B`) dB Ranges & KS Topology",
        "",
        f"- **Playback `IAudioEndpointVolume` (`FU 0x09`):** `{wasapi_info['playback_volume']}`",
        f"- **Capture `IAudioEndpointVolume` (`FU 0x0B`):** `{wasapi_info['capture_volume']}`",
    ])
    for kf in ks_info:
        nodes_interesting = [n for n in kf["nodes"] if "kind" in n]
        pins_interesting = [p for p in kf["pins"] if p["audio_ranges"]]
        if not nodes_interesting and not pins_interesting:
            continue
        ref = kf["path"].split("\\")[-1]
        lines.append(f"- **KS Filter (`{ref}`):** `{kf['instance_id']}`")
        for n in nodes_interesting:
            lines.append(f"  - Node `{n['node_id']}` (`{n['kind']}`): `{n}`")
        for p in pins_interesting:
            lines.append(f"  - Pin `{p['pin_id']}` Audio Ranges: `{p['audio_ranges']}`")

    lines.extend([
        "",
        "## 7. Simultaneous Playback (`CS 0x0D`) vs Capture (`CS 0x0F`) Clock Drift",
        "",
    ])
    d = wasapi_info["drift"]
    if d.get("ok"):
        lines.extend([
            f"- **Stream Mode:** `{d['mode']}` @ `{d['nominal_hz']} Hz` over `{d['measured_seconds']} s`",
            f"- **Playback (`CS 0x0D`):** `{d['pb_actual_hz']} Hz` (`{d['pb_ppm_vs_qpc']:+.2f} ppm` vs QPC, `IAudioClock freq={d['pb_freq']}`)",
        ])
        if d.get("cap_stalled"):
            lines.extend([
                f"- **Capture (`CS 0x0F` / `EP 0x81`):** **STALLED on Win11 `usbaudio2.sys`** (`cap_pkts={d['cap_pkts']}`, `cap_frames={d['cap_frames']}`, `cap_nonzero_pkts={d['cap_nonzero_pkts']}`, `IAudioClock freq={d['cap_freq']}`)",
                f"- **Diagnosis:** {d['cap_note']}",
            ])
        else:
            lines.extend([
                f"- **Capture (`CS 0x0F`):** `{d['cap_actual_hz']} Hz` (`{d['cap_ppm_vs_qpc']:+.2f} ppm` vs QPC, `IAudioClock freq={d['cap_freq']}`)",
                f"- **Relative Skew (Capture - Playback):** `{d['rel_drift_ppm']:+.2f} ppm` (`{d['drift_samples_per_min']:+.2f} samples/min`)",
            ])
    else:
        lines.append(f"- **Drift Measurement Error:** `{d}`")

    lines.extend([
        "",
        "## 8. Direct WinUSB UAC2 Control Transfers",
        "",
        f"- Result: `{winusb_info if winusb_info is not None else 'Skipped (--winusb not passed; run inside VM with WinUSB bound to MI_00)'}`",
    ])

    lines.extend([
        "",
        f"## 9. Raw {len(usb_info['config_raw'])}-Byte Configuration Descriptor (Hex)",
        "",
        "```text",
        usb_info["config_raw"].hex(),
        "```",
        "",
    ])
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# Self-Tests (Descriptor Parser & Topology Validator)
# ---------------------------------------------------------------------------

def _build_synthetic_valid_uac2_blob() -> bytes:
    """Build a synthetic 421-byte UAC2 config descriptor matching DS-ORCA MK3 spec."""
    cs_0d = struct.pack("<BBBBBBBB", 8, 0x24, 0x0A, 0x0D, 0x07, 0x07, 0x00, 0x00)
    cs_0f = struct.pack("<BBBBBBBB", 8, 0x24, 0x0A, 0x0F, 0x03, 0x07, 0x00, 0x00)
    it_01 = struct.pack("<BBBBHBBBIBHB", 17, 0x24, 0x02, 0x01, 0x0101, 0x00, 0x0D, 0, 0x00000000, 0, 0, 0)
    it_03 = struct.pack("<BBBBHBBBIBHB", 17, 0x24, 0x02, 0x03, 0x0603, 0x00, 0x0F, 2, 0x00000003, 0, 0, 0)
    ot_05 = struct.pack("<BBBBHBBBHB", 12, 0x24, 0x03, 0x05, 0x0301, 0x00, 0x09, 0x0D, 0x0000, 0)
    ot_07 = struct.pack("<BBBBHBBBHB", 12, 0x24, 0x03, 0x07, 0x0101, 0x00, 0x0B, 0x0F, 0x0000, 0)
    mixer_12 = struct.pack("<BBBBBBBBIBBBB", 16, 0x24, 0x04, 0x12, 2, 0x01, 0x11, 2, 0x00000003, 0, 0, 0, 0)
    fu_09 = struct.pack("<BBBBBIIIB", 18, 0x24, 0x06, 0x09, 0x12, 0x03, 0x0C, 0x0C, 0)
    fu_0b = struct.pack("<BBBBBIIIB", 18, 0x24, 0x06, 0x0B, 0x03, 0x0F, 0x0F, 0x0F, 0)
    fu_11 = struct.pack("<BBBBBIIIB", 18, 0x24, 0x06, 0x11, 0x03, 0x0F, 0x0F, 0x0F, 0)
    ac_body = cs_0d + cs_0f + it_01 + it_03 + ot_05 + ot_07 + mixer_12 + fu_09 + fu_0b + fu_11
    ac_hdr = struct.pack("<BBBHBHB", 9, 0x24, 0x01, 0x0200, 0x0A, 9 + len(ac_body), 0x00)
    ac_all = ac_hdr + ac_body

    iad_0 = struct.pack("<BBBBBBBB", 8, 0x0B, 0, 3, 0x01, 0x00, 0x20, 0)
    if_0 = struct.pack("<BBBBBBBBB", 9, 0x04, 0, 0, 1, 0x01, 0x01, 0x20, 0)
    ep_8f = struct.pack("<BBBBHB", 7, 0x05, 0x8F, 0x03, 6, 4)

    if_1_0 = struct.pack("<BBBBBBBBB", 9, 0x04, 1, 0, 0, 0x01, 0x02, 0x20, 0)
    if_1_1 = struct.pack("<BBBBBBBBB", 9, 0x04, 1, 1, 1, 0x01, 0x02, 0x20, 0)
    as_gen_1 = struct.pack("<BBBBBBIBIB", 16, 0x24, 0x01, 0x01, 0x00, 0x01, 0x00000001, 2, 0x00000003, 0)
    fmt_16 = struct.pack("<BBBBBB", 6, 0x24, 0x02, 0x01, 2, 16)
    ep_03_16 = struct.pack("<BBBBHB", 7, 0x05, 0x03, 0x0D, 104, 1)
    cs_ep_1 = struct.pack("<BBBBBBH", 8, 0x25, 0x01, 0x00, 0x00, 0x00, 0x0000)

    if_1_2 = struct.pack("<BBBBBBBBB", 9, 0x04, 1, 2, 1, 0x01, 0x02, 0x20, 0)
    fmt_24 = struct.pack("<BBBBBB", 6, 0x24, 0x02, 0x01, 3, 24)
    ep_03_24 = struct.pack("<BBBBHB", 7, 0x05, 0x03, 0x0D, 156, 1)

    if_2_0 = struct.pack("<BBBBBBBBB", 9, 0x04, 2, 0, 0, 0x01, 0x02, 0x20, 0)
    if_2_1 = struct.pack("<BBBBBBBBB", 9, 0x04, 2, 1, 1, 0x01, 0x02, 0x20, 0)
    as_gen_2 = struct.pack("<BBBBBBIBIB", 16, 0x24, 0x01, 0x07, 0x00, 0x01, 0x00000001, 2, 0x00000003, 0)
    ep_81_16 = struct.pack("<BBBBHB", 7, 0x05, 0x81, 0x05, 104, 1)
    if_2_2 = struct.pack("<BBBBBBBBB", 9, 0x04, 2, 2, 1, 0x01, 0x02, 0x20, 0)
    ep_81_24 = struct.pack("<BBBBHB", 7, 0x05, 0x81, 0x05, 156, 1)

    if_3 = struct.pack("<BBBBBBBBB", 9, 0x04, 3, 0, 1, 0x03, 0x00, 0x00, 0)
    hid_desc = struct.pack("<BBHBBBH", 9, 0x21, 0x0111, 0, 1, 0x22, 32)
    ep_84 = struct.pack("<BBBBHB", 7, 0x05, 0x84, 0x03, 16, 4)

    body = (
        iad_0 + if_0 + ac_all + ep_8f
        + if_1_0
        + if_1_1 + as_gen_1 + fmt_16 + ep_03_16 + cs_ep_1
        + if_1_2 + as_gen_1 + fmt_24 + ep_03_24 + cs_ep_1
        + if_2_0
        + if_2_1 + as_gen_2 + fmt_16 + ep_81_16 + cs_ep_1
        + if_2_2 + as_gen_2 + fmt_24 + ep_81_24 + cs_ep_1
        + if_3 + hid_desc + ep_84
    )
    cfg_hdr = struct.pack("<BBHBBBBB", 9, 0x02, 9 + len(body), 4, 1, 0, 0x80, 250)
    return cfg_hdr + body


class Uac2ProbeSelfTests(unittest.TestCase):
    def test_valid_uac2_topology(self) -> None:
        blob = _build_synthetic_valid_uac2_blob()
        parsed = parse_uac2_config_descriptor(blob)
        errors = validate_ds_orca_topology(parsed)
        self.assertEqual(errors, [])

    def test_rejects_empty_and_truncated(self) -> None:
        with self.assertRaises(Uac2ParseError):
            parse_uac2_config_descriptor(b"")
        blob = _build_synthetic_valid_uac2_blob()
        with self.assertRaises(Uac2ParseError):
            parse_uac2_config_descriptor(blob[:-5])

    def test_rejects_zero_blength(self) -> None:
        blob = bytearray(_build_synthetic_valid_uac2_blob())
        blob[9] = 0
        with self.assertRaises(Uac2ParseError):
            parse_uac2_config_descriptor(bytes(blob))

    def test_detects_wrong_ep03_attributes(self) -> None:
        blob = bytearray(_build_synthetic_valid_uac2_blob())
        idx = blob.find(struct.pack("<BBBBHB", 7, 0x05, 0x03, 0x0D, 156, 1))
        self.assertGreater(idx, 0)
        blob[idx + 3] = 0x05
        parsed = parse_uac2_config_descriptor(bytes(blob))
        errors = validate_ds_orca_topology(parsed)
        self.assertTrue(any("EP 0x03" in e for e in errors))

    def test_ks_stepping_long_sizeof_and_parse(self) -> None:
        self.assertEqual(ctypes.sizeof(KSPROPERTY_STEPPING_LONG), 12)
        total_min = (
            ctypes.sizeof(KSPROPERTY_DESCRIPTION)
            + ctypes.sizeof(KSPROPERTY_MEMBERSHEADER)
            + ctypes.sizeof(KSPROPERTY_STEPPING_LONG)
        )
        self.assertEqual(total_min, 68)
        desc = KSPROPERTY_DESCRIPTION(AccessFlags=3, DescriptionSize=68, MembersListCount=1)
        mem = KSPROPERTY_MEMBERSHEADER(MembersFlags=2, MembersSize=12, MembersCount=1, Flags=0)
        step = KSPROPERTY_STEPPING_LONG(SteppingDelta=65536, Minimum=-45 * 65536, Maximum=0)
        blob = bytes(desc) + bytes(mem) + bytes(step)
        self.assertEqual(len(blob), 68)
        parsed = parse_ks_stepping_long_range(blob)
        self.assertEqual(parsed, {"min_db": -45.0, "max_db": 0.0, "step_db": 1.0})

    def test_uac2_s16_range_parse(self) -> None:
        raw = struct.pack("<HhhH", 1, -45 * 256, 0, 256)
        self.assertEqual(parse_uac2_s16_range(raw), [{"min_db": -45.0, "max_db": 0.0, "res_db": 1.0}])

    def test_mixer_control_wvalue_encoding(self) -> None:
        expected = {mcn: 0x0100 + mcn for mcn in range(8)}
        expected[0xFF] = 0x01FF
        for mcn, wval in expected.items():
            self.assertEqual(encode_mixer_control_wvalue(mcn), wval)

    def test_parse_usb_id_valid_and_invalid(self) -> None:
        self.assertEqual(parse_usb_id("0x0D8C"), 0x0D8C)
        self.assertEqual(parse_usb_id("0270"), 0x0270)
        self.assertEqual(parse_usb_id("0xFFFF"), 0xFFFF)
        self.assertEqual(parse_usb_id("255"), 255)
        for bad in ("", "0xZZZZ", "0x10000", "-1"):
            with self.assertRaises(argparse.ArgumentTypeError):
                parse_usb_id(bad)

    def test_classify_compat_ds_orca_2x2_same(self) -> None:
        parsed = parse_uac2_config_descriptor(_build_synthetic_valid_uac2_blob())
        res = classify_porting_compatibility(parsed, "HighSpeed")
        self.assertEqual(res["verdict"], "compatible_same")
        self.assertEqual(res["reasons"], [])
        self.assertEqual(res["playback_channels"], 2)
        self.assertEqual(res["capture_channels"], 2)
        self.assertEqual(res["out_sync_type"], "Synchronous")
        self.assertFalse(res["has_feedback_ep"])

    def test_classify_compat_extra_channels_allowed(self) -> None:
        blob = bytearray(_build_synthetic_valid_uac2_blob())
        as_gen_1 = struct.pack("<BBBBBBIBIB", 16, 0x24, 0x01, 0x01, 0x00, 0x01, 0x00000001, 2, 0x00000003, 0)
        as_gen_4ch = struct.pack("<BBBBBBIBIB", 16, 0x24, 0x01, 0x01, 0x00, 0x01, 0x00000001, 4, 0x0000000F, 0)
        blob = bytes(blob).replace(as_gen_1, as_gen_4ch)
        parsed = parse_uac2_config_descriptor(blob)
        res = classify_porting_compatibility(parsed, "HighSpeed")
        self.assertEqual(res["verdict"], "compatible_extra_channels")
        self.assertEqual(res["playback_channels"], 4)
        self.assertEqual(res["capture_channels"], 2)

    def test_classify_compat_rejects_async_out_and_feedback(self) -> None:
        # 1) Asynchronous Isoch OUT endpoint (bmAttributes 0x0D -> 0x05)
        blob = bytearray(_build_synthetic_valid_uac2_blob())
        for mps in (104, 156):
            ep = struct.pack("<BBBBHB", 7, 0x05, 0x03, 0x0D, mps, 1)
            idx = blob.find(ep)
            self.assertGreater(idx, 0)
            blob[idx + 3] = 0x05
        parsed = parse_uac2_config_descriptor(bytes(blob))
        res = classify_porting_compatibility(parsed, "HighSpeed")
        self.assertEqual(res["verdict"], "incompatible")
        self.assertEqual(res["out_sync_type"], "Asynchronous")
        self.assertTrue(any("Async" in r or "Synchronous" in r for r in res["reasons"]))

        # 2) Explicit feedback IN endpoint (bmAttributes & 0x30 == 0x10) on playback interface
        parsed_fb = parse_uac2_config_descriptor(_build_synthetic_valid_uac2_blob())
        parsed_fb.endpoints.append(
            {"if_num": 1, "alt": 1, "address": 0x83, "bmAttributes": 0x11, "wMaxPacketSize": 4, "bInterval": 1}
        )
        res_fb = classify_porting_compatibility(parsed_fb, "HighSpeed")
        self.assertEqual(res_fb["verdict"], "incompatible")
        self.assertTrue(res_fb["has_feedback_ep"])

    def test_classify_compat_rejects_uac1_and_fullspeed(self) -> None:
        parsed_fs = parse_uac2_config_descriptor(_build_synthetic_valid_uac2_blob())
        res_fs = classify_porting_compatibility(parsed_fs, "FullSpeed")
        self.assertEqual(res_fs["verdict"], "incompatible")
        self.assertTrue(any("HighSpeed" in r for r in res_fs["reasons"]))

        parsed_uac1 = parse_uac2_config_descriptor(_build_synthetic_valid_uac2_blob())
        parsed_uac1.ac_bcd_adc = 0x0100
        res_uac1 = classify_porting_compatibility(parsed_uac1, "HighSpeed")
        self.assertEqual(res_uac1["verdict"], "incompatible")
        self.assertTrue(any("UAC" in r or "0x0200" in r for r in res_uac1["reasons"]))

    def test_classify_compat_rejects_missing_as_general(self) -> None:
        parsed = parse_uac2_config_descriptor(_build_synthetic_valid_uac2_blob())
        for iface in parsed.interfaces:
            if iface["if_num"] in (1, 2) and iface["alt"] > 0:
                iface["as_general"] = None
        res = classify_porting_compatibility(parsed, "HighSpeed")
        self.assertEqual(res["verdict"], "incompatible")
        self.assertEqual(res["playback_channels"], 0)
        self.assertEqual(res["capture_channels"], 0)
        self.assertTrue(any("AS_GENERAL" in r for r in res["reasons"]))

    def test_uac1_mixer_unit_parse_error_converts_to_incompatible(self) -> None:
        if_0 = struct.pack("<BBBBBBBBB", 9, 0x04, 0, 0, 0, 0x01, 0x01, 0x00, 0)
        ac_hdr = struct.pack("<BBBHBHB", 9, 0x24, 0x01, 0x0100, 0x00, 9 + 13, 0x00)
        # UAC 1.0 2-input Mixer Unit is 13 bytes, whereas UAC 2.0 requires >= 5 + 2 + 8 = 15 bytes
        uac1_mixer = struct.pack("<BBBBBBBBBBBBB", 13, 0x24, 0x04, 0x12, 2, 0x01, 0x02, 2, 0x03, 0x00, 0x00, 0x00, 0x00)
        body = if_0 + ac_hdr + uac1_mixer
        cfg = struct.pack("<BBHBBBBB", 9, 0x02, 9 + len(body), 1, 1, 0, 0x80, 50) + body

        with self.assertRaises(Uac2ParseError):
            parse_uac2_config_descriptor(cfg)

        parsed, topo_errors, compat = _parse_live_usb_config(cfg, "HighSpeed")
        self.assertIsNone(parsed)
        self.assertEqual(len(topo_errors), 1)
        self.assertEqual(compat["verdict"], "incompatible")
        self.assertTrue(any("Non-UAC2 or malformed audio descriptor" in r for r in compat["reasons"]))


def run_self_tests() -> int:
    suite = unittest.defaultTestLoader.loadTestsFromTestCase(Uac2ProbeSelfTests)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return 0 if result.wasSuccessful() else 1


def main() -> int:
    parser = argparse.ArgumentParser(description="DS-ORCA MK3 / UAC2 hardware probe")
    parser.add_argument("--self-test", action="store_true", help="Run descriptor parser self-tests")
    parser.add_argument("--list", action="store_true", help="List connected USB Audio devices across Windows USB hubs")
    parser.add_argument(
        "--vid",
        type=parse_usb_id,
        default=TARGET_VID,
        help=f"Target USB Vendor ID in hex or decimal (4-digit values treated as hex; default: 0x{TARGET_VID:04X})",
    )
    parser.add_argument(
        "--pid",
        type=parse_usb_id,
        default=TARGET_PID,
        help=f"Target USB Product ID in hex or decimal (4-digit values treated as hex; default: 0x{TARGET_PID:04X})",
    )
    parser.add_argument(
        "--check-compat",
        action="store_true",
        help="Check UAC2 porting compatibility for the target --vid/--pid device",
    )
    parser.add_argument("--report", metavar="PATH", help="Run live hardware recon and write Markdown report")
    parser.add_argument("--drift-seconds", type=float, default=60.0, help="Drift measurement duration in seconds")
    parser.add_argument("--winusb", action="store_true", help="Query direct UAC2 control requests via WinUSB")
    parser.add_argument("--winusb-guid", metavar="GUID", help="Optional WinUSB DeviceInterfaceGUID for MI_00")
    args = parser.parse_args()

    if args.self_test:
        return run_self_tests()

    if args.list:
        devices = list_usb_audio_devices()
        if not devices:
            print("No connected USB Audio devices found.")
            return 0
        for dev in devices:
            c = dev["compatibility"]
            label = " ".join(p for p in (dev["manufacturer"], dev["product"]) if p) or "(no USB product string)"
            print(
                f"{dev['vid_hex']}:{dev['pid_hex']}  {label} | {dev['speed']} | "
                f"bcdADC=0x{dev['bcd_adc']:04X} | PB={c['playback_channels']}ch CAP={c['capture_channels']}ch | "
                f"OUT_sync={c['out_sync_type']} feedback={c['has_feedback_ep']} | verdict={c['verdict']}"
            )
            for reason in c["reasons"]:
                print(f"    - {reason}")
        return 0

    if args.check_compat:
        usb_info = probe_live_usb_descriptors(vid=args.vid, pid=args.pid)
        c = usb_info["compatibility"]
        dd = usb_info["device_descriptor"]
        prod = usb_info["strings"].get(dd["iProduct"], "").strip()
        print(
            f"VID_{args.vid:04X}&PID_{args.pid:04X} ({prod or 'unknown'}) | "
            f"speed={c['speed']} bcdADC=0x{c['ac_bcd_adc']:04X} | "
            f"PB={c['playback_channels']}ch CAP={c['capture_channels']}ch | "
            f"OUT_sync={c['out_sync_type']} feedback={c['has_feedback_ep']} | verdict={c['verdict']}"
        )
        for reason in c["reasons"]:
            print(f"  - {reason}")
        return 0 if c["verdict"] != "incompatible" else 2

    if args.report:
        is_ds_orca = args.vid == TARGET_VID and args.pid == TARGET_PID
        print("[1/4] Probing live USB descriptors from hub...")
        usb_info = probe_live_usb_descriptors(vid=args.vid, pid=args.pid)
        compat = usb_info["compatibility"]
        print(
            f"      Found VID_{args.vid:04X}&PID_{args.pid:04X} on port {usb_info['port']} "
            f"({usb_info['speed']}), cfg={len(usb_info['config_raw'])}B, "
            f"compat={compat['verdict']}, topo_errors={usb_info['topology_errors']}"
        )
        if usb_info["parsed"] is None:
            print(
                f"ERROR: Device VID_{args.vid:04X}&PID_{args.pid:04X} has non-UAC2 or malformed descriptors "
                f"(verdict={compat['verdict']}):",
                file=sys.stderr,
            )
            for reason in compat["reasons"]:
                print(f"  - {reason}", file=sys.stderr)
            return 2
        print("[2/4] Probing KS filter properties on usbaudio2.sys...")
        ks_info = probe_ks_properties(f"VID_{args.vid:04X}&PID_{args.pid:04X}")
        print(f"      Found {len(ks_info)} KS filter(s)")
        dd = usb_info["device_descriptor"]
        prod_name = usb_info["strings"].get(dd["iProduct"], "").strip()
        endpoint_substr = "DS-ORCA MK3" if is_ds_orca else (prod_name or f"VID_{args.vid:04X}&PID_{args.pid:04X}")
        print(f"[3/4] Probing WASAPI format matrix + rate switch + {args.drift_seconds}s simultaneous clock drift...")
        wasapi_info = probe_wasapi_and_drift(args.drift_seconds, endpoint_substr=endpoint_substr)
        print(f"      Drift result: {wasapi_info['drift']}")
        winusb_info = None
        if args.winusb:
            print("[4/4] Probing WinUSB direct UAC2 controls...")
            winusb_info = probe_winusb_uac2_controls(winusb_guid=args.winusb_guid, vid=args.vid, pid=args.pid)
        else:
            print("[4/4] Skipping WinUSB direct controls (--winusb not passed)")
        md = render_markdown_report(usb_info, ks_info, wasapi_info, winusb_info)
        with open(args.report, "w", encoding="utf-8") as f:
            f.write(md)
        print(f"Wrote recon report to {args.report}")
        if is_ds_orca and usb_info["topology_errors"]:
            print("WARNING: Topology verification reported mismatches!", file=sys.stderr)
            return 2
        return 0

    if args.winusb:
        res = probe_winusb_uac2_controls(winusb_guid=args.winusb_guid, vid=args.vid, pid=args.pid)
        print(res)
        return 0 if res.get("available") else 1

    parser.print_help()
    return 1


if __name__ == "__main__":
    sys.exit(main())
