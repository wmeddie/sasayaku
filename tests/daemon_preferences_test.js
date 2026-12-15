// Run manually with a GTK display: gjs -m tests/daemon_preferences_test.js
import Adw from 'gi://Adw';
import Gtk from 'gi://Gtk?version=4.0';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Graphene from 'gi://Graphene';
import {createDaemonPage} from '../gnome-extension/sasayaku@wmeddie.github/daemonPreferences.js';
import {DaemonConfigStore} from '../gnome-extension/sasayaku@wmeddie.github/daemonConfig.js';

const directory = GLib.dir_make_tmp('sasayaku-ui-test-XXXXXX');
GLib.file_set_contents(`${directory}/model.bin`, 'test model path only');
GLib.file_set_contents(`${directory}/config.json`, JSON.stringify({api: {timeout_seconds: 7200, temperature: 0.7}, whisper: {model_path: `${directory}/model.bin`, temperature: 0.1}}));
const store = new DaemonConfigStore(`${directory}/config.json`);
function check(value, message) { if (!value) throw new Error(message); }
function find(widget, predicate) {
    if (predicate(widget)) return widget;
    for (let child = widget.get_first_child(); child; child = child.get_next_sibling()) {
        const result = find(child, predicate);
        if (result) return result;
    }
    return null;
}
function row(window, title) { return find(window, w => w instanceof Adw.PreferencesRow && w.title === title); }
function button(window, label) { return find(window, w => w instanceof Gtk.Button && w.label === label); }
const delay = ms => new Promise(resolve => GLib.timeout_add(GLib.PRIORITY_DEFAULT, ms, () => { resolve(); return GLib.SOURCE_REMOVE; }));
async function until(predicate) {
    for (let i=0; i<100; i++) { if (predicate()) return; await delay(50); }
    throw new Error('Timed out waiting for UI');
}
function screenshot(window, path) {
    const paintable = new Gtk.WidgetPaintable({widget: window});
    const snapshot = new Gtk.Snapshot();
    const width = window.get_width(), height = window.get_height();
    paintable.snapshot(snapshot, width, height);
    const node = snapshot.to_node();
    const texture = window.get_renderer().render_texture(node, new Graphene.Rect({origin: new Graphene.Point({x: 0, y: 0}), size: new Graphene.Size({width, height})}));
    texture.save_to_png(path);
}
let failed = false;
const app = new Adw.Application({application_id: 'org.sasayaku.PreferencesTest', flags: Gio.ApplicationFlags.NON_UNIQUE});
app.connect('activate', async () => {
    const window = new Adw.PreferencesWindow({application: app, title: 'Sasayaku Settings', default_width: 720, default_height: 780});
    window.add(createDaemonPage(window, store));
    window.present();
    try {
        await until(() => row(window, 'Changes apply to your next recording'));
        check(!row(window, 'Translate before processing'), 'Translation toggle belongs in the panel menu');
        check(row(window, 'Translate to').sensitive, 'Target language must always be editable');
        row(window, 'Translate to').text = 'x'.repeat(101);
        button(window, 'Save Settings').emit('clicked');
        await until(() => row(window, 'Settings were not saved'));
        check(row(window, 'Translate to').has_css_class('error'), 'Invalid target must be flagged');
        row(window, 'Translate to').text = 'Japanese';
        row(window, 'Default mode').selected = 1;
        button(window, 'Save Settings').emit('clicked');
        await until(() => row(window, 'Settings saved'));
        check(!store.config.translation.enabled && store.config.translation.target_language === 'Japanese', 'Saving a language must not enable translation');
        check(store.config.default_mode === 'email', 'Mode did not save');
        check(store.config.api.timeout_seconds === 7200, 'Existing timeout was clamped');
        check(store.config.api.temperature === 0.7 && store.config.whisper.temperature === 0.1, 'Unknown section key overwrote an unrelated field');
        check(!button(window, 'Save Settings').sensitive, 'Saved form must be clean');
        await delay(400);
        const screenshots = GLib.getenv('SASAYAKU_TEST_SCREENSHOTS');
        if (screenshots) screenshot(window, `${screenshots}/sasayaku-prefs-desktop.png`);
        window.set_default_size(520, 700);
        await delay(400);
        if (screenshots) screenshot(window, `${screenshots}/sasayaku-prefs-narrow.png`);
        print('GTK form, target validation, save, mode selection and responsive snapshots passed');
    } catch (error) { failed = true; logError(error); }
    window.destroy();
    app.quit();
});
app.run([]);
for (const name of ['config.json', 'model.bin']) Gio.File.new_for_path(`${directory}/${name}`).delete(null);
Gio.File.new_for_path(directory).delete(null);
if (failed) throw new Error('UI smoke test failed');
