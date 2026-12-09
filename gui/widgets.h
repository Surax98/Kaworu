// Theme loading and the few custom-painted widgets QSS can't express: toggle switches, segment buttons,
// letter-spaced section titles, the memory bar, the throughput graph and the per-thread grid.
#pragma once
#include "engine.h"
#include <QCheckBox>
#include <QColor>
#include <QFrame>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QRadioButton>
#include <QWidget>
#include <functional>
#include <vector>

class QBoxLayout;
class QTableWidget;

// Design tokens of the active theme (gui/theme/theme-*.qss), shared by the stylesheet and the painted widgets.
struct Palette {
    QHash<QString, QColor> tok;
    QColor operator()(const char *name) const { return tok.value(QLatin1String(name), QColor(Qt::magenta)); }
};
const Palette &theme();
QString loadTheme(bool dark);   // sets theme() and returns the stylesheet: theme tokens substituted into theme-base.qss

void setRole(QWidget *w, const char *cls, const char *tone = nullptr);   // QSS role ("cls") and optional "tone"
void setTone(QWidget *w, const char *tone);                              // change "tone" at runtime (re-polishes)
QIcon lineIcon(const QString &name, const QColor &normal, const QColor &disabled = {}, int px = 16);   // :/icons/<name>.svg
QPixmap linePixmap(const QString &name, const QColor &c, int px);

// Section title: 11px uppercase, letter-spacing 0.08em (QSS has no letter-spacing).
class Caps : public QLabel {
public:
    explicit Caps(const QString &text, QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
protected:
    void paintEvent(QPaintEvent *) override;
private:
    QFont spaced() const;
};

// On/off switch (34×20 track, 14 px knob). A QCheckBox, so isChecked/toggled/setChecked work as before.
// row = full-width 44 px row: label left, switch right, 1 px divider above unless it is the first row.
class ToggleSwitch : public QCheckBox {
public:
    explicit ToggleSwitch(const QString &text, bool row = false, QWidget *parent = nullptr);
    void setFirstRow(bool first) { first_ = first; update(); }
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return sizeHint(); }
protected:
    void paintEvent(QPaintEvent *) override;
    bool hitButton(const QPoint &p) const override { return rect().contains(p); }
private:
    bool row_, first_ = false;
};

// One half of a two-segment control; a QRadioButton underneath.
class SegmentButton : public QRadioButton {
public:
    explicit SegmentButton(const QString &text, QWidget *parent = nullptr);
    QSize sizeHint() const override;
protected:
    void paintEvent(QPaintEvent *) override;
    bool hitButton(const QPoint &p) const override { return rect().contains(p); }
};

// Keyboard- and mouse-activatable frame (the memory-locking notice).
class ClickFrame : public QFrame {
public:
    std::function<void()> onClick;
    explicit ClickFrame(QWidget *parent = nullptr);
protected:
    void mouseReleaseEvent(QMouseEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
};

// 10 px stacked bar: test size (accent) then the rest of the available memory, on a track of total memory.
class MemoryBar : public QWidget {
public:
    explicit MemoryBar(QWidget *parent = nullptr);
    void setValues(double total, double test, double avail);
    QSize sizeHint() const override { return { 200, 10 }; }
protected:
    void paintEvent(QPaintEvent *) override;
private:
    double total_ = 0, test_ = 0, avail_ = 0;
};

// Two columns side by side, stacked when narrower than `breakpoint`.
class ResponsiveRow : public QWidget {
public:
    ResponsiveRow(QWidget *left, QWidget *right, int breakpoint, int leftStretch = 1, int rightStretch = 1);
protected:
    void resizeEvent(QResizeEvent *e) override;
private:
    QBoxLayout *box_;
    int bp_;
};

// Table look: no grid, row dividers, row hover tint, no selection or editing.
void styleTable(QTableWidget *t);

class RateGraph : public QWidget {
public:
    explicit RateGraph(QWidget *parent = nullptr);
    void add(double t, double mbps);
    void markError(double t) { errors_.push_back(t); update(); }
    void markPhase(double t, const QString &label) { phases_.push_back({ t, label }); update(); }
    void clear();
    QSize sizeHint() const override { return { 520, 210 }; }
    QSize minimumSizeHint() const override { return { 240, 150 }; }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    std::vector<QPointF> pts_;
    std::vector<double> errors_;
    std::vector<std::pair<double, QString>> phases_;
};

class ThreadGrid : public QWidget {
public:
    explicit ThreadGrid(QWidget *parent = nullptr);
    void setThreads(const std::vector<kaworu::ThreadStats> &t);
    void setIdleCount(int n);   // empty cells shown before the first run: one per CPU
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override { return { 240, cellH }; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override;

protected:
    void paintEvent(QPaintEvent *) override;
    bool event(QEvent *e) override;   // per-cell tooltip

private:
    int count() const { return t_.empty() ? idle_ : (int)t_.size(); }
    QRectF cell(int i) const;
    std::vector<kaworu::ThreadStats> t_;
    int idle_ = 0;
    static constexpr int perRow = 16, cellH = 26, gap = 5;
};
