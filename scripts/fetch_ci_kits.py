#!/usr/bin/env python3
"""Fetch WDK 10.0.26100.6584 (x64/SDK) and WDK 10.0.22621.0 (km\\x86) into .tools\\toolchain\\kits for CI."""

from __future__ import annotations

import argparse
import pathlib
import shutil
import subprocess
import urllib.request
import zipfile

WDK_VER = "10.0.26100.6584"
NUGET_PKGS = [
    ("wdk.x64", f"https://api.nuget.org/v3-flatcontainer/microsoft.windows.wdk.x64/{WDK_VER}/microsoft.windows.wdk.x64.{WDK_VER}.nupkg"),
    ("sdk.cpp", f"https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp/{WDK_VER}/microsoft.windows.sdk.cpp.{WDK_VER}.nupkg"),
    ("sdk.cpp.x64", f"https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp.x64/{WDK_VER}/microsoft.windows.sdk.cpp.x64.{WDK_VER}.nupkg"),
    ("sdk.cpp.x86", f"https://api.nuget.org/v3-flatcontainer/microsoft.windows.sdk.cpp.x86/{WDK_VER}/microsoft.windows.sdk.cpp.x86.{WDK_VER}.nupkg"),
]
WDK_22621_URL = "https://go.microsoft.com/fwlink/?linkid=2330411"


def download(url: str, dst: pathlib.Path) -> pathlib.Path:
    if dst.exists() and dst.stat().st_size > 1024:
        print(f"SKIP {dst.name} ({dst.stat().st_size} bytes)", flush=True)
        return dst
    tmp = dst.with_suffix(dst.suffix + ".part")
    print(f"GET  {dst.name} <- {url}", flush=True)
    req = urllib.request.Request(url, headers={"User-Agent": "ds-orca-ci-toolchain/1.0"})
    with urllib.request.urlopen(req, timeout=180) as resp, open(tmp, "wb") as out:
        while True:
            chunk = resp.read(1024 * 1024)
            if not chunk:
                break
            out.write(chunk)
    tmp.replace(dst)
    print(f"OK   {dst.name} ({dst.stat().st_size} bytes)", flush=True)
    return dst


def extract_nupkg(archive: pathlib.Path, out_dir: pathlib.Path) -> None:
    marker = out_dir / f".done_{archive.name}"
    if marker.exists():
        print(f"EXTRACTED {archive.name}", flush=True)
        return
    print(f"UNZIP {archive.name} -> {out_dir}", flush=True)
    out_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive, "r") as zf:
        for info in zf.infolist():
            if info.is_dir():
                continue
            name = info.filename
            if not name.startswith("c/"):
                continue
            rel = name[2:]
            if rel.startswith("[") or rel.startswith("_rels/") or rel.endswith(".nuspec"):
                continue
            target = out_dir / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(info) as src, open(target, "wb") as dst:
                dst.write(src.read())
    marker.write_text("ok\n", encoding="utf-8")


def fetch_wdk_22621_x86(kits_root: pathlib.Path, dl_dir: pathlib.Path) -> None:
    target_lib = kits_root / "Lib" / "10.0.22621.0" / "km" / "x86"
    target_inc_km = kits_root / "Include" / "10.0.22621.0" / "km"
    target_inc_shared = kits_root / "Include" / "10.0.22621.0" / "shared"
    if (
        (target_lib / "ntoskrnl.lib").exists()
        and target_inc_km.exists()
        and target_inc_shared.exists()
    ):
        print("WDK 10.0.22621.0 km\\x86 already present.", flush=True)
        return

    wdk_exe = download(WDK_22621_URL, dl_dir / "wdksetup_22621.exe")
    layout_dir = dl_dir / "wdk_22621_layout"
    installers_dir = layout_dir / "Installers"
    if not installers_dir.exists() or not any(installers_dir.glob("*.msi")):
        print(f"LAYOUT {wdk_exe.name} -> {layout_dir}", flush=True)
        subprocess.run(
            [
                str(wdk_exe),
                "/quiet",
                "/layout",
                str(layout_dir),
                "/features",
                "OptionId.WindowsDriverKitComplete",
            ],
            check=True,
        )

    msi_files = sorted(installers_dir.glob("*.msi"))
    if not msi_files:
        raise RuntimeError(f"No MSI files found in {installers_dir}")

    wanted_msis = [
        m for m in msi_files
        if any(tok in m.name.lower() for tok in ("headers", "libs", "libraries", "x86"))
    ] or msi_files

    staging = dl_dir / "wdk_22621_staging"
    if staging.exists():
        shutil.rmtree(staging)
    staging.mkdir(parents=True, exist_ok=True)

    try:
        for msi in wanted_msis:
            print(f"MSIEXEC {msi.name} -> {staging}", flush=True)
            subprocess.run(
                ["msiexec", "/a", str(msi), "/qn", f"TARGETDIR={staging}"],
                check=True,
            )

        src_kits = staging / "Windows Kits" / "10"
        for src, dst in (
            (src_kits / "Include" / "10.0.22621.0" / "km", target_inc_km),
            (src_kits / "Include" / "10.0.22621.0" / "shared", target_inc_shared),
            (src_kits / "Lib" / "10.0.22621.0" / "km" / "x86", target_lib),
        ):
            if not src.exists():
                raise RuntimeError(f"Expected extracted path missing: {src}")
            print(f"COPY {src} -> {dst}", flush=True)
            shutil.copytree(src, dst, dirs_exist_ok=True)
    finally:
        shutil.rmtree(staging, ignore_errors=True)
        shutil.rmtree(layout_dir, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description="Fetch WDK/SDK kits for ds-orca-mk3-driver CI")
    parser.add_argument(
        "--root",
        default=".tools/toolchain",
        help="Destination toolchain root (kits will be placed under <root>/kits)",
    )
    parser.add_argument(
        "--downloads",
        default=".tools/downloads",
        help="Temporary download directory",
    )
    args = parser.parse_args()

    kits_root = pathlib.Path(args.root).resolve() / "kits"
    dl_dir = pathlib.Path(args.downloads).resolve()
    kits_root.mkdir(parents=True, exist_ok=True)
    dl_dir.mkdir(parents=True, exist_ok=True)

    for name, url in NUGET_PKGS:
        pkg = download(url, dl_dir / f"{name}.nupkg")
        extract_nupkg(pkg, kits_root)

    fetch_wdk_22621_x86(kits_root, dl_dir)
    shutil.rmtree(dl_dir, ignore_errors=True)
    print("CI_KITS_READY", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
