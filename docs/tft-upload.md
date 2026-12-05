# TFT firmware and upload

The screen's GUI comes from the HMI TFT firmware of [NSPanel Lovelace UI](https://github.com/joBr99/nspanel-lovelace-ui), not from this component. The version reported by the panel needs to be `52` or `53` for it to be compatible.

## Firmware version and source

Upload the appropriate `nspanel*.tft` file from [v4.3.3 of the HMI project](https://github.com/joBr99/nspanel-lovelace-ui/tree/v4.3.3/HMI). If the panel already reports `52` or `53`, no upload is needed.

## Uploading

Once this component is running on the ESP32, Home Assistant exposes an `upload_tft` service on the device; see the [basic example](../examples/basic-example.yaml).

- Serve the file from a server that supports HTTP **Range** requests — the uploader uses one for every block. Home Assistant's `/local` folder (`config/www`) works.
- A full upload takes **a few minutes**. After the last block the panel is unresponsive for up to ~3 minutes while it writes the TFT; do not cut power during this window.
- Success now requires the display's startup message. When the display restarts and sends that message, the ESP reboots. On an unconfirmed startup nothing reboots or resets the display — use the Screen Power switch and retry.

## Interrupted uploads and recovery

The [basic example](../examples/basic-example.yaml) tries the upload up to **3 times** in total, power-cycling the display once before the first attempt.

An interrupted upload can leave the display blank until it is flashed again. If the upload ended without a confirmed startup, do not power-cycle automatically; toggle the `Screen Power` switch off and on, then upload again to recover it. Recovery after an unconfirmed startup needs a fresh `upload_tft` service call, which the example script uses to clear the latch and power-cycle the display, so wait out the ~3-minute write window first.

## Hardened upload (experimental, opt-in)

`tft_upload_hardened: true` is unfinished and experimental. Do not use it to flash a display: the hardened HTTP adapter is not wired into the upload path, and its safety checks are not established end to end.

## Build variants

The component can be compiled without upload support (`USE_NSPANEL_TFT_UPLOAD` disabled). CI covers that path; see [Development and CI](development.md). For the exact recipe, including the API actions that must be removed, see [Reducing firmware size](low-memory.md).

[← Back to README](../README.md#install)
