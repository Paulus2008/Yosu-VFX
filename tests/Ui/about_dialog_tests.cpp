// Help > About & Licenses: the notices show every library of licenses/components.json, every
// link of theirs leads to a text that is there, back leads back, the terms open.
//   FX_UI_GRAB=<directory>   saves a picture of the notices and of the terms

#include "Support/SystemFont.h"
#include "Support/TestCheck.h"

#include "App/About/AboutDialog.h"
#include "App/Theme/AppTheme.h"
#include "backend/Files/ProgramFiles.h"

#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QTextBrowser>

using fxtest::check;

namespace {

void grab(AboutDialog& dialog, const char* name) {
    if (const QString directory = qEnvironmentVariable("FX_UI_GRAB"); !directory.isEmpty()) {
        QApplication::processEvents();
        dialog.grab().save(directory + QLatin1Char('/') + QLatin1String(name));
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication application(argc, argv);
    application.setApplicationVersion(QStringLiteral("1.0.0"));
    fxtest::useSystemFont();
    AppTheme::apply(application);
    AboutDialog dialog;
    dialog.show();
    auto* view = dialog.findChild<QTextBrowser*>(QStringLiteral("aboutLicences"));
    auto* back = dialog.findChild<QPushButton*>(QStringLiteral("aboutBack"));
    auto* terms = dialog.findChild<QPushButton*>(QStringLiteral("aboutTerms"));
    grab(dialog, "about-notices.png");

    const QString notices = view->toPlainText();
    QFile table(ProgramFiles::licence(QStringLiteral("components.json")));
    check(table.open(QIODevice::ReadOnly), QStringLiteral("The table of the libraries is missing."));
    const QJsonArray components = QJsonDocument::fromJson(table.readAll()).object().value(QStringLiteral("components")).toArray();
    check(components.size() > 30, QStringLiteral("The table of the libraries is not read."));
    for (const QJsonValue& component : components) {
        const QString name = component[QStringLiteral("name")].toString();
        const QString text = component[QStringLiteral("text")].toString();
        check(notices.contains(name), QStringLiteral("%1 is not in the notices.").arg(name));
        emit view->anchorClicked(QUrl(text));
        check(view->source().fileName() == text && view->toPlainText().size() > 300, QStringLiteral("%1: the licence does not open.").arg(name));
        back->click();
        check(view->source().fileName() == QStringLiteral("THIRD_PARTY_NOTICES.html"), QStringLiteral("%1: back leads elsewhere.").arg(name));
    }
    terms->click();
    check(view->source().fileName().startsWith(QStringLiteral("EULA")) && view->toPlainText().contains(QStringLiteral("LGPL")), QStringLiteral("The terms of use do not open."));
    grab(dialog, "about-terms.png");
    return fxtest::finish("about_dialog_tests");
}
