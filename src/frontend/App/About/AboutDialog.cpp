#include "AboutDialog.h"

#include "App/Theme/UiMetrics.h"
#include "backend/Files/ProgramFiles.h"

#include <QApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFile>
#include <QIcon>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace {

// The notices are HTML, the licences plain text: shown as they are written. Addresses open
// in the browser of the system.
class LicenceView final : public QTextBrowser {
public:
    explicit LicenceView(QWidget* parent) : QTextBrowser(parent) {
        setOpenLinks(false);
        document()->setDefaultStyleSheet(QStringLiteral("a { color: #7ab8f5; }")); // readable on the dark ground
        connect(this, &QTextBrowser::anchorClicked, this, [this](const QUrl& link) {
            const QUrl target = source().resolved(link);
            if (target.isLocalFile()) {
                setSource(target);
            } else {
                QDesktopServices::openUrl(target);
            }
        });
    }

    QVariant loadResource(int type, const QUrl& name) override {
        const QString path = source().resolved(name).toLocalFile();
        if (!path.endsWith(QLatin1String(".txt"), Qt::CaseInsensitive)) {
            return QTextBrowser::loadResource(type, name);
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QStringLiteral("<p style=\"white-space: pre-wrap;\">%1</p>").arg(QString::fromUtf8(file.readAll()).toHtmlEscaped());
    }
};

} // namespace

AboutDialog::AboutDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("About & Licenses"));
    auto* layout = new QVBoxLayout(this);

    auto* head = new QHBoxLayout;
    auto* logo = new QLabel(this);
    logo->setPixmap(QIcon(QStringLiteral(":/brand/yosu-vfx-logo.svg")).pixmap(UiMetrics::scaled(font(), 5.0)));
    head->addWidget(logo);
    auto* name = new QLabel(tr("<h2>Yosu VFX %1</h2>Editing, compositing, 3D, color and sound.").arg(QApplication::applicationVersion()), this);
    name->setObjectName(QStringLiteral("aboutName"));
    name->setWordWrap(true);
    head->addWidget(name, 1);
    layout->addLayout(head);

    auto* view = new LicenceView(this);
    view->setObjectName(QStringLiteral("aboutLicences"));
    view->setMinimumSize(UiMetrics::scaled(font(), 38.0), UiMetrics::scaled(font(), 16.0));
    layout->addWidget(view, 1);

    const QUrl notices = QUrl::fromLocalFile(ProgramFiles::licence(QStringLiteral("THIRD_PARTY_NOTICES.html")));
    const bool german = QLocale::system().language() == QLocale::German;
    const QUrl terms = QUrl::fromLocalFile(ProgramFiles::licence(german ? QStringLiteral("EULA_de.txt") : QStringLiteral("EULA.txt")));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto* back = buttons->addButton(tr("Back"), QDialogButtonBox::ActionRole);
    back->setObjectName(QStringLiteral("aboutBack"));
    back->setEnabled(false);
    connect(view, &QTextBrowser::backwardAvailable, back, &QWidget::setEnabled);
    connect(back, &QPushButton::clicked, view, &QTextBrowser::backward);
    auto* licences = buttons->addButton(tr("Licenses"), QDialogButtonBox::ActionRole);
    connect(licences, &QPushButton::clicked, view, [view, notices] { view->setSource(notices); });
    auto* use = buttons->addButton(tr("Terms of Use"), QDialogButtonBox::ActionRole);
    use->setObjectName(QStringLiteral("aboutTerms"));
    connect(use, &QPushButton::clicked, view, [view, terms] { view->setSource(terms); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    view->setSource(notices);
}
