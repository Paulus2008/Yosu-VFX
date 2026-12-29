#pragma once

#include "StagePage.h"

class QComboBox;
class QLabel;
class QPushButton;

// Tables and shot matching: a .cube file for the stage and what it expects, the whole
// grade as such a file, and the colours of another shot.
class LutPage final : public StagePage {
public:
    struct Handlers {
        std::function<void(const QString& path, int points)> exportGrade;
        std::function<void()> takeReference; // the picture at the playhead
        std::function<void()> match;         // the clip to it
    };

    explicit LutPage(QWidget* parent = nullptr);

    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }
    // What the reference shows; empty: there is none.
    void setReference(const QString& label);
    // False and *error if the file is no table.
    bool importTable(const QString& path, QString* error);

private:
    void showStage() override;
    void askForTable();
    void askForExport();

    Handlers handlers_;
    QLabel* table_ = nullptr;
    QComboBox* code_ = nullptr;
    QPushButton* remove_ = nullptr;
    QComboBox* points_ = nullptr;
    QLabel* reference_ = nullptr;
    QPushButton* match_ = nullptr;
    GradeValueRow* amount_ = nullptr;
};
