# DS-ORCA MK3 Pre-Kernel Hardware Recon Report

- **Generated:** 2026-11-29 15:04:33 UTC
- **USB Path:** Hub `USB\ROOT_HUB30\4&280E3A9A&0&0`, Port `5`, Address `34`, Speed `HighSpeed`
- **Device Descriptor:** `VID=0x0D8C`, `PID=0x0270`, `bcdDevice=0x0104`, `bcdUSB=0x0201`, `Class=0xEF/0x02/0x01`
- **Configuration Descriptor:** `421` bytes, `bNumInterfaces=4`, Topology Check: **PASS (0 errors)**

## 1. USB String Descriptors (ROM)

| Index | String |
|---|---|
| `1` | `CY` |
| `2` | `DS-ORCA MK3` |
| `3` | `USB2.0 Audio Device` |
| `4` | `Speaker` |
| `5` | `SPDIF Output` |
| `6` | `Microphone In` |
| `7` | `SPDIF Input` |
| `8` | `USB2.0 Digital Audio Device` |
| `9` | `Line In` |
| `10` | `USB2.0 Headset Device` |
| `11` | `Headphone` |

## 2. Live UAC2 Audio Control Topology (`IF 0`, `AC wTotalLength=153` bytes)

- **Clock Sources:**
  - `CS 0x0D`: `bmAttributes=0x07`, `bmControls=0x07`, `bAssocTerminal=0`
  - `CS 0x0F`: `bmAttributes=0x03`, `bmControls=0x07`, `bAssocTerminal=0`
- **Terminals & Units:**
  - `IT 0x01`: `wTerminalType=0x0101`, `clk=0x0D`, `ch=0`, `chCfg=0x00000000`
  - `IT 0x03`: `wTerminalType=0x0603`, `clk=0x0F`, `ch=2`, `chCfg=0x00000003`
  - `OT 0x05`: `wTerminalType=0x0301`, `src=0x09`, `clk=0x0D`
  - `OT 0x07`: `wTerminalType=0x0101`, `src=0x0B`, `clk=0x0F`
  - `MIXER 0x12`: `sources=[0x01, 0x11]`, `ch=2`, `chCfg=0x00000003`
  - `FU 0x09`: `src=0x12`, `bmaControls=[0x00000003, 0x0000000C, 0x0000000C]`
  - `FU 0x0B`: `src=0x03`, `bmaControls=[0x0000000F, 0x00000000, 0x00000000]`
  - `FU 0x11`: `src=0x03`, `bmaControls=[0x0000000F, 0x00000000, 0x00000000]`

## 3. Streaming Interfaces & Endpoints (`IF 0`–`IF 3`)

| IF | Alt | Class/Sub/Proto | Endpoint | bmAttr | MaxPacket | bInterval | Subslot / Bits |
|---|---|---|---|---|---|---|---|
| `0` | `0` | `01/01/20` | `0x8F` | `0x03` | `6` | `4` | - |
| `1` | `0` | `01/02/20` | `-` | `-` | `-` | `-` | - |
| `1` | `1` | `01/02/20` | `0x03` | `0x0D` | `104` | `1` | 2B / 16-bit |
| `1` | `2` | `01/02/20` | `0x03` | `0x0D` | `156` | `1` | 3B / 24-bit |
| `2` | `0` | `01/02/20` | `-` | `-` | `-` | `-` | - |
| `2` | `1` | `01/02/20` | `0x81` | `0x05` | `104` | `1` | 2B / 16-bit |
| `2` | `2` | `01/02/20` | `0x81` | `0x05` | `156` | `1` | 3B / 24-bit |
| `3` | `0` | `03/00/00` | `0x84` | `0x03` | `16` | `4` | - |

## 4. Windows `usbaudio2.sys` WASAPI Format Matrix

- **Render Endpoint:** `Speakers (DS-ORCA MK3)` (Shared Mix Format: `{'rate': 48000, 'channels': 2, 'bits': 24, 'tag': '0xFFFE'}`)
- **Capture Endpoint:** `Line (DS-ORCA MK3)` (Shared Mix Format: `{'rate': 44100, 'channels': 2, 'bits': 24, 'tag': '0xFFFE'}`)

| Side | Rate (Hz) | PCM16 Excl | PCM24_packed Excl | PCM24_in_32 Excl | PCM32 Excl | Shared (Any) |
|---|---|---|---|---|---|---|
| playback | `44100` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| playback | `48000` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | True |
| playback | `88200` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| playback | `96000` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| playback | `176400` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| playback | `192000` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| capture | `44100` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | True |
| capture | `48000` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| capture | `88200` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| capture | `96000` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| capture | `176400` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |
| capture | `192000` | True (S_OK) | True (S_OK) | False (0x88890008) | False (0x88890008) | False |

## 5. Exclusive-Mode Rate-Switch Latency (`usbaudio2.sys`)

| Target Rate (Hz) | Status | Init+Start Time (ms) |
|---|---|---|
| `44100` | OK | `15.66` |
| `48000` | OK | `13.32` |
| `96000` | OK | `13.12` |
| `192000` | OK | `14.12` |
| `44100` | OK | `13.45` |

## 6. Feature Unit (`FU 0x09` / `FU 0x0B`) dB Ranges & KS Topology

- **Playback `IAudioEndpointVolume` (`FU 0x09`):** `{'ok': True, 'mute': False, 'cur_db': -6.0, 'min_db': -45.0, 'max_db': 0.0, 'step_db': 1.0}`
- **Capture `IAudioEndpointVolume` (`FU 0x0B`):** `{'ok': True, 'mute': False, 'cur_db': 0.0, 'min_db': -15.0, 'max_db': 0.0, 'step_db': 1.0}`
- **KS Filter (`msft_topo`):** `USB\VID_0D8C&PID_0270&MI_00\6&3774C79B&0&0000`
  - Node `0` (`VOLUME`): `{'node_id': 0, 'type_guid': '3A5ACC00-C557-11D0-8A2B-00A0C9255AC1', 'kind': 'VOLUME'}`
  - Node `1` (`MUTE`): `{'node_id': 1, 'type_guid': '02B223C0-C557-11D0-8A2B-00A0C9255AC1', 'kind': 'MUTE'}`
  - Node `5` (`VOLUME`): `{'node_id': 5, 'type_guid': '3A5ACC00-C557-11D0-8A2B-00A0C9255AC1', 'kind': 'VOLUME'}`
  - Node `6` (`MUTE`): `{'node_id': 6, 'type_guid': '02B223C0-C557-11D0-8A2B-00A0C9255AC1', 'kind': 'MUTE'}`
  - Node `7` (`VOLUME`): `{'node_id': 7, 'type_guid': '3A5ACC00-C557-11D0-8A2B-00A0C9255AC1', 'kind': 'VOLUME'}`
  - Node `8` (`MUTE`): `{'node_id': 8, 'type_guid': '02B223C0-C557-11D0-8A2B-00A0C9255AC1', 'kind': 'MUTE'}`

## 7. Simultaneous Playback (`CS 0x0D`) vs Capture (`CS 0x0F`) Clock Drift

- **Stream Mode:** `Exclusive(EventCallback, 24-bit packed)` @ `48000 Hz` over `60.0 s`
- **Playback (`CS 0x0D`):** `47999.9658 Hz` (`-0.71 ppm` vs QPC, `IAudioClock freq=48000`)
- **Capture (`CS 0x0F` / `EP 0x81`):** **STALLED on Win11 `usbaudio2.sys`** (`cap_pkts=0`, `cap_frames=0`, `cap_nonzero_pkts=0`, `IAudioClock freq=48000`)
- **Diagnosis:** usbaudio2.sys Capture (Line / EP 0x81) stalled at pos=0 (0 packets) in EventCallback mode (shared/WinMM waveIn also stalled at 0 bytes); CS 0x0F vs CS 0x0D drift must be measured under WinUSB or custom ds_orca_uac2.sys in the Windows 8.1 VM.

## 8. Direct WinUSB UAC2 Control Transfers

- Result: `Skipped (--winusb not passed; run inside VM with WinUSB bound to MI_00)`

## 9. Raw 421-Byte Configuration Descriptor (Hex)

```text
0902a50104010080fa080b00030100200009040000010101200009240100020a990000112402010101000d000000000000400000112402030306000f0203000000004000000c240305010300090d0000000c2403070101000b0f0000001224060912030000000c0000000c000000001224060b030f00000000000000000000000008240a0d0707000008240a0f0307000012240611030f0000000000000000000000001024041202011102030000000000010007058f0306000409040100000102200b090401010101022000102401010501010000000203000000000624020102100705030d6800010825010000000000090401020101022000102401010501010000000203000000000624020103180705030d9c000108250100000000000904020000010220060904020101010220001024010705010100000002030000000006240201021007058105680001082501000000000009040202010102200010240107050101000000020300000000062402010318070581059c00010825010000000000080b03010300000009040300010300000009211101000122300007058403100004
```
