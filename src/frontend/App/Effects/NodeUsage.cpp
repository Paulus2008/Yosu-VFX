#include "NodeUsage.h"

#include <QSettings>
#include <QVariantMap>

namespace NodeUsage {

namespace {
const QString Key = QStringLiteral("effects/nodeUsage");
}

NodeSearch::Usage load() {
    NodeSearch::Usage usage;
    const QVariantMap stored = QSettings().value(Key).toMap();
    for (auto entry = stored.constBegin(); entry != stored.constEnd(); ++entry) {
        usage.insert(entry.key(), entry.value().toInt());
    }
    return usage;
}

void count(const QString& effectId) {
    QSettings settings;
    QVariantMap stored = settings.value(Key).toMap();
    stored.insert(effectId, stored.value(effectId).toInt() + 1);
    settings.setValue(Key, stored);
}

} // namespace NodeUsage
