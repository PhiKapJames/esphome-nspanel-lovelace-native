# Chart Card (`cardChart`)

The chart card draws a bar chart with a fixed 24 bars, an optional y-axis description and tick labels, and a configurable bar colour.

> **The component does no history collection.** Unlike the upstream AppDaemon backend (which calls HA's `get_history` itself), this component runs on the panel and only renders values that already exist in entity states. Either prepare the whole chart in one template sensor, or list one sensor per bar.

## Configuration

| Key | Required | Description |
|-----|----------|-------------|
| `type` | Yes | Must be `cardChart` |
| `entities` | Yes | 1–24 `sensor` entities. Each value is sent to the chart **verbatim**; a single state may carry many `~`-joined points (up to 24 in total) |
| `color` | No | Bar colour: RGB565 int, `#RRGGBB` hex or `[r, g, b]` (default: `65504`, yellow) |
| `y_axis_description` | No | Y-axis label (default: `Akku [%]`) |
| `y_axis_ticks` | No | Y-axis tick labels, `:`-separated (default: `25:50:75:100`) |
| `title` | No | Card title shown as the chart heading |
| `id` | No | Explicit card id (otherwise auto-generated) |
| `sleep_timeout` | No | Seconds before returning to the screensaver (default: `10`) |

## Form A: one sensor holds the whole chart

With a single entity, its state is the entire chart: up to 24 values joined with `~`. The card sends that state verbatim, so the joining happens on the HA side.

> **Getting the numbers into HA is a separate job the panel cannot do.** HA has **no `history()` Jinja function** — the recorder is reached through the REST/WebSocket `history` API, which a template sensor cannot call. So whatever produces the joined string (an MQTT publisher, an AppDaemon app, a script that queried the history API and wrote each bucket to its own `input_number`, or the upstream backend) supplies the data; the template below only *formats* values that already exist as states.

```yaml
template:
  - sensor:
      - name: "Battery history"
        unique_id: battery_history
        # Formats existing per-bucket states; it does not fetch history.
        state: >-
          {{ [states('sensor.battery_h00'), states('sensor.battery_h06'),
              states('sensor.battery_h12'), states('sensor.battery_h18')]
             | select('match', '-?\d+') | join('~') }}
```

```yaml
nspanel_lovelace:
  cards:
    - type: cardChart
      title: Battery
      entities:
        - sensor.battery_history
```

A point can carry an x-axis label with a `^` separator: `55^14:00` draws the bar for `55` labelled `14:00` (the HMI readme shows a `:` separator there — that is a typo; `^` is what the panel parses, as in the upstream backend's own examples).

## Form B: one sensor per bar

List up to 24 sensors and each state becomes one bar — no template joining:

```yaml
    - type: cardChart
      title: Power today
      y_axis_description: 'kW'
      y_axis_ticks: '0:2:4:6:8'
      color: '#FFAA00'
      entities:
        - sensor.power_h00
        - sensor.power_h01
        # ... one per bar, any number up to 24
```

## Values and limits

- Points are counted as `~`-separated **value tokens**, not entities: one sensor state like `10~20~30` is three bars, so 24 bars can come from any number of entities.
- At most **24 points** are sent. The whole command must also fit the panel's 275-byte receive buffer, so when a long title, axis labels or long values crowd it out, trailing whole points are dropped (never a point cut in half) until the command fits.
- A missing reading is **omitted, not zeroed**. The HMI stops reading values at the first empty field, so an empty sensor state is skipped rather than sent as a blank field (which would truncate the rest) or a fabricated `0`. The bars therefore pack left; there is no way to leave a deliberate gap.
- Values are not parsed or validated by the component: non-numeric text renders however the HMI handles it, so filter `unavailable`/`unknown` on the HA side (as in the template above).
- Non-sensor domains are rejected at config time.
- The card re-renders while it is showing when one of **its own** `entities` changes state; other sensors do not refresh it (`cardPower` still refreshes on any sensor update — a deliberate difference). However, the v4.3.3 `cardChart` HMI page keeps the tallest bar it has *ever* seen as the y-axis scale (it only ever raises the max, never lowers it) and only appends to its stored tap values — and the component has no wire command that resets either. So after a tall reading the scale can stay too tall on later updates, and an in-place update is not a clean reset. This HMI limitation is **unresolved**: it would need a reflashed TFT page, not a firmware change.
- The whole command must fit the TFT's 275-byte `strCommand` buffer, so whole trailing points are dropped to stay within it; a configured title/axis text so long that the header itself exceeds the limit sends nothing at all (no oversized or truncated command ever reaches the panel).

Colours use RGB565; see the [RGB565 colour picker](https://chrishewett.com/blog/true-rgb565-colour-picker/) for values.
