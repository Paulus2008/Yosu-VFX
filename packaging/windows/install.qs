// Shortcuts and the file type, as ticked on the options page; all on by default.
// Without a window (command line) the same names are keys: desktopShortcut=false ...
var Options = ["desktopShortcut", "startMenuShortcut", "fileAssociation"];

function Component() {
    for (var i = 0; i < Options.length; ++i) {
        if (installer.value(Options[i]) === "") {
            installer.setValue(Options[i], "true");
        }
    }
    if (installer.isInstaller()) {
        // One folder in the start menu: nothing to choose there.
        installer.setDefaultPageVisible(QInstaller.StartMenuSelection, false);
        component.loaded.connect(this, Component.prototype.addOptions);
    }
}

Component.prototype.addOptions = function() {
    if (!installer.addWizardPage(component, "OptionsPage", QInstaller.ReadyForInstallation)) {
        return; // no window
    }
    var page = gui.pageWidgetByObjectName("DynamicOptionsPage");
    for (var i = 0; i < Options.length; ++i) {
        connectOption(page[Options[i]], Options[i]);
    }
}

function connectOption(box, key) {
    box.checked = installer.value(key) === "true";
    box.toggled.connect(function(on) { installer.setValue(key, on ? "true" : "false"); });
}

Component.prototype.createOperations = function() {
    component.createOperations();
    var program = "@TargetDir@/YosuVFX.exe";
    var shortcut = function(at) {
        component.addOperation("CreateShortcut", program, at, "workingDirectory=@TargetDir@", "iconPath=" + program, "iconId=0", "description=Yosu VFX");
    };
    if (installer.value("desktopShortcut") === "true") {
        shortcut("@DesktopDir@/Yosu VFX.lnk");
    }
    if (installer.value("startMenuShortcut") === "true") {
        // The whole path: @StartMenuDir@ is only the folder's name while the start menu page is
        // hidden, and the links would land beside the setup file.
        var startMenu = "@UserStartMenuProgramsPath@/Yosu VFX/";
        shortcut(startMenu + "Yosu VFX.lnk");
        component.addOperation("CreateShortcut", "@TargetDir@/docs/UserGuide.html", startMenu + "User Guide.lnk");
    }
    if (installer.value("fileAssociation") === "true") {
        var exe = installer.value("TargetDir").replace(/\//g, "\\") + "\\YosuVFX.exe";
        // Undone last to first: once the type is unregistered, its description goes as well,
        // which RegisterFileType leaves behind.
        component.addOperation("Execute", "{0}", "cmd", "/c", "exit", "0",
            "UNDOEXECUTE", "{0,1}", "reg", "delete", "HKCU\\Software\\Classes\\YosuVFX.Project", "/f");
        component.addOperation("RegisterFileType", "yosuvfx", "\"" + exe + "\" \"%1\"", "Yosu VFX Project", "application/x-yosuvfx", exe + ",1", "ProgId=YosuVFX.Project");
    }
}
