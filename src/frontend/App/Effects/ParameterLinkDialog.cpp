#include "ParameterLinkDialog.h"

#include "App/Theme/UiMetrics.h"
#include "App/Workspace/ScrollPanel.h"

#include "backend/Effects/Stack/MathCurve.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

ParameterLinkDialog::ParameterLinkDialog(const QString& parameter, const ParameterLink& link, const MathNodes& nodes,
                                         QWidget* parent)
    : QDialog(parent), link_(link), expression_(new QLineEdit(link.expression, this)), node_(new QComboBox(this)),
      status_(new QLabel(this)),
      buttons_(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this)) {
    setObjectName(QStringLiteral("parameterLinkDialog"));
    setWindowTitle(tr("Expression — %1").arg(parameter));
    expression_->setObjectName(QStringLiteral("parameterLinkExpression"));
    expression_->setPlaceholderText(QStringLiteral("value + 10*sin(time)"));
    expression_->setMinimumWidth(UiMetrics::scaled(font(), 22.0));
    node_->setObjectName(QStringLiteral("parameterLinkNode"));
    node_->addItem(tr("None"), 0);
    for (const auto& [id, name] : nodes) {
        node_->addItem(name, id);
    }
    node_->setCurrentIndex(std::max(0, node_->findData(link.node)));
    status_->setObjectName(QStringLiteral("parameterLinkStatus"));
    status_->setWordWrap(true);
    auto* help = new QLabel(tr("Names: value (the parameter with its keyframes), frame, time (seconds), width, "
                               "height. A Math node gets the result and puts out f(result)."),
                            this);
    help->setWordWrap(true);
    help->setStyleSheet(QStringLiteral("color: #9aa3ad;"));
    QPushButton* remove = buttons_->addButton(tr("Remove"), QDialogButtonBox::DestructiveRole);
    remove->setObjectName(QStringLiteral("parameterLinkRemove"));
    auto* fields = new QWidget(this);
    auto* form = new QFormLayout(fields);
    form->setContentsMargins(0, 0, 0, 0);
    form->addRow(tr("Expression"), expression_);
    form->addRow(tr("Math node"), node_);
    form->addRow(status_);
    form->addRow(help);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new ScrollPanel(ScrollPanel::Kind::Panel, fields, this), 1);
    layout->addWidget(buttons_);
    connect(expression_, &QLineEdit::textChanged, this, [this] { validate(); });
    connect(remove, &QPushButton::clicked, this, [this] {
        removed_ = true;
        accept();
    });
    connect(buttons_, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject);
    validate();
}

ParameterLink ParameterLinkDialog::link() const {
    ParameterLink result{link_.valueIndex, {}, 0};
    if (!removed_) {
        result.expression = expression_->text().trimmed();
        result.node = node_->currentData().toInt();
    }
    return result;
}

void ParameterLinkDialog::validate() {
    QString error;
    ParameterLink candidate = link_;
    candidate.expression = expression_->text().trimmed();
    ParameterLinks::evaluate(candidate, 0.0F, MathFrame{}, &error);
    status_->setText(error);
    status_->setStyleSheet(QStringLiteral("color: #eb6e64;"));
    buttons_->button(QDialogButtonBox::Ok)->setEnabled(error.isEmpty());
}
