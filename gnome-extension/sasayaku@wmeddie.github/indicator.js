// Top-bar panel indicator: recording-state icon + menu (toggle, modes, settings).
import GObject from 'gi://GObject';
import St from 'gi://St';

import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

export const SasayakuIndicator = GObject.registerClass(
class SasayakuIndicator extends PanelMenu.Button {
    // callbacks: { onToggle(), onOpenPrefs(), onTranslationToggle(enabled) }
    _init(client, callbacks = {}) {
        super._init(0.0, 'Sasayaku');
        this._client = client;
        this._cb = callbacks;

        this._icon = new St.Icon({
            icon_name: 'audio-input-microphone-symbolic',
            style_class: 'system-status-icon',
        });
        this.add_child(this._icon);

        this._toggleItem = new PopupMenu.PopupMenuItem('Start Recording');
        this._toggleItem.connect('activate', () => this._cb.onDictate ? this._cb.onDictate() : this._cb.onToggle?.());
        this.menu.addMenuItem(this._toggleItem);

        this._guideItem = new PopupMenu.PopupMenuItem('Start Guide (Yudo)');
        this._guideItem.connect('activate', () => this._cb.onToggleGuide?.());
        this.menu.addMenuItem(this._guideItem);

        this._modesItem = new PopupMenu.PopupSubMenuMenuItem('Mode');
        this.menu.addMenuItem(this._modesItem);

        this._translationItem = new PopupMenu.PopupSwitchMenuItem('Translate speech', false);
        this._translationItem.setSensitive(false);
        this._translationItem.connect('toggled', (_item, enabled) => {
            if (this._updatingTranslation) return;
            this._translationItem.setSensitive(false);
            this._cb.onTranslationToggle?.(enabled);
        });
        this.menu.addMenuItem(this._translationItem);
        this._translationSettings = new PopupMenu.PopupMenuItem('Choose translation language…');
        this._translationSettings.connect('activate', () => this._cb.onOpenPrefs?.());
        this.menu.addMenuItem(this._translationSettings);

        this.menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());

        const settingsItem = new PopupMenu.PopupMenuItem('Settings');
        settingsItem.connect('activate', () => this._cb.onOpenPrefs?.());
        this.menu.addMenuItem(settingsItem);

        this.menu.connect('open-state-changed', (_menu, open) => {
            if (open)
                this._refresh();
        });
    }

    setModes(modes, currentMode = '') {
        this._currentMode = currentMode;
        this._modesItem.menu.removeAll();
        for (const [id, name] of modes) {
            const item = new PopupMenu.PopupMenuItem(name);
            if (currentMode && id === currentMode)
                item.setOrnament(PopupMenu.Ornament.DOT);
            item.connect('activate', () => this._client.setMode(id));
            this._modesItem.menu.addMenuItem(item);
        }
        this._updateLabels();
    }

    setAgentState(agentState) {
        this._agentState = agentState || 'idle';
        const active = this._agentState !== 'idle';
        if (active)
            this.add_style_class_name('sasayaku-agent-active');
        else
            this.remove_style_class_name('sasayaku-agent-active');
        this._updateLabels();
    }

    _updateLabels() {
        const active = Boolean(this._agentState && this._agentState !== 'idle');
        if (this._guideItem) {
            this._guideItem.visible = true;
            this._guideItem.label.text = active ? 'Stop Guide (Yudo)' : 'Start Guide (Yudo)';
            this._guideItem.setSensitive(this._client.available);
        }
    }

    setState(state) {
        this._state = state;
        const recording = state === 'recording';
        this._toggleItem.setSensitive(this._client.available && (this._translating || state !== 'processing'));
        this._toggleItem.label.text = this._translating ? 'Translating…' :
            recording ? 'Stop Recording' : state === 'processing' ? 'Processing…' : 'Start Recording';
        this._updateLabels();
        this._icon.icon_name = recording
            ? 'audio-input-microphone-high-symbolic'
            : 'audio-input-microphone-symbolic';
        if (recording)
            this.add_style_class_name('sasayaku-recording');
        else
            this.remove_style_class_name('sasayaku-recording');
    }

    setTranslating(translating) {
        this._translating = translating;
        this.setState(this._state ?? 'stopped');
    }

    setTranslationSettings({enabled, target_language: target}) {
        this._updatingTranslation = true;
        this._translationItem.label.text = target ? `Translate to ${target}` : 'Translate speech';
        this._translationItem.setToggleState(enabled);
        this._translationItem.setSensitive(Boolean(target.trim()) || enabled);
        this._translationSettings.visible = !target.trim();
        this._updatingTranslation = false;
    }

    _refresh() {
        this._client.refreshTranslationSettings();
        if (!this._client.available) {
            this._toggleItem.label.text = 'Daemon not running';
            this._toggleItem.setSensitive(false);
            return;
        }
        this._toggleItem.setSensitive(true);
        const currentMode = this._client.getCurrentMode?.() ?? '';
        this.setModes(this._client.getModes(), currentMode);
        this.setState(this._client.getStatus());
        if (typeof this._client.getAgentState === 'function')
            this.setAgentState(this._client.getAgentState());
    }
});
