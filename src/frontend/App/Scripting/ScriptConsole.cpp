#include "ScriptConsole.h"

#include "App/Theme/UiMetrics.h"

#include <QDir>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTextBlock>
#include <QVBoxLayout>

#include <utility>

ScriptConsole::ScriptConsole(Host host, QWidget* parent) : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("scriptConsole"));
    QFont fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    fixed.setPointSizeF(font().pointSizeF());
    const auto field = [this, &fixed](const char* name) {
        auto* edit = new QPlainTextEdit(this);
        edit->setObjectName(QLatin1String(name));
        edit->setFont(fixed);
        edit->setMinimumWidth(UiMetrics::scaled(font(), UiMetrics::RowWidth));
        return edit;
    };
    output_ = field("scriptOutput");
    output_->setReadOnly(true);
    output_->setMaximumBlockCount(MostLines);
    output_->setMinimumHeight(UiMetrics::scaled(font(), 3.0));
    input_ = field("scriptInput");
    input_->setPlaceholderText(tr("yosu.project().timeline.clips"));
    input_->setToolTip(tr("Enter runs it, Shift+Enter begins a new line, Up and Down bring back what was typed before"));
    input_->setTabChangesFocus(false);
    input_->setFixedHeight(UiMetrics::scaled(font(), 4.0));
    input_->installEventFilter(this);
    state_ = new QLabel(this);
    state_->setObjectName(QStringLiteral("scriptState"));
    state_->setWordWrap(true);

    auto* row = new QHBoxLayout;
    const auto button = [this, row](const char* name, const QString& text, const QString& tip, std::function<void()> press) {
        auto* made = new QPushButton(text, this);
        made->setObjectName(QLatin1String(name));
        made->setToolTip(tip);
        connect(made, &QPushButton::clicked, this, [act = std::move(press)] { act(); });
        row->addWidget(made);
        return made;
    };
    button("scriptRun", tr("Run"), tr("Runs what is typed above"), [this] { run(); });
    button("scriptOpen", tr("File…"), tr("Runs a script from a file"), host_.openFile);
    stop_ = button("scriptStop", tr("Stop"), tr("Ends the script at once; the variables of the console are lost"), host_.stop);
    button("scriptPython", tr("Python…"), tr("Chooses the Python that runs the scripts"), host_.choosePython);
    row->addStretch();

    auto* column = new QVBoxLayout(this);
    column->addWidget(output_, 1);
    column->addWidget(input_);
    column->addLayout(row);
    column->addWidget(state_);
}

void ScriptConsole::print(const QString& text, bool error) {
    QScrollBar* const bar = output_->verticalScrollBar();
    const bool follows = bar->value() >= bar->maximum() - 1; // not while the user reads further up
    QTextCursor end(output_->document());
    end.movePosition(QTextCursor::End);
    QTextCharFormat format;
    format.setForeground(error ? QBrush(QColor(224, 108, 90)) : palette().brush(QPalette::Text));
    end.insertText(text, format);
    if (follows) {
        bar->setValue(bar->maximum());
    }
}

void ScriptConsole::showState(bool running, const QString& python) {
    stop_->setEnabled(running);
    state_->setText(running ? tr("A script is running …") : python.isEmpty() ? tr("Python 3 was not found.") : QDir::toNativeSeparators(python).replace(QDir::separator(), QString(QDir::separator()) + QChar(0x200B))); // a long path wraps at its folders
}

void ScriptConsole::run() {
    const QString code = input_->toPlainText();
    if (code.trimmed().isEmpty()) {
        return;
    }
    if (commands_.isEmpty() || commands_.last() != code) {
        commands_.append(code);
        if (commands_.size() > MostCommands) {
            commands_.removeFirst();
        }
    }
    shown_ = commands_.size();
    input_->clear();
    print(QStringLiteral(">>> ") + QString(code).replace(QLatin1Char('\n'), QStringLiteral("\n... ")) + QLatin1Char('\n'), false);
    host_.run(code);
}

bool ScriptConsole::recall(int step) {
    const qsizetype wanted = shown_ + step;
    if (wanted < 0 || wanted > commands_.size()) {
        return false;
    }
    shown_ = wanted;
    input_->setPlainText(commands_.value(shown_));
    input_->moveCursor(QTextCursor::End);
    return true;
}

bool ScriptConsole::eventFilter(QObject* watched, QEvent* event) {
    if (watched != input_ || event->type() != QEvent::KeyPress) {
        return QWidget::eventFilter(watched, event);
    }
    const auto& key = static_cast<const QKeyEvent&>(*event);
    if ((key.key() == Qt::Key_Return || key.key() == Qt::Key_Enter) && !(key.modifiers() & Qt::ShiftModifier)) {
        run();
        return true;
    }
    // Between the lines of one command they move the cursor.
    const QTextBlock line = input_->textCursor().block();
    return (key.key() == Qt::Key_Up && !line.previous().isValid() && recall(-1)) || (key.key() == Qt::Key_Down && !line.next().isValid() && recall(1));
}
