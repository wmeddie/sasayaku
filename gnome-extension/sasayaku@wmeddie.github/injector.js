// Clipboard + synthetic keyboard/pointer input, using GNOME Shell's privileged
// Clutter/St APIs. Supports both dictation paste and Guide (Yudo) desktop control.
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import St from 'gi://St';

const TERMINAL_CLASSES = new Set([
    'gnome-terminal', 'gnome-terminal-server', 'org.gnome.terminal',
    'org.gnome.console', 'kgx', 'ptyxis', 'org.gnome.ptyxis',
    'kitty', 'alacritty', 'wezterm', 'org.wezfurlong.wezterm',
    'foot', 'konsole', 'tilix', 'terminator', 'xterm', 'urxvt', 'ghostty',
]);

const MODIFIER_ALIASES = {
    ctrl: Clutter.KEY_Control_L,
    control: Clutter.KEY_Control_L,
    control_l: Clutter.KEY_Control_L,
    control_r: Clutter.KEY_Control_R,
    alt: Clutter.KEY_Alt_L,
    alt_l: Clutter.KEY_Alt_L,
    alt_r: Clutter.KEY_Alt_R,
    meta: Clutter.KEY_Super_L,
    super: Clutter.KEY_Super_L,
    super_l: Clutter.KEY_Super_L,
    super_r: Clutter.KEY_Super_R,
    win: Clutter.KEY_Super_L,
    cmd: Clutter.KEY_Super_L,
    shift: Clutter.KEY_Shift_L,
    shift_l: Clutter.KEY_Shift_L,
    shift_r: Clutter.KEY_Shift_R,
};

const KEY_ALIASES = {
    return: Clutter.KEY_Return,
    enter: Clutter.KEY_Return,
    kp_enter: Clutter.KEY_KP_Enter,
    tab: Clutter.KEY_Tab,
    iso_left_tab: Clutter.KEY_ISO_Left_Tab,
    esc: Clutter.KEY_Escape,
    escape: Clutter.KEY_Escape,
    space: Clutter.KEY_space,
    ' ': Clutter.KEY_space,
    backspace: Clutter.KEY_BackSpace,
    delete: Clutter.KEY_Delete,
    del: Clutter.KEY_Delete,
    insert: Clutter.KEY_Insert,
    up: Clutter.KEY_Up,
    down: Clutter.KEY_Down,
    left: Clutter.KEY_Left,
    right: Clutter.KEY_Right,
    home: Clutter.KEY_Home,
    end: Clutter.KEY_End,
    page_up: Clutter.KEY_Page_Up,
    pageup: Clutter.KEY_Page_Up,
    prior: Clutter.KEY_Page_Up,
    page_down: Clutter.KEY_Page_Down,
    pagedown: Clutter.KEY_Page_Down,
    next: Clutter.KEY_Page_Down,
    print: Clutter.KEY_Print,
    pause: Clutter.KEY_Pause,
    menu: Clutter.KEY_Menu,
    plus: Clutter.KEY_plus,
    minus: Clutter.KEY_minus,
    equal: Clutter.KEY_equal,
    slash: Clutter.KEY_slash,
    backslash: Clutter.KEY_backslash,
    comma: Clutter.KEY_comma,
    period: Clutter.KEY_period,
    semicolon: Clutter.KEY_semicolon,
    apostrophe: Clutter.KEY_apostrophe,
    grave: Clutter.KEY_grave,
    bracketleft: Clutter.KEY_bracketleft,
    bracketright: Clutter.KEY_bracketright,
    f1: Clutter.KEY_F1,
    f2: Clutter.KEY_F2,
    f3: Clutter.KEY_F3,
    f4: Clutter.KEY_F4,
    f5: Clutter.KEY_F5,
    f6: Clutter.KEY_F6,
    f7: Clutter.KEY_F7,
    f8: Clutter.KEY_F8,
    f9: Clutter.KEY_F9,
    f10: Clutter.KEY_F10,
    f11: Clutter.KEY_F11,
    f12: Clutter.KEY_F12,
    xf86audioraisevolume: Clutter.KEY_AudioRaiseVolume,
    xf86audiolowervolume: Clutter.KEY_AudioLowerVolume,
    xf86audiomute: Clutter.KEY_AudioMute,
    xf86audioplay: Clutter.KEY_AudioPlay,
};

function resolveKeyval(token) {
    if (!token)
        return null;
    const trimmed = token.trim();
    const lower = trimmed.toLowerCase();
    if (lower in KEY_ALIASES)
        return KEY_ALIASES[lower];
    if (lower in MODIFIER_ALIASES)
        return MODIFIER_ALIASES[lower];

    // Try exact Clutter.KEY_<name> lookup (e.g., "Return", "XF86Back", "a").
    const directKey = `KEY_${trimmed}`;
    if (typeof Clutter[directKey] === 'number')
        return Clutter[directKey];

    // Single Unicode character -> keysym.
    const chars = Array.from(trimmed);
    if (chars.length === 1) {
        const ks = Clutter.unicode_to_keysym(chars[0].codePointAt(0));
        if (ks && ks !== Clutter.KEY_VoidSymbol)
            return ks;
    }
    return null;
}

export function isTerminalWindowClass(wmClass) {
    if (!wmClass)
        return false;
    const lower = wmClass.toLowerCase();
    if (TERMINAL_CLASSES.has(lower))
        return true;
    for (const candidate of TERMINAL_CLASSES) {
        if (lower.includes(candidate))
            return true;
    }
    return false;
}

export class Injector {
    constructor() {
        this._seat = Clutter.get_default_backend().get_default_seat();
        this._kbd = this._seat.create_virtual_device(Clutter.InputDeviceType.KEYBOARD_DEVICE);
        this._ptr = this._seat.create_virtual_device(Clutter.InputDeviceType.POINTER_DEVICE);
        this._timeouts = new Set();
        this._pendingResolvers = new Set();
        this._heldButtons = new Set();
        this._heldModifiers = new Set();
        this._cancelGen = 0;

        // Track synthetic events so physical-input preemption never mistakes our
        // own virtual motion/clicks/keys for a user takeover.
        this._lastSyntheticPointerUs = 0;
        this._lastSyntheticPos = null;
        this._lastSyntheticKeyUs = 0;
    }

    setClipboard(text) {
        St.Clipboard.get_default().set_text(St.ClipboardType.CLIPBOARD, text ?? '');
    }

    getClipboardAsync() {
        return new Promise((resolve) => {
            try {
                St.Clipboard.get_default().get_text(St.ClipboardType.CLIPBOARD, (_cb, text) => {
                    resolve(text ?? '');
                });
            } catch (_e) {
                resolve('');
            }
        });
    }

    isSyntheticPointerEvent(event) {
        const src = event.get_source_device?.();
        if (src && (src === this._ptr || src === this._kbd))
            return true;
        const nowUs = GLib.get_monotonic_time();
        if (nowUs - this._lastSyntheticPointerUs < 180_000) {
            const type = event.type();
            if (type === Clutter.EventType.BUTTON_PRESS ||
                type === Clutter.EventType.BUTTON_RELEASE ||
                type === Clutter.EventType.SCROLL)
                return true;
            if (type === Clutter.EventType.MOTION && this._lastSyntheticPos) {
                const [ex, ey] = event.get_coords();
                const dist = Math.hypot(ex - this._lastSyntheticPos.x, ey - this._lastSyntheticPos.y);
                if (dist <= 18)
                    return true;
            }
        }
        return false;
    }

    isSyntheticKeyEvent(event) {
        const src = event.get_source_device?.();
        if (src && (src === this._kbd || src === this._ptr))
            return true;
        const nowUs = GLib.get_monotonic_time();
        return (nowUs - this._lastSyntheticKeyUs) < 120_000;
    }

    sleep(ms, gen = this._cancelGen) {
        if (gen !== this._cancelGen)
            return Promise.resolve(false);
        if (ms <= 0)
            return Promise.resolve(true);
        return new Promise((resolve) => {
            const finish = (ok) => {
                this._pendingResolvers.delete(finish);
                resolve(ok);
            };
            this._pendingResolvers.add(finish);
            const id = GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
                this._timeouts.delete(id);
                finish(gen === this._cancelGen);
                return GLib.SOURCE_REMOVE;
            });
            this._timeouts.add(id);
        });
    }

    abortPending() {
        this._cancelGen++;
        for (const id of this._timeouts)
            GLib.source_remove(id);
        this._timeouts.clear();
        for (const finish of [...this._pendingResolvers])
            finish(false);
        this._pendingResolvers.clear();
        this.releaseAll();
    }

    releaseAll() {
        const t = GLib.get_monotonic_time();
        if (this._ptr && this._heldButtons.size > 0) {
            this._lastSyntheticPointerUs = t;
            for (const btn of [...this._heldButtons]) {
                try {
                    this._ptr.notify_button(t, btn, Clutter.ButtonState.RELEASED);
                } catch (_e) {
                    // Best-effort cleanup
                }
            }
            this._heldButtons.clear();
        }
        if (this._kbd && this._heldModifiers.size > 0) {
            this._lastSyntheticKeyUs = t;
            for (const mod of [...this._heldModifiers].reverse()) {
                try {
                    this._kbd.notify_keyval(t, mod, Clutter.KeyState.RELEASED);
                } catch (_e) {
                    // Best-effort cleanup
                }
            }
            this._heldModifiers.clear();
        }
    }

    // Press (and release) `keyval` while holding the given modifier keyvals.
    // The virtual input device expects timestamps in microseconds.
    _tap(keyval, modifiers = []) {
        if (!this._kbd)
            return;
        const t = GLib.get_monotonic_time();
        this._lastSyntheticKeyUs = t;
        for (const m of modifiers) {
            this._kbd.notify_keyval(t, m, Clutter.KeyState.PRESSED);
            this._heldModifiers.add(m);
        }
        this._kbd.notify_keyval(t, keyval, Clutter.KeyState.PRESSED);
        this._kbd.notify_keyval(t, keyval, Clutter.KeyState.RELEASED);
        for (const m of [...modifiers].reverse()) {
            this._kbd.notify_keyval(t, m, Clutter.KeyState.RELEASED);
            this._heldModifiers.delete(m);
        }
    }

    // Re-activate the target window, then run `fn` after a short delay so the
    // compositor has finished moving focus before we synthesize input.
    _afterActivate(targetWindow, fn) {
        if (targetWindow) {
            try {
                targetWindow.activate(global.get_current_time());
            } catch (e) {
                logError(e, 'sasayaku: failed to activate target window');
            }
        }
        const id = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 150, () => {
            this._timeouts.delete(id);
            fn();
            return GLib.SOURCE_REMOVE;
        });
        this._timeouts.add(id);
    }

    // Set the clipboard to `text`, focus the target window, and send Ctrl+V.
    pasteText(targetWindow, text) {
        this.setClipboard(text);
        this._afterActivate(targetWindow, () => this._tap(Clutter.KEY_v, [Clutter.KEY_Control_L]));
    }

    // Focus the target window and send Return.
    sendEnter(targetWindow) {
        this._afterActivate(targetWindow, () => this._tap(Clutter.KEY_Return));
    }

    // --- Guide (Yudo) pointer & keyboard actions ---

    movePointer(x, y) {
        if (!this._ptr)
            return;
        const t = GLib.get_monotonic_time();
        this._lastSyntheticPointerUs = t;
        this._lastSyntheticPos = {x, y};

        // If the pointer is parked right on the top-left hot-corner (0, 0),
        // slide out past the 100px hot-corner barrier along y=0 (dy=0) first
        // so Mutter's barrier clamp never intercepts the move or opens Overview.
        const [curX, curY] = global.get_pointer();
        if (curX <= 2 && curY <= 2 && (x > 2 || y > 2)) {
            this._ptr.notify_absolute_motion(t, Math.max(120, x), 0);
        }
        this._ptr.notify_absolute_motion(GLib.get_monotonic_time(), x, y);
    }

    async click(x, y, button = Clutter.BUTTON_PRIMARY, count = 1) {
        if (!this._ptr)
            return false;
        const gen = this._cancelGen;
        this.movePointer(x, y);
        if (!(await this.sleep(25, gen)))
            return false;

        for (let i = 0; i < count; i++) {
            const tDown = GLib.get_monotonic_time();
            this._lastSyntheticPointerUs = tDown;
            this._lastSyntheticPos = {x, y};
            this._ptr.notify_button(tDown, button, Clutter.ButtonState.PRESSED);
            this._heldButtons.add(button);

            if (!(await this.sleep(40, gen)))
                return false;

            const tUp = GLib.get_monotonic_time();
            this._lastSyntheticPointerUs = tUp;
            this._ptr.notify_button(tUp, button, Clutter.ButtonState.RELEASED);
            this._heldButtons.delete(button);

            if (i + 1 < count && !(await this.sleep(65, gen)))
                return false;
        }
        return true;
    }

    async drag(fromX, fromY, toX, toY, button = Clutter.BUTTON_PRIMARY, durationMs = 260) {
        if (!this._ptr)
            return false;
        const gen = this._cancelGen;
        this.movePointer(fromX, fromY);
        if (!(await this.sleep(30, gen)))
            return false;

        const tDown = GLib.get_monotonic_time();
        this._lastSyntheticPointerUs = tDown;
        this._ptr.notify_button(tDown, button, Clutter.ButtonState.PRESSED);
        this._heldButtons.add(button);

        const steps = Math.max(6, Math.min(20, Math.round(durationMs / 25)));
        const stepDelay = Math.max(12, Math.round(durationMs / steps));
        for (let i = 1; i <= steps; i++) {
            if (!(await this.sleep(stepDelay, gen)))
                return false;
            const frac = i / steps;
            const cx = fromX + (toX - fromX) * frac;
            const cy = fromY + (toY - fromY) * frac;
            this.movePointer(cx, cy);
        }

        if (!(await this.sleep(25, gen)))
            return false;
        const tUp = GLib.get_monotonic_time();
        this._lastSyntheticPointerUs = tUp;
        this._ptr.notify_button(tUp, button, Clutter.ButtonState.RELEASED);
        this._heldButtons.delete(button);
        return true;
    }

    async scroll(x, y, direction = 'down', amount = 3) {
        if (!this._ptr)
            return false;
        const gen = this._cancelGen;
        this.movePointer(x, y);
        if (!(await this.sleep(20, gen)))
            return false;

        const dirMap = {
            up: Clutter.ScrollDirection.UP,
            down: Clutter.ScrollDirection.DOWN,
            left: Clutter.ScrollDirection.LEFT,
            right: Clutter.ScrollDirection.RIGHT,
        };
        const scrollDir = dirMap[(direction ?? 'down').toLowerCase()] ?? Clutter.ScrollDirection.DOWN;
        const ticks = Math.max(1, Math.min(30, Math.round(amount || 3)));

        for (let i = 0; i < ticks; i++) {
            const t = GLib.get_monotonic_time();
            this._lastSyntheticPointerUs = t;
            this._lastSyntheticPos = {x, y};
            if (typeof this._ptr.notify_discrete_scroll === 'function') {
                this._ptr.notify_discrete_scroll(t, scrollDir, Clutter.ScrollSource.WHEEL);
            } else if (typeof this._ptr.notify_scroll_continuous === 'function') {
                const dx = scrollDir === Clutter.ScrollDirection.LEFT ? -15
                    : scrollDir === Clutter.ScrollDirection.RIGHT ? 15 : 0;
                const dy = scrollDir === Clutter.ScrollDirection.UP ? -15
                    : scrollDir === Clutter.ScrollDirection.DOWN ? 15 : 0;
                this._ptr.notify_scroll_continuous(t, dx, dy, Clutter.ScrollSource.WHEEL, Clutter.ScrollFinishFlags.NONE);
            }
            if (i + 1 < ticks && !(await this.sleep(25, gen)))
                return false;
        }
        return true;
    }

    _parseKeyTokens(keysSpec) {
        const stripQuotes = s => {
            let t = String(s).trim();
            while (t.length >= 2 &&
                   ((t.startsWith('"') && t.endsWith('"')) ||
                    (t.startsWith("'") && t.endsWith("'")))) {
                t = t.slice(1, -1).trim();
            }
            return t;
        };

        const normAtom = raw => {
            if (raw === ' ')
                return 'space';
            const t = stripQuotes(raw);
            if (t === '+')
                return 'plus';
            if (t === '-')
                return 'minus';
            if (t === ',')
                return 'comma';
            return t;
        };

        const items = [];
        if (Array.isArray(keysSpec)) {
            for (const el of keysSpec) {
                if (typeof el === 'string')
                    items.push(el);
            }
        } else if (typeof keysSpec === 'string') {
            if (keysSpec === ' ')
                return ['space'];
            const s = keysSpec.trim();
            if (!s)
                return [];
            if (s.startsWith('[') && s.endsWith(']')) {
                let parsed = null;
                try {
                    const p = JSON.parse(s);
                    if (Array.isArray(p))
                        parsed = p;
                } catch (_e) {
                    // Fallback for single-quoted or unquoted bracket lists
                }
                if (parsed) {
                    for (const el of parsed) {
                        if (typeof el === 'string')
                            items.push(el);
                    }
                } else {
                    for (const part of s.slice(1, -1).split(',')) {
                        const clean = stripQuotes(part);
                        if (clean)
                            items.push(clean);
                    }
                }
            } else {
                items.push(s);
            }
        } else {
            return [];
        }

        const tokens = [];
        const pushPart = part => {
            const p = normAtom(part);
            if (!p)
                return;
            const dash = p.indexOf('-');
            if (dash > 0 && (p.slice(0, dash).toLowerCase() in MODIFIER_ALIASES)) {
                let body = p;
                let trailingMinus = false;
                if (body.endsWith('--')) {
                    body = body.slice(0, -2);
                    trailingMinus = true;
                }
                for (const seg of body.split('-')) {
                    const n = normAtom(seg);
                    if (n)
                        tokens.push(n);
                }
                if (trailingMinus)
                    tokens.push('minus');
                return;
            }
            tokens.push(p);
        };

        const splitItem = rawItem => {
            if (rawItem === ' ') {
                tokens.push('space');
                return;
            }
            const t = stripQuotes(rawItem);
            if (!t)
                return;
            if (t === '+' || t === '-' || t === ',') {
                tokens.push(normAtom(t));
                return;
            }
            if (t.includes('+')) {
                let body = t;
                let trailingPlus = false;
                if (body.endsWith('+')) {
                    const withoutLast = body.slice(0, -1).trim();
                    if (withoutLast.endsWith('+')) {
                        trailingPlus = true;
                        body = withoutLast.slice(0, -1).trim();
                    }
                }
                for (const seg of body.split('+')) {
                    for (const w of seg.trim().split(/\s+/).filter(Boolean))
                        pushPart(w);
                }
                if (trailingPlus)
                    tokens.push('plus');
                return;
            }
            if (t.includes(',')) {
                for (const seg of t.split(','))
                    splitItem(seg);
                return;
            }
            for (const w of t.split(/\s+/).filter(Boolean))
                pushPart(w);
        };

        for (const item of items)
            splitItem(item);
        return tokens;
    }

    keyCombo(keysSpec) {
        if (!this._kbd || !keysSpec)
            return {ok: false, error: 'Missing key specification'};

        // Support "ctrl+shift+t", "Alt+F4", "Return", "ctrl++", and LLM array/space forms like '["ctrl", "t"]'.
        const rawParts = this._parseKeyTokens(keysSpec);
        if (rawParts.length === 0)
            return {ok: false, error: `Empty key spec: ${keysSpec}`};

        const modifiers = [];
        let hasShift = false;
        for (let i = 0; i < rawParts.length - 1; i++) {
            const mod = MODIFIER_ALIASES[rawParts[i].toLowerCase()];
            if (!mod)
                return {ok: false, error: `Unknown modifier: ${rawParts[i]}`};
            if (mod === Clutter.KEY_Shift_L || mod === Clutter.KEY_Shift_R)
                hasShift = true;
            modifiers.push(mod);
        }

        let finalToken = rawParts[rawParts.length - 1];
        if (modifiers.length > 0 && !hasShift && /^[A-Z]$/.test(finalToken))
            finalToken = finalToken.toLowerCase();

        const keyval = resolveKeyval(finalToken);
        if (!keyval)
            return {ok: false, error: `Unknown key: ${finalToken}`};

        this._tap(keyval, modifiers);
        return {ok: true};
    }

    async typeText(text, pressEnter = false, activeWindowClass = '') {
        if (!this._kbd)
            return {ok: false, error: 'Virtual keyboard unavailable'};
        const gen = this._cancelGen;
        const str = String(text ?? '');

        // Check whether all characters are printable ASCII, tab, or newline.
        let pureAscii = true;
        for (const ch of str) {
            const cp = ch.codePointAt(0);
            if (!(cp === 0x0a || cp === 0x0d || cp === 0x09 || (cp >= 0x20 && cp <= 0x7e))) {
                pureAscii = false;
                break;
            }
        }

        if (pureAscii) {
            for (const ch of str) {
                if (gen !== this._cancelGen)
                    return {ok: false, error: 'Aborted'};
                if (ch === '\r')
                    continue;
                let keyval;
                if (ch === '\n')
                    keyval = Clutter.KEY_Return;
                else if (ch === '\t')
                    keyval = Clutter.KEY_Tab;
                else
                    keyval = Clutter.unicode_to_keysym(ch.codePointAt(0));

                if (keyval && keyval !== Clutter.KEY_VoidSymbol)
                    this._tap(keyval);

                if (!(await this.sleep(10, gen)))
                    return {ok: false, error: 'Aborted'};
            }
        } else {
            // Non-ASCII (e.g., CJK / emoji): paste via clipboard and restore previous value.
            const previous = await this.getClipboardAsync();
            if (gen !== this._cancelGen)
                return {ok: false, error: 'Aborted'};
            this.setClipboard(str);
            if (!(await this.sleep(35, gen)))
                return {ok: false, error: 'Aborted'};
            const pasteMods = isTerminalWindowClass(activeWindowClass)
                ? [Clutter.KEY_Control_L, Clutter.KEY_Shift_L]
                : [Clutter.KEY_Control_L];
            this._tap(Clutter.KEY_v, pasteMods);
            if (!(await this.sleep(120, gen)))
                return {ok: false, error: 'Aborted'};
            this.setClipboard(previous);
        }

        if (pressEnter) {
            if (!(await this.sleep(25, gen)))
                return {ok: false, error: 'Aborted'};
            this._tap(Clutter.KEY_Return);
        }
        return {ok: true};
    }

    destroy() {
        this.abortPending();
        this._ptr = null;
        this._kbd = null;
        this._seat = null;
    }
}
