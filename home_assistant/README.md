# Mitsubishi LT-5V Home Assistant Dashboard Card

Custom Lovelace dashboard card (`dist/lit5v-turntable-card.js`) for the LIT-5V Pico 2 W turntable controller.

## Features
- **Clean native Home Assistant theme**: Adapts automatically to Light and Dark Mode using standard `<ha-card>` CSS tokens.
- **Animated vertical turntable stage**: Spinning vinyl platter (33⅓ / 45 RPM speed) and sliding linear-tracking tonearm carriage mapped to live FSM states (`REST_DOWN`, `SEEK_LEADIN`, `PLAYING`, `CUED_UP`, `RETURNING_*`, `FAULT`).
- **Contextual hardware controls**: Mirrors the physical panel (`Start`, `Cue / Lift`, `Stop`, `Speed`, `Repeat`), switches `Start`/`Stop` into **tap-or-hold jog** (`◄ Jog In` / `Jog Out ►`) while `CUED_UP`, plus a dedicated **Panic Stop** button to unconditionally return to rest.
- **Collapsible Tuning & Diagnostics drawer**: Live Motor Reduction Ratio editor + `±0.10` / `±0.01` nudge buttons, **Save to Flash**, Firmware Version, and IP Address.
- **Instant Online / Offline indicator** driven by MQTT Last Will & Testament (LWT).

---

## Installation via HACS (Recommended)

1. Push/merge this repository to GitHub (make sure `hacs.json` and `dist/lit5v-turntable-card.js` are on your default branch or in a release).
2. In Home Assistant, open **HACS → (⋮ top-right menu) → Custom repositories**.
3. Paste your GitHub repository URL, select **Type: Dashboard**, and click **Add**.
4. Find **Mitsubishi LT-5V Turntable Card** in HACS and click **Download**.
5. Reload your browser when prompted (HACS automatically registers the Lovelace resource).

### Adding to Your Dashboard
Edit any dashboard → **Add Card → Manual** (or search for **Mitsubishi LT-5V Turntable**):

```yaml
type: custom:lit5v-turntable-card
```

### Optional Configuration Overrides
```yaml
type: custom:lit5v-turntable-card
title: Mitsubishi LT-5V
# Only needed if you renamed the device in Home Assistant:
prefix: mitsubishi_lt_5v_turntable
```

---

## Local Browser Preview
Open [preview.html](preview.html) via a local HTTP server (e.g. `python3 -m http.server` from the repo root, then browse to `/home_assistant/preview.html`) to test all states, hold-to-jog, ratio tuning, and Light/Dark Mode locally.
