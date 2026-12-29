#pragma once

#include "backend/Effects/Grading/ColorGrade.h"

#include <QString>
#include <QToolButton>

#include <functional>

// "Look" button of the Color page: copy / paste the grade of a clip
// (system clipboard, JSON) and saved looks (GradeLooks, one file per user).
// It does not hold the grade: it reads the current one from `current` and
// hands every new one to `apply` (the panel's single report path).
//  - A saved look has no keys: it is the grade as `shown` at the playhead.
//  - Paste sets the whole grade (values and on/off) as copied.
//  - Applying a look sets its values and switches the grade on.
class LookMenu final : public QToolButton {
public:
    using CurrentGrade = std::function<ColorGrade()>;
    using ApplyGrade = std::function<void(const ColorGrade&)>;

    LookMenu(CurrentGrade current, CurrentGrade shown, ApplyGrade apply, QWidget* parent = nullptr,
             QString looksPath = QString());

    void copyGrade();
    // False when the clipboard holds no grade.
    bool pasteGrade();
    // Saves the current values under `name` (an existing look is replaced).
    bool saveLook(const QString& name);
    bool applyLook(const QString& name);
    void removeLook(const QString& name);

    static bool clipboardHasGrade();

private:
    void rebuildMenu();
    void askAndSaveLook();

    CurrentGrade current_;
    CurrentGrade shown_;
    ApplyGrade apply_;
    QString looksPath_;
};
