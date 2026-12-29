#include "WelcomeDialog.h"

#include "App/Theme/UiMetrics.h"

#include <QApplication>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QPushButton>
#include <QRadialGradient>
#include <QSettings>
#include <QVBoxLayout>

#include <utility>

namespace {

const QString AtStartKey = QStringLiteral("welcome/atStart");

} // namespace

bool WelcomeDialog::wantedAtStart() { return QSettings().value(AtStartKey, true).toBool(); }

WelcomeDialog::WelcomeDialog(Handlers handlers, QWidget* parent) : QDialog(parent, Qt::Dialog | Qt::FramelessWindowHint) {
    setObjectName(QStringLiteral("welcomeDialog"));
    setWindowTitle(tr("Welcome to Yosu VFX"));
    setAttribute(Qt::WA_DeleteOnClose);
    const auto lines = [this](double count) { return UiMetrics::scaled(font(), count); };

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(lines(2.5), lines(2.5), lines(2.5), lines(1.5));
    layout->setSpacing(lines(0.8));

    auto* head = new QHBoxLayout;
    head->setSpacing(lines(1.0));
    auto* mark = new QLabel(this);
    mark->setPixmap(QIcon(QStringLiteral(":/brand/yosu-vfx-logo.svg")).pixmap(lines(5.0)));
    head->addWidget(mark);
    auto* name = new QLabel(tr("<h1>Yosu VFX %1</h1>Editing, compositing, 3D, color and sound.").arg(QApplication::applicationVersion()), this);
    name->setObjectName(QStringLiteral("welcomeName"));
    head->addWidget(name, 1);
    layout->addLayout(head);

    auto* about = new QLabel(tr("Free and open source, in an early phase: save often and keep copies. The studio demo is a live project of volumetric light, "
                                "metal type, lens flares, sparks and sound that flies round the room; open its nodes afterwards and change them."), this);
    about->setWordWrap(true);
    about->setMinimumWidth(lines(30.0));
    layout->addWidget(about);
    layout->addStretch(1);

    auto* row = new QHBoxLayout;
    row->setSpacing(lines(0.6));
    const auto button = [&](const QString& label, const char* id, std::function<void()> chosen) {
        auto* made = new QPushButton(label, this);
        made->setObjectName(QLatin1String(id));
        connect(made, &QPushButton::clicked, this, [this, chosen = std::move(chosen)] {
            accept();
            if (chosen) {
                chosen();
            }
        });
        row->addWidget(made);
        return made;
    };
    button(tr("Play Studio Demo"), "welcomePlay", std::move(handlers.playDemo));
    button(tr("Open Project..."), "welcomeOpen", std::move(handlers.openProject));
    // Return and the space bar go on to the empty project.
    auto* const start = button(tr("Start Editing"), "welcomeStart", {});
    start->setDefault(true);
    start->setFocus();
    layout->addLayout(row);

    auto* atStart = new QCheckBox(tr("Show this at the start"), this);
    atStart->setObjectName(QStringLiteral("welcomeAtStart"));
    atStart->setChecked(wantedAtStart());
    connect(atStart, &QCheckBox::toggled, this, [](bool on) { QSettings().setValue(AtStartKey, on); });
    layout->addWidget(atStart);
}

void WelcomeDialog::paintEvent(QPaintEvent*) {
    // A lamp behind the dark, its line across the picture.
    QPainter painter(this);
    const QRectF area = rect();
    QLinearGradient ground(area.topLeft(), area.bottomRight());
    ground.setColorAt(0.0, QColor(22, 28, 44));
    ground.setColorAt(1.0, QColor(11, 13, 20));
    painter.fillRect(area, ground);
    const QPointF lamp(0.82 * area.width(), 0.24 * area.height());
    QRadialGradient light(lamp, 0.5 * area.width());
    light.setColorAt(0.0, QColor(120, 170, 255, 110));
    light.setColorAt(0.25, QColor(90, 110, 220, 40));
    light.setColorAt(1.0, Qt::transparent);
    painter.fillRect(area, light);
    QLinearGradient streak(area.left(), 0.0, area.right(), 0.0);
    streak.setColorAt(0.0, Qt::transparent);
    streak.setColorAt(0.82, QColor(170, 205, 255, 170));
    streak.setColorAt(1.0, Qt::transparent);
    const double height = std::max(1.0, 0.1 * UiMetrics::lineHeight(font()));
    painter.fillRect(QRectF(area.left(), lamp.y() - 0.5 * height, area.width(), height), streak);
    painter.setPen(QColor(60, 74, 108));
    painter.drawRect(rect().adjusted(0, 0, -1, -1));
}
