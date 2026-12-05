# DS-ORCA MK3 `v1.1.1` Stereo Volume & WaveRT Stutter Fix — Short Design

**Date:** 2026-12-01  
**Size:** Small change  
**Status:** Approved

## Intent & Why
Fix two real-hardware Windows audio bugs reported on `v1.1.0` while keeping ASIO bit-transparent and low-latency:
1. **L/R Volume Imbalance:** Turning Windows volume down left faint sound in the Right channel, and cranking Windows volume to 100% made the Left channel dominate Right (affecting both WDM and ASIO via `FU 0x09`).
2. **Persistent Windows Sound Stutter After CPU/Battery Spikes (Fixed by Pausing):** Under CPU throttling / battery power + heavy apps, Windows audio (WDM/WASAPI) entered a continuous stutter state that cleared only after pausing and resuming playback.

## Root Causes Found
1. **Stereo Volume (`driver/topology.cpp:363-375, 388-462`):** `DSORCA_TOPO_NODE_PB_VOLUME` (`FU 0x09`) returned `MembersCount = 1` in `BASICSUPPORT` and did not reject `channel >= 2` on `GET`, so Windows treated `Speakers` as a 1-channel volume node and only ever sent `SET(channel = 0)` — updating `FU 0x09` Left (`ch 1`) while leaving Right (`ch 2`) permanently stuck at its firmware boot level.
2. **Persistent WaveRT Stutter (`driver/usb_isoch.c:119-135`):** Every filled OUT URB pushes an entry into `WaveRtRender.Pending[]` (`driver/wavert.cpp`), which is only popped when `Engine->PlaybackFrames` advances. When a CPU/battery DPC spike caused an OUT URB to fail (`!NT_SUCCESS(IrpStatus)` or `!USBD_SUCCESS(UrbHeader.Status)`), `DsOrcaIsochProcessCompletedOutUrb` skipped `InterlockedAdd64(&Engine->PlaybackFrames, frames)`. Each dropped URB permanently leaked ~1 ms of lag between `ReadOffsetBytes` and `GetPosition()`/`NotificationEvents` until `WaveRtRender` wrapped out of phase and stuttered continuously — until pausing (`KSSTATE_PAUSE`/`STOP` -> `RUN`) reset `PendingCount` to `0`.
3. **Battery DPC Cushion (`driver/driver.h:30-31`, `driver/asio_iface.cpp`):** Safe Mode used `10` URBs (`10 ms`), which can still starve under 12–15 ms battery ACPI/GPU DPC spikes, and toggling Safe Mode did not immediately restart an active WDM-only stream.

## Approaches Considered
- **Approach 1 (Selected): True 2-Channel Stereo Volume + WaveRT Xrun Frame Accounting + 16-URB Live Safe Mode**
  - Report `MembersCount = 2` (`KSPROPERTY_STEPPING_LONG[2]`, `KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_MULTICHANNEL`) on `DSORCA_TOPO_NODE_PB_VOLUME`, enforce channel bounds (`0..1` playback, `0` capture), and equalize mismatched `FU 0x09` ch 1/ch 2 to `max(ch1, ch2)` on startup.
  - Always advance `Engine->PlaybackFrames` in `DsOrcaIsochProcessCompletedOutUrb` for non-cancelled, non-stopping OUT URBs (even on USB xrun errors) so `WaveRtRender.Pending[]` never accumulates permanent phase lag; keep incrementing `Engine->XrunCount`.
  - Deepen Safe Mode from `10` to `16` URBs (`16 ms` cushion, `+10 ms` latency in `GET_CAPS`) while keeping Normal Mode at `6` URBs (`6 ms`), and restart the isoch ring cleanly when Safe Mode is toggled during WDM-only playback.
- **Approach 2 (Rejected): Locked Master-Only Volume / No Safe Mode Deepening** — Removes Windows/Panel L/R balance and leaves battery-throttled laptops vulnerable to 12–15 ms DPC bursts.

## Files & Version Bump (`1.1.1.0`)
- `driver/topology.cpp`: Stereo 2-channel `BASICSUPPORT`, strict channel validation, startup `FU 0x09` L/R equalization.
- `driver/usb_isoch.c`: Advance `Engine->PlaybackFrames` on completed non-cancelled OUT URBs even on USB xrun errors.
- `driver/driver.h`, `driver/usb_uac2.c`, `driver/asio_iface.cpp`: `DSORCA_URB_RING_MAX_DEPTH = 16u`, `+10 ms` Safe Mode latency in `GET_CAPS`, live Safe Mode restart for WDM-only streaming (`!AsioActive && IsochRunning`), use `DSORCA_DRIVER_VERSION_PACKED`.
- `pkg/ds_orca_uac2.inf` (`DriverVer = 12/01/2026,1.1.1.0`), `shared/dsorca_ioctl.h` (`0x00010101u`), `panel/panel_ui.cpp` (`Version 1.1.1`), `tests/test_core.c` (`0x00010101u`).

## Verification
- Run `powershell -ExecutionPolicy Bypass -File scripts\build_dist.ps1` (all builds, `test_core64/32`, `asio_host_test64/32 --unit`, `wasapi_player64 --self-test`, `ds_orca_panel --self-test`, `check_win81_imports.py`, `InfVerif`, `Inf2Cat`, SHA-256 signing, 9-file `dist/`).
- Human-in-the-loop hardware test: verify L=R balance at 0% and 100% on Windows audio & ASIO, verify Windows audio recovers cleanly from heavy CPU/battery spikes without needing pause/resume, and verify live Safe Mode toggle.
