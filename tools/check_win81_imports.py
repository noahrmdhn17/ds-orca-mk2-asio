#!/usr/bin/env python3
"""Static PE import table and subsystem validator for Windows Vista+ (x64/x86) WDM drivers and user-mode PEs."""

from __future__ import annotations

import argparse
import struct
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable

IMAGE_FILE_MACHINE_I386 = 0x014C
IMAGE_FILE_MACHINE_AMD64 = 0x8664
IMAGE_NT_OPTIONAL_HDR32_MAGIC = 0x010B
IMAGE_NT_OPTIONAL_HDR64_MAGIC = 0x020B
IMAGE_SUBSYSTEM_NATIVE = 1
IMAGE_SUBSYSTEM_WINDOWS_GUI = 2
IMAGE_SUBSYSTEM_WINDOWS_CUI = 3

MAX_VISTA_MAJOR = 6
MAX_VISTA_MINOR = 0

ALLOWED_KERNEL_DLLS = frozenset({
    "ntoskrnl.exe",
    "hal.dll",
    "portcls.sys",
    "usbd.sys",
})

FORBIDDEN_SYMBOLS = frozenset({
    # KMDF framework entrypoints
    "WdfVersionBind",
    "WdfVersionUnbind",
    "WdfVersionBindClass",
    "WdfVersionUnbindClass",
    # Windows 7+ APIs (absent from Windows Vista RTM/SP1/SP2)
    "PcUnregisterAdapterPowerManagement",
    "KeQueryUnbiasedInterruptTime",
    # Windows 8+ APIs (absent from Windows Vista/7)
    "ExAllocatePoolWithTagPriority",
    "MmAllocateContiguousNodeMemory",
    "PoFxRegisterDevice",
    "PoFxUnregisterDevice",
    "PoFxActivateComponent",
    "PoFxIdleComponent",
    "PoFxCompleteIdleState",
    "IoIsInitiator32bitProcess",
    # Windows 10+ pool APIs (absent from Windows 7/8.1 ntoskrnl.exe)
    "ExAllocatePool2",
    "ExAllocatePool3",
    "ExAllocatePoolZero",
    "ExAllocatePoolUninitialized",
    "ExAllocatePoolPriorityZero",
    "ExAllocatePoolPriorityUninitialized",
    "ExAllocatePoolQuotaZero",
    "ExAllocatePoolQuotaUninitialized",
    "ExPoolZeroingNativelySupported",
    # Windows 10+ I/O & PnP APIs
    "IoGetActivityIdIrp",
    "IoSetActivityIdIrp",
    "IoAllocateActivityIdIrp",
    "IoFreeActivityIdIrp",
    "IoPropagateActivityIdToThread",
    "IoGetDeviceDirectory",
    "IoOpenDriverRegistryKey",
    "IoOpenDeviceInterfaceRegistryKey",
    "IoReportInterruptActive",
    "IoReportInterruptInactive",
    "IoSetShareAccessEx",
    "IoBuildPoFxPowerControl",
    "IoGetGenericIrpExtension",
    "IoSetGenericIrpExtension",
    # Windows 10+ Kernel / Timer / Memory / Runtime APIs
    "KeQueryUnbiasedInterruptTimePrecise",
    "KeQueryInterruptTimePrecise",
    "KeQuerySystemTimePrecise",
    "KeSetTargetProcessorDpcEx",
    "MmAllocateMdlForIoSpace",
    "MmFreePagesFromMdlEx",
    "MmProtectDriverSection",
    "MmAllocateMappingAddressEx",
    "PsGetProcessStartKey",
    "PsCreateSystemThreadEx",
    "RtlIsStateSeparationEnabled",
    "RtlGetDeviceFamilyInfoEnum",
    "RtlQueryPackageIdentity",
    "RtlQueryRegistryValuesEx",
    "ExGetFirmwareEnvironmentVariable",
    "ExSetFirmwareEnvironmentVariable",
    # Windows 10+ PortCls / USBD exports
    "PcRegisterPhysicalConnectionFromExternal",
    "PcRegisterPhysicalConnectionToExternal",
    "PcPostPowerStateChange",
    "USBD_CreateHandle",
    "USBD_CloseHandle",
    "USBD_UrbAllocate",
    "USBD_IsochUrbAllocate",
})

FORBIDDEN_X86_SYMBOLS = frozenset({
    "IoIs32bitProcess",
})

FORBIDDEN_USERMODE_SYMBOLS = frozenset({
    # Windows 7+ user-mode APIs (absent from Windows Vista)
    "ChangeWindowMessageFilterEx",
})

FORBIDDEN_PREFIXES = ("Wdf",)


@dataclass
class PeSection:
    name: str
    virtual_size: int
    virtual_address: int
    raw_size: int
    raw_offset: int


@dataclass
class PeAuditResult:
    machine: int = 0
    subsystem: int = 0
    os_version: tuple[int, int] = (0, 0)
    subsystem_version: tuple[int, int] = (0, 0)
    imports: dict[str, list[str]] = field(default_factory=dict)
    delay_imports: dict[str, list[str]] = field(default_factory=dict)
    errors: list[str] = field(default_factory=list)

    @property
    def ok(self) -> bool:
        return len(self.errors) == 0


def _rva_to_offset(rva: int, sections: list[PeSection], data_len: int) -> int | None:
    if rva == 0:
        return None
    for sec in sections:
        span = max(sec.virtual_size, sec.raw_size)
        if sec.virtual_address <= rva < sec.virtual_address + span:
            delta = rva - sec.virtual_address
            if delta < sec.raw_size:
                off = sec.raw_offset + delta
                if off < data_len:
                    return off
            return None
    if rva < data_len:
        return rva
    return None


def _read_cstr(data: bytes, offset: int | None) -> str:
    if offset is None or offset < 0 or offset >= len(data):
        return ""
    end = data.find(b"\x00", offset)
    if end == -1:
        end = len(data)
    return data[offset:end].decode("ascii", errors="replace")


def _parse_import_thunks(
    data: bytes,
    sections: list[PeSection],
    ilt_rva: int,
    is_pe32_plus: bool,
) -> list[str]:
    names: list[str] = []
    thunk_off = _rva_to_offset(ilt_rva, sections, len(data))
    if thunk_off is None:
        return names

    step = 8 if is_pe32_plus else 4
    ordinal_bit = (1 << 63) if is_pe32_plus else (1 << 31)
    fmt = "<Q" if is_pe32_plus else "<I"

    pos = thunk_off
    while pos + step <= len(data):
        val = struct.unpack_from(fmt, data, pos)[0]
        if val == 0:
            break
        if val & ordinal_bit:
            names.append(f"ORDINAL#{val & 0xFFFF}")
        else:
            hint_name_rva = val & 0x7FFFFFFF
            hn_off = _rva_to_offset(hint_name_rva, sections, len(data))
            if hn_off is None or hn_off + 2 >= len(data):
                names.append(f"<invalid-rva:0x{hint_name_rva:x}>")
            else:
                names.append(_read_cstr(data, hn_off + 2))
        pos += step
    return names


def _version_le_vista(ver: tuple[int, int]) -> bool:
    return ver[0] < MAX_VISTA_MAJOR or (ver[0] == MAX_VISTA_MAJOR and ver[1] <= MAX_VISTA_MINOR)


def audit_pe_bytes(data: bytes, usermode: bool = False) -> PeAuditResult:
    res = PeAuditResult()
    if len(data) < 0x40 or data[:2] != b"MZ":
        res.errors.append("Invalid DOS header (missing MZ signature)")
        return res

    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if e_lfanew + 24 > len(data) or data[e_lfanew : e_lfanew + 4] != b"PE\x00\x00":
        res.errors.append("Invalid PE signature")
        return res

    coff_off = e_lfanew + 4
    machine, num_sections, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, coff_off)
    res.machine = machine
    if machine not in (IMAGE_FILE_MACHINE_AMD64, IMAGE_FILE_MACHINE_I386):
        res.errors.append(
            f"Unsupported PE machine 0x{machine:04X} (expected AMD64 0x8664 or I386 0x014C)"
        )
        return res

    is_pe32_plus = machine == IMAGE_FILE_MACHINE_AMD64
    min_opt_size = 112 if is_pe32_plus else 96
    expected_magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC if is_pe32_plus else IMAGE_NT_OPTIONAL_HDR32_MAGIC
    opt_label = "PE32+" if is_pe32_plus else "PE32"

    opt_off = coff_off + 20
    if opt_off + opt_size > len(data) or opt_size < min_opt_size:
        res.errors.append(f"Truncated {opt_label} optional header")
        return res

    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != expected_magic:
        res.errors.append(
            f"Expected {opt_label} optional header (0x{expected_magic:04X}), got 0x{magic:04X}"
        )
        return res

    os_maj, os_min = struct.unpack_from("<HH", data, opt_off + 40)
    sub_maj, sub_min = struct.unpack_from("<HH", data, opt_off + 48)
    subsystem = struct.unpack_from("<H", data, opt_off + 68)[0]
    num_rva_off = opt_off + (108 if is_pe32_plus else 92)
    dd_off = opt_off + (112 if is_pe32_plus else 96)
    num_rva_sizes = struct.unpack_from("<I", data, num_rva_off)[0]

    res.os_version = (os_maj, os_min)
    res.subsystem_version = (sub_maj, sub_min)
    res.subsystem = subsystem

    if usermode:
        if subsystem not in (IMAGE_SUBSYSTEM_WINDOWS_GUI, IMAGE_SUBSYSTEM_WINDOWS_CUI):
            res.errors.append(f"User-mode subsystem must be GUI (2) or CUI (3), got {subsystem}")
    else:
        if subsystem != IMAGE_SUBSYSTEM_NATIVE:
            res.errors.append(f"Subsystem must be NATIVE (1), got {subsystem}")

    if not _version_le_vista(res.subsystem_version):
        res.errors.append(
            f"Subsystem version {sub_maj}.{sub_min} exceeds Windows Vista ceiling (6.0)"
        )
    if not _version_le_vista(res.os_version):
        res.errors.append(
            f"OS version {os_maj}.{os_min} exceeds Windows Vista ceiling (6.0)"
        )

    sec_off = opt_off + opt_size
    sections: list[PeSection] = []
    for i in range(num_sections):
        cur = sec_off + i * 40
        if cur + 40 > len(data):
            res.errors.append("Truncated section header table")
            return res
        raw_name, v_size, v_addr, r_size, r_off = struct.unpack_from("<8sIIII", data, cur)
        sec_name = raw_name.split(b"\x00", 1)[0].decode("ascii", errors="replace")
        sections.append(PeSection(sec_name, v_size, v_addr, r_size, r_off))

    data_dirs: list[tuple[int, int]] = []
    for i in range(min(num_rva_sizes, 16)):
        if dd_off + (i + 1) * 8 <= opt_off + opt_size:
            data_dirs.append(struct.unpack_from("<II", data, dd_off + i * 8))
        else:
            data_dirs.append((0, 0))

    # Index 1: Standard Import Directory
    if len(data_dirs) > 1 and data_dirs[1][0] != 0:
        imp_off = _rva_to_offset(data_dirs[1][0], sections, len(data))
        if imp_off is None:
            res.errors.append(f"Unresolvable import directory RVA 0x{data_dirs[1][0]:X}")
            return res

        cur = imp_off
        while cur + 20 <= len(data):
            orig_first_thunk, _, _, name_rva, first_thunk = struct.unpack_from("<IIIII", data, cur)
            if orig_first_thunk == 0 and name_rva == 0 and first_thunk == 0:
                break
            dll_name = _read_cstr(data, _rva_to_offset(name_rva, sections, len(data)))
            thunk_rva = orig_first_thunk if orig_first_thunk != 0 else first_thunk
            syms = _parse_import_thunks(data, sections, thunk_rva, is_pe32_plus=is_pe32_plus)
            res.imports.setdefault(dll_name, []).extend(syms)
            cur += 20

    # Index 13: Delay-Load Import Directory
    if len(data_dirs) > 13 and data_dirs[13][0] != 0:
        dly_off = _rva_to_offset(data_dirs[13][0], sections, len(data))
        if dly_off is None:
            res.errors.append(f"Unresolvable delay-import directory RVA 0x{data_dirs[13][0]:X}")
            return res
        cur = dly_off
        while cur + 32 <= len(data):
            attrs, dll_name_rva, _, _, int_rva, _, _, _ = struct.unpack_from("<IIIIIIII", data, cur)
            if attrs == 0 and dll_name_rva == 0 and int_rva == 0:
                break
            dll_name = _read_cstr(data, _rva_to_offset(dll_name_rva, sections, len(data)))
            syms = _parse_import_thunks(data, sections, int_rva, is_pe32_plus=is_pe32_plus)
            res.delay_imports.setdefault(dll_name, []).extend(syms)
            cur += 32

    if usermode:
        _validate_usermode_imports(res.imports, "import", res.errors)
        _validate_usermode_imports(res.delay_imports, "delay-import", res.errors)
    else:
        _validate_imports(res.imports, "import", res.machine, res.errors)
        _validate_imports(res.delay_imports, "delay-import", res.machine, res.errors)
    return res


def _validate_usermode_imports(
    table: dict[str, list[str]],
    kind: str,
    errors: list[str],
) -> None:
    for dll_name, syms in table.items():
        for sym in syms:
            if sym in FORBIDDEN_USERMODE_SYMBOLS:
                errors.append(f"Forbidden post-Vista user-mode {kind} '{dll_name}!{sym}'")


def _validate_imports(
    table: dict[str, list[str]],
    kind: str,
    machine: int,
    errors: list[str],
) -> None:
    for dll_name, syms in table.items():
        dll_lower = dll_name.lower()
        if dll_lower not in ALLOWED_KERNEL_DLLS:
            errors.append(f"Disallowed {kind} module '{dll_name}' (not in Windows Vista WDM allowlist)")
        for sym in syms:
            if sym in FORBIDDEN_SYMBOLS or any(sym.startswith(pfx) for pfx in FORBIDDEN_PREFIXES):
                errors.append(f"Forbidden post-Vista/KMDF {kind} '{dll_name}!{sym}'")
            if machine == IMAGE_FILE_MACHINE_I386 and sym in FORBIDDEN_X86_SYMBOLS:
                errors.append(f"Forbidden x86 PE32 {kind} '{dll_name}!{sym}'")


def _build_synthetic_pe(
    imports: dict[str, Iterable[str]],
    subsystem_version: tuple[int, int] = (6, 0),
    os_version: tuple[int, int] = (6, 0),
    subsystem: int = IMAGE_SUBSYSTEM_NATIVE,
    is_pe32_plus: bool = True,
) -> bytes:
    """Construct a minimal valid PE32 or PE32+ binary in memory for self-tests."""
    section_rva = 0x1000
    section_raw_off = 0x200

    # Build .idata section content relative to section_rva
    descriptors: list[tuple[int, int, int]] = []  # (ilt_rel, name_rel, iat_rel)
    body = bytearray()

    num_dlls = len(imports)
    desc_table_size = (num_dlls + 1) * 20
    body.extend(b"\x00" * desc_table_size)

    def align_even(buf: bytearray) -> None:
        if len(buf) & 1:
            buf.append(0)

    def align_thunk(buf: bytearray) -> None:
        mask = 7 if is_pe32_plus else 3
        rem = len(buf) & mask
        if rem:
            buf.extend(b"\x00" * ((mask + 1) - rem))

    thunk_fmt = "<Q" if is_pe32_plus else "<I"

    for dll_name, sym_list in imports.items():
        syms = list(sym_list)
        name_rel = len(body)
        body.extend(dll_name.encode("ascii") + b"\x00")
        align_even(body)

        hint_name_rels: list[int] = []
        for sym in syms:
            hint_name_rels.append(len(body))
            body.extend(struct.pack("<H", 0))
            body.extend(sym.encode("ascii") + b"\x00")
            align_even(body)

        align_thunk(body)
        ilt_rel = len(body)
        for hn_rel in hint_name_rels:
            body.extend(struct.pack(thunk_fmt, section_rva + hn_rel))
        body.extend(struct.pack(thunk_fmt, 0))

        iat_rel = len(body)
        for hn_rel in hint_name_rels:
            body.extend(struct.pack(thunk_fmt, section_rva + hn_rel))
        body.extend(struct.pack(thunk_fmt, 0))

        descriptors.append((ilt_rel, name_rel, iat_rel))

    for idx, (ilt_rel, name_rel, iat_rel) in enumerate(descriptors):
        struct.pack_into(
            "<IIIII",
            body,
            idx * 20,
            section_rva + ilt_rel,
            0,
            0,
            section_rva + name_rel,
            section_rva + iat_rel,
        )

    raw_size = ((len(body) + 0x1FF) // 0x200) * 0x200
    padded_body = bytes(body) + b"\x00" * (raw_size - len(body))

    # Build headers (0x200 bytes total)
    dos_hdr = bytearray(0x40)
    dos_hdr[0:2] = b"MZ"
    struct.pack_into("<I", dos_hdr, 0x3C, 0x40)

    pe_sig = b"PE\x00\x00"
    machine = IMAGE_FILE_MACHINE_AMD64 if is_pe32_plus else IMAGE_FILE_MACHINE_I386
    opt_size = 240 if is_pe32_plus else 224
    characteristics = 0x0022 if is_pe32_plus else 0x0102
    coff = struct.pack(
        "<HHIIIHH",
        machine,
        1,          # NumberOfSections
        0, 0, 0,
        opt_size,
        characteristics,
    )

    opt = bytearray(opt_size)
    magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC if is_pe32_plus else IMAGE_NT_OPTIONAL_HDR32_MAGIC
    struct.pack_into("<H", opt, 0, magic)
    struct.pack_into("<I", opt, 32, 0x1000)                  # SectionAlignment
    struct.pack_into("<I", opt, 36, 0x200)                   # FileAlignment
    struct.pack_into("<HH", opt, 40, os_version[0], os_version[1])
    struct.pack_into("<HH", opt, 48, subsystem_version[0], subsystem_version[1])
    struct.pack_into("<I", opt, 56, 0x3000)                  # SizeOfImage
    struct.pack_into("<I", opt, 60, section_raw_off)         # SizeOfHeaders
    struct.pack_into("<H", opt, 68, subsystem)               # Subsystem
    num_rva_off = 108 if is_pe32_plus else 92
    dd_off = 112 if is_pe32_plus else 96
    struct.pack_into("<I", opt, num_rva_off, 16)             # NumberOfRvaAndSizes
    struct.pack_into("<II", opt, dd_off + 1 * 8, section_rva, desc_table_size)

    sec_hdr = struct.pack(
        "<8sIIIIIIHHI",
        b".idata\x00\x00",
        len(body),
        section_rva,
        raw_size,
        section_raw_off,
        0, 0, 0, 0,
        0x40000040,
    )

    headers = bytearray(dos_hdr + pe_sig + coff + opt + sec_hdr)
    if len(headers) > section_raw_off:
        raise ValueError("Synthetic PE headers exceeded 0x200 bytes")
    headers.extend(b"\x00" * (section_raw_off - len(headers)))
    return bytes(headers) + padded_body


def build_synthetic_pe64(
    imports: dict[str, Iterable[str]],
    subsystem_version: tuple[int, int] = (6, 0),
    os_version: tuple[int, int] = (6, 0),
    subsystem: int = IMAGE_SUBSYSTEM_NATIVE,
) -> bytes:
    """Construct a minimal valid PE32+ x64 binary in memory for self-tests."""
    return _build_synthetic_pe(
        imports=imports,
        subsystem_version=subsystem_version,
        os_version=os_version,
        subsystem=subsystem,
        is_pe32_plus=True,
    )


def build_synthetic_pe32(
    imports: dict[str, Iterable[str]],
    subsystem_version: tuple[int, int] = (6, 0),
    os_version: tuple[int, int] = (6, 0),
    subsystem: int = IMAGE_SUBSYSTEM_NATIVE,
) -> bytes:
    """Construct a minimal valid PE32 x86 binary in memory for self-tests."""
    return _build_synthetic_pe(
        imports=imports,
        subsystem_version=subsystem_version,
        os_version=os_version,
        subsystem=subsystem,
        is_pe32_plus=False,
    )


def run_self_test() -> int:
    clean_kernel_imports = {
        "ntoskrnl.exe": [
            "ExAllocatePoolWithTag",
            "ExFreePoolWithTag",
            "IoAllocateIrp",
            "IoCancelIrp",
            "IoFreeIrp",
            "ExInitializeRundownProtection",
        ],
        "portcls.sys": [
            "PcInitializeAdapterDriver",
            "PcRegisterSubdevice",
            "PcCreateSubdeviceDescriptor",
        ],
        "usbd.sys": [
            "USBD_CreateConfigurationRequestEx",
            "USBD_ParseConfigurationDescriptorEx",
        ],
    }

    print("[self-test] Case 1: clean Vista x64 (6.0) WDM driver imports (expect PASS)")
    clean_pe64 = build_synthetic_pe64(
        imports=clean_kernel_imports,
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_clean64 = audit_pe_bytes(clean_pe64)
    if not r_clean64.ok:
        print(f"SELF-TEST FAILURE: expected clean Vista x64 PE to pass, got errors: {r_clean64.errors}")
        return 1

    print("[self-test] Case 2: clean Vista x86 (6.0) PE32 WDM driver imports (expect PASS)")
    clean_pe32 = build_synthetic_pe32(
        imports=clean_kernel_imports,
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_clean32 = audit_pe_bytes(clean_pe32)
    if not r_clean32.ok:
        print(f"SELF-TEST FAILURE: expected clean Vista x86 PE32 to pass, got errors: {r_clean32.errors}")
        return 1

    print("[self-test] Case 3: Win7 (6.1) subsystem/os on kernel PE (expect FAIL)")
    win7_subsys = build_synthetic_pe64(
        imports={"ntoskrnl.exe": ["ExAllocatePoolWithTag"]},
        subsystem_version=(6, 1),
        os_version=(6, 1),
    )
    r_win7_sub = audit_pe_bytes(win7_subsys)
    if r_win7_sub.ok:
        print("SELF-TEST FAILURE: expected subsystem (6, 1) to fail Vista (6.0) ceiling")
        return 1

    print("[self-test] Case 4: Win7-only kernel imports PcUnregisterAdapterPowerManagement & KeQueryUnbiasedInterruptTime (expect FAIL)")
    bad_win7_km = build_synthetic_pe64(
        imports={
            "portcls.sys": ["PcUnregisterAdapterPowerManagement"],
            "ntoskrnl.exe": ["KeQueryUnbiasedInterruptTime"],
        },
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_win7_km = audit_pe_bytes(bad_win7_km)
    if r_win7_km.ok or len(r_win7_km.errors) < 2:
        print(f"SELF-TEST FAILURE: expected Win7-only kernel APIs to fail, got ok={r_win7_km.ok}, errors={r_win7_km.errors}")
        return 1

    print("[self-test] Case 5: synthetic Win8+ imports ExAllocatePoolWithTagPriority & PoFxRegisterDevice (expect FAIL)")
    bad_win8 = build_synthetic_pe64(
        imports={"ntoskrnl.exe": ["ExAllocatePoolWithTagPriority", "PoFxRegisterDevice"]},
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_win8 = audit_pe_bytes(bad_win8)
    if r_win8.ok or len(r_win8.errors) < 2:
        print(f"SELF-TEST FAILURE: expected Win8+ APIs to fail, got ok={r_win8.ok}, errors={r_win8.errors}")
        return 1

    print("[self-test] Case 6: IoIs32bitProcess forbidden on x86 PE32, allowed on x64 PE32+ (expect x86 FAIL, x64 PASS)")
    x86_32bit_proc = build_synthetic_pe32(
        imports={"ntoskrnl.exe": ["IoIs32bitProcess"]},
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_x86_32 = audit_pe_bytes(x86_32bit_proc)
    if r_x86_32.ok or not any("IoIs32bitProcess" in e for e in r_x86_32.errors):
        print(f"SELF-TEST FAILURE: expected x86 IoIs32bitProcess to fail, got ok={r_x86_32.ok}, errors={r_x86_32.errors}")
        return 1

    x64_32bit_proc = build_synthetic_pe64(
        imports={"ntoskrnl.exe": ["IoIs32bitProcess"]},
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_x64_32 = audit_pe_bytes(x64_32bit_proc)
    if not r_x64_32.ok:
        print(f"SELF-TEST FAILURE: expected x64 IoIs32bitProcess to pass, got errors: {r_x64_32.errors}")
        return 1

    print("[self-test] Case 7: Win10 ExAllocatePool2, KMDF WdfVersionBind, and subsystem 10.0 (expect FAIL)")
    bad_pool2 = build_synthetic_pe64(
        imports={"ntoskrnl.exe": ["ExAllocatePool2", "IoAllocateIrp"]},
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_pool2 = audit_pe_bytes(bad_pool2)
    if r_pool2.ok or not any("ExAllocatePool2" in e for e in r_pool2.errors):
        print(f"SELF-TEST FAILURE: expected ExAllocatePool2 to fail, got ok={r_pool2.ok}, errors={r_pool2.errors}")
        return 1

    bad_kmdf = build_synthetic_pe64(
        imports={"wdfldr.sys": ["WdfVersionBind", "WdfVersionUnbind"]},
        subsystem_version=(6, 0),
        os_version=(6, 0),
    )
    r_kmdf = audit_pe_bytes(bad_kmdf)
    if r_kmdf.ok or not any("WdfVersionBind" in e for e in r_kmdf.errors):
        print(f"SELF-TEST FAILURE: expected WdfVersionBind to fail, got ok={r_kmdf.ok}, errors={r_kmdf.errors}")
        return 1

    bad_subsys = build_synthetic_pe64(
        imports={"ntoskrnl.exe": ["ExAllocatePoolWithTag"]},
        subsystem_version=(10, 0),
        os_version=(10, 0),
    )
    r_subsys = audit_pe_bytes(bad_subsys)
    if r_subsys.ok:
        print("SELF-TEST FAILURE: expected subsystem 10.0 to fail")
        return 1

    print("[self-test] Case 8: --usermode PE32/PE32+ GUI/CUI (6.0) PASS, (6.1) FAIL, ChangeWindowMessageFilterEx FAIL")
    for label, builder in (("PE32+", build_synthetic_pe64), ("PE32", build_synthetic_pe32)):
        for sub_name, sub_id in (("GUI", 2), ("CUI", 3)):
            um_ok = builder(
                imports={"KERNEL32.dll": ["GetCurrentProcessId"], "USER32.dll": ["ChangeWindowMessageFilter"]},
                subsystem_version=(6, 0),
                os_version=(6, 0),
                subsystem=sub_id,
            )
            r_um_ok = audit_pe_bytes(um_ok, usermode=True)
            if not r_um_ok.ok:
                print(f"SELF-TEST FAILURE: expected {label} {sub_name} (6.0) usermode to pass, got errors: {r_um_ok.errors}")
                return 1

            um_bad_ver = builder(
                imports={"KERNEL32.dll": ["GetCurrentProcessId"]},
                subsystem_version=(6, 1),
                os_version=(6, 1),
                subsystem=sub_id,
            )
            r_um_bad_ver = audit_pe_bytes(um_bad_ver, usermode=True)
            if r_um_bad_ver.ok:
                print(f"SELF-TEST FAILURE: expected {label} {sub_name} (6.1) usermode to fail")
                return 1

            um_bad_sym = builder(
                imports={"USER32.dll": ["ChangeWindowMessageFilterEx"]},
                subsystem_version=(6, 0),
                os_version=(6, 0),
                subsystem=sub_id,
            )
            r_um_bad_sym = audit_pe_bytes(um_bad_sym, usermode=True)
            if r_um_bad_sym.ok or not any("ChangeWindowMessageFilterEx" in e for e in r_um_bad_sym.errors):
                print(f"SELF-TEST FAILURE: expected {label} {sub_name} ChangeWindowMessageFilterEx to fail, got {r_um_bad_sym.errors}")
                return 1

    um_native = build_synthetic_pe64(
        imports={"KERNEL32.dll": ["GetCurrentProcessId"]},
        subsystem_version=(6, 0),
        os_version=(6, 0),
        subsystem=IMAGE_SUBSYSTEM_NATIVE,
    )
    if audit_pe_bytes(um_native, usermode=True).ok:
        print("SELF-TEST FAILURE: expected NATIVE (1) subsystem to fail under --usermode")
        return 1

    print("PASS: self-test validated Vista 6.0 PE32/PE32+, Win7+/Win8+/Win10/KMDF/x86 bans, and --usermode checks")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Verify PE imports and subsystem ceiling for Windows Vista+ (x64/x86)"
    )
    parser.add_argument("binary", nargs="?", help="Path to PE binary (.sys, .dll, or .exe)")
    parser.add_argument("--self-test", action="store_true", help="Run built-in RED/GREEN PE audit self-tests")
    parser.add_argument("--verbose", action="store_true", help="Print all parsed import modules and symbols")
    parser.add_argument(
        "--usermode",
        action="store_true",
        help="Validate user-mode DLL/EXE (GUI/CUI subsystem <= 6.0; ban post-Vista user-mode imports)",
    )
    parser.add_argument(
        "--emit-bad-pe",
        metavar="PATH",
        help="Write a synthetic failing PE (.sys with ExAllocatePool2) to PATH for CLI gate testing",
    )
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()

    if args.emit_bad_pe:
        bad_bytes = build_synthetic_pe64(
            imports={"ntoskrnl.exe": ["ExAllocatePool2", "IoAllocateIrp"], "wdfldr.sys": ["WdfVersionBind"]},
            subsystem_version=(6, 0),
            os_version=(6, 0),
        )
        Path(args.emit_bad_pe).write_bytes(bad_bytes)
        print(f"Wrote synthetic failing PE to {args.emit_bad_pe}")
        return 0

    if not args.binary:
        parser.error("Provide a binary path or --self-test")

    target = Path(args.binary)
    if not target.is_file():
        print(f"FAIL: binary not found: {target}", file=sys.stderr)
        return 1

    res = audit_pe_bytes(target.read_bytes(), usermode=args.usermode)
    if args.verbose:
        print(
            f"PE info: machine=0x{res.machine:04X}, subsystem={res.subsystem} "
            f"({res.subsystem_version[0]}.{res.subsystem_version[1]}), "
            f"os=({res.os_version[0]}.{res.os_version[1]})"
        )
        for dll, syms in sorted(res.imports.items()):
            print(f"  [{dll}] ({len(syms)} imports): {', '.join(syms)}")
        for dll, syms in sorted(res.delay_imports.items()):
            print(f"  [delay:{dll}] ({len(syms)} imports): {', '.join(syms)}")

    if not res.ok:
        for err in res.errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1

    arch = "x64" if res.machine == IMAGE_FILE_MACHINE_AMD64 else "x86"
    mode = "user-mode" if args.usermode else "kernel"
    total_syms = sum(len(s) for s in res.imports.values())
    print(
        f"PASS: {mode} PE compatible with Windows Vista+ {arch} "
        f"(subsystem={res.subsystem_version[0]}.{res.subsystem_version[1]}, "
        f"os={res.os_version[0]}.{res.os_version[1]}, "
        f"modules={len(res.imports)}, symbols={total_syms})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
