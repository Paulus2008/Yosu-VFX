#pragma once

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <cmath>
#include <vector>

// Why a script gets no answer; caught where the call came in, before anything of
// the project was changed.
struct ScriptError {
    QString text;
};

// The arguments of a call or one edit of a list, checked as they are read.
class ScriptArguments final {
    Q_DECLARE_TR_FUNCTIONS(ScriptArguments)
public:
    // `results`: of the edits before; "$0" stands for the first one.
    explicit ScriptArguments(const QJsonObject& values, const QJsonArray* results = nullptr) : values_(values), results_(results) {}

    bool has(const char* name) const { return !values_.value(QLatin1String(name)).isUndefined() && !values_.value(QLatin1String(name)).isNull(); }
    QJsonValue value(const char* name) const { return resolved(values_.value(QLatin1String(name))); }

    QString text(const char* name) const {
        const QJsonValue found = value(name);
        if (!found.isString()) {
            throw ScriptError{tr("\"%1\" must be a text.").arg(QLatin1String(name))};
        }
        return found.toString();
    }
    QString text(const char* name, const QString& otherwise) const { return has(name) ? text(name) : otherwise; }
    int whole(const char* name, int least = -MaximumFrame, int most = MaximumFrame) const { return whole(value(name), name, least, most); }
    int whole(const char* name, int least, int most, int otherwise) const { return has(name) ? whole(name, least, most) : otherwise; }
    double number(const char* name) const {
        const QJsonValue found = value(name);
        if (!found.isDouble() || !std::isfinite(found.toDouble())) {
            throw ScriptError{tr("\"%1\" must be a number.").arg(QLatin1String(name))};
        }
        return found.toDouble();
    }
    bool on(const char* name) const {
        const QJsonValue found = value(name);
        if (!found.isBool()) {
            throw ScriptError{tr("\"%1\" must be True or False.").arg(QLatin1String(name))};
        }
        return found.toBool();
    }
    bool on(const char* name, bool otherwise) const { return has(name) ? on(name) : otherwise; }
    std::vector<int> wholes(const char* name, int least = -MaximumFrame, int most = MaximumFrame) const {
        const QJsonValue found = value(name);
        if (!found.isArray()) {
            throw ScriptError{tr("\"%1\" must be a list.").arg(QLatin1String(name))};
        }
        std::vector<int> numbers;
        for (const QJsonValue& each : found.toArray()) {
            numbers.push_back(whole(resolved(each), name, least, most));
        }
        return numbers;
    }

    // Far beyond any timeline, and sums of a few of them still fit an int.
    static constexpr int MaximumFrame = 100'000'000;

private:
    QJsonValue resolved(const QJsonValue& found) const {
        if (!results_ || !found.isString() || !found.toString().startsWith(QLatin1Char('$'))) {
            return found;
        }
        bool number = false;
        const int at = found.toString().mid(1).toInt(&number);
        if (!number) {
            return found; // some other text
        }
        if (at < 0 || at >= results_->size()) {
            throw ScriptError{tr("%1: there is no such edit before this one.").arg(found.toString())};
        }
        return results_->at(at);
    }
    static int whole(const QJsonValue& found, const char* name, int least, int most) {
        const double number = found.toDouble(NAN);
        if (!std::isfinite(number) || number != std::floor(number)) {
            throw ScriptError{tr("\"%1\" must be a whole number.").arg(QLatin1String(name))};
        }
        if (number < least || number > most) {
            throw ScriptError{tr("\"%1\" must lie between %2 and %3.").arg(QLatin1String(name)).arg(least).arg(most)};
        }
        return static_cast<int>(number);
    }

    const QJsonObject& values_;
    const QJsonArray* results_;
};
