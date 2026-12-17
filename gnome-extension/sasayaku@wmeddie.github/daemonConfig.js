import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

Gio._promisify(Gio.File.prototype, 'load_contents_async', 'load_contents_finish');
Gio._promisify(Gio.File.prototype, 'replace_contents_bytes_async', 'replace_contents_finish');

export const BUILTIN_MODES = [
    ['voice_to_text', 'Voice to Text'], ['email', 'Email'], ['note', 'Notes'],
    ['prompt', 'Prompt'], ['super', 'Super'], ['code', 'Code'],
    ['computer_use', 'Guide (Yudo)'],
];

export function defaultConfig() {
    return {
        api: {base_url: 'http://localhost:8080/v1', api_key: 'local', model: 'local',
            temperature: 0.7, max_tokens: 2048, timeout_seconds: 30},
        whisper: {model_path: GLib.build_filenamev([GLib.get_user_data_dir(),
            'sasayaku', 'models', 'ggml-large-v3-turbo.bin']),
        use_gpu: true, gpu_device: 0, n_threads: 4, language: 'en'},
        audio: {device_name: ''},
        translation: {enabled: false, target_language: ''},
        computer_use: {
            base_url: 'http://localhost:8080/v1',
            api_key: 'local',
            model: 'local',
            temperature: 0.4,
            max_tokens: 1024,
            timeout_seconds: 90,
            enable_thinking: false,
            system1_enabled: true,
            system2_thinking: false,
            reactions_enabled: true,
            reaction_auto_refresh: true,
            fast_image_max_dim: 896,
            max_steps: 25,
            step_delay_ms: 350,
            image_max_dim: 1280,
            jpeg_quality: 80,
            action_preview_ms: 200,
            max_image_history: 1,
            confirm_risky: true,
            vad_barge_in: true,
            vad_threshold: 0.014,
            vad_silence_ms: 600,
            tts: {
                enabled: false,
                url: 'http://localhost:8091',
                voice_id: 'default',
                speed: 1.0,
                timeout_seconds: 15,
            },
        },
        default_mode: 'voice_to_text',
    };
}

function isObject(value) {
    return value !== null && typeof value === 'object' && !Array.isArray(value);
}

function mergeSection(rawSection, defaultSection, pathPrefix) {
    const merged = {...defaultSection, ...rawSection};
    for (const [field, fallback] of Object.entries(defaultSection)) {
        const fullPath = `${pathPrefix}.${field}`;
        if (isObject(fallback)) {
            if (field in rawSection && !isObject(rawSection[field]))
                throw new Error(`The “${fullPath}” settings must be a JSON object.`);
            merged[field] = mergeSection(rawSection[field] ?? {}, fallback, fullPath);
        } else if (typeof merged[field] !== typeof fallback) {
            throw new Error(`Invalid value for ${fullPath}.`);
        }
    }
    return merged;
}

function deepMergeUpdate(existing, patch) {
    const result = {...existing};
    for (const [key, value] of Object.entries(patch)) {
        if (isObject(value) && isObject(result[key]))
            result[key] = deepMergeUpdate(result[key], value);
        else
            result[key] = value;
    }
    return result;
}

// Keep unknown fields, custom modes and vocabulary intact. Reject malformed
// sections instead of replacing a user's configuration with defaults.
export function withDefaults(raw) {
    if (!isObject(raw)) throw new Error('The configuration must be a JSON object.');
    const config = {...raw};
    for (const [key, value] of Object.entries(defaultConfig())) {
        if (isObject(value)) {
            if (key in raw && !isObject(raw[key]))
                throw new Error(`The “${key}” settings must be a JSON object.`);
            config[key] = mergeSection(raw[key] ?? {}, value, key);
        } else {
            config[key] = raw[key] ?? value;
            if (typeof config[key] !== typeof value)
                throw new Error(`Invalid value for ${key}.`);
        }
    }
    if ('modes' in raw && !isObject(raw.modes))
        throw new Error('The modes settings must be a JSON object.');
    return config;
}

export class DaemonConfigStore {
    constructor(path = GLib.build_filenamev([GLib.get_user_config_dir(), 'sasayaku', 'config.json'])) {
        this.file = Gio.File.new_for_path(path);
        this.config = null;
        this._etag = null;
        this._exists = false;
        this._contents = null;
    }

    async load() {
        let raw = {};
        try {
            const [contents, etag] = await this.file.load_contents_async(null);
            this._contents = new TextDecoder().decode(contents);
            raw = JSON.parse(this._contents);
            this._etag = etag;
            this._exists = true;
        } catch (error) {
            if (!error.matches?.(Gio.io_error_quark(), Gio.IOErrorEnum.NOT_FOUND)) throw error;
            this._etag = null;
            this._exists = false;
            this._contents = null;
        }
        this.config = withDefaults(raw);
        return this.config;
    }

    async save(values) {
        // Detect changes since opening preferences, including first-run daemon
        // creation. The etag also protects the interval between this read/write.
        let latestEtag = null;
        let latestContents = null;
        try {
            const [contents, etag] = await this.file.load_contents_async(null);
            latestEtag = etag;
            latestContents = new TextDecoder().decode(contents);
        } catch (error) {
            if (!error.matches?.(Gio.io_error_quark(), Gio.IOErrorEnum.NOT_FOUND)) throw error;
        }
        if (latestEtag !== this._etag || latestContents !== this._contents ||
            this._exists !== (latestContents !== null))
            throw new Error('Settings changed in another window. Reload settings before saving.');

        const updated = deepMergeUpdate(this.config, values);
        withDefaults(updated);
        const parent = this.file.get_parent().get_path();
        if (GLib.mkdir_with_parents(parent, 0o700) !== 0)
            throw new Error('Could not create the settings directory. Check its permissions.');
        const contents = `${JSON.stringify(updated, null, 2)}\n`;
        const bytes = new GLib.Bytes(new TextEncoder().encode(contents));
        const [etag] = await this.file.replace_contents_bytes_async(bytes, this._etag, false,
            Gio.FileCreateFlags.PRIVATE | Gio.FileCreateFlags.REPLACE_DESTINATION, null);
        this._etag = etag;
        this._exists = true;
        this._contents = contents;
        this.config = updated;
    }
}
