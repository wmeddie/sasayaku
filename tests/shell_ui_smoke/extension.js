// Staged beside the real extension by the isolated headless Shell test runner.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Shell from 'gi://Shell';
import St from 'gi://St';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import {SasayakuHud} from '../sasayaku@wmeddie.github/hud.js';
import {SasayakuIndicator} from '../sasayaku@wmeddie.github/indicator.js';
import {Injector} from '../sasayaku@wmeddie.github/injector.js';
import {YudoOverlay} from '../sasayaku@wmeddie.github/yudoOverlay.js';
import {ShellBridge} from '../sasayaku@wmeddie.github/shellBridge.js';
import SasayakuExtension from '../sasayaku@wmeddie.github/extension.js';

const delay = ms => new Promise(resolve => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => { resolve(); return GLib.SOURCE_REMOVE; }));
function check(value, message) { if (!value) throw new Error(message); }
const output = GLib.getenv('SASAYAKU_SHELL_TEST_OUTPUT');

export default class ShellTest extends Extension {
    enable() {
        this._timer = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 1500, () => {
            this._timer = 0;
            this.run().then(() => this.finish(null), error => this.finish(error));
            return GLib.SOURCE_REMOVE;
        });
    }

    async screenshot(name) {
        await delay(200);
        const stream = Gio.File.new_for_path(`${output}/${name}.png`).replace(null, false, Gio.FileCreateFlags.NONE, null);
        await new Shell.Screenshot().screenshot(false, stream);
        stream.close(null);
    }

    async run() {
        Main.overview.hide();
        await delay(500);
        this._css = Gio.File.new_for_path(`${this.path}/../sasayaku@wmeddie.github/stylesheet.css`);
        this._theme = St.ThemeContext.get_for_stage(global.stage).get_theme();
        this._theme.load_stylesheet(this._css);
        let toggles = 0;
        const client = {available: true, refreshTranslationSettings() {}, getModes() { return [['email', 'Email']]; }, getStatus() { return 'stopped'; }};
        this._indicator = new SasayakuIndicator(client, {onTranslationToggle: enabled => {
            toggles++;
            this._indicator.setTranslationSettings({enabled, target_language: 'Japanese'});
        }});
        Main.panel.addToStatusArea('sasayaku-test', this._indicator);
        this._indicator.setTranslationSettings({enabled: false, target_language: 'Japanese'});
        check(toggles === 0, 'Refreshing the menu must not trigger a save');
        this._indicator._translationItem.toggle();
        check(toggles === 1 && this._indicator._translationItem.state, 'Menu must toggle on');
        this._indicator._translationItem.toggle();
        check(toggles === 2 && !this._indicator._translationItem.state, 'Menu must toggle off');

        const controller = Object.create(SasayakuExtension.prototype);
        let calls = 0, clipboard = 'Previous clipboard', complete, fail;
        controller._client = {...client, translateText: () => {
            calls++;
            return new Promise((resolve, reject) => { complete = resolve; fail = reject; });
        }};
        controller._state = 'done';
        controller._translating = false;
        controller._dismissed = false;
        controller._indicator = this._indicator;
        controller._injector = {setClipboard: text => { clipboard = text; }};
        this._hud = new SasayakuHud({onTranslate: text => controller._translateOnce(text), onClose: () => controller._dismiss()});
        controller._hud = this._hud;
        this._hud.setTranslationSettings({enabled: false, target_language: 'Japanese'});
        const draft = 'Hi Aki,\n\nCould we move our meeting to Thursday?\n\nThanks!';
        this._hud.showResult(draft);
        check(this._hud._translationBox.visible, 'One-shot action must show while translation is off');
        this._indicator.menu.open();
        await this.screenshot('translation-menu-overlay');
        this._indicator.menu.close();
        this._hud.setTranslationSettings({enabled: true, target_language: 'Japanese'});
        check(!this._hud._translationBox.visible, 'One-shot action must hide when the menu switch is on');
        this._hud.setTranslationSettings({enabled: false, target_language: 'Japanese'});
        const pending = controller._translateOnce(draft);
        await controller._translateOnce(draft);
        check(calls === 1, 'Repeated clicks must not send duplicate requests');
        check(this._hud.getText() === draft && this._hud._entry.visible, 'Draft must stay visible while translating');
        check(!this._hud._translateButton.reactive, 'Translate must be disabled while busy');
        fail(new Error('Test connection failed.'));
        await pending;
        check(this._hud.getText() === draft && this._hud._translateButton.reactive, 'Failure must preserve draft and allow retry');
        await this.screenshot('translation-error');

        const retry = controller._translateOnce(draft);
        complete('木曜日に打ち合わせを変更できますか？');
        await retry;
        check(clipboard === this._hud.getText() && !this._hud._translationBox.visible, 'Successful one-shot must update the result once');
        check(!this._indicator._translationItem.state, 'One-shot must not enable the menu switch');

        this._hud.showResult(draft);
        const dismissed = controller._translateOnce(draft);
        controller._dismiss();
        this._indicator._refresh();
        check(this._indicator._toggleItem.label.text === 'Translating…' && this._indicator._toggleItem.sensitive,
            'Dismissed translation must remain visible and recoverable in the menu');
        controller._onToggle();
        check(this._hud.visible && this._hud.getText() === draft && !controller._dismissed,
            'Recording shortcut must reopen the pending translation');
        controller._dismiss();
        const previousClipboard = clipboard;
        complete('Late result');
        await dismissed;
        check(!this._hud.visible && clipboard === previousClipboard, 'Dismissed request must not reopen or replace clipboard');
        check(!controller._translating, 'Busy state must clear after a dismissed request');

        controller._dismissed = false;
        this._hud.showResult(draft);
        const disabled = controller._translateOnce(draft);
        controller._hud = null;
        complete('Disabled extension result');
        await disabled;
        check(clipboard === previousClipboard, 'Disabled extension must ignore a late response');

        // --- Guide (Yudo): Injector + YudoOverlay + ShellBridge (real D-Bus & Shell.Screenshot) ---
        let takeovers = [];
        let confirms = [];
        this._injector = new Injector();
        this._overlay = new YudoOverlay(this._injector, {
            onUserTakeover: reason => takeovers.push(reason),
            onConfirm: (id, allowed) => confirms.push([id, allowed]),
        });
        this._bridge = new ShellBridge(this._injector, this._overlay);
        this._bridge.enable();
        await delay(150);

        const callBridge = (method, variant = null) => new Promise((resolve, reject) => {
            Gio.DBus.session.call(
                'org.sasayaku.ShellBridge', '/org/sasayaku/ShellBridge', 'org.sasayaku.ShellBridge',
                method, variant, null, Gio.DBusCallFlags.NONE, 10000, null,
                (conn, res) => {
                    try {
                        resolve(conn.call_finish(res).deepUnpack());
                    } catch (e) {
                        reject(e);
                    }
                });
        });

        // 1. Ping over session D-Bus
        const [alive] = await callBridge('Ping');
        check(alive === true, 'ShellBridge.Ping must return true');

        // 2. CaptureScreen via real Shell.Screenshot -> downscaled JPEG on tmpfs
        const [capStr] = await callBridge('CaptureScreen', new GLib.Variant('(ii)', [640, 80]));
        const cap = JSON.parse(capStr);
        check(cap.ok === true, `CaptureScreen failed: ${cap.error}`);
        check(cap.width === 640 && cap.height === 450, `Expected 640x450 downscale, got ${cap.width}x${cap.height}`);
        check(cap.monitor_w === 1280 && cap.monitor_h === 900, `Expected 1280x900 monitor, got ${cap.monitor_w}x${cap.monitor_h}`);
        check(GLib.file_test(cap.path, GLib.FileTest.IS_REGULAR), `JPEG frame missing at ${cap.path}`);

        // 3. Render Yudo border + floating control bar + annotations + confirmation banner
        await callBridge('SetOverlayState', new GLib.Variant('(s)', [JSON.stringify({
            state: 'acting', step: 2, max_steps: 10,
            goal: 'Show me where the settings are',
            detail: 'Highlighting the top panel controls.',
            vad_armed: true,
        })]));
        const [annStr] = await callBridge('PerformAction', new GLib.Variant('(s)', [JSON.stringify({
            type: 'annotate',
            items: [
                {type: 'box', x: 180, y: 180, w: 280, h: 110, label: 'Target Area'},
                {type: 'circle', x: 640, y: 450, r: 42, label: 'Center Focus'},
                {type: 'arrow', x: 980, y: 260, from_x: 840, from_y: 360, label: 'Click Here'},
            ],
            message: 'Tutor annotations rendered on Wayland.',
        })]));
        const annRes = JSON.parse(annStr);
        check(annRes.ok === true && annRes.count === 3, `annotate failed: ${annStr}`);
        await this.screenshot('yudo-tutor-overlay');

        // 4. Synthetic click/key actions must succeed WITHOUT falsely triggering UserTakeover!
        this._hud.hide();
        console.log(`[yudo-test] init: ptr=${global.get_pointer()} overview=${Main.overview.visible}`);
        const [clickStr] = await callBridge('PerformAction', new GLib.Variant('(s)', [JSON.stringify({
            type: 'left_click', x: 640, y: 450, preview_ms: 80,
        })]));
        check(JSON.parse(clickStr).ok === true, `left_click failed: ${clickStr}`);
        await delay(50);
        const [px, py] = global.get_pointer();
        console.log(`[yudo-test] after click(640,450): ptr=${px},${py} overview=${Main.overview.visible} dateOpen=${Main.panel.statusArea.dateMenu.menu.isOpen}`);
        check(Math.abs(px - 640) <= 4 && Math.abs(py - 450) <= 4, `Pointer moved to (${px},${py}) instead of (640,450)`);

        const [keyStr] = await callBridge('PerformAction', new GLib.Variant('(s)', [JSON.stringify({
            type: 'press_key', keys: 'ctrl+a',
        })]));
        check(JSON.parse(keyStr).ok === true, `press_key failed: ${keyStr}`);
        await delay(50);
        console.log(`[yudo-test] after press_key: overview=${Main.overview.visible} dateOpen=${Main.panel.statusArea.dateMenu.menu.isOpen}`);

        const [typeStr] = await callBridge('PerformAction', new GLib.Variant('(s)', [JSON.stringify({
            type: 'type_text', text: 'hi', press_enter: false,
        })]));
        check(JSON.parse(typeStr).ok === true, `type_text failed: ${typeStr}`);

        const [scrollStr] = await callBridge('PerformAction', new GLib.Variant('(s)', [JSON.stringify({
            type: 'scroll', x: 640, y: 450, direction: 'down', amount: 2,
        })]));
        check(JSON.parse(scrollStr).ok === true, `scroll failed: ${scrollStr}`);

        await delay(80);
        console.log(`[yudo-test] after actions: overview=${Main.overview.visible} dateOpen=${Main.panel.statusArea.dateMenu.menu.isOpen}`);
        check(!Main.overview.visible, 'Synthetic actions must not accidentally open Overview');
        check(takeovers.length === 0, `Synthetic actions falsely triggered takeover: ${takeovers}`);

        // 5. Risky action confirmation banner -> Allow button callback
        await callBridge('ShowConfirmation', new GLib.Variant('(ss)', ['confirm_42', 'Run sudo apt update in terminal']));
        await delay(100);
        await this.screenshot('yudo-confirm-overlay');
        this._overlay._allowBtn.emit('clicked', 1);
        check(confirms.length === 1 && confirms[0][0] === 'confirm_42' && confirms[0][1] === true,
            `Allow button did not emit confirm: ${JSON.stringify(confirms)}`);

        // 6. Live Listening standby + temporary auto-fading callout & freehand path annotations
        await callBridge('SetOverlayState', new GLib.Variant('(s)', [JSON.stringify({
            state: 'listening', step: 0, max_steps: 25,
            goal: 'Listening — just speak anytime',
            detail: 'Listening — just speak anytime',
            vad_armed: true,
        })]));
        const [tempAnnStr] = await callBridge('PerformAction', new GLib.Variant('(s)', [JSON.stringify({
            type: 'annotate',
            duration_ms: 450,
            items: [
                {type: 'callout', x: 340, y: 240, color: 'cyan', label: 'Temporary note'},
                {type: 'path', points: [[200, 420], [340, 450], [500, 410]], color: 'green', label: 'Freehand stroke'},
            ],
            message: 'Fades out automatically.',
        })]));
        check(JSON.parse(tempAnnStr).ok === true, `temp annotate failed: ${tempAnnStr}`);
        await delay(120);
        check(this._overlay.hasAnnotations, 'Temporary annotations must be visible before TTL expires');
        await this.screenshot('yudo-listening-temp-overlay');
        await delay(500);
        check(!this._overlay.hasAnnotations, 'Temporary annotations must auto-expire after duration_ms');

        await callBridge('SetOverlayState', new GLib.Variant('(s)', [JSON.stringify({state: 'idle'})]));
        this._overlay.clearAnnotations();
    }

    finish(error) {
        GLib.file_set_contents(`${output}/result.json`, JSON.stringify({success: !error, error: error?.stack ?? null}));
        if (error) logError(error);
        global.context.terminate();
    }

    disable() {
        if (this._timer) GLib.source_remove(this._timer);
        this._bridge?.destroy();
        this._overlay?.destroy();
        this._injector?.destroy();
        this._hud?.destroy();
        this._indicator?.destroy();
        if (this._css) this._theme.unload_stylesheet(this._css);
    }
}
