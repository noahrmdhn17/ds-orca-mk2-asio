# `AGENTS.md`, Hardware Porting Prompt & Probe CLI Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a maintenance `AGENTS.md`, a gated hardware-porting agent prompt (`docs/PORTING_PROMPT.md`), bilingual README porting sections, and device-selection/compatibility CLI flags on `tools/uac2_probe.py`.

**Architecture:** `tools/uac2_probe.py` gains non-destructive USB audio enumeration (`--list`), target VID/PID overrides (`--vid`/`--pid`), and a pure-Python UAC2 porting compatibility classifier (`--check-compat`) tested via its existing `unittest` self-test suite. `AGENTS.md` and `docs/PORTING_PROMPT.md` anchor agent workflows in the real codebase and probe CLI, while `README.md` (Indonesian) and `README.en.md` (English) link to them with a short copy-paste starter prompt.

**Tech Stack:** Python 3 (stdlib `ctypes`, `argparse`, `unittest`), Markdown, PowerShell/Git.

**Spec:** [2026-11-30-agents-md-and-porting-prompt-design.md](file:///c:/HANDY/CaitDev/odm/docs/superpowers/specs/2026-11-30-agents-md-and-porting-prompt-design.md)

## Global Constraints

- `tools/uac2_probe.py` must remain 100% backward compatible with existing flags (`--self-test`, `--report PATH`, `--drift-seconds`, `--winusb`, `--winusb-guid`) and default to `TARGET_VID = 0x0D8C`, `TARGET_PID = 0x0270`.
- `python tools/uac2_probe.py --self-test` must pass with 0 failures.
- No kernel (`driver/`), ASIO (`asio/`), shared ABI (`shared/`), or control panel (`panel/`) source files are modified.
- `AGENTS.md` and `docs/PORTING_PROMPT.md` are written in English; `README.md` (Indonesian) and `README.en.md` (English) receive matching bilingual sections.
- Compatibility gate must hard-stop on UAC 1.0, non-High-Speed USB, and Asynchronous Isoch OUT with an explicit feedback endpoint, and allow High-Speed UAC 2.0 Synchronous Isoch OUT interfaces including those with additional channels (>2 in or >2 out).

## Review Focus

- Hex and decimal `--vid`/`--pid` CLI parsing (e.g. `0x0D8C`, `0D8C`, `3468`, invalid strings like `0xZZZZ` or out-of-range `0x10000`) must reject invalid inputs cleanly with a clear CLI error instead of crashing or silently matching nothing.
- A UAC 2.0 device with Asynchronous Isoch OUT (`(bmAttributes & 0x0C) == 0x04`) and/or an explicit feedback IN endpoint (`(bmAttributes & 0x30) == 0x10`) on the playback streaming interface must be classified `"incompatible"`, even if its capture endpoint is Asynchronous IN (which is normal and expected).
- A UAC 1.0 device (`ac_bcd_adc == 0x0100`, `bInterfaceProtocol == 0x00`) or Full-Speed USB 1.1 device (`speed == "FullSpeed"`) must be classified `"incompatible"` with explicit reasons.
- A High-Speed UAC 2.0 Synchronous Isoch OUT device with >2 channels (e.g. 4-in/4-out or 2-in/4-out) must be classified `"compatible_extra_channels"` (not `"incompatible"` and not `"compatible_same"`).
- Running `uac2_probe.py --report` against a non-DS-ORCA VID/PID must not fail solely because `validate_ds_orca_topology()` expects DS-ORCA's exact entity IDs (`0x0D`/`0x0F`/`0x09`/`0x0B`), and must pass the target VID/PID to `probe_ks_properties()` and `probe_winusb_uac2_controls()`.

---

### Task 1: Upgrade `tools/uac2_probe.py` with `--list`, `--vid`/`--pid`, and `--check-compat`

**Files:**
- Modify: `tools/uac2_probe.py:208-272` (add `classify_porting_compatibility`, `parse_usb_id`)
- Modify: `tools/uac2_probe.py:542-635` (add `list_usb_audio_devices`, pass `vid`/`pid` cleanly)
- Modify: `tools/uac2_probe.py:1055-1075` (allow optional `endpoint_substr` in `probe_wasapi_and_drift`)
- Modify: `tools/uac2_probe.py:1415-1430` (pass `vid`/`pid` into `probe_winusb_uac2_controls`)
- Modify: `tools/uac2_probe.py:1747-1856` (unit tests + CLI flags `--list`, `--vid`, `--pid`, `--check-compat`)

**Interfaces:**
- Produces:
  - `parse_usb_id(raw: str) -> int` — parses `"0x0D8C"`, `"0D8C"`, or `"3468"` into `0..0xFFFF`, raising `argparse.ArgumentTypeError` on invalid input.
  - `classify_porting_compatibility(cfg: ParsedUac2Config, speed: str) -> dict[str, Any]` — returns dict with keys `verdict` (`"compatible_same" | "compatible_extra_channels" | "incompatible"`), `reasons: list[str]`, `speed: str`, `ac_bcd_adc: int`, `playback_channels: int`, `capture_channels: int`, `out_sync_type: str`, `has_feedback_ep: bool`.
  - `list_usb_audio_devices() -> list[dict[str, Any]]` — enumerates connected USB devices exposing at least one Audio class (`0x01`) interface across Windows USB hubs.
  - CLI: `python tools/uac2_probe.py --list`, `python tools/uac2_probe.py --vid 0xXXXX --pid 0xYYYY --check-compat`, `python tools/uac2_probe.py --vid 0xXXXX --pid 0xYYYY --report PATH`.

- [ ] **Step 1: Write failing unit tests in `Uac2ProbeSelfTests` (`tools/uac2_probe.py`)**

Add tests to `Uac2ProbeSelfTests`:
```python
def test_parse_usb_id_valid_and_invalid(self) -> None:
    self.assertEqual(parse_usb_id("0x0D8C"), 0x0D8C)
    self.assertEqual(parse_usb_id("0270"), 0x0270)
    self.assertEqual(parse_usb_id("0xFFFF"), 0xFFFF)
    for bad in ("", "0xZZZZ", "0x10000", "-1"):
        with self.assertRaises(argparse.ArgumentTypeError):
            parse_usb_id(bad)

def test_classify_compat_ds_orca_2x2_same(self) -> None:
    parsed = parse_uac2_config_descriptor(_build_synthetic_valid_uac2_blob())
    res = classify_porting_compatibility(parsed, "HighSpeed")
    self.assertEqual(res["verdict"], "compatible_same")
    self.assertEqual(res["playback_channels"], 2)
    self.assertEqual(res["capture_channels"], 2)
    self.assertEqual(res["out_sync_type"], "Synchronous")
    self.assertFalse(res["has_feedback_ep"])

def test_classify_compat_extra_channels_allowed(self) -> None:
    blob = bytearray(_build_synthetic_valid_uac2_blob())
    # Patch bNrChannels (offset +10 in 16-byte AS_GENERAL) from 2 to 4 on playback & capture
    as_gen_pb = struct.pack("<BBBBBBIBIB", 16, 0x24, 0x01, 0x01, 0x00, 0x01, 0x00000001, 2, 0x00000003, 0)
    as_gen_pb4 = struct.pack("<BBBBBBIBIB", 16, 0x24, 0x01, 0x01, 0x00, 0x01, 0x00000001, 4, 0x00000033, 0)
    self.assertIn(as_gen_pb, blob)
    blob = bytearray(bytes(blob).replace(as_gen_pb, as_gen_pb4))
    parsed = parse_uac2_config_descriptor(bytes(blob))
    res = classify_porting_compatibility(parsed, "HighSpeed")
    self.assertEqual(res["verdict"], "compatible_extra_channels")
    self.assertEqual(res["playback_channels"], 4)
    self.assertEqual(res["capture_channels"], 2)

def test_classify_compat_rejects_async_out_and_feedback(self) -> None:
    blob = bytearray(_build_synthetic_valid_uac2_blob())
    # Change playback EP 0x03 bmAttributes from 0x0D (Sync) to 0x05 (Async)
    for mps in (104, 156):
        old = struct.pack("<BBBBHB", 7, 0x05, 0x03, 0x0D, mps, 1)
        new = struct.pack("<BBBBHB", 7, 0x05, 0x03, 0x05, mps, 1)
        blob = bytearray(bytes(blob).replace(old, new))
    parsed = parse_uac2_config_descriptor(bytes(blob))
    res = classify_porting_compatibility(parsed, "HighSpeed")
    self.assertEqual(res["verdict"], "incompatible")
    self.assertEqual(res["out_sync_type"], "Asynchronous")
    self.assertTrue(any("Async" in r or "Synchronous" in r for r in res["reasons"]))

def test_classify_compat_rejects_uac1_and_fullspeed(self) -> None:
    parsed = parse_uac2_config_descriptor(_build_synthetic_valid_uac2_blob())
    res_fs = classify_porting_compatibility(parsed, "FullSpeed")
    self.assertEqual(res_fs["verdict"], "incompatible")
    self.assertTrue(any("HighSpeed" in r for r in res_fs["reasons"]))

    parsed.ac_bcd_adc = 0x0100
    res_uac1 = classify_porting_compatibility(parsed, "HighSpeed")
    self.assertEqual(res_uac1["verdict"], "incompatible")
    self.assertTrue(any("UAC" in r or "0x0200" in r for r in res_uac1["reasons"]))
```

- [ ] **Step 2: Run `--self-test` to verify the new tests fail**

Run: `python tools/uac2_probe.py --self-test`
Expected: FAIL (`NameError: name 'parse_usb_id' is not defined` / `classify_porting_compatibility` not defined).

- [ ] **Step 3: Implement `parse_usb_id`, `classify_porting_compatibility`, `list_usb_audio_devices`, and CLI flags in `tools/uac2_probe.py`**

- `parse_usb_id(raw: str) -> int`: strip whitespace, parse base 16 if prefixed with `0x`/`0X` or containing hex letters `a-f`/`A-F` or exactly 4 hex digits (matching Windows `VID_XXXX` convention), validate `0 <= val <= 0xFFFF`, else raise `argparse.ArgumentTypeError`.
- `classify_porting_compatibility(cfg: ParsedUac2Config, speed: str) -> dict[str, Any]`:
  - Check `speed == "HighSpeed"` (else add incompatibility reason).
  - Check `cfg.ac_bcd_adc == 0x0200` (else add incompatibility reason noting UAC 1.0 / unsupported `bcdADC`).
  - Inspect Audio Streaming (`class == 0x01, subclass == 0x02`) alt > 0 interfaces and their isochronous endpoints (`(bmAttributes & 0x03) == 0x01`):
    - Playback OUT endpoints (`(address & 0x80) == 0`): extract sync type bits `(bmAttributes >> 2) & 0x03` (`0: None, 1: Asynchronous, 2: Adaptive, 3: Synchronous`), check for any explicit feedback IN endpoint (`(address & 0x80) != 0` and `(bmAttributes & 0x30) == 0x10`) on the same playback interface, and read max `bNrChannels` from `as_general`.
    - Capture IN endpoints (`(address & 0x80) != 0`, data usage `(bmAttributes & 0x30) == 0x00`): read max `bNrChannels` from `as_general`.
  - If `out_sync_type != "Synchronous"` or `has_feedback_ep` or no playback/capture isoch endpoints found: add incompatibility reason.
  - Verdict: `"incompatible"` if `reasons` is non-empty; `"compatible_same"` if `playback_channels == 2 and capture_channels == 2`; `"compatible_extra_channels"` if `playback_channels > 2 or capture_channels > 2` (or `"compatible_same"` if `<= 2`).
- `list_usb_audio_devices() -> list[dict[str, Any]]`: reuse the Windows USB hub scan loop from `probe_live_usb_descriptors()` to enumerate every connected port whose config descriptor contains an Audio class (`0x01`) interface, returning `vid`, `pid`, `bcd_device`, `speed`, `port`, `manufacturer`, `product`, `serial`, `ac_bcd_adc`.
- Update `probe_wasapi_and_drift(drift_seconds: float = 15.0, endpoint_substr: str = "DS-ORCA MK3")` and `probe_winusb_uac2_controls(winusb_guid: str | None = None, vid: int = TARGET_VID, pid: int = TARGET_PID)` so `--vid`/`--pid` flow through cleanly.
- Update `main()` to accept `--list`, `--vid` (type `parse_usb_id`, default `TARGET_VID`), `--pid` (type `parse_usb_id`, default `TARGET_PID`), and `--check-compat`. When `--report` runs for a non-DS-ORCA VID/PID, include the compatibility verdict and don't exit 2 purely on DS-ORCA-specific `topology_errors`.

- [ ] **Step 4: Run `--self-test` and CLI smoke checks**

Run:
- `python tools/uac2_probe.py --self-test` → Expected: `OK` (all tests pass).
- `python tools/uac2_probe.py --help` → Expected: shows `--list`, `--vid`, `--pid`, `--check-compat`.

- [ ] **Step 5: Commit**

```bash
git add tools/uac2_probe.py
git commit -m "feat(tools): add --list, --vid/--pid, and UAC2 porting compatibility check to uac2_probe.py"
```

---

### Task 2: Author `AGENTS.md` at Repository Root

**Files:**
- Create: `AGENTS.md`

**Interfaces:**
- Consumes: CLI commands from Task 1 (`python tools/uac2_probe.py --self-test`, `--list`, `--check-compat`) and existing repo build/test scripts (`scripts/build_dist.ps1`, `tools/check_win81_imports.py`, `tests/test_core.c`, `tests/asio_host_test.cpp`, `tests/vm_verify.ps1`).
- Produces: Canonical repo-root `AGENTS.md` referenced by `docs/PORTING_PROMPT.md` and both READMEs.

- [ ] **Step 1: Create `AGENTS.md`**

Include the following concrete sections grounded in the codebase:
1. **Project Overview & Verified Hardware Baseline**: DS-ORCA MK3 (`USB\VID_0D8C&PID_0270&REV_0104`), USB 2.0 High-Speed UAC 2.0, Sync Isoch OUT (`EP 0x03`), Async Isoch IN (`EP 0x81`), 2-in/2-out, Windows 8.1/10/11 x64, v1.1.0.
2. **Repository Map**: Exact role of `shared/`, `core/`, `driver/`, `asio/`, `panel/`, `pkg/`, `scripts/`, `tools/`, `tests/`, `docs/`.
3. **Build, Test & Audit Commands**:
   - Full build + unit tests + Win 8.1 PE audit + test-signed bundle: `powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1`
   - Probe self-test: `python tools/uac2_probe.py --self-test`
   - Win 8.1 import audit: `python tools/check_win81_imports.py <path-to-sys>`
   - VM verification harness: `tests/vm_verify.ps1`
   - Note `.tools\toolchain` / `DSORCA_TOOLCHAIN` env var requirement.
4. **Hard Architecture & ABI Invariants (Do Not Violate)**:
   - Kernel driver (`driver/`) is pure WDM + PortCls WaveRT compiled for `NTDDI_WINBLUE` (Windows 8.1) with **zero KMDF dependency** — never introduce Win10-only kernel imports (`tools/check_win81_imports.py` must stay green).
   - `core/` is pure C11 integer-only (no floating point in kernel, no Windows headers) so it compiles identically in kernel mode and user-mode unit tests.
   - `shared/dsorca_ioctl.h` structs are WOW64-safe (shared between 64-bit kernel and 32-bit/64-bit ASIO DLLs) with compile-time `sizeof` assertions — any ABI change must preserve alignment and update both sides.
   - `\ctrl` (`GUID_DEVINTERFACE_DSORCA_CONTROL`) is non-exclusive telemetry/Safe Mode; `\asio` (`GUID_DEVINTERFACE_DSORCA_ASIO`) is exclusive single-DAW ownership — never block DAWs from the panel.
   - PnP removal safety: handle `IRP_MN_QUERY_REMOVE_DEVICE`, vetoed removal recovery (`removeHoldUntilTick`), and `SURPRISE_REMOVAL` without leaking handles or bugchecking.
   - Packaging: bump `DriverVer` in `pkg/ds_orca_uac2.inf` and `DSORCA_DRIVER_VERSION_PACKED` in `shared/dsorca_ioctl.h` for upgrades so `pnputil` replaces older installations in place.
5. **AI + Human-in-the-Loop Maintenance Protocol**:
   - What agents can verify autonomously: builds, `test_core64/32`, `asio_host_test64/32 --unit`, `wasapi_player64 --self-test`, `ds_orca_panel --self-test`, `check_win81_imports.py`, `uac2_probe.py --self-test`, INF/catalog verification.
   - What **requires human intervention** (agents must stop, summarize changes, and ask the user to test): real USB hardware audio listening (glitches/clicks/drift), DAW sessions (Pro Tools 12.5 on Win 8.1, Nuendo 14, FL Studio, REAPER, Ableton Live), hot-unplug/replug mid-stream, multi-client DAW + browser at mismatched sample rates, Ryzen/hybrid CPU Safe Mode stress, and test-signed install/upgrade/uninstall on physical/VM Windows.
   - Pointer to `docs/PORTING_PROMPT.md` for hardware porting requests.

- [ ] **Step 2: Verify all file paths and commands referenced in `AGENTS.md` exist in the repo**

Run a quick PowerShell check confirming every referenced file path exists.

- [ ] **Step 3: Commit**

```bash
git add AGENTS.md
git commit -m "docs: add AGENTS.md for AI-assisted maintenance and human-in-the-loop testing"
```

---

### Task 3: Author `docs/PORTING_PROMPT.md`

**Files:**
- Create: `docs/PORTING_PROMPT.md`

**Interfaces:**
- Consumes: `AGENTS.md`, `python tools/uac2_probe.py --list`, `python tools/uac2_probe.py --vid 0xXXXX --pid 0xYYYY --check-compat`, `python tools/uac2_probe.py --vid 0xXXXX --pid 0xYYYY --report PATH`.
- Produces: Self-contained, tool-agnostic porting prompt linked from `README.md` and `README.en.md`.

- [ ] **Step 1: Create `docs/PORTING_PROMPT.md`**

Structure the file with a brief header (how to use it with any AI coding agent + prerequisites: device plugged in, WDK/MSVC toolchain, Windows Test-Signing) followed by a clearly fenced, copy-pasteable prompt covering:
1. **Role & Mandatory Rules**:
   - Read `AGENTS.md` first.
   - **Mandatory plugged-in hardware rule:** Confirm the user's audio interface is physically plugged in before doing anything. Never guess VID/PID, endpoints, or UAC2 descriptors.
2. **Phase 1 — Live Hardware Recon & Compatibility Gate**:
   - Run `python tools/uac2_probe.py --list` and ask the user to confirm which detected device is their target interface (or stop and ask them to plug it in if missing).
   - Run `python tools/uac2_probe.py --vid 0x<VID> --pid 0x<PID> --check-compat` (and optionally `--report docs/recon-<model>.md`).
   - **Hard-Stop Gate:** If the verdict is `incompatible` — specifically **UAC 1.0** (`bcdADC < 0x0200`), **non-High-Speed USB**, or **Asynchronous Isoch OUT with an explicit feedback endpoint** — **STOP IMMEDIATELY**. Output a clear incompatibility report showing the probed descriptor facts and explaining why this driver architecture does not fit. Do not edit any code.
   - **Proceed Gate:** If High-Speed UAC 2.0 with Synchronous Isoch OUT (`compatible_same` or `compatible_extra_channels`), proceed to Phase 2.
3. **Phase 2 — Standalone Port vs. Upstream Contribution Plan**:
   - Ask the user for their target product/brand short name (e.g., `myiface`).
   - **Path A (`compatible_same` — 2-in/2-out, same behavior as DS-ORCA MK3):**
     - Build & verify for their device first; explain that if it behaves identically, they can contribute their hardware recon report + INF hardware ID support back to `ds-orca-mk3-driver` via a GitHub PR/issue.
     - For a standalone driver build (coexisting safely with DS-ORCA MK3), generate fresh `GUID_DEVINTERFACE_*` GUIDs (`shared/dsorca_ioctl.h`), fresh ASIO CLSID (`asio/ds_orca_asio.cpp`), and distinct service/INF/binary/cert/install names (`pkg/`, `scripts/build_dist.ps1`).
   - **Path B (`compatible_extra_channels` — >2 in or >2 out, Sync-OUT UAC 2.0):**
     - Require standalone isolation (fresh GUIDs/CLSIDs + renames).
     - Provide the exact file-by-file adaptation checklist:
       - `shared/dsorca_ioctl.h`: `DSORCA_NUM_IN_CHANNELS`, `DSORCA_NUM_OUT_CHANNELS`, `DSORCA_TOTAL_PLANES`, `DSORCA_PLANE_IN`/`OUT` macros, and compile-time `sizeof` assertions.
       - `core/uac2_desc.h` / `core/uac2_desc.c`: verify channel count, `wMaxPacketSize`, alt settings, and Feature Unit discovery.
       - `core/pcm24.c`, `core/mixer_src.c`, `core/cadence.c`: multi-channel interleaving/deinterleaving and stereo WDM-to-N-ch ASIO mix routing.
       - `driver/usb_isoch.c`, `driver/asio_iface.cpp`, `driver/wavert.cpp`, `driver/topology.cpp`: URB packet sizing, multi-channel ASIO plane mapping, and Feature Unit channel controls matching the probed descriptor.
       - `asio/ds_orca_asio.cpp` & `panel/`: ASIO channel enumeration and volume/status display.
       - `tests/test_core.c` & `tests/asio_host_test.cpp`: update unit tests for the new channel count.
4. **Phase 3 — Build, Automated Audits & Mandatory Human-in-the-Loop Testing**:
   - Run `powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1` (builds all binaries, runs unit tests, runs `check_win81_imports.py`, generates test-signed bundle).
   - Hand off to the human user with an explicit step-by-step test checklist: enable Test-Signing, run `install.bat` as Admin, verify Device Manager (`MEDIA` class, no yellow bang), play Windows audio (WASAPI), open a DAW and test ASIO playback/recording on all channels + simultaneous YouTube/browser multi-client audio + rate switches + hot-unplug/replug, and report back any glitches/BSODs/edge cases.

- [ ] **Step 2: Verify all file paths, symbols, and commands referenced in `docs/PORTING_PROMPT.md` exist**

- [ ] **Step 3: Commit**

```bash
git add docs/PORTING_PROMPT.md
git commit -m "docs: add gated AI agent porting prompt for compatible UAC2 interfaces"
```

---

### Task 4: Add Bilingual Porting Sections to `README.md` and `README.en.md`

**Files:**
- Modify: `README.en.md` (add "Porting to Another Audio Interface" section before "Support This Project")
- Modify: `README.md` (add Indonesian "Porting ke Audio Interface Lain (dengan AI Agent)" section before "Dukung Proyek Ini")

**Interfaces:**
- Consumes: `AGENTS.md`, `docs/PORTING_PROMPT.md`.

- [ ] **Step 1: Update `README.en.md`**

Add a concise `## Porting to Another Audio Interface (AI Agent Prompt)` section covering:
- Prerequisites: interface **must be physically plugged in** during porting, WDK/MSVC toolchain, and Windows Test-Signing.
- Compatibility at a glance: works for **USB 2.0 High-Speed UAC 2.0 Synchronous-OUT** interfaces (including models with extra channels); automatically stops for **UAC 1.0** or **Asynchronous-OUT with feedback endpoint** devices.
- Note that if a ported device behaves identically to DS-ORCA MK3, users are welcome to contribute it back to this repository.
- Short 2-line copy-paste starter prompt pointing any AI coding agent at `AGENTS.md` and `docs/PORTING_PROMPT.md`.

- [ ] **Step 2: Update `README.md` (Indonesian)**

Add matching Indonesian section `## Porting ke Audio Interface Lain (dengan AI Agent)` with the same prerequisites, compatibility summary, contribution note, and links to `docs/PORTING_PROMPT.md` and `AGENTS.md`.

- [ ] **Step 3: Run final verification**

Run:
- `python tools/uac2_probe.py --self-test`
- `git status` and `git diff --stat` to confirm only intended files were touched.

- [ ] **Step 4: Commit**

```bash
git add README.md README.en.md
git commit -m "docs: add bilingual AI-agent hardware porting sections to READMEs"
```
