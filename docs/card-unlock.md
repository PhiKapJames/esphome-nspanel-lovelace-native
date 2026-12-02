# Unlock Card (`cardUnlock`)

The unlock card shows a numeric keypad and opens another card only when the entered PIN matches. It is a gate to a `hidden: true` card, not a security boundary (see [Limitations](#limitations)).

The HMI has no `cardUnlock` page: the card reuses the alarm numpad layout (`cardAlarm`) with a single **Unlock** button. The card keeps its own `cardUnlock` type internally, so behaviour matches the upstream backend's `cardUnlock` on the wire.

## Configuration

| Key | Required | Description |
|-----|----------|-------------|
| `type` | Yes | Must be `cardUnlock` |
| `pin` | Yes | Digits only, 4–10 characters (the panel numpad field holds 10) |
| `destination` | No | The `id` of the card to open on a correct PIN. The destination may be (and normally is) `hidden: true` |
| `id` | No | Explicit card id (otherwise auto-generated) |
| `title` | No | Card title shown in the numpad header |
| `sleep_timeout` | No | Seconds before returning to the screensaver (default: `10`) |

```yaml
nspanel_lovelace:
  cards:
    - type: cardUnlock
      id: vault
      title: Vault
      pin: '1234'
      destination: vault_devices
    - type: cardGrid
      id: vault_devices
      hidden: true
      title: Vault Devices
      entities:
        - entity_id: switch.secret_gadget
          name: Gadget
```

## Behaviour

- The PIN is compared **on the panel** by exact string match, and is never sent to the screen. Quote the value in YAML (`pin: '0123'`) — an unquoted `0123` loses the leading zero before it reaches the config.
- A wrong PIN re-renders the pad, which clears the typed digits. Nothing else happens.
- A card with no `destination` logs a warning on a correct PIN and stays put.
- A correct PIN navigates to the destination even when it is hidden; hidden cards keep the fork's existing back-to-Home navigation.
- `pin` is required: an omitted `pin` is a config error (the upstream backend silently treats a missing PIN as always-open; this fork does not).
- There is **no wrong-PIN rate limiting or lockout**, matching upstream.

## Limitations

The PIN is stored plaintext in the compiled firmware, and the unlock is enforced only by the panel — anyone with the panel's serial connection, or physical access to the display, can read it or bypass the gate. Treat `cardUnlock` as a child-proof latch over whatever the destination cards control, and keep the real authorization on the Home Assistant side (e.g. restrict what the destination switches actually do).
