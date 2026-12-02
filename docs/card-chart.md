# Chart Card (`cardChart`)

The chart card draws a bar chart with a fixed 24 bars, an optional y-axis description and tick labels, and a configurable bar colour.

> **The component does no history collection.** Unlike the upstream AppDaemon backend (which calls HA's `get_history` itself), this component runs on the panel and only renders values that already exist in entity states. Either prepare the whole chart in one template sensor, or list one sensor per bar.

## Configuration

| Key | Required | Description |
|-----|----------|-------------|
| `type` | Yes | Must be `cardChart` |
| `entities` | Yes | 1–24 `sensor` entities. Each value is sent to the chart **verbatim** |
| `color` | No | Bar colour: RGB565 int, `#RRGGBB` hex or `[r, g, b]` (default: `65504`, yellow) |
| `y_axis_description` | No | Y-axis label (default: `Akku [%]`) |
| `y_axis_ticks` | No | Y-axis tick labels, `:`-separated (default: `25:50:75:100`) |
| `title` | No | Card title shown as the chart heading |
| `id` | No | Explicit card id (otherwise auto-generated) |
| `sleep_timeout` | No | Seconds before returning to the screensaver (default: `10`) |

## Form A: one template sensor (upstream-style history chart)

With a single entity, its state is the entire chart: up to 24 values joined with `~`. HA's `history()` template function provides the data:

```yaml
template:
  - triggers:
      - trigger: time_pattern
        minutes: "/30"          # refresh; history does not trigger itself
    sensor:
      - name: "Battery history"
        unique_id: battery_history
        state: >-
          {%- set hist = history(entity_id=['sensor.battery'],
                                 start_date_diff=7,
                                 return_response=True)['sensor.battery'] %}
          {%- set vals = hist | map(attribute='state')
                             | select('regex', '^-?\\d+$') | list %}
          {{ (vals[-24:] + [''] * 24)[:24] | join('~') }}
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

- Only the **first 24** entities are used; extras are ignored.
- Fewer than 24 values (or empty states) leave those bars blank — the field layout never shifts.
- Values are not parsed or validated by the component: non-numeric text renders however the HMI handles it, so filter `unavailable`/`unknown` on the HA side (as in the template above).
- Non-sensor domains are rejected at config time.
- The page refreshes whenever any `sensor` state changes while the chart is showing, same as `cardPower`.

Colours use RGB565; see the [RGB565 colour picker](https://chrishewett.com/blog/true-rgb565-colour-picker/) for values.
