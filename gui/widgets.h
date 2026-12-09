// Custom-painted widgets: throughput graph and per-thread coverage grid.
#pragma once
#include "engine.h"
#include <QColor>
#include <QWidget>
#include <vector>

struct Palette {
    QColor bg, panel, inner, border, text, secondary, muted, accent, accentDim, error, warn, ok;
    static Palette dark();
    static Palette light();
};

class RateGraph : public QWidget {
public:
    explicit RateGraph(QWidget *parent = nullptr);
    void setPalette2(const Palette &p) { pal_ = p; update(); }
    void add(double t, double mbps);
    void markError(double t) { errors_.push_back(t); update(); }
    void markPhase(double t, const QString &label) { phases_.push_back({ t, label }); update(); }
    void clear();
    QSize sizeHint() const override { return { 520, 180 }; }
    QSize minimumSizeHint() const override { return { 240, 120 }; }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    Palette pal_ = Palette::dark();
    std::vector<QPointF> pts_;
    std::vector<double> errors_;
    std::vector<std::pair<double, QString>> phases_;
};

class ThreadGrid : public QWidget {
public:
    explicit ThreadGrid(QWidget *parent = nullptr);
    void setPalette2(const Palette &p) { pal_ = p; update(); }
    void setThreads(const std::vector<kaworu::ThreadStats> &t);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return { 240, 40 }; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override;

protected:
    void paintEvent(QPaintEvent *) override;

private:
    Palette pal_ = Palette::dark();
    std::vector<kaworu::ThreadStats> t_;
    static constexpr int cellW = 74, cellH = 38, gap = 6;
};
