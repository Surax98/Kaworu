#include "widgets.h"
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

// Dark: KGuiX's teal-on-slate palette, deepened for contrast. Light: KGuiX light theme.
Palette Palette::dark()
{
    return { QColor("#0A1114"), QColor("#101A1E"), QColor("#0C1518"), QColor("#22313A"), QColor("#DAE6E1"),
             QColor("#9AA8A6"), QColor("#6F7D7C"), QColor("#78CCAD"), QColor("#2B4A40"), QColor("#FF6B4A"),
             QColor("#F5A524"), QColor("#3DD68C") };
}

Palette Palette::light()
{
    return { QColor("#E9EDEC"), QColor("#FFFFFF"), QColor("#F4F6F6"), QColor("#C9D2D0"), QColor("#16201E"),
             QColor("#4D5A58"), QColor("#6B7674"), QColor("#117A4F"), QColor("#BFE3D3"), QColor("#C62A0C"),
             QColor("#9A5B00"), QColor("#13804F") };
}

RateGraph::RateGraph(QWidget *parent) : QWidget(parent)
{
    setAccessibleName("Throughput graph");
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void RateGraph::add(double t, double mbps)
{
    if (!pts_.empty() && t <= pts_.back().x()) return;
    pts_.emplace_back(t, mbps);
    if (pts_.size() > 3000) pts_.erase(pts_.begin(), pts_.begin() + 1000);   // keep the graph cheap on long runs
    update();
}

void RateGraph::clear()
{
    pts_.clear();
    errors_.clear();
    phases_.clear();
    update();
}

static QString niceRate(double v) { return v >= 10000 ? QString::number(v / 1000, 'f', 0) + " GB/s" : QString::number(v, 'f', 0) + " MB/s"; }

void RateGraph::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(46, 8, -8, -20);
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.85);
    p.setFont(f);

    double tmax = pts_.empty() ? 60 : std::max(60.0, pts_.back().x());
    double tmin = pts_.empty() ? 0 : pts_.front().x();
    double vmax = 1000;
    for (const auto &q : pts_) vmax = std::max(vmax, q.y());
    double step = std::pow(10, std::floor(std::log10(vmax)));   // round the scale to 1/2/5 steps
    for (double m : { 1.0, 2.0, 5.0, 10.0 }) if (vmax <= step * m) { vmax = step * m; break; }

    p.setPen(QPen(pal_.border, 1, Qt::DotLine));
    for (int i = 0; i <= 4; i++) {
        double y = r.bottom() - r.height() * i / 4;
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        p.setPen(pal_.muted);
        p.drawText(QRectF(0, y - 8, r.left() - 6, 16), Qt::AlignRight | Qt::AlignVCenter, niceRate(vmax * i / 4).replace(" MB/s", "").replace(" GB/s", "G"));
        p.setPen(QPen(pal_.border, 1, Qt::DotLine));
    }
    p.setPen(pal_.muted);
    p.drawText(QRectF(r.left(), r.bottom() + 3, r.width(), 16), Qt::AlignLeft, QString::fromStdString(kaworu::format_duration(tmin)));
    p.drawText(QRectF(r.left(), r.bottom() + 3, r.width(), 16), Qt::AlignRight, QString::fromStdString(kaworu::format_duration(tmax)));
    p.drawText(QRectF(r.left(), r.bottom() + 3, r.width(), 16), Qt::AlignHCenter, "throughput, MB/s");

    auto X = [&](double t) { return r.left() + (t - tmin) / std::max(1e-9, tmax - tmin) * r.width(); };
    auto Y = [&](double v) { return r.bottom() - v / vmax * r.height(); };
    for (const auto &[t, label] : phases_) {
        if (t < tmin) continue;   // scrolled out with the oldest samples
        p.setPen(QPen(pal_.secondary, 1, Qt::DashLine));
        p.drawLine(QPointF(X(t), r.top()), QPointF(X(t), r.bottom()));
        p.setPen(pal_.secondary);
        p.drawText(QPointF(X(t) + 3, r.top() + 10), label);
    }
    if (pts_.size() >= 2) {
        QPainterPath line, area;
        line.moveTo(X(pts_[0].x()), Y(pts_[0].y()));
        for (size_t i = 1; i < pts_.size(); i++) line.lineTo(X(pts_[i].x()), Y(pts_[i].y()));
        area = line;
        area.lineTo(X(pts_.back().x()), r.bottom());
        area.lineTo(X(pts_.front().x()), r.bottom());
        area.closeSubpath();
        QLinearGradient g(r.topLeft(), r.bottomLeft());
        QColor a = pal_.accent;
        a.setAlpha(90);
        g.setColorAt(0, a);
        a.setAlpha(0);
        g.setColorAt(1, a);
        p.fillPath(area, g);
        p.setPen(QPen(pal_.accent, 2));
        p.drawPath(line);
    } else {
        p.setPen(pal_.muted);
        p.drawText(r, Qt::AlignCenter, pts_.empty() && phases_.empty() ? "Start a test to see live throughput" : "Collecting samples…");
    }
    p.setPen(QPen(pal_.error, 2));
    for (double t : errors_) if (t >= tmin) p.drawLine(QPointF(X(t), r.top()), QPointF(X(t), r.bottom()));
}

ThreadGrid::ThreadGrid(QWidget *parent) : QWidget(parent)
{
    setAccessibleName("Per-thread coverage");
    QSizePolicy sp(QSizePolicy::Expanding, QSizePolicy::Preferred);
    sp.setHeightForWidth(true);
    setSizePolicy(sp);
}

void ThreadGrid::setThreads(const std::vector<kaworu::ThreadStats> &t)
{
    bool resize = t.size() != t_.size();
    t_ = t;
    if (resize) updateGeometry();
    update();
}

int ThreadGrid::heightForWidth(int w) const
{
    int cols = std::max(1, (w + gap) / (cellW + gap));
    int rows = std::max<int>(1, ((int)t_.size() + cols - 1) / cols);
    return rows * (cellH + gap);
}

QSize ThreadGrid::sizeHint() const { return { 8 * (cellW + gap), heightForWidth(8 * (cellW + gap)) }; }

void ThreadGrid::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 0.82);
    p.setFont(f);
    if (t_.empty()) {
        p.setPen(pal_.muted);
        p.drawText(rect(), Qt::AlignCenter, "Threads appear here while a test runs");
        return;
    }
    int cols = std::max(1, (width() + gap) / (cellW + gap));
    for (size_t i = 0; i < t_.size(); i++) {
        const auto &t = t_[i];
        QRectF c((int)(i % cols) * (cellW + gap), (int)(i / cols) * (cellH + gap), cellW, cellH);
        bool bad = t.errors > 0;
        p.setPen(QPen(bad ? pal_.error : pal_.border, bad ? 1.5 : 1));
        p.setBrush(pal_.inner);
        p.drawRoundedRect(c.adjusted(0.5, 0.5, -0.5, -0.5), 6, 6);
        double frac = t.coverage - std::floor(t.coverage);
        QRectF bar(c.left() + 6, c.bottom() - 9, (c.width() - 12), 4);
        p.setPen(Qt::NoPen);
        p.setBrush(pal_.border);
        p.drawRoundedRect(bar, 2, 2);
        p.setBrush(bad ? pal_.error : t.active ? pal_.accent : pal_.secondary);
        p.drawRoundedRect(QRectF(bar.left(), bar.top(), bar.width() * frac, bar.height()), 2, 2);
        p.setPen(pal_.text);
        p.drawText(c.adjusted(6, 3, -6, -12), Qt::AlignLeft | Qt::AlignTop, QString("T%1").arg(i));
        p.setPen(bad ? pal_.error : pal_.secondary);
        p.drawText(c.adjusted(6, 3, -6, -12), Qt::AlignRight | Qt::AlignTop,
                   bad ? QString("%1 err").arg(t.errors) : QString("%1%").arg(t.coverage * 100, 0, 'f', 0));
        if (t.cpu >= 0) {
            p.setPen(pal_.muted);
            p.drawText(c.adjusted(6, 15, -6, -9), Qt::AlignLeft | Qt::AlignTop, QString("cpu %1").arg(t.cpu));
        }
    }
}
