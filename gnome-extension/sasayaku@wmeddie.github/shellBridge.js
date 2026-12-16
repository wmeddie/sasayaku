// Extension-side D-Bus bridge (org.sasayaku.ShellBridge) enabling the local
// sasayaku-daemon Guide (Yudo) agent to capture Wayland screens, synthesize
// virtual input, render overlays, and receive user takeover signals.
import Clutter from 'gi://Clutter';
import GdkPixbuf from 'gi://GdkPixbuf';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Shell from 'gi://Shell';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';

try {
    Gio._promisify(Shell.Screenshot.prototype, 'screenshot', 'screenshot_finish');
} catch (_e) { /* already promisified */ }
try {
    Gio._promisify(Shell.Screenshot.prototype, 'screenshot_area', 'screenshot_area_finish');
} catch (_e) { /* already promisified */ }

const BUS_NAME = 'org.sasayaku.ShellBridge';
const OBJECT_PATH = '/org/sasayaku/ShellBridge';

const BRIDGE_XML = `
<node>
  <interface name="org.sasayaku.ShellBridge">
    <method name="Ping">
      <arg type="b" name="alive" direction="out"/>
    </method>
    <method name="GetDesktopContext">
      <arg type="s" name="result_json" direction="out"/>
    </method>
    <method name="CaptureScreen">
      <arg type="i" name="max_dim" direction="in"/>
      <arg type="i" name="jpeg_quality" direction="in"/>
      <arg type="s" name="result_json" direction="out"/>
    </method>
    <method name="PerformAction">
      <arg type="s" name="action_json" direction="in"/>
      <arg type="s" name="result_json" direction="out"/>
    </method>
    <method name="SetOverlayState">
      <arg type="s" name="state_json" direction="in"/>
    </method>
    <method name="ShowConfirmation">
      <arg type="s" name="id" direction="in"/>
      <arg type="s" name="summary" direction="in"/>
    </method>
    <method name="HideConfirmation"/>
    <method name="AbortActiveAction"/>
    <signal name="UserTakeover">
      <arg type="s" name="reason"/>
    </signal>
    <signal name="ConfirmResponse">
      <arg type="s" name="id"/>
      <arg type="b" name="allowed"/>
    </signal>
    <signal name="AgentControl">
      <arg type="s" name="command"/>
    </signal>
  </interface>
</node>`;

function sleepMs(ms) {
    return new Promise((resolve) => {
        GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
            resolve();
            return GLib.SOURCE_REMOVE;
        });
    });
}

export class ShellBridge {
    // options: { setHudHiddenForCapture(hidden) }
    constructor(injector, overlay, options = {}) {
        this._injector = injector;
        this._overlay = overlay;
        this._options = options;
        this._dbusObj = null;
        this._ownerId = 0;
        this._frameSeq = 0;
        this._recentFrames = [];
        this._actionAborted = false;
        this._destroyed = false;

        const runtimeDir = GLib.get_user_runtime_dir() || '/tmp';
        this._frameDir = GLib.build_filenamev([runtimeDir, 'sasayaku']);
        GLib.mkdir_with_parents(this._frameDir, 0o700);
    }

    enable() {
        this._dbusObj = Gio.DBusExportedObject.wrapJSObject(BRIDGE_XML, this);
        this._dbusObj.export(Gio.DBus.session, OBJECT_PATH);
        this._ownerId = Gio.bus_own_name(
            Gio.BusType.SESSION,
            BUS_NAME,
            Gio.BusNameOwnerFlags.ALLOW_REPLACEMENT | Gio.BusNameOwnerFlags.REPLACE,
            null,
            () => console.log(`[sasayaku] ${BUS_NAME} acquired`),
            () => console.log(`[sasayaku] ${BUS_NAME} lost`)
        );
    }

    emitUserTakeover(reason) {
        this.AbortActiveAction();
        try {
            this._dbusObj?.emit_signal('UserTakeover', new GLib.Variant('(s)', [String(reason ?? 'user')]));
        } catch (e) {
            logError(e, 'sasayaku: failed to emit UserTakeover');
        }
    }

    emitConfirmResponse(id, allowed) {
        try {
            this._dbusObj?.emit_signal('ConfirmResponse', new GLib.Variant('(sb)', [String(id), Boolean(allowed)]));
        } catch (e) {
            logError(e, 'sasayaku: failed to emit ConfirmResponse');
        }
    }

    emitAgentControl(command) {
        try {
            this._dbusObj?.emit_signal('AgentControl', new GLib.Variant('(s)', [String(command)]));
        } catch (e) {
            logError(e, 'sasayaku: failed to emit AgentControl');
        }
    }

    // --- D-Bus Methods ---

    Ping() {
        return true;
    }

    GetDesktopContext() {
        const focusWin = global.display.focus_window;
        const monitors = Main.layoutManager.monitors;
        let monIdx = Main.layoutManager.primaryIndex;
        if (focusWin) {
            const winMon = focusWin.get_monitor();
            if (winMon >= 0 && winMon < monitors.length)
                monIdx = winMon;
        }
        const mon = monitors[monIdx] ?? Main.layoutManager.primaryMonitor;
        const [cursorX, cursorY] = global.get_pointer();

        const openWindows = [];
        try {
            const actors = global.get_window_actors();
            for (const actor of actors) {
                const win = actor.meta_window;
                if (!win || win.is_skip_taskbar())
                    continue;
                const title = win.get_title?.() ?? '';
                const cls = win.get_wm_class?.() ?? '';
                if (!title && !cls)
                    continue;
                openWindows.push({
                    title,
                    wm_class: cls,
                    focused: win === focusWin,
                });
                if (openWindows.length >= 16)
                    break;
            }
        } catch (_e) { /* best-effort window listing */ }

        return JSON.stringify({
            ok: Boolean(mon),
            monitor_index: monIdx,
            monitor_x: mon?.x ?? 0,
            monitor_y: mon?.y ?? 0,
            monitor_w: mon?.width ?? 0,
            monitor_h: mon?.height ?? 0,
            cursor_x: Math.round(cursorX),
            cursor_y: Math.round(cursorY),
            active_window_title: focusWin?.get_title?.() ?? '',
            active_window_class: focusWin?.get_wm_class?.() ?? '',
            open_windows: openWindows,
        });
    }

    SetOverlayState(stateJson) {
        try {
            const payload = JSON.parse(stateJson);
            this._overlay?.setState(payload);
        } catch (e) {
            logError(e, 'sasayaku: SetOverlayState parse error');
        }
    }

    ShowConfirmation(id, summary) {
        this._overlay?.showConfirmation(id, summary);
    }

    HideConfirmation() {
        this._overlay?.hideConfirmation();
    }

    AbortActiveAction() {
        this._actionAborted = true;
        this._injector?.abortPending();
        this._overlay?.clearReticle();
    }

    async CaptureScreenAsync(params, invocation) {
        const [maxDimRaw, jpegQualityRaw] = params;
        const maxDim = Math.max(320, Math.min(3840, maxDimRaw || 1280));
        const jpegQuality = Math.max(30, Math.min(100, jpegQualityRaw || 80));

        const focusWin = global.display.focus_window;
        const monitors = Main.layoutManager.monitors;
        let monIdx = Main.layoutManager.primaryIndex;
        if (focusWin) {
            const winMon = focusWin.get_monitor();
            if (winMon >= 0 && winMon < monitors.length)
                monIdx = winMon;
        }
        const mon = monitors[monIdx] ?? Main.layoutManager.primaryMonitor;
        if (!mon) {
            invocation.return_value(new GLib.Variant('(s)', [JSON.stringify({
                ok: false, error: 'No monitor available',
            })]));
            return;
        }

        this._overlay?.setMonitorIndex(monIdx);

        const [cursorX, cursorY] = global.get_pointer();
        const activeTitle = focusWin?.get_title?.() ?? '';
        const activeClass = focusWin?.get_wm_class?.() ?? '';
        let scale = 1.0;
        try {
            scale = mon.geometry_scale ?? global.display.get_monitor_scale(monIdx) ?? 1.0;
        } catch (_e) {
            scale = 1.0;
        }

        this._overlay?.setCaptureHidden(true);
        this._options.setHudHiddenForCapture?.(true);

        try {
            // Wait ~35ms (~2 compositor frames) so our HUD & border are gone before capture.
            await sleepMs(35);
            if (this._destroyed)
                throw new Error('ShellBridge destroyed');

            const memOut = Gio.MemoryOutputStream.new_resizable();
            const screenshot = new Shell.Screenshot();
            if (monitors.length > 1 && typeof screenshot.screenshot_area === 'function') {
                await screenshot.screenshot_area(mon.x, mon.y, mon.width, mon.height, memOut);
            } else {
                await screenshot.screenshot(false, memOut);
            }
            memOut.close(null);

            const pngBytes = memOut.steal_as_bytes();
            const inStream = Gio.MemoryInputStream.new_from_bytes(pngBytes);
            let pixbuf = GdkPixbuf.Pixbuf.new_from_stream(inStream, null);
            inStream.close(null);

            let outW = pixbuf.get_width();
            let outH = pixbuf.get_height();
            if (outW > maxDim || outH > maxDim) {
                const factor = maxDim / Math.max(outW, outH);
                const targetW = Math.max(1, Math.round(outW * factor));
                const targetH = Math.max(1, Math.round(outH * factor));
                pixbuf = pixbuf.scale_simple(targetW, targetH, GdkPixbuf.InterpType.BILINEAR);
                outW = pixbuf.get_width();
                outH = pixbuf.get_height();
            }

            // GNOME 50 / glycin JPEG encoder requires 3-channel RGB8 (no alpha).
            if (pixbuf.get_has_alpha()) {
                const rgb = GdkPixbuf.Pixbuf.new(GdkPixbuf.Colorspace.RGB, false, 8, outW, outH);
                rgb.fill(0x000000ff);
                pixbuf.composite(rgb, 0, 0, outW, outH, 0, 0, 1.0, 1.0, GdkPixbuf.InterpType.NEAREST, 255);
                pixbuf = rgb;
            }

            const seq = ++this._frameSeq;
            const framePath = GLib.build_filenamev([this._frameDir, `frame_${seq}.jpg`]);
            pixbuf.savev(framePath, 'jpeg', ['quality'], [String(jpegQuality)]);
            this._trackFrame(framePath);

            const result = {
                ok: true,
                path: framePath,
                width: outW,
                height: outH,
                monitor_index: monIdx,
                monitor_x: mon.x,
                monitor_y: mon.y,
                monitor_w: mon.width,
                monitor_h: mon.height,
                scale,
                cursor_x: Math.round(cursorX),
                cursor_y: Math.round(cursorY),
                active_window_title: activeTitle,
                active_window_class: activeClass,
            };
            invocation.return_value(new GLib.Variant('(s)', [JSON.stringify(result)]));
        } catch (e) {
            logError(e, 'sasayaku: CaptureScreen failed');
            invocation.return_value(new GLib.Variant('(s)', [JSON.stringify({
                ok: false,
                error: e?.message ?? String(e),
            })]));
        } finally {
            this._overlay?.setCaptureHidden(false);
            this._options.setHudHiddenForCapture?.(false);
        }
    }

    async PerformActionAsync(params, invocation) {
        const [actionJson] = params;
        this._actionAborted = false;

        let action;
        try {
            action = JSON.parse(actionJson);
        } catch (e) {
            invocation.return_value(new GLib.Variant('(s)', [JSON.stringify({
                ok: false, error: `Invalid action JSON: ${e.message}`,
            })]));
            return;
        }

        const type = String(action.type ?? '');
        const previewMs = typeof action.preview_ms === 'number' ? action.preview_ms : 200;
        const focusClass = global.display.focus_window?.get_wm_class?.() ?? '';

        const finish = (obj) => {
            invocation.return_value(new GLib.Variant('(s)', [JSON.stringify(obj)]));
        };

        try {
            const waitPreview = async (x, y, kind, endX = null, endY = null) => {
                if (previewMs <= 0)
                    return !this._actionAborted;
                this._overlay?.showReticle(x, y, kind, previewMs, endX, endY);
                const ok = await this._injector.sleep(previewMs);
                return ok && !this._actionAborted;
            };

            switch (type) {
            case 'mouse_move': {
                const x = Number(action.x ?? 0);
                const y = Number(action.y ?? 0);
                this._overlay?.showReticle(x, y, 'move', Math.min(previewMs, 140));
                this._injector.movePointer(x, y);
                finish({ok: true});
                return;
            }
            case 'left_click':
            case 'double_click':
            case 'triple_click':
            case 'right_click':
            case 'middle_click': {
                const x = Number(action.x ?? 0);
                const y = Number(action.y ?? 0);
                if (!(await waitPreview(x, y, type))) {
                    this._overlay?.clearReticle();
                    finish({ok: false, aborted: true, error: 'Aborted during preview'});
                    return;
                }
                const button = type === 'right_click'
                    ? Clutter.BUTTON_SECONDARY
                    : type === 'middle_click'
                        ? Clutter.BUTTON_MIDDLE
                        : Clutter.BUTTON_PRIMARY;
                const count = type === 'triple_click' ? 3 : type === 'double_click' ? 2 : 1;
                const ok = await this._injector.click(x, y, button, count);
                finish(ok ? {ok: true} : {ok: false, aborted: true, error: 'Click aborted'});
                return;
            }
            case 'left_click_drag': {
                const fx = Number(action.from_x ?? 0);
                const fy = Number(action.from_y ?? 0);
                const tx = Number(action.to_x ?? 0);
                const ty = Number(action.to_y ?? 0);
                if (!(await waitPreview(fx, fy, 'drag', tx, ty))) {
                    this._overlay?.clearReticle();
                    finish({ok: false, aborted: true, error: 'Aborted during drag preview'});
                    return;
                }
                const ok = await this._injector.drag(fx, fy, tx, ty, Clutter.BUTTON_PRIMARY, 280);
                finish(ok ? {ok: true} : {ok: false, aborted: true, error: 'Drag aborted'});
                return;
            }
            case 'scroll': {
                const x = Number(action.x ?? 0);
                const y = Number(action.y ?? 0);
                const dir = String(action.direction ?? 'down');
                const amount = Number(action.amount ?? 3);
                const ok = await this._injector.scroll(x, y, dir, amount);
                finish(ok ? {ok: true} : {ok: false, aborted: true, error: 'Scroll aborted'});
                return;
            }
            case 'type_text': {
                const text = String(action.text ?? '');
                const pressEnter = Boolean(action.press_enter);
                const res = await this._injector.typeText(text, pressEnter, focusClass);
                finish(res);
                return;
            }
            case 'press_key': {
                const keys = String(action.keys ?? '');
                const res = this._injector.keyCombo(keys);
                finish(res);
                return;
            }
            case 'wait': {
                const ms = Math.max(0, Math.min(15000, Number(action.ms ?? 500)));
                const ok = await this._injector.sleep(ms);
                finish(ok ? {ok: true} : {ok: false, aborted: true, error: 'Wait aborted'});
                return;
            }
            case 'annotate': {
                const items = Array.isArray(action.items) ? action.items : [];
                const message = String(action.message ?? '');
                const durationMs = typeof action.duration_ms === 'number' ? action.duration_ms : 6000;
                const replace = action.replace !== false;
                this._overlay?.setAnnotations(items, message, {durationMs, replace});
                finish({ok: true, count: items.length, duration_ms: durationMs});
                return;
            }
            case 'clear_annotations': {
                this._overlay?.clearAnnotations();
                finish({ok: true});
                return;
            }
            case 'focus_window': {
                const query = String(action.query ?? '').trim().toLowerCase();
                if (!query) {
                    finish({ok: false, error: 'Missing window query'});
                    return;
                }
                let bestWin = null;
                let bestScore = 0;
                for (const actor of global.get_window_actors()) {
                    const win = actor.meta_window;
                    if (!win || win.is_skip_taskbar())
                        continue;
                    const title = (win.get_title?.() ?? '').toLowerCase();
                    const cls = (win.get_wm_class?.() ?? '').toLowerCase();
                    let score = 0;
                    if (title === query || cls === query)
                        score = 100;
                    else if (title.includes(query))
                        score = 80;
                    else if (cls.includes(query))
                        score = 60;
                    if (score > bestScore) {
                        bestScore = score;
                        bestWin = win;
                    }
                }
                if (!bestWin) {
                    finish({ok: false, error: `No open window matching: ${action.query}`});
                    return;
                }
                try {
                    const ws = bestWin.get_workspace?.();
                    if (ws && ws !== global.workspace_manager.get_active_workspace())
                        ws.activate(global.get_current_time());
                    bestWin.activate(global.get_current_time());
                    finish({
                        ok: true,
                        title: bestWin.get_title?.() ?? '',
                        wm_class: bestWin.get_wm_class?.() ?? '',
                    });
                } catch (e) {
                    finish({ok: false, error: e?.message ?? String(e)});
                }
                return;
            }
            default:
                finish({ok: false, error: `Unknown action type: ${type}`});
                return;
            }
        } catch (e) {
            logError(e, `sasayaku: PerformAction(${type}) failed`);
            finish({ok: false, error: e?.message ?? String(e)});
        }
    }

    _trackFrame(path) {
        this._recentFrames.push(path);
        while (this._recentFrames.length > 3) {
            const old = this._recentFrames.shift();
            try {
                Gio.File.new_for_path(old).delete(null);
            } catch (_e) { /* already cleaned up */ }
        }
    }

    destroy() {
        this._destroyed = true;
        this.AbortActiveAction();
        for (const path of this._recentFrames) {
            try {
                Gio.File.new_for_path(path).delete(null);
            } catch (_e) { /* ignore */ }
        }
        this._recentFrames = [];
        if (this._dbusObj) {
            this._dbusObj.unexport();
            this._dbusObj = null;
        }
        if (this._ownerId) {
            Gio.bus_unown_name(this._ownerId);
            this._ownerId = 0;
        }
    }
}
