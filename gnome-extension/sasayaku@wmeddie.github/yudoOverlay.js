// Click-through Guide (Yudo) overlay: glowing screen border, action reticle preview,
// temporary auto-fading visual annotations (box/circle/arrow/callout/path),
// floating non-focus-stealing control bar with inline confirmation, and physical takeover.
import Cairo from 'cairo';
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import Pango from 'gi://Pango';
import PangoCairo from 'gi://PangoCairo';
import St from 'gi://St';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';

const STATE_PALETTE = {
    listening:  {rgb: [0.19, 0.82, 0.58], label: 'Listening',   dot: 'listening'},
    observing:  {rgb: [0.22, 0.74, 0.97], label: 'Observing',   dot: 'acting'},
    planning:   {rgb: [0.04, 0.52, 1.00], label: 'Planning',    dot: 'acting'},
    acting:     {rgb: [0.22, 0.74, 0.97], label: 'Acting',      dot: 'acting'},
    barge_in:   {rgb: [0.66, 0.33, 0.97], label: 'Hearing you…', dot: 'bargein'},
    confirming: {rgb: [1.00, 0.62, 0.04], label: 'Confirm',     dot: 'confirm'},
    paused:     {rgb: [1.00, 0.62, 0.04], label: 'Paused',      dot: 'confirm'},
    takeover:   {rgb: [1.00, 0.27, 0.23], label: 'Taken Over',  dot: 'danger'},
    error:      {rgb: [1.00, 0.27, 0.23], label: 'Error',       dot: 'danger'},
    done:       {rgb: [0.19, 0.82, 0.35], label: 'Done',        dot: 'done'},
    idle:       {rgb: [0.22, 0.74, 0.97], label: 'Idle',        dot: 'idle'},
};

const ANNOTATION_COLORS = {
    amber:  [1.00, 0.68, 0.08],
    yellow: [1.00, 0.78, 0.12],
    cyan:   [0.22, 0.74, 0.97],
    blue:   [0.22, 0.74, 0.97],
    green:  [0.19, 0.82, 0.35],
    red:    [1.00, 0.32, 0.28],
    purple: [0.68, 0.38, 0.98],
};

const ACTIVE_PREEMPT_STATES = new Set(['observing', 'planning', 'acting']);
const MOUSE_TAKEOVER_DISTANCE_PX = 28;
const DOUBLE_ESC_WINDOW_US = 550_000;
const ANNOTATION_FADE_IN_MS = 220;
const ANNOTATION_FADE_OUT_MS = 800;

function drawRoundedRect(cr, x, y, w, h, r) {
    const radius = Math.min(r, w / 2, h / 2);
    cr.newSubPath();
    cr.arc(x + w - radius, y + radius, radius, -Math.PI / 2, 0);
    cr.arc(x + w - radius, y + h - radius, radius, 0, Math.PI / 2);
    cr.arc(x + radius, y + h - radius, radius, Math.PI / 2, Math.PI);
    cr.arc(x + radius, y + radius, radius, Math.PI, 3 * Math.PI / 2);
    cr.closePath();
}

export const YudoOverlay = GObject.registerClass(
class YudoOverlay extends GObject.Object {
    // callbacks: { onUserTakeover(reason), onConfirm(id, allowed), onControl(cmd) }
    _init(injector, callbacks = {}) {
        super._init();
        this._injector = injector;
        this._cb = callbacks;

        this._state = 'idle';
        this._step = 0;
        this._maxSteps = 0;
        this._goal = '';
        this._detail = '';
        this._vadArmed = false;
        this._confirmId = null;
        this._captureHidden = false;
        this._monitorIndex = -1;

        this._annotations = [];
        this._reticle = null; // { x, y, endX, endY, kind, startUs, durationMs }
        this._animId = 0;
        this._autoHideId = 0;
        this._reticleClearId = 0;

        // Physical takeover tracking
        this._capturedEventId = 0;
        this._lastPhysPos = null;
        this._accumulatedMove = 0;
        this._lastEscUs = 0;

        // 1. Click-through full-monitor Cairo canvas (added directly to uiGroup
        //    so it never reserves any input region or blocks clicks underneath).
        this._canvas = new St.DrawingArea({
            reactive: false,
            visible: false,
        });
        this._canvas.connect('repaint', (area) => this._repaint(area));
        Main.layoutManager.uiGroup.add_child(this._canvas);

        // 2. Non-focus-stealing floating Agent Control Bar
        this._bar = new St.BoxLayout({
            style_class: 'sasayaku-yudo-bar',
            orientation: Clutter.Orientation.VERTICAL,
            reactive: true,
            can_focus: false,
            visible: false,
        });
        this._buildBar();
        Main.layoutManager.addChrome(this._bar);
        this._bar.connect('notify::width', () => this._repositionBar());
        this._bar.connect('notify::height', () => this._repositionBar());

        this._monitorsId = Main.layoutManager.connect('monitors-changed', () => {
            this._syncGeometry();
        });
        this._syncGeometry();
    }

    _buildBar() {
        // Top row: dot, title, mic pill, buttons
        const topRow = new St.BoxLayout({
            style_class: 'sasayaku-yudo-top',
            x_expand: true,
        });

        this._dot = new St.Widget({
            style_class: 'sasayaku-dot',
            width: 10,
            height: 10,
            y_align: Clutter.ActorAlign.CENTER,
        });
        this._headerLabel = new St.Label({
            style_class: 'sasayaku-yudo-title',
            text: 'Yudo',
            x_expand: true,
            y_align: Clutter.ActorAlign.CENTER,
        });
        this._headerLabel.clutter_text.set_ellipsize(Pango.EllipsizeMode.END);

        this._vadBadge = new St.Label({
            style_class: 'sasayaku-yudo-vad',
            text: 'MIC',
            y_align: Clutter.ActorAlign.CENTER,
            visible: false,
        });

        this._clearBtn = this._makeBtn('Clear', 'sasayaku-yudo-btn', () => {
            this.clearAnnotations();
            this._cb.onControl?.('clear_annotations');
        });
        this._clearBtn.visible = false;

        this._pauseBtn = this._makeBtn('Pause', 'sasayaku-yudo-btn', () => {
            this._cb.onControl?.(this._state === 'paused' ? 'resume' : 'pause');
        });

        this._speakBtn = this._makeBtn('Speak', 'sasayaku-yudo-btn', () => {
            this._cb.onControl?.('speak');
        });

        this._stopBtn = this._makeBtn('Stop', 'sasayaku-yudo-btn sasayaku-yudo-btn-danger', () => {
            this._cb.onUserTakeover?.('stop_button');
        });

        topRow.add_child(this._dot);
        topRow.add_child(this._headerLabel);
        topRow.add_child(this._vadBadge);
        topRow.add_child(this._clearBtn);
        topRow.add_child(this._pauseBtn);
        topRow.add_child(this._speakBtn);
        topRow.add_child(this._stopBtn);
        this._bar.add_child(topRow);

        // Subtitle / live thought / explanation
        this._detailLabel = new St.Label({
            style_class: 'sasayaku-yudo-detail',
            text: '',
            x_expand: true,
            visible: false,
        });
        this._detailLabel.clutter_text.set_line_wrap(true);
        this._detailLabel.clutter_text.set_line_wrap_mode(Pango.WrapMode.WORD_CHAR);
        this._bar.add_child(this._detailLabel);

        // Inline risky-action confirmation row
        this._confirmBox = new St.BoxLayout({
            style_class: 'sasayaku-yudo-confirm',
            x_expand: true,
            visible: false,
        });
        this._confirmLabel = new St.Label({
            style_class: 'sasayaku-yudo-confirm-text',
            text: '',
            x_expand: true,
            y_align: Clutter.ActorAlign.CENTER,
        });
        this._confirmLabel.clutter_text.set_line_wrap(true);
        this._confirmLabel.clutter_text.set_line_wrap_mode(Pango.WrapMode.WORD_CHAR);

        this._allowBtn = this._makeBtn('Allow', 'sasayaku-yudo-btn sasayaku-yudo-btn-primary', () => {
            const id = this._confirmId;
            this.hideConfirmation();
            if (id)
                this._cb.onConfirm?.(id, true);
        });
        this._denyBtn = this._makeBtn('Deny', 'sasayaku-yudo-btn sasayaku-yudo-btn-danger', () => {
            const id = this._confirmId;
            this.hideConfirmation();
            if (id)
                this._cb.onConfirm?.(id, false);
        });

        this._confirmBox.add_child(this._confirmLabel);
        this._confirmBox.add_child(this._allowBtn);
        this._confirmBox.add_child(this._denyBtn);
        this._bar.add_child(this._confirmBox);
    }

    _makeBtn(label, styleClass, onClick) {
        const btn = new St.Button({
            style_class: styleClass,
            label,
            can_focus: false,
            reactive: true,
        });
        btn.connect('clicked', () => onClick());
        return btn;
    }

    getTargetMonitor() {
        const monitors = Main.layoutManager.monitors;
        if (this._monitorIndex >= 0 && this._monitorIndex < monitors.length)
            return monitors[this._monitorIndex];
        return Main.layoutManager.primaryMonitor ?? monitors[0] ?? null;
    }

    setMonitorIndex(index) {
        if (this._monitorIndex !== index) {
            this._monitorIndex = index;
            this._syncGeometry();
        }
    }

    _syncGeometry() {
        const mon = this.getTargetMonitor();
        if (!mon)
            return;
        this._canvas.set_position(mon.x, mon.y);
        this._canvas.set_size(mon.width, mon.height);
        this._repositionBar();
        if (this._canvas.visible)
            this._canvas.queue_repaint();
    }

    _repositionBar() {
        const mon = this.getTargetMonitor();
        if (!mon)
            return;
        const barWidth = Math.min(640, Math.max(420, Math.round(mon.width * 0.45)));
        this._bar.set_width(barWidth);
        const x = Math.round(mon.x + (mon.width - barWidth) / 2);
        const y = Math.round(mon.y + 40);
        this._bar.set_position(x, y);
    }

    setState(payload) {
        this._clearAutoHide();
        const prevState = this._state;
        this._state = payload.state ?? 'idle';
        if (typeof payload.step === 'number')
            this._step = payload.step;
        if (typeof payload.max_steps === 'number')
            this._maxSteps = payload.max_steps;
        if (typeof payload.goal === 'string')
            this._goal = payload.goal;
        if (typeof payload.detail === 'string')
            this._detail = payload.detail;
        if (typeof payload.vad_armed === 'boolean')
            this._vadArmed = payload.vad_armed;
        if (typeof payload.monitor_index === 'number')
            this.setMonitorIndex(payload.monitor_index);

        if (this._state !== 'confirming')
            this._confirmBox.visible = false;

        if (this._state === 'idle') {
            this._confirmId = null;
            this._reticle = null;
            this._pruneExpiredAnnotations();
            if (!this._hasAnimatedAnnotations())
                this._stopAnim();
            this._updateCapturedEventHook();
            if (this._annotations.length === 0) {
                this._canvas.hide();
                this._bar.hide();
            } else {
                // Keep active temporary/pinned annotations visible until they fade or are cleared.
                this._renderBarContents();
                this._applyVisibility();
                if (this._hasAnimatedAnnotations())
                    this._ensureAnim();
                this._canvas.queue_repaint();
            }
            return;
        }

        // Reset motion accumulator when transitioning into active states so
        // leftover movement before start doesn't trigger an immediate takeover.
        if (ACTIVE_PREEMPT_STATES.has(this._state) && !ACTIVE_PREEMPT_STATES.has(prevState)) {
            this._lastPhysPos = null;
            this._accumulatedMove = 0;
        }

        this._renderBarContents();
        this._updateCapturedEventHook();
        this._applyVisibility();

        if (ACTIVE_PREEMPT_STATES.has(this._state) ||
            this._state === 'barge_in' ||
            this._state === 'listening' ||
            this._hasAnimatedAnnotations())
            this._ensureAnim();
        else
            this._stopAnim();

        this._canvas.queue_repaint();

        // Auto-dismiss transient terminal states if no Tutor annotations remain.
        if (this._state === 'done' || this._state === 'takeover' || this._state === 'error') {
            const hideMs = this._annotations.length > 0 ? 0 : (this._state === 'done' ? 5000 : 3500);
            if (hideMs > 0) {
                this._autoHideId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, hideMs, () => {
                    this._autoHideId = 0;
                    if (this._state === 'done' || this._state === 'takeover' || this._state === 'error')
                        this.setState({state: 'idle'});
                    return GLib.SOURCE_REMOVE;
                });
            }
        }
    }

    _renderBarContents() {
        const info = STATE_PALETTE[this._state] ?? STATE_PALETTE.idle;
        this._dot.style_class = `sasayaku-dot sasayaku-yudo-dot-${info.dot}`;

        if (this._state === 'idle' && this._annotations.length > 0) {
            this._headerLabel.text = `Yudo · ${this._annotations.length} highlight${this._annotations.length === 1 ? '' : 's'}`;
        } else {
            const stepStr = this._maxSteps > 0 ? `Step ${this._step}/${this._maxSteps}` : '';
            const parts = ['Yudo', info.label];
            if (stepStr && this._step > 0)
                parts.push(stepStr);
            this._headerLabel.text = parts.join(' · ');
        }

        const caption = this._detail || this._goal;
        this._detailLabel.text = caption;
        this._detailLabel.visible = Boolean(caption);

        const isRunning = this._state !== 'idle' && this._state !== 'done' &&
            this._state !== 'takeover' && this._state !== 'error';
        const isStandby = this._state === 'listening';
        this._vadBadge.visible = isRunning && this._vadArmed;
        this._vadBadge.text = this._state === 'barge_in' ? 'HEARING' : (isStandby ? 'MIC ON' : 'VAD');
        if (this._state === 'barge_in')
            this._vadBadge.add_style_class_name('sasayaku-yudo-vad-live');
        else
            this._vadBadge.remove_style_class_name('sasayaku-yudo-vad-live');

        this._clearBtn.visible = this._annotations.length > 0;
        this._pauseBtn.visible = isRunning && !isStandby;
        this._pauseBtn.label = this._state === 'paused' ? 'Resume' : 'Pause';
        this._speakBtn.visible = isRunning && !isStandby;
        this._stopBtn.visible = isRunning;
        this._repositionBar();
    }

    showConfirmation(id, summary) {
        this._confirmId = id;
        this._confirmLabel.text = `Confirm: ${summary}`;
        this._confirmBox.visible = true;
        this.setState({state: 'confirming', detail: this._detail});
        this._confirmBox.visible = true;
        this._repositionBar();
    }

    hideConfirmation() {
        this._confirmId = null;
        this._confirmBox.visible = false;
        this._repositionBar();
    }

    showReticle(x, y, kind = 'click', durationMs = 200, endX = null, endY = null) {
        if (this._reticleClearId) {
            GLib.source_remove(this._reticleClearId);
            this._reticleClearId = 0;
        }
        this._reticle = {
            x, y, endX, endY, kind,
            startUs: GLib.get_monotonic_time(),
            durationMs: Math.max(120, durationMs),
        };
        this._applyVisibility();
        this._ensureAnim();
        this._canvas.queue_repaint();

        this._reticleClearId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, Math.max(260, durationMs + 180), () => {
            this._reticleClearId = 0;
            this._reticle = null;
            this._canvas.queue_repaint();
            return GLib.SOURCE_REMOVE;
        });
    }

    clearReticle() {
        if (this._reticleClearId) {
            GLib.source_remove(this._reticleClearId);
            this._reticleClearId = 0;
        }
        this._reticle = null;
        if (this._canvas.visible)
            this._canvas.queue_repaint();
    }

    setAnnotations(items = [], message = '', options = {}) {
        const nowUs = GLib.get_monotonic_time();
        const defaultDurationMs = typeof options.durationMs === 'number' ? options.durationMs : 6000;
        const replace = options.replace !== false;
        const normalized = (Array.isArray(items) ? items : []).map((it) => {
            const dur = typeof it.duration_ms === 'number' ? it.duration_ms : defaultDurationMs;
            return {
                ...it,
                _createdUs: nowUs,
                _durationMs: Math.max(0, dur),
            };
        });
        this._annotations = replace ? normalized : [...this._annotations, ...normalized];
        if (message)
            this._detail = message;
        this._renderBarContents();
        this._updateCapturedEventHook();
        this._applyVisibility();
        if (this._hasAnimatedAnnotations())
            this._ensureAnim();
        this._canvas.queue_repaint();
    }

    _hasAnimatedAnnotations() {
        const nowUs = GLib.get_monotonic_time();
        return this._annotations.some((it) => {
            if (it._durationMs > 0)
                return true;
            const elapsedMs = (nowUs - (it._createdUs ?? 0)) / 1000.0;
            return elapsedMs < ANNOTATION_FADE_IN_MS + 60;
        });
    }

    _pruneExpiredAnnotations() {
        if (this._annotations.length === 0)
            return false;
        const nowUs = GLib.get_monotonic_time();
        const before = this._annotations.length;
        this._annotations = this._annotations.filter((it) => {
            if (!it._durationMs || it._durationMs <= 0)
                return true;
            const elapsedMs = (nowUs - (it._createdUs ?? nowUs)) / 1000.0;
            return elapsedMs < it._durationMs;
        });
        return this._annotations.length !== before;
    }

    clearAnnotations() {
        this._annotations = [];
        this._renderBarContents();
        this._updateCapturedEventHook();
        if (this._state === 'idle') {
            this._canvas.hide();
            this._bar.hide();
        } else {
            this._canvas.queue_repaint();
        }
    }

    get hasAnnotations() {
        return this._annotations.length > 0;
    }

    setCaptureHidden(hidden) {
        this._captureHidden = hidden;
        this._applyVisibility();
    }

    _applyVisibility() {
        const shouldShowCanvas = !this._captureHidden &&
            (this._state !== 'idle' || this._annotations.length > 0 || this._reticle !== null);
        const shouldShowBar = !this._captureHidden &&
            (this._state !== 'idle' || this._annotations.length > 0);

        if (shouldShowCanvas) {
            this._syncGeometry();
            this._canvas.show();
        } else {
            this._canvas.hide();
        }

        if (shouldShowBar) {
            this._repositionBar();
            this._bar.show();
        } else {
            this._bar.hide();
        }
    }

    _ensureAnim() {
        if (this._animId)
            return;
        this._animId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 40, () => {
            const expiredAny = this._pruneExpiredAnnotations();
            if (expiredAny) {
                this._renderBarContents();
                this._updateCapturedEventHook();
                if (this._annotations.length === 0 && this._state === 'idle') {
                    this._canvas.hide();
                    this._bar.hide();
                    this._animId = 0;
                    return GLib.SOURCE_REMOVE;
                }
            }
            if (!this._canvas.visible)
                return GLib.SOURCE_CONTINUE;
            this._canvas.queue_repaint();
            if (!ACTIVE_PREEMPT_STATES.has(this._state) &&
                this._state !== 'barge_in' &&
                this._state !== 'listening' &&
                this._reticle === null &&
                !this._hasAnimatedAnnotations()) {
                this._animId = 0;
                return GLib.SOURCE_REMOVE;
            }
            return GLib.SOURCE_CONTINUE;
        });
    }

    _stopAnim() {
        if (this._animId) {
            GLib.source_remove(this._animId);
            this._animId = 0;
        }
    }

    _clearAutoHide() {
        if (this._autoHideId) {
            GLib.source_remove(this._autoHideId);
            this._autoHideId = 0;
        }
    }

    _isPointInBar(stageX, stageY) {
        if (!this._bar.visible)
            return false;
        const [bx, by] = this._bar.get_transformed_position();
        const [bw, bh] = this._bar.get_transformed_size();
        return stageX >= bx - 8 && stageX <= bx + bw + 8 &&
               stageY >= by - 8 && stageY <= by + bh + 8;
    }

    _updateCapturedEventHook() {
        const needHook = this._state !== 'idle' || this._annotations.length > 0;
        if (needHook && !this._capturedEventId) {
            this._capturedEventId = global.stage.connect('captured-event', (_stage, event) => {
                return this._onCapturedEvent(event);
            });
        } else if (!needHook && this._capturedEventId) {
            global.stage.disconnect(this._capturedEventId);
            this._capturedEventId = 0;
            this._lastPhysPos = null;
            this._accumulatedMove = 0;
        }
    }

    _onCapturedEvent(event) {
        const type = event.type();

        // Double-Escape from physical keyboard always aborts / clears overlays.
        if (type === Clutter.EventType.KEY_PRESS &&
            event.get_key_symbol() === Clutter.KEY_Escape &&
            !this._injector.isSyntheticKeyEvent(event)) {
            const nowUs = GLib.get_monotonic_time();
            if (nowUs - this._lastEscUs <= DOUBLE_ESC_WINDOW_US) {
                this._lastEscUs = 0;
                if (this._state !== 'idle' && this._state !== 'done') {
                    this._cb.onUserTakeover?.('double_escape');
                } else if (this._annotations.length > 0) {
                    this.clearAnnotations();
                    this._cb.onControl?.('clear_annotations');
                }
                return Clutter.EVENT_STOP;
            }
            this._lastEscUs = nowUs;
            return Clutter.EVENT_PROPAGATE;
        }

        // Physical mouse/click takeover during active automated control.
        if (!ACTIVE_PREEMPT_STATES.has(this._state))
            return Clutter.EVENT_PROPAGATE;

        if (type === Clutter.EventType.MOTION || type === Clutter.EventType.BUTTON_PRESS) {
            if (this._injector.isSyntheticPointerEvent(event))
                return Clutter.EVENT_PROPAGATE;

            const [ex, ey] = event.get_coords();
            if (this._isPointInBar(ex, ey))
                return Clutter.EVENT_PROPAGATE;

            if (type === Clutter.EventType.BUTTON_PRESS) {
                this._lastPhysPos = null;
                this._accumulatedMove = 0;
                this._cb.onUserTakeover?.('mouse_click');
                return Clutter.EVENT_PROPAGATE;
            }

            if (this._lastPhysPos) {
                const d = Math.hypot(ex - this._lastPhysPos.x, ey - this._lastPhysPos.y);
                if (d < 400) // Ignore warp jumps
                    this._accumulatedMove += d;
            }
            this._lastPhysPos = {x: ex, y: ey};

            if (this._accumulatedMove >= MOUSE_TAKEOVER_DISTANCE_PX) {
                this._lastPhysPos = null;
                this._accumulatedMove = 0;
                this._cb.onUserTakeover?.('mouse');
            }
        }
        return Clutter.EVENT_PROPAGATE;
    }

    _repaint(area) {
        const cr = area.get_context();
        const [width, height] = area.get_surface_size();
        const mon = this.getTargetMonitor();
        const ox = mon ? mon.x : 0;
        const oy = mon ? mon.y : 0;

        // Clear transparent
        cr.setOperator(Cairo.Operator.CLEAR);
        cr.paint();
        cr.setOperator(Cairo.Operator.OVER);

        const nowSec = GLib.get_monotonic_time() / 1_000_000.0;
        const pulse = 0.5 + 0.5 * Math.sin(nowSec * 3.8);

        // 1. Guide (Yudo) glowing screen perimeter border
        if (this._state !== 'idle') {
            const info = STATE_PALETTE[this._state] ?? STATE_PALETTE.acting;
            const [r, g, b] = info.rgb;
            const alphaBase = this._state === 'listening'
                ? (0.28 + 0.16 * pulse)
                : (ACTIVE_PREEMPT_STATES.has(this._state) || this._state === 'barge_in'
                    ? (0.55 + 0.30 * pulse)
                    : 0.72);

            // Multi-stroke soft outer glow
            const layers = [
                {lw: 14, a: alphaBase * 0.14},
                {lw: 8,  a: alphaBase * 0.28},
                {lw: 3,  a: alphaBase * 0.85},
            ];
            for (const layer of layers) {
                cr.setSourceRGBA(r, g, b, layer.a);
                cr.setLineWidth(layer.lw);
                const inset = layer.lw / 2;
                drawRoundedRect(cr, inset, inset, width - layer.lw, height - layer.lw, 12);
                cr.stroke();
            }
        }

        // 2. Temporary & pinned Guide (Yudo) annotations (box / circle / arrow / callout / path)
        if (this._annotations.length > 0) {
            const nowUs = GLib.get_monotonic_time();
            this._annotations.forEach((item, idx) => {
                this._drawAnnotation(cr, item, idx + 1, ox, oy, width, height, nowUs);
            });
        }

        // 3. Action Reticle Preview
        if (this._reticle) {
            this._drawReticle(cr, this._reticle, ox, oy);
        }

        cr.$dispose();
    }

    _drawReticle(cr, ret, ox, oy) {
        const rx = ret.x - ox;
        const ry = ret.y - oy;
        const elapsedMs = (GLib.get_monotonic_time() - ret.startUs) / 1000.0;
        const frac = Math.min(1.0, Math.max(0.0, elapsedMs / ret.durationMs));

        // Drag preview dashed vector
        if (ret.endX !== null && ret.endY !== null) {
            const ex = ret.endX - ox;
            const ey = ret.endY - oy;
            cr.save();
            cr.setSourceRGBA(0.22, 0.74, 0.97, 0.85);
            cr.setLineWidth(3);
            cr.setDash([8, 6], 0);
            cr.moveTo(rx, ry);
            cr.lineTo(ex, ey);
            cr.stroke();
            cr.setDash([], 0);
            this._drawArrowHead(cr, rx, ry, ex, ey, 12, [0.22, 0.74, 0.97, 0.95]);
            cr.restore();
        }

        // Expanding ripple + crisp crosshair
        const outerR = 14 + frac * 18;
        const alpha = 1.0 - frac * 0.55;
        cr.setSourceRGBA(0.22, 0.74, 0.97, alpha * 0.30);
        cr.arc(rx, ry, outerR, 0, Math.PI * 2);
        cr.fill();

        cr.setSourceRGBA(0.22, 0.74, 0.97, alpha * 0.95);
        cr.setLineWidth(2.5);
        cr.arc(rx, ry, outerR, 0, Math.PI * 2);
        cr.stroke();

        // Inner dot + crosshair ticks
        cr.setSourceRGBA(1, 1, 1, 0.95);
        cr.arc(rx, ry, 4, 0, Math.PI * 2);
        cr.fill();

        cr.setSourceRGBA(0.04, 0.52, 1.0, 0.95);
        cr.setLineWidth(2);
        const tick = 10;
        cr.moveTo(rx - tick, ry); cr.lineTo(rx - 4, ry);
        cr.moveTo(rx + 4, ry); cr.lineTo(rx + tick, ry);
        cr.moveTo(rx, ry - tick); cr.lineTo(rx, ry - 4);
        cr.moveTo(rx, ry + 4); cr.lineTo(rx, ry + tick);
        cr.stroke();
    }

    _drawArrowHead(cr, fromX, fromY, toX, toY, size, rgba) {
        const angle = Math.atan2(toY - fromY, toX - fromX);
        cr.setSourceRGBA(rgba[0], rgba[1], rgba[2], rgba[3]);
        cr.moveTo(toX, toY);
        cr.lineTo(toX - size * Math.cos(angle - Math.PI / 6), toY - size * Math.sin(angle - Math.PI / 6));
        cr.lineTo(toX - size * Math.cos(angle + Math.PI / 6), toY - size * Math.sin(angle + Math.PI / 6));
        cr.closePath();
        cr.fill();
    }

    _drawAnnotation(cr, item, index, ox, oy, width, height, nowUs) {
        const elapsedMs = Math.max(0, (nowUs - (item._createdUs ?? nowUs)) / 1000.0);
        const durMs = item._durationMs ?? 0;
        if (durMs > 0 && elapsedMs >= durMs)
            return;

        const fadeIn = Math.min(1.0, elapsedMs / ANNOTATION_FADE_IN_MS);
        const fadeOut = durMs > 0
            ? Math.min(1.0, Math.max(0.0, (durMs - elapsedMs) / ANNOTATION_FADE_OUT_MS))
            : 1.0;
        const alpha = fadeIn * fadeOut;
        if (alpha <= 0.01)
            return;

        const kind = (item.type ?? 'box').toLowerCase();
        const x = (item.x ?? 0) - ox;
        const y = (item.y ?? 0) - oy;
        const colorKey = String(item.color ?? 'amber').toLowerCase();
        const color = ANNOTATION_COLORS[colorKey] ?? ANNOTATION_COLORS.amber;
        const showIndex = this._annotations.length > 1;
        const label = item.label
            ? (showIndex ? `${index}. ${item.label}` : String(item.label))
            : (kind === 'path' || kind === 'draw' ? '' : `${index}`);

        let labelAnchorX = x;
        let labelAnchorY = y - 12;

        if (kind === 'circle') {
            const r = Math.min(Math.min(width, height) / 2, Math.max(16, Number(item.r ?? item.radius ?? 28) || 28));
            cr.setSourceRGBA(color[0], color[1], color[2], 0.16 * alpha);
            cr.arc(x, y, r, 0, Math.PI * 2);
            cr.fill();

            cr.setSourceRGBA(color[0], color[1], color[2], 0.30 * alpha);
            cr.setLineWidth(8);
            cr.arc(x, y, r, 0, Math.PI * 2);
            cr.stroke();

            cr.setSourceRGBA(color[0], color[1], color[2], 0.96 * alpha);
            cr.setLineWidth(3);
            cr.arc(x, y, r, 0, Math.PI * 2);
            cr.stroke();
            labelAnchorX = x - r;
            labelAnchorY = y - r - 10;
        } else if (kind === 'arrow') {
            const fx = typeof item.from_x === 'number'
                ? item.from_x - ox
                : (x > width * 0.5 ? x - 90 : x + 90);
            const fy = typeof item.from_y === 'number'
                ? item.from_y - oy
                : (y > height * 0.5 ? y - 70 : y + 70);

            cr.setSourceRGBA(color[0], color[1], color[2], 0.96 * alpha);
            cr.setLineWidth(4);
            cr.setLineCap(Cairo.LineCap.ROUND);
            cr.moveTo(fx, fy);
            cr.lineTo(x, y);
            cr.stroke();
            this._drawArrowHead(cr, fx, fy, x, y, 16, [color[0], color[1], color[2], 0.98 * alpha]);
            const adx = x - fx;
            const ady = y - fy;
            labelAnchorX = adx >= 0 ? (fx - 20) : (fx + 10);
            labelAnchorY = ady <= 0 ? (fy + 38) : (fy - 10);
        } else if (kind === 'callout' || kind === 'text') {
            cr.setSourceRGBA(color[0], color[1], color[2], 0.32 * alpha);
            cr.arc(x, y, 11, 0, Math.PI * 2);
            cr.fill();
            cr.setSourceRGBA(color[0], color[1], color[2], 0.96 * alpha);
            cr.arc(x, y, 5, 0, Math.PI * 2);
            cr.fill();
            labelAnchorX = x + 10;
            labelAnchorY = y - 10;
        } else if (kind === 'path' || kind === 'draw') {
            const pts = Array.isArray(item.points) ? item.points : [];
            if (pts.length >= 2) {
                const trace = () => {
                    cr.newPath();
                    cr.moveTo((pts[0][0] ?? 0) - ox, (pts[0][1] ?? 0) - oy);
                    for (let i = 1; i < pts.length; i++)
                        cr.lineTo((pts[i][0] ?? 0) - ox, (pts[i][1] ?? 0) - oy);
                };
                cr.setLineCap(Cairo.LineCap.ROUND);
                cr.setLineJoin(Cairo.LineJoin.ROUND);
                cr.setSourceRGBA(color[0], color[1], color[2], 0.28 * alpha);
                cr.setLineWidth(10);
                trace();
                cr.stroke();

                cr.setSourceRGBA(color[0], color[1], color[2], 0.96 * alpha);
                cr.setLineWidth(4);
                trace();
                cr.stroke();

                labelAnchorX = (pts[0][0] ?? 0) - ox;
                labelAnchorY = (pts[0][1] ?? 0) - oy - 12;
            }
        } else {
            // Default: highlight box (clamped inside monitor bounds)
            const rawW = Number(item.w ?? item.width ?? 120) || 120;
            const rawH = Number(item.h ?? item.height ?? 44) || 44;
            const w = Math.min(Math.max(24, width - x - 4), Math.max(24, rawW));
            const h = Math.min(Math.max(24, height - y - 4), Math.max(24, rawH));
            cr.setSourceRGBA(color[0], color[1], color[2], 0.14 * alpha);
            drawRoundedRect(cr, x, y, w, h, 10);
            cr.fill();

            cr.setSourceRGBA(color[0], color[1], color[2], 0.28 * alpha);
            cr.setLineWidth(8);
            drawRoundedRect(cr, x, y, w, h, 10);
            cr.stroke();

            cr.setSourceRGBA(color[0], color[1], color[2], 0.96 * alpha);
            cr.setLineWidth(3);
            drawRoundedRect(cr, x, y, w, h, 10);
            cr.stroke();
            labelAnchorX = x;
            labelAnchorY = y - 10;
        }

        if (label)
            this._drawLabelPill(cr, label, labelAnchorX, labelAnchorY, width, height, color, alpha);
    }

    _drawLabelPill(cr, text, anchorX, anchorY, maxW, maxH, accentRgb, alpha = 1.0) {
        const layout = PangoCairo.create_layout(cr);
        layout.set_font_description(Pango.FontDescription.from_string('Sans Bold 11'));
        layout.set_text(text, -1);
        const [textW, textH] = layout.get_pixel_size();
        const padX = 10;
        const padY = 5;
        const boxW = textW + padX * 2;
        const boxH = textH + padY * 2;

        let bx = Math.max(12, Math.min(maxW - boxW - 12, anchorX));
        let by = anchorY - boxH;
        if (by < 12)
            by = Math.min(maxH - boxH - 12, anchorY + 26);

        cr.setSourceRGBA(0.08, 0.09, 0.11, 0.92 * alpha);
        drawRoundedRect(cr, bx, by, boxW, boxH, 8);
        cr.fill();

        cr.setSourceRGBA(accentRgb[0], accentRgb[1], accentRgb[2], 0.95 * alpha);
        cr.setLineWidth(1.5);
        drawRoundedRect(cr, bx, by, boxW, boxH, 8);
        cr.stroke();

        cr.setSourceRGBA(1, 1, 1, 0.98 * alpha);
        cr.moveTo(bx + padX, by + padY);
        PangoCairo.show_layout(cr, layout);
    }

    destroy() {
        this._clearAutoHide();
        this._stopAnim();
        this.clearReticle();
        if (this._capturedEventId) {
            global.stage.disconnect(this._capturedEventId);
            this._capturedEventId = 0;
        }
        if (this._monitorsId) {
            Main.layoutManager.disconnect(this._monitorsId);
            this._monitorsId = 0;
        }
        Main.layoutManager.uiGroup.remove_child(this._canvas);
        Main.layoutManager.removeChrome(this._bar);
        this._canvas.destroy();
        this._bar.destroy();
        this._canvas = null;
        this._bar = null;
    }
});
