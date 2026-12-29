// What the pages of the installer say.
function Controller() {}

function say(text) { return qsTranslate("Controller", text); }

Controller.prototype.IntroductionPageCallback = function() {
    var page = gui.currentPageWidget();
    if (page === null || !installer.isInstaller()) {
        return;
    }
    page.MessageLabel.setText(
        "<h2>" + say("Welcome to Yosu VFX") + " " + installer.value("ProductVersion") + "</h2>" +
        "<p>" + say("Editing, compositing, 3D, simulation, color and sound in one program.") + "</p>" +
        "<p><b>" + say("Free and open source.") + "</b> " +
        say("Yosu VFX costs nothing. It is under the MIT license: use it for private and commercial work, look into it, change it, pass it on.") + "</p>" +
        "<p><b>" + say("An early phase.") + "</b> " +
        say("The project is young and still growing. Functions can change, be incomplete or contain bugs. Keep copies of your projects and media.") + "</p>" +
        "<p>" + say("There is no advertising, no account, and nothing is sent anywhere.") + "</p>");
}

Controller.prototype.LicenseAgreementPageCallback = function() {
    var page = gui.currentPageWidget();
    // The original wraps, and the banner has room for one line.
    page.subTitle = "<font color=\"#c5d2ea\">" + say("Free to use, without warranty: please read the terms.") + "</font>";
    page.AcceptLicenseLabel.setText(
        say("I accept the terms of use and the disclaimer<br>(Ich akzeptiere die Nutzungsbedingungen und den Haftungsausschluss)"));
}

Controller.prototype.FinishedPageCallback = function() {
    var page = gui.currentPageWidget();
    if (page !== null && installer.isInstaller() && installer.status === QInstaller.Success) {
        page.MessageLabel.setText("<h2>" + say("Yosu VFX is ready") + "</h2><p>" +
            say("Help > Play Studio Demo opens a finished project whose node graph you can take apart. The user guide is in the start menu.") + "</p>");
    }
}
