import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import {DaemonConfigStore, withDefaults} from '../gnome-extension/sasayaku@wmeddie.github/daemonConfig.js';
import {DaemonClient} from '../gnome-extension/sasayaku@wmeddie.github/daemonClient.js';

function check(condition, message) {
    if (!condition) throw new Error(message);
}

const delay = ms => new Promise(resolve => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => {
    resolve();
    return GLib.SOURCE_REMOVE;
}));

const directory = GLib.dir_make_tmp('sasayaku-prefs-test-XXXXXX');
const path = `${directory}/config.json`;
try {
    const store = new DaemonConfigStore(path);
    const defaults = await store.load();
    check(!defaults.translation.enabled, 'Translation should default to disabled');
    await store.save({translation: {enabled: true, target_language: '日本語'}});
    // Consecutive saves must track the returned etag.
    await store.save({audio: {device_name: 'test-mic'}});
    const reread = new DaemonConfigStore(path);
    const saved = await reread.load();
    check(saved.translation.target_language === '日本語', 'Target language was lost');
    check(saved.audio.device_name === 'test-mic', 'Microphone was lost');
    const permissions = store.file.query_info('unix::mode', Gio.FileQueryInfoFlags.NONE, null);
    check((permissions.get_attribute_uint32('unix::mode') & 0o777) === 0o600, 'API key file must be private');

    GLib.file_set_contents(path, JSON.stringify({
        api: {model: 'custom', extra: 'preserve'}, modes: {custom: {name: 'Custom', prompt: 'Keep me'}},
        vocabulary: {term: 'replacement'}, future: {keep: true},
    }));
    await store.load();
    await store.save({api: {model: 'changed'}, translation: {enabled: true, target_language: 'Japanese'}});
    const preserved = await reread.load();
    check(preserved.api.extra === 'preserve', 'Unknown API setting was lost');
    check(preserved.modes.custom.prompt === 'Keep me', 'Custom mode was lost');
    check(preserved.vocabulary.term === 'replacement' && preserved.future.keep, 'Unrelated settings were lost');

    const client = new DaemonClient(() => new DaemonConfigStore(path));
    let translation;
    client._handlers = {onTranslationSettings: value => { translation = value; }};
    await client.setTranslationEnabled(false);
    check(!translation.enabled && translation.target_language === 'Japanese', 'Panel off must preserve language');
    await client.setTranslationEnabled(true);
    check(translation.enabled, 'Panel on must enable translation');
    const menuSaved = await store.load();
    check(menuSaved.api.model === 'changed' && menuSaved.modes.custom.prompt === 'Keep me', 'Panel toggle lost other settings');
    await store.save({translation: {enabled: false, target_language: ''}});
    let noLanguage = false;
    try { await client.setTranslationEnabled(true); } catch (_) { noLanguage = true; }
    check(noLanguage && !(await store.load()).translation.enabled, 'Missing language must not enable translation');
    client._watchTranslationSettings();
    await store.save({translation: {target_language: 'Spanish'}});
    for (let i = 0; i < 40 && translation.target_language !== 'Spanish'; i++)
        await delay(50);
    check(translation.target_language === 'Spanish' && !translation.enabled,
        'Saving a language in preferences must update an existing menu and HUD');
    await store.save({translation: {target_language: 'Japanese'}});
    for (let i = 0; i < 40 && translation.target_language !== 'Japanese'; i++)
        await delay(50);
    check(translation.target_language === 'Japanese', 'Watcher must survive repeated atomic saves');
    client.destroy();
    check(!client._configMonitor && !client._configRefreshSource, 'Destroy must stop watching settings');

    GLib.file_set_contents(path, '{"changed":true}');
    let conflict = false;
    try { await store.save({api: {model: 'stale'}}); } catch (_) { conflict = true; }
    check(conflict, 'Concurrent edits must not be overwritten');
    check(new TextDecoder().decode(store.file.load_contents(null)[1]) === '{"changed":true}', 'Conflict overwrote file');

    for (const invalid of [[], null, {api: []}, {translation: {enabled: 'yes'}}]) {
        let rejected = false;
        try { withDefaults(invalid); } catch (_) { rejected = true; }
        check(rejected, 'Malformed settings must not be silently replaced');
    }
    GLib.file_set_contents(path, 'not JSON');
    let rejected = false;
    try { await reread.load(); } catch (_) { rejected = true; }
    check(rejected, 'Invalid JSON must not be overwritten');
    print('Preferences persistence, permissions and conflict tests passed');
} finally {
    Gio.File.new_for_path(path).delete(null);
    Gio.File.new_for_path(directory).delete(null);
}
