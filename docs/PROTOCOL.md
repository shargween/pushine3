# What Live 12 expects from a Push 3 (macOS)

Reverse engineered from Live 12.4.17: `Live.app/Contents/Helpers/Push3.app` (the native helper that drives the
hardware, x86_64 slice, radare2) and its Python script (`Resources/python/Push2/*.pyc`, Python 3.11 bytecode,
disassembled with `dis`). Checked end to end against Live with the Maschine+ emulator on 2026-12-17.

## Detection

1. Live reads the CoreMIDI integer property `USBVendorProduct` of each MIDI device and builds
   `vid_XXXX&pid_XXXX`; `vid_2982&pid_1969` is a Push 3, and Live starts `Helpers/Push3.app`.
2. The helper takes the **first** CoreMIDI source and destination whose `kMIDIPropertyModel` is exactly
   `Ableton Push 3` (the USB product string) as the Live port.
3. The helper opens the first USB device with idVendor 0x2982 and either idProduct 0x1967 and bDeviceClass 0
   (Push 2, "rev A") or idProduct 0x1969 and **bDeviceClass 0xEF** (Push 3, "rev B"). It claims interface 0.
   Bulk OUT 0x01, bulk IN 0x81, timeout 1 s. On macOS it uses no other interface.

Live does not start the helper again when the device re-enumerates while Live runs ("Failed to start Push3.app" in
Log.txt). Connect the device first, or restart Live.

## Bulk handshake (interface 0)

Requests are 16 bytes: `F8 F8 13 13 <cmd> 00 00 00 <arg u32 LE> 00 00 00 00`. Replies are 40 bytes on bulk IN.

| cmd | arg | reply magic (u32 LE at 0) | fields |
|---|---|---|---|
| 0x0A system info | 0 | 0xFFF000FE | [4] sysinfo version (1); [5] engineering run (5..7 = ER1..3); [7] flash lock flag; [13] compute module (0/0xFF = none); [14] battery (0/0xFF = none); [16] serial u32; [20] uptime s u32; [24] package version u32: build u16, minor, major |
| 0x01 firmware version | 6 pmc, 8 apc, 7 xySensor, 0 startupImage, 9 imagery | 0xFFF000FF | pmc, apc: major [32], minor [33]; xySensor: minor [32], major [34]; startupImage: major [32]; imagery: major [32], minor [34] |

The script skips firmware updates when it cannot read the system info, when the flash lock flag is set, or when a
compute module is installed while not standalone. The emulator sets the flash lock flag.

## Display

Same as Push 2: a 16-byte header `FF CC AA 88 00..`, then 160 lines of 2048 bytes (960 pixels, 16 bit little endian,
red in bits 0-4, green 5-10, blue 11-15, then 128 bytes of padding), XORed with `E7 F3 E7 FF` repeating.

## MIDI

- Identity: request `F0 7E 7F 06 01 F7`; reply `F0 7E 01 06 02 00 21 1D 69 32 03 00 <fw major> <fw minor>
  <build lsb7> <build msb7> <serial 5x7 bit> <board revision> F7` (Push 2: `67 32 02 00`).
- Ableton SysEx: `F0 00 21 1D 01 01 <cmd> ...`. After identification the script polls 0x42 (firmware update
  results) until byte 1 of the value is not 0..3 (updating); reply `F0 00 21 1D 01 01 42 05 05 F7`. It also polls
  0x38 (audio controls) and 0x3A (power state); unanswered, it carries on.
- Push buttons and encoders: `Push2/elements.pyc`. Buttons above the display 102-109, below 20-27; encoders 71-78
  (touch: notes 0-7), master 79, tempo 14 (press: 15, switches the encoder between tempo and swing; Push 3 has no
  swing encoder); jog wheel 70, press 94, nudge 93/95; arrows 46/47/44/45.
