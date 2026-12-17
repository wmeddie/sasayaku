import Adw from 'gi://Adw';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Gtk from 'gi://Gtk';

import {BUILTIN_MODES, DaemonConfigStore, defaultConfig} from './daemonConfig.js';

// Extend the existing GNOME preferences with native Adwaita rows. Translation
// composes with the selected mode; all daemon edits are saved together.
export function createDaemonPage(window, store = new DaemonConfigStore()) {
    const page = new Adw.PreferencesPage({title: 'Daemon Settings', icon_name: 'preferences-system-symbolic'});
    const fields = {};
    let loading = true;
    let dirty = false;
    let busy = false;
    let devices = [{id: '', label: 'System default'}];
    let modes = [...BUILTIN_MODES];

    const save = new Gtk.Button({label: 'Save Settings', valign: Gtk.Align.CENTER, sensitive: false,
        css_classes: ['suggested-action']});
    const reload = new Gtk.Button({label: 'Reload', valign: Gtk.Align.CENTER,
        tooltip_text: 'Discard unsaved changes and reload settings'});
    const actions = new Gtk.Box({spacing: 6});
    actions.append(reload);
    actions.append(save);
    const statusGroup = new Adw.PreferencesGroup({title: 'Daemon settings', header_suffix: actions});
    const status = new Adw.ActionRow({title: 'Loading settings…', subtitle: store.file.get_path()});
    statusGroup.add(status);
    page.add(statusGroup);

    function changed() {
        if (loading) return;
        dirty = true;
        save.sensitive = !busy;
        status.title = 'Unsaved changes';
        status.subtitle = 'Save to use these settings on your next recording.';
        status.remove_css_class('error');
    }

    function group(title, description) {
        const result = new Adw.PreferencesGroup({title, description});
        page.add(result);
        return result;
    }

    function entry(parent, key, title, password = false) {
        const row = password ? new Adw.PasswordEntryRow({title}) : new Adw.EntryRow({title});
        row.connect('changed', changed);
        parent.add(row);
        fields[key] = row;
        return row;
    }

    function toggle(parent, key, title, subtitle) {
        const row = new Adw.SwitchRow({title, subtitle});
        row.connect('notify::active', changed);
        parent.add(row);
        fields[key] = row;
        return row;
    }

    function spin(parent, key, title, lower, upper, step, digits = 0) {
        const row = new Adw.SpinRow({title, digits,
            adjustment: new Gtk.Adjustment({lower, upper, step_increment: step, page_increment: step * 10})});
        row.connect('notify::value', changed);
        parent.add(row);
        fields[key] = row;
    }

    const output = group('Output', 'Choose a mode from the panel menu for individual recordings.');
    fields.default_mode = new Adw.ComboRow({title: 'Default mode'});
    fields.default_mode.connect('notify::selected', changed);
    output.add(fields.default_mode);

    const translation = group('Translation',
        'Turn translation on or off from the panel menu, or use Translate once on a result. Choose the target language here.');
    const target = entry(translation, 'target_language', 'Translate to');
    target.tooltip_text = 'Enter a language, for example Japanese, English or Brazilian Portuguese.';
    const targetHint = new Adw.ActionRow({title: 'Use a language name',
        subtitle: 'For example: Japanese, English or Brazilian Portuguese. Translation uses your configured AI model.'});
    translation.add(targetHint);

    const api = group('AI model', 'Use llama.cpp (llama-server) or any OpenAI-compatible service for translation and mode processing.');
    entry(api, 'base_url', 'API base URL');
    entry(api, 'api_key', 'API key', true);
    entry(api, 'model', 'Model');
    spin(api, 'temperature', 'Temperature', 0, 2, 0.1, 1);
    spin(api, 'max_tokens', 'Maximum output tokens', 1, 1048576, 1);
    spin(api, 'timeout_seconds', 'Request timeout (seconds)', 1, 3600, 1);

    const speech = group('Speech recognition',
        'Choose an existing Whisper model file. For multilingual speech, use a multilingual model rather than an .en model.');
    const modelPath = entry(speech, 'model_path', 'Whisper model file');
    const browse = new Gtk.Button({icon_name: 'document-open-symbolic', valign: Gtk.Align.CENTER,
        tooltip_text: 'Choose a Whisper model file'});
    modelPath.add_suffix(browse);
    browse.connect('clicked', () => {
        const dialog = new Gtk.FileDialog({title: 'Choose a Whisper model', modal: true});
        dialog.open(window, null, (source, result) => {
            try {
                const file = source.open_finish(result);
                if (file?.get_path()) modelPath.text = file.get_path();
            } catch (error) {
                if (!error.matches(Gtk.dialog_error_quark(), Gtk.DialogError.DISMISSED))
                    showError(error);
            }
        });
    });
    entry(speech, 'language', 'Spoken language code');
    speech.add(new Adw.ActionRow({title: 'Speech language',
        subtitle: 'Use auto to detect the language, or a Whisper code such as en, ja, es or fr. This is separate from the translation language.'}));
    toggle(speech, 'use_gpu', 'Use GPU acceleration', 'Uses the GPU backend available in your Whisper build.');
    spin(speech, 'gpu_device', 'GPU device index', 0, 64, 1);
    fields.use_gpu.connect('notify::active', () => { fields.gpu_device.sensitive = fields.use_gpu.active; });
    spin(speech, 'n_threads', 'CPU threads', 1, 1024, 1);

    const audio = group('Microphone', 'System default follows the input selected in GNOME Sound settings.');
    fields.device_name = new Adw.ComboRow({title: 'Input device',
        model: Gtk.StringList.new(devices.map(d => d.label))});
    fields.device_name.connect('notify::selected', changed);
    audio.add(fields.device_name);

    const computerUse = group('Guide (Yudo)',
        'Local live voice-and-vision desktop guide with temporary screen annotations.');
    entry(computerUse, 'cu_base_url', 'Vision API base URL');
    entry(computerUse, 'cu_api_key', 'Vision API key', true);
    entry(computerUse, 'cu_model', 'Vision model');
    toggle(computerUse, 'cu_system1_enabled', 'Fast System 1 reflexes',
        'Decide direct actions/shortcuts without a screenshot first; escalate to vision or deep mode only when needed.');
    toggle(computerUse, 'cu_reactions_enabled', 'Instant Voice Reaction Trees',
        'Let the model compile context-aware voice reflexes (e.g. game arrows, media controls) that execute in <10ms locally.');
    toggle(computerUse, 'cu_reaction_auto_refresh', 'Auto-refresh reactions on window change',
        'Quietly pre-compile fresh voice reactions in the background when you switch apps during live listening.');
    toggle(computerUse, 'cu_system2_thinking', 'Deep thinking on System 2 escalation',
        'Enable deeper model thinking automatically when a task escalates to full-resolution deep mode.');
    toggle(computerUse, 'cu_enable_thinking', 'Always enable thinking',
        'Force model thinking on every deep step (slower).');
    spin(computerUse, 'cu_max_steps', 'Maximum steps per run', 1, 100, 1);
    spin(computerUse, 'cu_fast_image_max_dim', 'Fast screenshot max dimension (px)', 480, 1920, 64);
    spin(computerUse, 'cu_image_max_dim', 'Full screenshot max dimension (px)', 640, 2560, 64);
    toggle(computerUse, 'cu_confirm_risky', 'Confirm risky actions',
        'Prompt inline before typing into terminals or running destructive shortcuts.');
    toggle(computerUse, 'cu_vad_barge_in', 'Hands-free voice barge-in (VAD)',
        'Keep the mic listening during agent runs so you can speak to steer or stop without pressing a hotkey.');

    const ttsGroup = group('Agent Voice (OmniVoice TTS)',
        'Optional local OmniVoice HTTP server (/synth) for spoken narration and tutor guidance.');
    toggle(ttsGroup, 'tts_enabled', 'Speak replies via OmniVoice',
        'Interrupts playback immediately if you speak or stop the agent.');
    entry(ttsGroup, 'tts_url', 'OmniVoice server URL');
    entry(ttsGroup, 'tts_voice_id', 'Voice ID');
    spin(ttsGroup, 'tts_speed', 'Speech speed', 0.8, 1.2, 0.05, 2);

    function showError(error) {
        status.title = 'Settings were not saved';
        status.subtitle = error.message;
        status.add_css_class('error');
    }

    async function loadDevices(selected) {
        devices = [{id: '', label: 'System default'}];
        try {
            const process = Gio.Subprocess.new(['pw-dump'],
                Gio.SubprocessFlags.STDOUT_PIPE | Gio.SubprocessFlags.STDERR_PIPE);
            const stdout = await new Promise((resolve, reject) => {
                process.communicate_utf8_async(null, null, (source, result) => {
                    try {
                        const [, out] = source.communicate_utf8_finish(result);
                        if (!source.get_successful()) throw new Error('PipeWire is unavailable.');
                        resolve(out);
                    } catch (error) { reject(error); }
                });
            });
            for (const node of JSON.parse(stdout)) {
                const props = node.info?.props;
                if (node.type !== 'PipeWire:Interface:Node' ||
                    props?.['media.class'] !== 'Audio/Source' || !props['node.name']) continue;
                devices.push({id: props['node.name'], label: props['node.description'] ?? props['node.name']});
            }
            fields.device_name.subtitle = '';
        } catch (_) {
            fields.device_name.subtitle = 'Could not list microphones. The saved device is still available below.';
        }
        if (selected && !devices.some(d => d.id === selected))
            devices.push({id: selected, label: `${selected} (saved device)`});
        fields.device_name.model = Gtk.StringList.new(devices.map(d => d.label));
        fields.device_name.selected = Math.max(0, devices.findIndex(d => d.id === selected));
    }

    const editableGroups = [output, translation, api, speech, audio, computerUse, ttsGroup];
    async function load() {
        loading = true;
        save.sensitive = false;
        reload.sensitive = false;
        editableGroups.forEach(g => { g.sensitive = false; });
        try {
            const config = await store.load();
            const defaults = defaultConfig();
            for (const section of ['api', 'whisper', 'translation']) {
                // Only load controls owned by this section. Unknown keys must
                // survive saving without overriding similarly named controls.
                for (const key of Object.keys(defaults[section])) {
                    const value = config[section][key];
                    const row = fields[key];
                    if (!row) continue;
                    if (typeof value === 'boolean') row.active = value;
                    else if (typeof value === 'number') {
                        // Do not clamp manually configured values on an
                        // unrelated edit (for example a longer API timeout).
                        row.adjustment.lower = Math.min(row.adjustment.lower, value);
                        row.adjustment.upper = Math.max(row.adjustment.upper, value);
                        row.value = value;
                    }
                    else row.text = value;
                }
            }
            modes = [...new Map([...BUILTIN_MODES,
                ...Object.entries(config.modes ?? {}).map(([id, mode]) => [id, mode.name || id])])];
            fields.default_mode.model = Gtk.StringList.new(modes.map(([, name]) => name));
            fields.default_mode.selected = Math.max(0, modes.findIndex(([id]) => id === config.default_mode));
            await loadDevices(config.audio.device_name);
            fields.gpu_device.sensitive = fields.use_gpu.active;
            const cu = config.computer_use;
            fields.cu_base_url.text = cu.base_url;
            fields.cu_api_key.text = cu.api_key;
            fields.cu_model.text = cu.model;
            fields.cu_system1_enabled.active = cu.system1_enabled;
            fields.cu_reactions_enabled.active = cu.reactions_enabled;
            fields.cu_reaction_auto_refresh.active = cu.reaction_auto_refresh;
            fields.cu_system2_thinking.active = cu.system2_thinking;
            fields.cu_enable_thinking.active = cu.enable_thinking;
            fields.cu_max_steps.value = cu.max_steps;
            fields.cu_fast_image_max_dim.value = cu.fast_image_max_dim;
            fields.cu_image_max_dim.value = cu.image_max_dim;
            fields.cu_confirm_risky.active = cu.confirm_risky;
            fields.cu_vad_barge_in.active = cu.vad_barge_in;
            fields.tts_enabled.active = cu.tts.enabled;
            fields.tts_url.text = cu.tts.url;
            fields.tts_voice_id.text = cu.tts.voice_id;
            fields.tts_speed.value = cu.tts.speed;
            status.title = 'Changes apply to your next recording';
            status.subtitle = 'Your current recording keeps its settings. Save after making changes.';
            status.remove_css_class('error');
            dirty = false;
            editableGroups.forEach(g => { g.sensitive = true; });
        } catch (error) {
            status.title = 'Could not load settings';
            status.subtitle = `${error.message} Fix ${store.file.get_path()}, then reload.`;
            status.add_css_class('error');
        } finally {
            loading = false;
            reload.sensitive = true;
        }
    }

    function requireValue(key, message, predicate) {
        const value = fields[key].text.trim();
        if (!predicate(value)) {
            fields[key].add_css_class('error');
            fields[key].grab_focus();
            throw new Error(message);
        }
        return value;
    }

    save.connect('clicked', async () => {
        if (busy || !dirty) return;
        busy = true;
        save.sensitive = false;
        reload.sensitive = false;
        Object.values(fields).forEach(row => row.remove_css_class('error'));
        try {
            const baseUrl = requireValue('base_url', 'Enter an http:// or https:// API base URL.',
                value => /^https?:\/\/[^\s/?#]+(?:\/[^\s?#]*)?$/.test(value));
            const model = requireValue('model', 'Enter the AI model name.', value => value.length > 0);
            const modelFile = requireValue('model_path', 'Choose an existing Whisper model file.',
                value => GLib.path_is_absolute(value) && GLib.file_test(value, GLib.FileTest.IS_REGULAR));
            const language = requireValue('language', 'Use auto or a Whisper language code, such as en or ja.',
                value => /^(auto|[a-z]{2,3})$/.test(value));
            const targetLanguage = requireValue('target_language', 'Enter a language name, such as Japanese or Brazilian Portuguese.',
                value => (!store.config.translation.enabled || value.length > 0) &&
                    new TextEncoder().encode(value).length <= 100 && !/[\r\n]/.test(value));
            const cuBaseUrl = requireValue('cu_base_url', 'Enter an http:// or https:// Vision API base URL.',
                value => /^https?:\/\/[^\s/?#]+(?:\/[^\s?#]*)?$/.test(value));
            const cuModel = requireValue('cu_model', 'Enter the Vision model name.', value => value.length > 0);
            const ttsUrl = requireValue('tts_url', 'Enter an http:// or https:// OmniVoice server URL.',
                value => !fields.tts_enabled.active || /^https?:\/\/[^\s/?#]+(?:\/[^\s?#]*)?$/.test(value));
            const values = {
                api: {base_url: baseUrl, api_key: fields.api_key.text, model,
                    temperature: fields.temperature.value, max_tokens: fields.max_tokens.value,
                    timeout_seconds: fields.timeout_seconds.value},
                whisper: {model_path: modelFile, language, use_gpu: fields.use_gpu.active,
                    gpu_device: fields.gpu_device.value, n_threads: fields.n_threads.value},
                audio: {device_name: devices[fields.device_name.selected].id},
                translation: {target_language: targetLanguage},
                computer_use: {
                    base_url: cuBaseUrl,
                    api_key: fields.cu_api_key.text,
                    model: cuModel,
                    enable_thinking: fields.cu_enable_thinking.active,
                    system1_enabled: fields.cu_system1_enabled.active,
                    reactions_enabled: fields.cu_reactions_enabled.active,
                    reaction_auto_refresh: fields.cu_reaction_auto_refresh.active,
                    system2_thinking: fields.cu_system2_thinking.active,
                    fast_image_max_dim: fields.cu_fast_image_max_dim.value,
                    max_steps: fields.cu_max_steps.value,
                    image_max_dim: fields.cu_image_max_dim.value,
                    confirm_risky: fields.cu_confirm_risky.active,
                    vad_barge_in: fields.cu_vad_barge_in.active,
                    tts: {
                        enabled: fields.tts_enabled.active,
                        url: ttsUrl,
                        voice_id: fields.tts_voice_id.text.trim(),
                        speed: fields.tts_speed.value,
                    },
                },
                default_mode: modes[fields.default_mode.selected][0],
            };
            editableGroups.forEach(g => { g.sensitive = false; });
            await store.save(values);
            dirty = false;
            status.title = 'Settings saved';
            status.subtitle = 'They will take effect on your next recording.';
            status.remove_css_class('error');
            window.add_toast(new Adw.Toast({title: 'Settings saved'}));
        } catch (error) {
            showError(error);
        } finally {
            busy = false;
            save.sensitive = dirty;
            reload.sensitive = true;
            editableGroups.forEach(g => { g.sensitive = true; });
        }
    });
    reload.connect('clicked', load);
    load();
    return page;
}
