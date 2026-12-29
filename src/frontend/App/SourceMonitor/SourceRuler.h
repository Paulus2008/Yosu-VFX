#pragma once

#include <QWidget>

#include <functional>

// The mini timeline of the source monitor: the whole source over the width,
// In to Out highlighted, the playhead; click or drag seeks.
class SourceRuler final : public QWidget {
public:
    explicit SourceRuler(std::function<void(int frame)> seek, QWidget* parent = nullptr);

    void setRange(int frames, int in, int out);
    void setPlayhead(int frame);
    int xOf(int frame) const;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;

private:
    void seekTo(double x);

    std::function<void(int)> seek_;
    int frames_ = 0;
    int in_ = 0;
    int out_ = 0;
    int playhead_ = 0;
};
