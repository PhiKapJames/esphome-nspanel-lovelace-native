# TFT firmware and upload

The screen's GUI comes from the HMI TFT firmware of [NSPanel Lovelace UI](https://github.com/joBr99/nspanel-lovelace-ui), not from this component. The version reported by the panel needs to be `52` or `53` for it to be compatible.

## Firmware version and source

Upload the appropriate `nspanel*.tft` file from [v4.3.3 of the HMI project](https://github.com/joBr99/nspanel-lovelace-ui/tree/v4.3.3/HMI). If the panel already reports `52` or `53`, no upload is needed.

## Uploading

Once this component is running on the ESP32, Home Assistant exposes an `upload_tft` service on the device; see the [basic example](../examples/basic-example.yaml).

- Serve the file from a server that supports HTTP **Range** requests — the uploader uses one for every block. Home Assistant's `/local` folder (`config/www`) works.
- A full upload takes **a few minutes**. After the last block the panel is unresponsive for up to ~3 minutes while it writes the TFT; do not cut power during this window.
- Success now requires the display's startup message. When the display restarts and sends that message, the ESP reboots. On an unconfirmed startup nothing reboots or resets the display — wait out the write window, then retry `upload_tft` (see [Interrupted uploads and recovery](#interrupted-uploads-and-recovery)).

## Interrupted uploads and recovery

The [basic example](../examples/basic-example.yaml) tries the upload up to **3 times** in total, power-cycling the display once before the first attempt.

An interrupted upload can leave the display blank until it is flashed again. Recovery after an unconfirmed startup is a fresh `upload_tft` call: it clears the latch and, in the [basic example](../examples/basic-example.yaml), power-cycles the display before the first attempt, so wait out the ~3-minute write window before calling it and do not toggle Screen Power separately.

## Hardened upload (available, opt-in)

`tft_upload_hardened: true` enables the hardened transfer path. It is opt-in and not the default; leave it unset (or `false`) for the legacy uploader.

The hardened path uses a fixed-length reply boundary derived from physical capture: `0x05` is a one-byte ACK and `0x08` is a five-byte resume frame (`0x08` + 4 little-endian offset bytes). No external reply-boundary signal and no UART-empty/timing inference is used. After a payload, at most three optional `0xFF` bytes are drained as terminators; a single non-`0xFF` startup byte coalesced after the final ACK is held for the startup window. A fourth `0xFF` already queued at that boundary is invalid; one arriving later reads as the next reply's leading terminator. The final ACK opens the startup window immediately, and the display's startup event must be confirmed before any reboot; a display that may still be writing is never power-cycled.

Remaining limits: forced-interruption capture was not reproduced, so an interruption mid-write is not covered. Physical UART timing and restart behaviour remain unverified on hardware.

## Build variants

The component can be compiled without upload support (`USE_NSPANEL_TFT_UPLOAD` disabled). CI covers that path; see [Development and CI](development.md). For the exact recipe, including the API actions that must be removed, see [Reducing firmware size](low-memory.md).

[← Back to README](../README.md#install)
