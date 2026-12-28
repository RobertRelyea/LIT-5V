/**
 * Mitsubishi LT-5V Turntable Card for Home Assistant
 *
 * Clean, zero-dependency custom Lovelace card designed to pair with the
 * LIT-5V Pico 2 W firmware's Home Assistant MQTT Auto-Discovery entities.
 *
 * Installation via HACS (Custom Repository -> Dashboard) or manually in
 * /config/www/lit5v-turntable-card.js (/local/lit5v-turntable-card.js).
 */

const CARD_VERSION = '1.0.0';
const DEFAULT_PREFIX = 'mitsubishi_lt_5v_turntable';
const JOG_REPEAT_MS = 240; // Slightly under firmware's 300 ms VIRTUAL_JOG_PULSE_MS for smooth continuous jog

const STATE_META = {
  REST_DOWN:       { label: 'Parked',           tone: 'idle',    armX: 150, armDown: true,  spinning: false },
  REST_UP:         { label: 'Lifted at Rest',   tone: 'cued',    armX: 150, armDown: false, spinning: false },
  STARTING:        { label: 'Spinning Up',      tone: 'moving',  armX: 146, armDown: false, spinning: true  },
  LIFT_RAISING:    { label: 'Raising Arm',      tone: 'moving',  armX: 112, armDown: false, spinning: true  },
  LIFT_LOWERING:   { label: 'Lowering Arm',     tone: 'moving',  armX: 108, armDown: true,  spinning: true  },
  SEEK_LEADIN:     { label: 'Seeking Lead-In',  tone: 'moving',  armX: 122, armDown: false, spinning: true  },
  PLAYING:         { label: 'Playing',          tone: 'playing', armX: 98,  armDown: true,  spinning: true  },
  CUED_UP:         { label: 'Cued Up',          tone: 'cued',    armX: 98,  armDown: false, spinning: true  },
  RETURNING_LIFT:  { label: 'Returning (Lift)', tone: 'moving',  armX: 106, armDown: false, spinning: true  },
  RETURNING_MOVE:  { label: 'Returning Home',   tone: 'moving',  armX: 136, armDown: false, spinning: true  },
  RETURNING_LOWER: { label: 'Parking Arm',      tone: 'moving',  armX: 150, armDown: true,  spinning: false },
  REPEAT_SEEK:     { label: 'Repeat Seek',      tone: 'moving',  armX: 122, armDown: false, spinning: true  },
  FAULT:           { label: 'Fault',            tone: 'fault',   armX: 118, armDown: false, spinning: false },
};

class Lit5vTurntableCard extends HTMLElement {
  constructor() {
    super();
    this.attachShadow({ mode: 'open' });
    this._config = {};
    this._hass = null;
    this._built = false;
    this._drawerOpen = false;
    this._jogTimer = null;
    this._jogActiveEntity = null;
    this._saveFeedbackTimer = null;
  }

  static getStubConfig() {
    return {
      title: 'Mitsubishi LT-5V',
    };
  }

  getCardSize() {
    return this._drawerOpen ? 8 : 6;
  }

  setConfig(config) {
    if (!config) {
      throw new Error('Invalid configuration');
    }
    const prefix = config.prefix || DEFAULT_PREFIX;
    const overrides = config.entities || {};
    this._config = {
      title: config.title || 'Mitsubishi LT-5V',
      prefix,
      entities: {
        state:          overrides.state          || `sensor.${prefix}_tonearm_state`,
        rpm:            overrides.rpm            || `sensor.${prefix}_platter_rpm`,
        fault:          overrides.fault          || `binary_sensor.${prefix}_fault`,
        firmware:       overrides.firmware       || `sensor.${prefix}_firmware_version`,
        ip:             overrides.ip             || `sensor.${prefix}_ip_address`,
        speed_select:   overrides.speed_select   || `select.${prefix}_target_speed`,
        repeat_switch:  overrides.repeat_switch  || `switch.${prefix}_repeat_mode`,
        ratio_number:   overrides.ratio_number   || `number.${prefix}_motor_reduction_ratio`,
        btn_start:      overrides.btn_start      || `button.${prefix}_start`,
        btn_stop:       overrides.btn_stop       || `button.${prefix}_stop`,
        btn_cue:        overrides.btn_cue        || `button.${prefix}_cue_lift`,
        btn_speed:      overrides.btn_speed      || `button.${prefix}_speed`,
        btn_repeat:     overrides.btn_repeat     || `button.${prefix}_repeat`,
        btn_panic:      overrides.btn_panic      || `button.${prefix}_panic_stop_return_to_rest`,
        btn_save_ratio: overrides.btn_save_ratio || `button.${prefix}_save_ratio_to_flash`,
      },
    };
    if (!this._built) {
      this._buildDom();
    }
    if (this._hass) {
      this._updateDom();
    }
  }

  set hass(hass) {
    this._hass = hass;
    if (!this._built) {
      this._buildDom();
    }
    this._updateDom();
  }

  disconnectedCallback() {
    this._stopJog();
    if (this._saveFeedbackTimer) {
      clearTimeout(this._saveFeedbackTimer);
      this._saveFeedbackTimer = null;
    }
  }

  _entityState(key) {
    if (!this._hass || !this._config.entities) return null;
    return this._hass.states[this._config.entities[key]] || null;
  }

  _callService(domain, service, data) {
    if (!this._hass) return;
    this._hass.callService(domain, service, data);
  }

  _pressButton(key) {
    const entityId = this._config.entities[key];
    if (!entityId) return;
    this._callService('button', 'press', { entity_id: entityId });
  }

  _startJog(key) {
    this._stopJog();
    this._pressButton(key);
    this._jogActiveEntity = key;
    this._jogTimer = setInterval(() => {
      const st = this._entityState('state');
      if (!st || st.state !== 'CUED_UP') {
        this._stopJog();
        return;
      }
      this._pressButton(key);
    }, JOG_REPEAT_MS);
  }

  _stopJog() {
    if (this._jogTimer) {
      clearInterval(this._jogTimer);
      this._jogTimer = null;
    }
    this._jogActiveEntity = null;
  }

  _setRatio(val) {
    const num = Math.min(55.0, Math.max(30.0, Math.round(val * 100) / 100));
    if (Number.isNaN(num)) return;
    this._callService('number', 'set_value', {
      entity_id: this._config.entities.ratio_number,
      value: num,
    });
  }

  _nudgeRatio(delta) {
    const ratioObj = this._entityState('ratio_number');
    const current = ratioObj ? parseFloat(ratioObj.state) : NaN;
    if (Number.isNaN(current)) return;
    this._setRatio(current + delta);
  }

  _buildDom() {
    this._built = true;
    this.shadowRoot.innerHTML = `
      <style>
        :host {
          display: block;
          --lt-radius: 12px;
          --lt-muted-bg: var(--secondary-background-color, rgba(127, 127, 127, 0.1));
          --lt-border: var(--divider-color, rgba(127, 127, 127, 0.22));
          --lt-accent: var(--primary-color, #03a9f4);
          --lt-ok: var(--success-color, #43a047);
          --lt-warn: var(--warning-color, #fb8c00);
          --lt-err: var(--error-color, #db4437);
        }

        ha-card {
          padding: 16px;
          color: var(--primary-text-color);
          transition: opacity 0.25s ease;
          overflow: hidden;
        }

        ha-card.offline .body-content {
          opacity: 0.48;
          pointer-events: none;
        }

        /* Header */
        .header {
          display: flex;
          align-items: center;
          justify-content: space-between;
          gap: 12px;
          margin-bottom: 14px;
        }

        .title-group {
          min-width: 0;
        }

        .title {
          font-size: 1.05rem;
          font-weight: 600;
          line-height: 1.25;
          letter-spacing: -0.01em;
          white-space: nowrap;
          overflow: hidden;
          text-overflow: ellipsis;
        }

        .subtitle {
          font-size: 0.82rem;
          color: var(--secondary-text-color);
          margin-top: 2px;
          display: flex;
          align-items: center;
          gap: 6px;
        }

        .state-dot {
          width: 8px;
          height: 8px;
          border-radius: 50%;
          background: var(--secondary-text-color);
          flex-shrink: 0;
        }
        .state-dot.playing { background: var(--lt-ok); box-shadow: 0 0 6px var(--lt-ok); }
        .state-dot.cued    { background: var(--lt-warn); }
        .state-dot.moving  { background: var(--lt-accent); }
        .state-dot.fault   { background: var(--lt-err); box-shadow: 0 0 6px var(--lt-err); }

        .avail-pill {
          display: inline-flex;
          align-items: center;
          gap: 6px;
          padding: 4px 10px;
          border-radius: 999px;
          font-size: 0.74rem;
          font-weight: 600;
          letter-spacing: 0.02em;
          background: var(--lt-muted-bg);
          border: 1px solid var(--lt-border);
          color: var(--secondary-text-color);
          flex-shrink: 0;
        }
        .avail-pill.online {
          color: var(--lt-ok);
          border-color: color-mix(in srgb, var(--lt-ok) 40%, transparent);
        }
        .avail-pill.offline {
          color: var(--lt-err);
          border-color: color-mix(in srgb, var(--lt-err) 40%, transparent);
        }
        .avail-dot {
          width: 7px;
          height: 7px;
          border-radius: 50%;
          background: currentColor;
        }

        /* Fault Banner */
        .fault-banner {
          display: none;
          align-items: center;
          justify-content: space-between;
          gap: 10px;
          padding: 10px 12px;
          margin-bottom: 14px;
          border-radius: 10px;
          background: color-mix(in srgb, var(--lt-err) 14%, transparent);
          border: 1px solid color-mix(in srgb, var(--lt-err) 45%, transparent);
          color: var(--lt-err);
          font-size: 0.82rem;
        }
        .fault-banner.visible { display: flex; }
        .fault-banner button {
          background: var(--lt-err);
          color: #fff;
          border: none;
          border-radius: 8px;
          padding: 5px 10px;
          font-size: 0.76rem;
          font-weight: 600;
          cursor: pointer;
          flex-shrink: 0;
        }

        /* Visual Turntable Stage */
        .stage {
          display: grid;
          grid-template-columns: 164px 1fr;
          gap: 14px;
          align-items: center;
          padding: 12px;
          border-radius: var(--lt-radius);
          background: var(--lt-muted-bg);
          border: 1px solid var(--lt-border);
          margin-bottom: 14px;
        }

        @media (max-width: 360px) {
          .stage {
            grid-template-columns: 1fr;
            justify-items: center;
          }
          .metrics {
            width: 100%;
          }
        }

        .turntable-svg {
          width: 160px;
          height: 152px;
          display: block;
          user-select: none;
        }

        @keyframes lit5v-spin {
          from { transform: rotate(0deg); }
          to   { transform: rotate(360deg); }
        }

        #vinyl-disc {
          transform-box: fill-box;
          transform-origin: center;
          animation: lit5v-spin 1.8s linear infinite;
          animation-play-state: paused;
        }
        #vinyl-disc.spinning {
          animation-play-state: running;
        }
        #vinyl-disc.speed-45 {
          animation-duration: 1.333s;
        }

        #tonearm-carriage {
          transition: transform 0.65s cubic-bezier(0.4, 0, 0.2, 1);
        }

        #stylus-wand {
          transition: transform 0.35s ease;
          transform-origin: 0px 8px;
        }
        #stylus-wand.lifted {
          transform: translateY(-4px) scaleY(0.92);
        }

        /* Metrics Column */
        .metrics {
          display: flex;
          flex-direction: column;
          gap: 10px;
          min-width: 0;
        }

        .rpm-block {
          display: flex;
          flex-direction: column;
        }
        .metric-label {
          font-size: 0.72rem;
          text-transform: uppercase;
          letter-spacing: 0.06em;
          color: var(--secondary-text-color);
          font-weight: 600;
        }
        .rpm-value {
          font-size: 1.65rem;
          font-weight: 700;
          font-variant-numeric: tabular-nums;
          line-height: 1.15;
          margin-top: 2px;
        }
        .rpm-unit {
          font-size: 0.82rem;
          font-weight: 500;
          color: var(--secondary-text-color);
          margin-left: 3px;
        }

        /* Segmented Speed Selector */
        .speed-seg {
          display: grid;
          grid-template-columns: 1fr 1fr;
          gap: 4px;
          padding: 3px;
          border-radius: 10px;
          background: var(--card-background-color, rgba(0, 0, 0, 0.06));
          border: 1px solid var(--lt-border);
        }
        .speed-seg button {
          border: none;
          background: transparent;
          color: var(--secondary-text-color);
          font-size: 0.78rem;
          font-weight: 600;
          padding: 6px 4px;
          border-radius: 7px;
          cursor: pointer;
          transition: background 0.15s ease, color 0.15s ease;
        }
        .speed-seg button.active {
          background: var(--lt-accent);
          color: var(--text-primary-color, #fff);
        }

        .chip-row {
          display: flex;
          flex-wrap: wrap;
          gap: 6px;
        }
        .chip {
          font-size: 0.72rem;
          font-weight: 600;
          padding: 3px 8px;
          border-radius: 999px;
          background: var(--card-background-color, rgba(127, 127, 127, 0.12));
          border: 1px solid var(--lt-border);
          color: var(--secondary-text-color);
        }
        .chip.active {
          color: var(--lt-accent);
          border-color: color-mix(in srgb, var(--lt-accent) 45%, transparent);
        }

        /* Cue Jog Hint */
        .jog-hint {
          display: none;
          font-size: 0.75rem;
          color: var(--lt-warn);
          text-align: center;
          margin: -4px 0 8px 0;
          font-weight: 500;
        }
        .jog-hint.visible { display: block; }

        /* Tactile Front-Panel Controls */
        .controls-primary {
          display: grid;
          grid-template-columns: repeat(3, 1fr);
          gap: 8px;
          margin-bottom: 8px;
        }
        .controls-secondary {
          display: grid;
          grid-template-columns: 1fr 1fr 1.4fr;
          gap: 8px;
          margin-bottom: 12px;
        }

        .ctrl-btn {
          appearance: none;
          display: flex;
          flex-direction: column;
          align-items: center;
          justify-content: center;
          gap: 4px;
          padding: 10px 6px;
          border-radius: 10px;
          border: 1px solid var(--lt-border);
          background: var(--lt-muted-bg);
          color: var(--primary-text-color);
          font-family: inherit;
          font-size: 0.78rem;
          font-weight: 600;
          cursor: pointer;
          user-select: none;
          touch-action: manipulation;
          transition: background 0.12s ease, border-color 0.12s ease, transform 0.08s ease;
        }
        .ctrl-btn:hover:not(:disabled) {
          border-color: var(--lt-accent);
        }
        .ctrl-btn:active:not(:disabled),
        .ctrl-btn.pressing {
          transform: scale(0.97);
          background: color-mix(in srgb, var(--lt-accent) 18%, var(--lt-muted-bg));
        }
        .ctrl-btn.active {
          background: color-mix(in srgb, var(--lt-accent) 16%, transparent);
          border-color: var(--lt-accent);
          color: var(--lt-accent);
        }
        .ctrl-btn.jog-mode {
          border-color: color-mix(in srgb, var(--lt-warn) 60%, transparent);
          color: var(--lt-warn);
        }
        .ctrl-btn.panic {
          flex-direction: row;
          gap: 6px;
          color: var(--lt-err);
          border-color: color-mix(in srgb, var(--lt-err) 45%, transparent);
          background: color-mix(in srgb, var(--lt-err) 8%, transparent);
        }
        .ctrl-btn.panic:hover:not(:disabled) {
          background: color-mix(in srgb, var(--lt-err) 16%, transparent);
          border-color: var(--lt-err);
        }
        .ctrl-btn.panic.muted {
          opacity: 0.55;
        }
        .ctrl-btn:disabled {
          opacity: 0.45;
          cursor: not-allowed;
        }
        .ctrl-btn svg {
          width: 18px;
          height: 18px;
          fill: currentColor;
          flex-shrink: 0;
        }

        /* Collapsible Tuning & Diagnostics Drawer */
        .drawer-toggle {
          width: 100%;
          display: flex;
          align-items: center;
          justify-content: space-between;
          padding: 8px 10px;
          border-radius: 10px;
          border: 1px solid var(--lt-border);
          background: transparent;
          color: var(--secondary-text-color);
          font-family: inherit;
          font-size: 0.78rem;
          font-weight: 600;
          cursor: pointer;
        }
        .drawer-toggle:hover {
          color: var(--primary-text-color);
          background: var(--lt-muted-bg);
        }
        .drawer-chevron {
          transition: transform 0.2s ease;
        }
        .drawer-toggle.open .drawer-chevron {
          transform: rotate(180deg);
        }

        .drawer-body {
          display: none;
          margin-top: 10px;
          padding: 12px;
          border-radius: 10px;
          background: var(--lt-muted-bg);
          border: 1px solid var(--lt-border);
        }
        .drawer-body.open {
          display: block;
        }

        .tuning-header {
          display: flex;
          align-items: center;
          justify-content: space-between;
          margin-bottom: 8px;
        }
        .ratio-input-row {
          display: flex;
          align-items: center;
          gap: 6px;
          margin-bottom: 8px;
        }
        .ratio-input {
          flex: 1;
          min-width: 0;
          padding: 7px 10px;
          border-radius: 8px;
          border: 1px solid var(--lt-border);
          background: var(--card-background-color, #fff);
          color: var(--primary-text-color);
          font-family: inherit;
          font-size: 0.9rem;
          font-weight: 600;
          font-variant-numeric: tabular-nums;
        }
        .save-btn {
          padding: 7px 12px;
          border-radius: 8px;
          border: 1px solid var(--lt-accent);
          background: var(--lt-accent);
          color: var(--text-primary-color, #fff);
          font-family: inherit;
          font-size: 0.78rem;
          font-weight: 600;
          cursor: pointer;
          white-space: nowrap;
        }
        .save-btn.saved {
          background: var(--lt-ok);
          border-color: var(--lt-ok);
        }

        .nudge-row {
          display: grid;
          grid-template-columns: repeat(4, 1fr);
          gap: 6px;
          margin-bottom: 12px;
        }
        .nudge-btn {
          padding: 6px 4px;
          border-radius: 8px;
          border: 1px solid var(--lt-border);
          background: var(--card-background-color, transparent);
          color: var(--primary-text-color);
          font-family: inherit;
          font-size: 0.76rem;
          font-weight: 600;
          font-variant-numeric: tabular-nums;
          cursor: pointer;
        }
        .nudge-btn:hover {
          border-color: var(--lt-accent);
          color: var(--lt-accent);
        }

        .diag-row {
          display: flex;
          flex-wrap: wrap;
          justify-content: space-between;
          gap: 6px 12px;
          padding-top: 8px;
          border-top: 1px solid var(--lt-border);
          font-size: 0.74rem;
          color: var(--secondary-text-color);
          font-variant-numeric: tabular-nums;
        }
      </style>

      <ha-card id="card">
        <div class="header">
          <div class="title-group">
            <div class="title" id="card-title">Mitsubishi LT-5V</div>
            <div class="subtitle">
              <span class="state-dot" id="state-dot"></span>
              <span id="state-label">Connecting…</span>
            </div>
          </div>
          <div class="avail-pill" id="avail-pill">
            <span class="avail-dot"></span>
            <span id="avail-text">Offline</span>
          </div>
        </div>

        <div class="fault-banner" id="fault-banner">
          <span id="fault-text">Fault detected</span>
          <button id="fault-clear-btn" type="button">Return to Rest</button>
        </div>

        <div class="body-content">
          <div class="stage">
            <!-- Upright Mitsubishi LT-5V Vertical Platter & Linear Tracking Arm -->
            <svg class="turntable-svg" viewBox="0 0 180 172" aria-label="Mitsubishi LT-5V vertical platter">
              <!-- Linear-tracking top rail -->
              <rect x="12" y="10" width="156" height="6" rx="3" fill="currentColor" opacity="0.16" />
              <line x1="18" y1="13" x2="162" y2="13" stroke="currentColor" stroke-opacity="0.32" stroke-width="1.5" />

              <!-- Platter base ring -->
              <circle cx="84" cy="98" r="68" fill="currentColor" opacity="0.08" stroke="currentColor" stroke-opacity="0.18" stroke-width="1.5" />

              <!-- Rotating vinyl record -->
              <g id="vinyl-disc">
                <circle cx="84" cy="98" r="63" fill="#181a1f" stroke="#2d313a" stroke-width="1.5" />
                <circle cx="84" cy="98" r="55" fill="none" stroke="#ffffff" stroke-opacity="0.07" stroke-width="1" />
                <circle cx="84" cy="98" r="46" fill="none" stroke="#ffffff" stroke-opacity="0.06" stroke-width="1" />
                <circle cx="84" cy="98" r="37" fill="none" stroke="#ffffff" stroke-opacity="0.07" stroke-width="1" />
                <circle cx="84" cy="98" r="28" fill="none" stroke="#ffffff" stroke-opacity="0.06" stroke-width="1" />
                <!-- Subtle sheen arc so rotation is clearly visible -->
                <path d="M 84 40 A 58 58 0 0 1 134 69" fill="none" stroke="#ffffff" stroke-opacity="0.16" stroke-width="3" stroke-linecap="round" />
                <path d="M 84 156 A 58 58 0 0 1 34 127" fill="none" stroke="#ffffff" stroke-opacity="0.12" stroke-width="2.5" stroke-linecap="round" />
                <!-- Record label -->
                <circle cx="84" cy="98" r="21" fill="var(--lt-accent)" opacity="0.88" />
                <circle cx="84" cy="98" r="17" fill="none" stroke="#ffffff" stroke-opacity="0.35" stroke-width="1" />
                <text x="84" y="92" text-anchor="middle" fill="#ffffff" font-size="6.5" font-weight="700" letter-spacing="0.5">LT-5V</text>
                <text id="label-rpm" x="84" y="109" text-anchor="middle" fill="#ffffff" font-size="6" opacity="0.9">33⅓</text>
                <!-- Spindle clamp -->
                <circle cx="84" cy="98" r="6" fill="#d8dde6" stroke="#181a1f" stroke-width="1.5" />
                <circle cx="84" cy="98" r="2" fill="#444a55" />
              </g>

              <!-- Rest post indicator on right -->
              <rect x="148" y="96" width="12" height="6" rx="2" fill="currentColor" opacity="0.28" />

              <!-- Sliding linear-tracking tonearm carriage -->
              <g id="tonearm-carriage" transform="translate(150, 6)">
                <rect x="-8" y="0" width="16" height="14" rx="3" fill="var(--primary-text-color)" opacity="0.85" />
                <g id="stylus-wand">
                  <rect x="-2" y="13" width="4" height="74" rx="2" fill="var(--primary-text-color)" opacity="0.78" />
                  <!-- Cartridge headshell -->
                  <rect x="-5" y="84" width="10" height="14" rx="2.5" fill="var(--primary-text-color)" opacity="0.92" />
                  <circle id="stylus-led" cx="0" cy="91" r="2.6" fill="var(--lt-ok)" />
                </g>
              </g>
            </svg>

            <div class="metrics">
              <div class="rpm-block">
                <span class="metric-label">Platter Speed</span>
                <div class="rpm-value"><span id="rpm-val">0.00</span><span class="rpm-unit">RPM</span></div>
              </div>

              <div class="speed-seg" role="group" aria-label="Target Speed">
                <button id="seg-33" type="button">33⅓ RPM</button>
                <button id="seg-45" type="button">45 RPM</button>
              </div>

              <div class="chip-row">
                <span class="chip" id="chip-stylus">Parked</span>
                <span class="chip" id="chip-repeat">Repeat Off</span>
              </div>
            </div>
          </div>

          <div class="jog-hint" id="jog-hint">Cued up — tap or hold Start / Stop to jog tonearm</div>

          <!-- Primary Hardware Row: Start, Cue/Lift, Stop -->
          <div class="controls-primary">
            <button class="ctrl-btn" id="btn-start" type="button">
              <svg viewBox="0 0 24 24"><path d="M8 5v14l11-7z"/></svg>
              <span id="btn-start-label">Start</span>
            </button>
            <button class="ctrl-btn" id="btn-cue" type="button">
              <svg viewBox="0 0 24 24"><path d="M12 4l-5 5h10l-5-5zm0 16l5-5H7l5 5z"/></svg>
              <span id="btn-cue-label">Cue / Lift</span>
            </button>
            <button class="ctrl-btn" id="btn-stop" type="button">
              <svg viewBox="0 0 24 24"><path d="M6 6h12v12H6z"/></svg>
              <span id="btn-stop-label">Stop</span>
            </button>
          </div>

          <!-- Secondary Row: Speed, Repeat, Panic Stop -->
          <div class="controls-secondary">
            <button class="ctrl-btn" id="btn-speed" type="button">
              <svg viewBox="0 0 24 24"><path d="M12 4a9 9 0 0 0-9 9c0 3.07 1.54 5.79 3.89 7.42l1.42-1.42A6.98 6.98 0 0 1 5 13a7 7 0 1 1 14 0c0 2.41-1.22 4.54-3.08 5.8l1.42 1.42A8.96 8.96 0 0 0 21 13a9 9 0 0 0-9-9zm-1 9.41l4.95-4.95 1.41 1.41-4.95 4.95A2 2 0 1 1 11 13.41z"/></svg>
              <span>Speed</span>
            </button>
            <button class="ctrl-btn" id="btn-repeat" type="button">
              <svg viewBox="0 0 24 24"><path d="M7 7h10v3l4-4-4-4v3H5v6h2V7zm10 10H7v-3l-4 4 4 4v-3h12v-6h-2v4z"/></svg>
              <span>Repeat</span>
            </button>
            <button class="ctrl-btn panic" id="btn-panic" type="button">
              <svg viewBox="0 0 24 24"><path d="M12 2a10 10 0 1 0 10 10A10 10 0 0 0 12 2zm4 14H8V8h8z"/></svg>
              <span>Panic Stop</span>
            </button>
          </div>

          <!-- Collapsible Tuning & Diagnostics Drawer -->
          <button class="drawer-toggle" id="drawer-toggle" type="button" aria-expanded="false">
            <span>Tuning &amp; Diagnostics</span>
            <span class="drawer-chevron">▾</span>
          </button>

          <div class="drawer-body" id="drawer-body">
            <div class="tuning-header">
              <span class="metric-label">Motor Reduction Ratio</span>
              <span class="metric-label" id="ratio-live">41.56 : 1</span>
            </div>
            <div class="ratio-input-row">
              <input class="ratio-input" id="ratio-input" type="number" min="30.00" max="55.00" step="0.01" />
              <button class="save-btn" id="btn-save-ratio" type="button">Save to Flash</button>
            </div>
            <div class="nudge-row">
              <button class="nudge-btn" data-delta="-0.10" type="button">−0.10</button>
              <button class="nudge-btn" data-delta="-0.01" type="button">−0.01</button>
              <button class="nudge-btn" data-delta="0.01"  type="button">+0.01</button>
              <button class="nudge-btn" data-delta="0.10"  type="button">+0.10</button>
            </div>
            <div class="diag-row">
              <span>FW: <strong id="diag-fw">—</strong></span>
              <span>IP: <strong id="diag-ip">—</strong></span>
              <span>FSM: <strong id="diag-fsm">—</strong></span>
            </div>
          </div>
        </div>
      </ha-card>
    `;

    this._bindEvents();
  }

  _bindEvents() {
    const $ = (id) => this.shadowRoot.getElementById(id);

    // Start & Stop support hold-to-jog when CUED_UP, single press otherwise
    const bindJogCapable = (btnEl, key) => {
      btnEl.addEventListener('pointerdown', (e) => {
        if (btnEl.disabled) return;
        const st = this._entityState('state');
        if (st && st.state === 'CUED_UP') {
          e.preventDefault();
          btnEl.classList.add('pressing');
          if (btnEl.setPointerCapture) {
            try { btnEl.setPointerCapture(e.pointerId); } catch (_) {}
          }
          this._startJog(key);
        }
      });

      const endJog = () => {
        btnEl.classList.remove('pressing');
        if (this._jogActiveEntity === key) {
          this._stopJog();
        }
      };

      btnEl.addEventListener('pointerup', endJog);
      btnEl.addEventListener('pointercancel', endJog);
      btnEl.addEventListener('lostpointercapture', endJog);

      btnEl.addEventListener('click', () => {
        if (btnEl.disabled) return;
        const st = this._entityState('state');
        if (st && st.state === 'CUED_UP') {
          // Already dispatched on pointerdown
          return;
        }
        this._pressButton(key);
      });
    };

    bindJogCapable($('btn-start'), 'btn_start');
    bindJogCapable($('btn-stop'), 'btn_stop');

    $('btn-cue').addEventListener('click', () => this._pressButton('btn_cue'));
    $('btn-speed').addEventListener('click', () => this._pressButton('btn_speed'));
    $('btn-repeat').addEventListener('click', () => {
      const sw = this._entityState('repeat_switch');
      if (sw && (sw.state === 'on' || sw.state === 'off')) {
        this._callService('switch', sw.state === 'on' ? 'turn_off' : 'turn_on', {
          entity_id: this._config.entities.repeat_switch,
        });
      } else {
        this._pressButton('btn_repeat');
      }
    });
    $('btn-panic').addEventListener('click', () => this._pressButton('btn_panic'));
    $('fault-clear-btn').addEventListener('click', () => this._pressButton('btn_panic'));

    // Segmented Speed Select
    $('seg-33').addEventListener('click', () => {
      this._callService('select', 'select_option', {
        entity_id: this._config.entities.speed_select,
        option: '33 1/3 RPM',
      });
    });
    $('seg-45').addEventListener('click', () => {
      this._callService('select', 'select_option', {
        entity_id: this._config.entities.speed_select,
        option: '45 RPM',
      });
    });

    // Collapsible Drawer
    $('drawer-toggle').addEventListener('click', () => {
      this._drawerOpen = !this._drawerOpen;
      $('drawer-toggle').classList.toggle('open', this._drawerOpen);
      $('drawer-toggle').setAttribute('aria-expanded', String(this._drawerOpen));
      $('drawer-body').classList.toggle('open', this._drawerOpen);
    });

    // Ratio Numeric Input
    const ratioInput = $('ratio-input');
    const commitInput = () => {
      const parsed = parseFloat(ratioInput.value);
      if (!Number.isNaN(parsed)) {
        this._setRatio(parsed);
      }
    };
    ratioInput.addEventListener('change', commitInput);
    ratioInput.addEventListener('keydown', (e) => {
      if (e.key === 'Enter') {
        commitInput();
        ratioInput.blur();
      }
    });

    // Ratio Nudge Buttons
    this.shadowRoot.querySelectorAll('.nudge-btn').forEach((btn) => {
      btn.addEventListener('click', () => {
        const delta = parseFloat(btn.dataset.delta);
        if (!Number.isNaN(delta)) {
          this._nudgeRatio(delta);
        }
      });
    });

    // Save Ratio to Flash
    const saveBtn = $('btn-save-ratio');
    saveBtn.addEventListener('click', () => {
      this._pressButton('btn_save_ratio');
      saveBtn.textContent = 'Saved ✓';
      saveBtn.classList.add('saved');
      if (this._saveFeedbackTimer) clearTimeout(this._saveFeedbackTimer);
      this._saveFeedbackTimer = setTimeout(() => {
        saveBtn.textContent = 'Save to Flash';
        saveBtn.classList.remove('saved');
      }, 2000);
    });
  }

  _updateDom() {
    const $ = (id) => this.shadowRoot.getElementById(id);

    $('card-title').textContent = this._config.title || 'Mitsubishi LT-5V';

    const stateObj   = this._entityState('state');
    const rpmObj     = this._entityState('rpm');
    const faultObj   = this._entityState('fault');
    const fwObj      = this._entityState('firmware');
    const ipObj      = this._entityState('ip');
    const speedObj   = this._entityState('speed_select');
    const repeatObj  = this._entityState('repeat_switch');
    const ratioObj   = this._entityState('ratio_number');

    const rawState = stateObj ? stateObj.state : 'unavailable';
    const isOnline = stateObj && rawState !== 'unavailable' && rawState !== 'unknown';
    const meta = STATE_META[rawState] || {
      label: isOnline ? rawState : 'Offline',
      tone: 'idle',
      armX: 150,
      armDown: true,
      spinning: false,
    };

    const card = $('card');
    card.classList.toggle('offline', !isOnline);

    // Availability pill
    const availPill = $('avail-pill');
    availPill.classList.toggle('online', !!isOnline);
    availPill.classList.toggle('offline', !isOnline);
    $('avail-text').textContent = isOnline ? 'Online' : 'Offline';

    // State subtitle & dot
    const dot = $('state-dot');
    dot.className = `state-dot ${isOnline ? meta.tone : ''}`;
    $('state-label').textContent = isOnline ? meta.label : 'Turntable unreachable';

    // Fault banner
    const isFault = isOnline && ((faultObj && faultObj.state === 'on') || rawState === 'FAULT');
    const faultReason = (faultObj && faultObj.attributes && faultObj.attributes.reason) || 'Safety stop triggered';
    $('fault-banner').classList.toggle('visible', isFault);
    if (isFault) {
      $('fault-text').textContent = `Fault: ${faultReason}`;
    }

    // RPM & spinning vinyl
    const rpmNum = rpmObj && !Number.isNaN(parseFloat(rpmObj.state)) ? parseFloat(rpmObj.state) : 0;
    $('rpm-val').textContent = isOnline ? rpmNum.toFixed(2) : '—';

    const is45 = speedObj && String(speedObj.state).startsWith('45');
    $('label-rpm').textContent = is45 ? '45' : '33⅓';
    $('seg-33').classList.toggle('active', isOnline && !is45);
    $('seg-45').classList.toggle('active', isOnline && !!is45);

    const spinning = isOnline && (meta.spinning || rpmNum > 1.0);
    const vinyl = $('vinyl-disc');
    vinyl.classList.toggle('spinning', spinning);
    vinyl.classList.toggle('speed-45', !!is45);

    // Linear tonearm carriage & stylus
    $('tonearm-carriage').setAttribute('transform', `translate(${meta.armX}, 6)`);
    $('stylus-wand').classList.toggle('lifted', !meta.armDown);
    const stylusLed = $('stylus-led');
    if (isFault) {
      stylusLed.setAttribute('fill', 'var(--lt-err)');
    } else if (rawState === 'PLAYING') {
      stylusLed.setAttribute('fill', 'var(--lt-ok)');
    } else if (!meta.armDown) {
      stylusLed.setAttribute('fill', 'var(--lt-warn)');
    } else {
      stylusLed.setAttribute('fill', 'var(--secondary-text-color)');
    }

    // Chips
    const chipStylus = $('chip-stylus');
    if (!isOnline) {
      chipStylus.textContent = 'Offline';
      chipStylus.classList.remove('active');
    } else if (rawState === 'PLAYING') {
      chipStylus.textContent = 'Stylus Down';
      chipStylus.classList.add('active');
    } else if (!meta.armDown) {
      chipStylus.textContent = 'Stylus Up';
      chipStylus.classList.add('active');
    } else {
      chipStylus.textContent = 'Parked';
      chipStylus.classList.remove('active');
    }

    const repeatOn = isOnline && repeatObj && repeatObj.state === 'on';
    const chipRepeat = $('chip-repeat');
    chipRepeat.textContent = repeatOn ? 'Repeat On' : 'Repeat Off';
    chipRepeat.classList.toggle('active', !!repeatOn);

    // Contextual CUED_UP Jog Mode
    const isCuedUp = isOnline && rawState === 'CUED_UP';
    if (!isCuedUp && this._jogTimer) {
      this._stopJog();
    }
    $('jog-hint').classList.toggle('visible', isCuedUp);

    const btnStart = $('btn-start');
    const btnStop  = $('btn-stop');
    const btnCue   = $('btn-cue');
    const btnRep   = $('btn-repeat');
    const btnPanic = $('btn-panic');

    btnStart.classList.toggle('jog-mode', isCuedUp);
    btnStop.classList.toggle('jog-mode', isCuedUp);
    $('btn-start-label').textContent = isCuedUp ? '◄ Jog In' : 'Start';
    $('btn-stop-label').textContent  = isCuedUp ? 'Jog Out ►' : 'Stop';

    btnStart.classList.toggle('active', isOnline && rawState === 'PLAYING');
    btnCue.classList.toggle('active', isOnline && (rawState === 'CUED_UP' || rawState === 'REST_UP'));
    btnRep.classList.toggle('active', !!repeatOn);
    btnPanic.classList.toggle('muted', !isOnline || rawState === 'REST_DOWN');

    // Ratio & Diagnostics Drawer
    const ratioNum = ratioObj && !Number.isNaN(parseFloat(ratioObj.state)) ? parseFloat(ratioObj.state) : null;
    $('ratio-live').textContent = ratioNum !== null ? `${ratioNum.toFixed(2)} : 1` : '—';
    const ratioInput = $('ratio-input');
    if (ratioNum !== null && this.shadowRoot.activeElement !== ratioInput) {
      ratioInput.value = ratioNum.toFixed(2);
    }

    $('diag-fw').textContent  = (fwObj && fwObj.state && fwObj.state !== 'unavailable') ? `v${fwObj.state}` : '—';
    $('diag-ip').textContent  = (ipObj && ipObj.state && ipObj.state !== 'unavailable') ? ipObj.state : '—';
    $('diag-fsm').textContent = isOnline ? rawState : 'OFFLINE';
  }
}

if (!customElements.get('lit5v-turntable-card')) {
  customElements.define('lit5v-turntable-card', Lit5vTurntableCard);
}

window.customCards = window.customCards || [];
window.customCards.push({
  type: 'lit5v-turntable-card',
  name: 'Mitsubishi LT-5V Turntable',
  description: 'Clean native Home Assistant control panel with animated vertical platter, linear tonearm, hold-to-jog cueing, Panic Stop, and live ratio tuning.',
  preview: true,
});

console.info(
  `%c LIT5V-TURNTABLE-CARD %c v${CARD_VERSION} `,
  'color:#fff;background:#03a9f4;font-weight:700;padding:2px 6px;border-radius:4px 0 0 4px;',
  'color:#03a9f4;background:#e1f5fe;font-weight:700;padding:2px 6px;border-radius:0 4px 4px 0;'
);
