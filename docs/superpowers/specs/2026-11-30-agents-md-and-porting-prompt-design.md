# Design: `AGENTS.md`, Hardware Porting Agent Prompt & Probe CLI Upgrade

**Date:** 2026-11-30  
**Scope:** Small change (documentation, agent prompt, bilingual README updates, and backward-compatible CLI flags on `tools/uac2_probe.py`)

---

## Intent & Why

Users with similar-but-different USB audio interfaces (different brand, VID/PID/REV, or extra channels) want to port this driver stack to their own hardware, and maintainers want AI coding agents to work safely on this Windows kernel/ASIO/Win32 codebase without violating hard ABI or hardware invariants.

1. **Porting prompt (`docs/PORTING_PROMPT.md`):** Gives any user with a coding agent a repeatable, hardware-grounded workflow to port the driver to their own plugged-in interface — stopping early when the hardware is fundamentally incompatible, guiding channel-count adaptation when structurally similar, and offering a clean path to contribute back if the device behaves identically to DS-ORCA MK3.
2. **Maintenance guide (`AGENTS.md`):** Grounds AI agents in the repository layout, build/test/audit commands, kernel/ABI invariants, and the boundary between automated verification and human-in-the-loop DAW/hardware testing.

---

## Goals, Non-Goals & Anti-Goals

### Goals
- Provide a root `AGENTS.md` that teaches AI agents how to navigate, build, audit, test, and safely modify this repo, with explicit rules for when to pause for human testing and edge-case validation.
- Provide a tool-agnostic, copy-pasteable porting prompt in `docs/PORTING_PROMPT.md` that **mandates the user plug in their audio interface** during the porting process.
- Enforce a strict **hardware compatibility gate** in the porting prompt:
  - **Hard stop** with a structured incompatibility report if the device is UAC 1.0, not USB 2.0 High-Speed, or uses **Asynchronous Isoch OUT with an explicit feedback endpoint**.
  - **Allow & guide** if the device is USB 2.0 High-Speed UAC 2.0 with **Synchronous Isoch OUT**, including interfaces with **additional channels** (e.g., 4-in/4-out, 2-in/4-out).
  - Clearly distinguish **standalone fork/build for the user's own device** (fresh GUIDs/CLSIDs, renamed service/INF/binaries) vs. **contributing back to this repo** when the hardware behaves the same as DS-ORCA MK3.
- Add `--list`, `--vid`, and `--pid` CLI flags to `tools/uac2_probe.py` (defaulting to `0x0D8C`/`0x0270`) so agents can enumerate connected USB audio devices and run live descriptor recon without editing tracked files.
- Add concise bilingual "Porting to Another Audio Interface" sections to `README.md` (Indonesian) and `README.en.md` (English) linking to `docs/PORTING_PROMPT.md` and `AGENTS.md` with a short starter prompt.

### Non-Goals
- Refactoring the kernel driver (`driver/`) or shared ABI (`shared/`) to be dynamically multi-device or runtime-configurable for arbitrary channel counts right now.
- Adding Asynchronous Isoch OUT feedback-endpoint support or UAC 1.0 support.
- Translating `AGENTS.md` or `docs/PORTING_PROMPT.md` into Indonesian (English is kept as the single source of truth for agent instructions; `README.md` explains the workflow in Indonesian and links to them).

### Anti-Goals
- Letting a porting agent guess USB descriptors, VID/PID, or endpoint attributes without live plugged-in hardware recon.
- Letting a porting agent ship a cloned driver that reuses DS-ORCA MK3's `GUID_DEVINTERFACE_*`, ASIO CLSID, service name, or INF hardware IDs in a standalone port (which would collide on machines with both drivers).
- Letting an agent claim a driver port or kernel fix is "verified" without human testing on real hardware and DAWs.

---

## Constraints

- `tools/uac2_probe.py` must remain 100% backward compatible with existing invocations (`--self-test`, `--report PATH`, `--drift-seconds`, `--winusb`) and pass `python tools/uac2_probe.py --self-test`.
- All documentation must accurately reflect the current codebase (`v1.1.0`, `NTDDI_WINBLUE` / Win 8.1 ABI, zero KMDF, pure C11 `core/`, `scripts/build_dist.ps1`, `tools/check_win81_imports.py`, `tests/test_core.c`, `tests/asio_host_test.cpp`, `tests/vm_verify.ps1`).
- No kernel, ASIO, or panel binaries are modified by this change.

---

## Approaches Considered

| Approach | Summary | Tradeoffs |
|---|---|---|
| **A: `AGENTS.md` + `docs/PORTING_PROMPT.md` + `uac2_probe.py` CLI flags** *(Selected)* | Root `AGENTS.md`, dedicated `docs/PORTING_PROMPT.md`, short bilingual README sections, and `--list`/`--vid`/`--pid` on `tools/uac2_probe.py`. | Small Python change (tested via `--self-test`), but live hardware recon is deterministic and never dirties tracked files. |
| **B: Pure Documentation** | Same markdown files, leave `tools/uac2_probe.py` untouched. | Zero code diff, but every porting agent has to hack `TARGET_VID`/`TARGET_PID` or write ad-hoc USB probing scripts. |
| **C: Inline Prompt in READMEs** | Embed the full porting prompt inside `<details>` blocks in `README.md` / `README.en.md` plus `AGENTS.md`. | One fewer file, but bloats the READMEs and causes bilingual maintenance drift. |

**Why Approach A was picked:** Keeps the bilingual READMEs clean, gives all AI coding agents one authoritative prompt file, and makes the mandatory plugged-in hardware check reliable out of the box.

---

## Key Decisions

- **Target audience & repo flow (user-decided):** Porting targets building a driver for the user's own device; if the device behaves identically to DS-ORCA MK3, the prompt guides contributing it back to this repo.
- **Compatibility boundary (user-decided):** Hard-stop on UAC 1.0 and Asynchronous Isoch OUT with a feedback endpoint; allow and guide porting for structurally similar UAC 2.0 Sync-OUT devices that have additional channels.
- **File placement & language (agent call):**
  - `AGENTS.md` at repo root (English, standard convention for AI coding agents).
  - `docs/PORTING_PROMPT.md` (English, single source of truth).
  - Concise pointer + starter prompt in both `README.md` (Indonesian) and `README.en.md` (English).
  - `tools/uac2_probe.py` gains `--list`, `--vid` (hex/int, default `0x0D8C`), `--pid` (hex/int, default `0x0270`), and a generic compatibility summary alongside DS-ORCA topology validation when probing a non-DS-ORCA VID/PID.

---

## Left to the Builder

- Exact wording and section structure of `AGENTS.md`, `docs/PORTING_PROMPT.md`, and the README blocks.
- Exact implementation of `--list` USB audio enumeration and compatibility-check output in `tools/uac2_probe.py`, plus unit tests in `Uac2ProbeSelfTests` covering non-DS-ORCA compatibility classification (Sync-OUT 2x2 pass, Sync-OUT 4x4 pass-with-channel-adaptation, Async-OUT + feedback EP reject, UAC 1.0 reject).
