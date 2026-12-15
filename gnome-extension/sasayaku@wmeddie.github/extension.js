import Meta from 'gi://Meta';
import Shell from 'gi://Shell';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

import {DaemonClient} from './daemonClient.js';
import {FocusTracker} from './focusTracker.js';
import {Injector} from './injector.js';
import {SasayakuHud} from './hud.js';
import {SasayakuIndicator} from './indicator.js';
import {ShellBridge} from './shellBridge.js';
import {YudoOverlay} from './yudoOverlay.js';

export default class SasayakuExtension extends Extension {
    enable() {
        this._settings = this.getSettings();

        this._client = new DaemonClient();
        this._client.connectDaemon({
            onState: (s) => this._onState(s),
            onAudioLevel: (l) => this._hud?.setLevel(l),
            onTranscription: (t) => this._onTranscription(t),
            onError: (m) => this._hud?.showError(m),
            onTranslationSettings: (settings) => {
                this._translation = settings;
                this._indicator?.setTranslationSettings(settings);
                this._hud?.setTranslationSettings(settings);
            },
            onTranslationSettingsError: (message) => Main.notify('Sasayaku', message),
            onAgentState: (agentState) => {
                this._indicator?.setAgentState(agentState);
                if (agentState !== 'idle')
                    this._hud?.hide();
            },
            onAgentFinished: () => this._indicator?.setAgentState('idle'),
        });

        this._state = 'idle';
        this._dismissed = false;
        this._translating = false;
        this._hudHiddenForCapture = false;

        // Launch the daemon (D-Bus activation) if it is not already running.
        this._client.ensureRunning();

        this._focus = new FocusTracker();
        this._focus.enable();

        this._injector = new Injector();

        this._yudoOverlay = new YudoOverlay(this._injector, {
            onUserTakeover: (reason) => {
                this._shellBridge?.emitUserTakeover(reason);
                if (reason === 'double_escape' || reason === 'hotkey' || reason === 'stop_button')
                    this._client?.cancelAgent();
            },
            onConfirm: (id, allowed) => {
                this._shellBridge?.emitConfirmResponse(id, allowed);
                this._client?.approveAgentAction(id, allowed);
            },
            onControl: (cmd) => {
                this._shellBridge?.emitAgentControl(cmd);
                if (cmd === 'pause') this._client?.pauseAgent();
                else if (cmd === 'resume') this._client?.resumeAgent();
                else if (cmd === 'stop') this._client?.cancelAgent();
            },
        });

        this._shellBridge = new ShellBridge(this._injector, this._yudoOverlay, {
            setHudHiddenForCapture: (hidden) => {
                if (!this._hud) return;
                if (hidden) {
                    this._hudHiddenForCapture = this._hud.visible;
                    if (this._hudHiddenForCapture)
                        this._hud.hide();
                } else if (this._hudHiddenForCapture) {
                    this._hudHiddenForCapture = false;
                    this._hud.show();
                }
            },
        });
        this._shellBridge.enable();

        this._hud = new SasayakuHud({
            onCopy: (text) => this._injector.setClipboard(text),
            onPaste: (text) => {
                const target = this._focus.target;
                this._hud.hide();
                this._injector.pasteText(target, text);
            },
            onEnter: () => {
                const target = this._focus.target;
                this._hud.hide();
                this._injector.sendEnter(target);
            },
            onRerecord: () => {
                this._hud.hide();
                this._focus.snapshot();
                this._client.startRecording();
            },
            onClose: () => this._dismiss(),
            onTranslate: (text) => this._translateOnce(text),
            onTranslationSettings: () => this.openPreferences(),
        });

        this._indicator = new SasayakuIndicator(this._client, {
            onToggle: () => this._onToggle(),
            onDictate: () => this._onDictate(),
            onOpenPrefs: () => this.openPreferences(),
            onTranslationToggle: (enabled) => this._setTranslationEnabled(enabled),
            onToggleGuide: () => {
                if (!this._client.available) {
                    Main.notify('Sasayaku', 'The Sasayaku daemon is not running.');
                    return;
                }
                this._client.toggleGuide();
            },
        });
        Main.panel.addToStatusArea(this.uuid, this._indicator);
        this._client.refreshTranslationSettings();

        Main.wm.addKeybinding(
            'toggle-recording',
            this._settings,
            Meta.KeyBindingFlags.NONE,
            Shell.ActionMode.NORMAL | Shell.ActionMode.OVERVIEW,
            () => this._onToggle());

        Main.wm.addKeybinding(
            'abort-agent',
            this._settings,
            Meta.KeyBindingFlags.NONE,
            Shell.ActionMode.NORMAL | Shell.ActionMode.OVERVIEW,
            () => this._onAbortAgent());

        if (this._client.available) {
            this._indicator.setModes(this._client.getModes());
            this._indicator.setState(this._client.getStatus());
        }
        console.log(`[sasayaku] enabled; daemon available=${this._client.available}`);
    }

    _onToggle() {
        if (this._translating) {
            this._dismissed = false;
            this._hud?.showTranslating();
            return;
        }
        console.log(`[sasayaku] _onToggle; daemon available=${this._client.available}`);
        if (!this._client.available) {
            Main.notify('Sasayaku', 'The Sasayaku daemon is not running.');
            return;
        }
        // Snapshot the target window before toggling (harmless when stopping).
        this._focus.snapshot();
        this._client.toggleRecording();
    }

    _onDictate() {
        if (this._translating) {
            this._dismissed = false;
            this._hud?.showTranslating();
            return;
        }
        if (!this._client.available) {
            Main.notify('Sasayaku', 'The Sasayaku daemon is not running.');
            return;
        }
        this._focus.snapshot();
        if (this._state === 'recording')
            this._client.stopRecording();
        else
            this._client.startRecording();
    }

    _onState(state) {
        console.log(`[sasayaku] _onState: ${state}`);
        this._state = state;
        this._indicator?.setState(state);

        if (state === 'recording')
            this._dismissed = false; // a fresh recording re-arms the HUD

        if (this._dismissed)
            return; // user pressed Esc/Close — stay hidden until next recording

        switch (state) {
        case 'recording':
            this._hud?.showRecording();
            break;
        case 'processing':
            this._hud?.showProcessing();
            break;
        // 'done' is paired with TranscriptionComplete -> showResult().
        }
    }

    _onAbortAgent() {
        this._shellBridge?.emitUserTakeover('hotkey');
        this._client?.cancelAgent();
        if (this._yudoOverlay?.hasAnnotations)
            this._yudoOverlay.clearAnnotations();
    }

    _onTranscription(text) {
        this._client?.refreshTranslationSettings();
        // Put the text on the clipboard immediately so it is pasteable even if
        // the user dismissed the HUD.
        this._injector?.setClipboard(text);
        if (this._dismissed)
            return;
        this._hud?.showResult(text);
    }

    async _setTranslationEnabled(enabled) {
        try {
            await this._client.setTranslationEnabled(enabled);
        } catch (error) {
            Main.notify('Sasayaku', error.message);
            this._client?.refreshTranslationSettings();
        }
    }

    async _translateOnce(text) {
        if (this._translating || !text.trim()) return;
        const hud = this._hud;
        this._translating = true;
        hud.showTranslating();
        this._indicator?.setTranslating(true);
        try {
            const translated = await this._client.translateText(text);
            if (this._hud !== hud || this._dismissed) return;
            hud.showResult(translated, true);
            this._injector?.setClipboard(translated);
        } catch (error) {
            if (this._hud === hud && !this._dismissed)
                hud.showTranslationError(error.message);
        } finally {
            if (this._hud === hud) {
                this._translating = false;
                this._indicator?.setTranslating(false);
                this._indicator?.setState(this._state);
            }
        }
    }

    // Esc / Close: hide the HUD; if still recording/processing, stop the daemon
    // and suppress the result popup.
    _dismiss() {
        this._dismissed = true;
        if (this._state === 'recording' || this._state === 'processing')
            this._client.stopRecording();
        this._hud?.hide();
    }

    disable() {
        Main.wm.removeKeybinding('toggle-recording');
        Main.wm.removeKeybinding('abort-agent');
        this._shellBridge?.destroy();
        this._shellBridge = null;
        this._yudoOverlay?.destroy();
        this._yudoOverlay = null;
        this._indicator?.destroy();
        this._indicator = null;
        this._hud?.destroy();
        this._hud = null;
        this._injector?.destroy();
        this._injector = null;
        this._focus?.disable();
        this._focus = null;
        this._client?.destroy();
        this._client = null;
        this._settings = null;
    }
}
