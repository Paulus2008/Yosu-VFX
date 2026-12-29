#include "WordMatch.h"

#include <QStringList>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace WordMatch {

QString normalized(const QString& text, std::vector<int>* positions) {
    QString result;
    result.reserve(text.size());
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (c.isLetterOrNumber()) {
            result += c.toLower();
        } else if (!result.isEmpty() && result.back() != QLatin1Char(' ')) {
            result += QLatin1Char(' ');
        } else {
            continue;
        }
        if (positions) {
            positions->push_back(static_cast<int>(i));
        }
    }
    return result.trimmed();
}

QString initialsOf(const QString& normalizedName) {
    QString result;
    for (const QString& word : normalizedName.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        result += word.front();
    }
    return result;
}

qsizetype wordStart(const QString& text, const QString& word, bool* whole) {
    for (qsizetype at = text.indexOf(word); at >= 0; at = text.indexOf(word, at + 1)) {
        if (at == 0 || text[at - 1] == QLatin1Char(' ')) {
            const qsizetype end = at + word.size();
            *whole = end == text.size() || text[end] == QLatin1Char(' ');
            return at;
        }
    }
    return -1;
}

int lettersInOrder(const QString& text, const QString& word) {
    qsizetype at = -1;
    int points = 0;
    for (const QChar c : word) {
        const qsizetype next = text.indexOf(c, at + 1);
        if (next < 0) {
            return -1;
        }
        const bool start = next == 0 || text[next - 1] == QLatin1Char(' ');
        points += start ? 3 : next == at + 1 ? 2 : 0;
        at = next;
    }
    return points * 100 / static_cast<int>(3 * word.size());
}

int typos(const QString& a, const QString& b, int most) {
    if (std::abs(a.size() - b.size()) > most) {
        return most + 1;
    }
    const auto width = static_cast<std::size_t>(b.size()) + 1;
    std::vector<int> before(width);
    std::vector<int> last(width);
    std::vector<int> row(width);
    for (std::size_t j = 0; j < width; ++j) {
        last[j] = static_cast<int>(j);
    }
    for (qsizetype i = 1; i <= a.size(); ++i) {
        row[0] = static_cast<int>(i);
        for (qsizetype j = 1; j <= b.size(); ++j) {
            const auto at = static_cast<std::size_t>(j);
            const bool same = a[i - 1] == b[j - 1];
            row[at] = std::min({last[at] + 1, row[at - 1] + 1, last[at - 1] + (same ? 0 : 1)});
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) {
                row[at] = std::min(row[at], before[at - 2] + 1);
            }
        }
        std::swap(before, last);
        std::swap(last, row);
    }
    return std::min(last[width - 1], most + 1);
}

} // namespace WordMatch
