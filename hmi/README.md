# HMI color-wheel feedback (US-L and US-P)

The visible light popup lives in the Nextion HMI firmware, not in this ESPHome
component. This folder carries the HMI half of the color-wheel dot, the
`White` button, and the screensaver AM/PM fix.

Base: upstream `joBr99/nspanel-lovelace-ui` v4.3.3:
- US landscape: `HMI/US/landscape/nspanel_US_L.HMI`
- US portrait: `HMI/US/portrait/nspanel_US_P.HMI`

## What the patch does

- Draws a high-contrast marker on the wheel at the light's current color.
- Adds a white `White` button that asks the ESP to set a plain white color.
- Keeps the existing Color/Temperature toggle behaviour.
- Shows the AM/PM field again when the time has an AM/PM part (the stock
  HMI only ever hides it, so it stayed hidden for a whole screensaver visit
  after a 24-hour time update). Covered by simulator tests.
- Fixes two upstream `screensaver*.nx` lines where a comment sits between
  `if(tch0==0)` and `{`, which the current compiler rejects.

The ESP counterpart is in this branch too: it sends the marker as extra
trailing fields of the light `entityUpdateDetail` command and handles
`event,buttonPress2,<entity>,white`. The old HMI ignores the extra fields, and
the new HMI treats missing fields as `disable`, so either half can be updated
first.

## Build

Needs [`nxwright`](https://github.com/nixiewright/nxwright) on `PATH`, or set
`NXWRIGHT` to its command. The first compile asks nxwright for the Nextion
firmware (`--download`) unless it is already cached.

```sh
hmi/build.sh us-l   # US landscape
hmi/build.sh us-p   # US portrait
```

Inputs are fetched from the pinned upstream tag unless given locally:

```sh
hmi/build.sh us-l /path/to/nspanel_US_L.HMI
```

Outputs go to the repo's ignored `.build/hmi/` directory:

- `app-us-l/`, `app-us-p/` - extracted and patched HMI source
- `color-feedback-us-l.tft`, `color-feedback-us-p.tft` - compiled TFT firmware

## Validation boundary

`nxwright check`, the simulator tests in `tests/`, and `nxwright compile`
prove the HMI source builds and its page logic behaves in simulation. They do
not prove what the panel renders. Installing a TFT needs a transfer path and
owner approval; TFT upload is disabled on `extra3-nspanel`.
