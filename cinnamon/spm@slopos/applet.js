// spm in your Cinnamon panel: every SlopOS port, built from source on click.
// Ports come from /usr/share/slopos/ports; what's installed is recorded in
// ~/.local/share/slopos/installed (that's where spm keeps its database when
// it runs outside SlopOS). Builds run in a SlopDE terminal window, so you get
// the full wall of compiler output.
const Applet = imports.ui.applet;
const PopupMenu = imports.ui.popupMenu;
const Util = imports.misc.util;
const GLib = imports.gi.GLib;
const Gio = imports.gi.Gio;
const St = imports.gi.St;

const PORTS = "/usr/share/slopos/ports";

function readText(path) {
    try {
        let [ok, bytes] = GLib.file_get_contents(path);
        if (ok) return new TextDecoder().decode(bytes);
    } catch (e) { }
    return null;
}

function listPorts() {
    let ports = [];
    let dir = Gio.File.new_for_path(PORTS);
    let en;
    try { en = dir.enumerate_children("standard::name,standard::type", Gio.FileQueryInfoFlags.NONE, null); }
    catch (e) { return ports; }
    let info;
    while ((info = en.next_file(null)) !== null) {
        let name = info.get_name();
        if (!/^[A-Za-z0-9_-]+$/.test(name)) continue;
        let text = readText(PORTS + "/" + name + "/SLOPBUILD");
        if (!text) continue;
        let p = { name: name, type: "bin", description: "", version: "" };
        for (let line of text.split("\n")) {
            let i = line.indexOf("=");
            if (i > 0 && line[0] !== "#") p[line.slice(0, i).trim()] = line.slice(i + 1).trim();
        }
        p.installed = GLib.file_test(GLib.get_user_data_dir() + "/slopos/installed/" + name, GLib.FileTest.EXISTS);
        ports.push(p);
    }
    en.close(null);
    ports.sort((a, b) => a.name.localeCompare(b.name));
    return ports;
}

class SpmApplet extends Applet.IconApplet {
    constructor(metadata, orientation, panelHeight, instanceId) {
        super(orientation, panelHeight, instanceId);
        this.set_applet_icon_name("slopos-store");
        this.set_applet_tooltip("spm: build SlopOS packages from source");
        this.menuManager = new PopupMenu.PopupMenuManager(this);
        this.menu = new Applet.AppletPopupMenu(this, orientation);
        this.menuManager.addMenu(this.menu);
        this._build();
    }

    _run(cmd) { Util.spawn(["slopde", "--app", "run", cmd]); }

    _build() {
        this.menu.removeAll();
        let ports = listPorts();
        let title = new PopupMenu.PopupMenuItem("spm: the Slop Package Manager", { reactive: false });
        this.menu.addMenuItem(title);
        if (!ports.length) {
            this.menu.addMenuItem(new PopupMenu.PopupMenuItem("no ports found in " + PORTS, { reactive: false }));
        }
        // one submenu per category (games, fun, sci, ...), sets and libraries last
        let cats = {};
        for (let p of ports) {
            let c = p.type === "meta" ? "sets" : p.type === "lib" ? "libraries" : (p.category || "misc");
            (cats[c] = cats[c] || []).push(p);
        }
        let order = Object.keys(cats).filter(c => c !== "sets" && c !== "libraries").sort();
        for (let c of ["sets", "libraries"]) if (cats[c]) order.push(c);
        for (let c of order) {
            let n = cats[c].filter(p => p.installed).length;
            let sub = new PopupMenu.PopupSubMenuMenuItem(c + "  (" + n + "/" + cats[c].length + ")");
            for (let p of cats[c]) {
                let what = p.installed ? (p.type === "bin" ? "  (installed: click to run)" : "  (installed)") : "  (click to build)";
                let item = new PopupMenu.PopupIconMenuItem(p.name + "  " + p.version + what,
                    p.installed ? "emblem-ok-symbolic" : "document-save-symbolic", St.IconType.SYMBOLIC);
                item.actor.tooltip_text = p.description;
                item.connect("activate", () => {
                    if (p.installed && p.type === "bin") this._run(p.name);
                    else if (!p.installed) this._run("spm install " + p.name);
                });
                sub.menu.addMenuItem(item);
            }
            this.menu.addMenuItem(sub);
        }
        this.menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());
        let add = (label, icon, argv) => {
            let it = new PopupMenu.PopupIconMenuItem(label, icon, St.IconType.FULLCOLOR);
            it.connect("activate", () => Util.spawn(argv));
            this.menu.addMenuItem(it);
        };
        add("Slop Store", "slopos-store", ["slopde", "--app", "store"]);
        add("slopsh terminal", "slopos-terminal", ["slopde", "--app", "terminal"]);
        add("Installed packages", "slopos-terminal", ["slopde", "--app", "run", "spm installed"]);
        add("SlopDE desktop (in a window)", "slopos-desktop", ["slopde"]);
    }

    on_applet_clicked() {
        if (!this.menu.isOpen) this._build();      // pick up installs and removals
        this.menu.toggle();
    }
}

function main(metadata, orientation, panelHeight, instanceId) {
    return new SpmApplet(metadata, orientation, panelHeight, instanceId);
}
