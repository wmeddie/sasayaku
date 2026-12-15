import Adw from 'gi://Adw';

import {ExtensionPreferences} from 'resource:///org/gnome/Shell/Extensions/js/extensions/prefs.js';
import {createDaemonPage} from './daemonPreferences.js';

export default class SasayakuPreferences extends ExtensionPreferences {
    fillPreferencesWindow(window) {
        const settings = this.getSettings();

        window.set_default_size(720, 780);
        window.search_enabled = true;
        const page = new Adw.PreferencesPage({title: 'General', icon_name: 'preferences-desktop-keyboard-symbolic'});
        window.add(page);

        const shortcutGroup = new Adw.PreferencesGroup({
            title: 'Shortcut',
            description: 'Global hotkey to start/stop dictation, in accelerator syntax (e.g. <Control><Alt>space). Leave empty to disable.',
        });
        page.add(shortcutGroup);

        const row = new Adw.EntryRow({ title: 'Toggle recording' });
        const current = settings.get_strv('toggle-recording');
        row.text = current.length ? current[0] : '';
        row.connect('changed', () => {
            const value = row.text.trim();
            settings.set_strv('toggle-recording', value ? [value] : []);
        });
        shortcutGroup.add(row);

        const abortRow = new Adw.EntryRow({ title: 'Stop Guide (Yudo)' });
        const currentAbort = settings.get_strv('abort-agent');
        abortRow.text = currentAbort.length ? currentAbort[0] : '';
        abortRow.connect('changed', () => {
            const value = abortRow.text.trim();
            settings.set_strv('abort-agent', value ? [value] : []);
        });
        shortcutGroup.add(abortRow);

        window.add(createDaemonPage(window));
    }
}
