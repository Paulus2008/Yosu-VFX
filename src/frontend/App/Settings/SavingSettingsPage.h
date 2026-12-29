#pragma once

#include <QWidget>

class QSettings;
class QSpinBox;

// Settings page "Saving". Belongs to the user: QSettings "saving/".
class SavingSettingsPage final : public QWidget {
public:
    static constexpr int DefaultMinutes = 1;

    explicit SavingSettingsPage(QWidget* parent = nullptr);

    static int loadMinutes(const QSettings& settings); // 0: no autosave
    static void saveMinutes(QSettings& settings, int minutes);

    int minutes() const;
    void setMinutes(int minutes);

private:
    QSpinBox* minutes_ = nullptr;
};
