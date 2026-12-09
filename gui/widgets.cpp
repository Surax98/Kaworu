#include "widgets.h"
#include <QApplication>
#include <QBoxLayout>
#include <QFile>
#include <QHeaderView>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QSvgRenderer>
#include <QTableWidget>
#include <QToolTip>
#include <algorithm>
#include <cmath>

// ---------------------------------------------------------------- theme
static Palette g_theme;
const Palette &theme() { return g_theme; }

static QString readResource(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}

QString loadTheme(bool dark)
{
    QString own = readResource(dark ? ":/theme/theme-dark.qss" : ":/theme/theme-light.qss");
    static const QRegularExpression def(R"(^\s*@([A-Za-z][A-Za-z0-9]*)\s*:\s*(#[0-9A-Fa-f]{6})\s*;\s*$)",
                                        QRegularExpression::MultilineOption);
    g_theme.tok.clear();
    for (auto it = def.globalMatch(own); it.hasNext();) {
        auto m = it.next();
        g_theme.tok.insert(m.captured(1), QColor(m.captured(2)));
    }
    own.remove(def);
    QString qss = readResource(":/theme/theme-base.qss") + "\n" + own;
    static const QRegularExpression comment(R"(/\*.*?\*/)", QRegularExpression::DotMatchesEverythingOption);
    qss.remove(comment);   // comments mention "@token"
    static const QRegularExpression use(R"(@([A-Za-z][A-Za-z0-9]*))");
    QString out;
    qsizetype last = 0;
    for (auto it = use.globalMatch(qss); it.hasNext();) {
        auto m = it.next();
        out += qss.mid(last, m.capturedStart() - last);
        auto c = g_theme.tok.constFind(m.captured(1));
        out += c != g_theme.tok.constEnd() ? c->name() : m.captured(0);
        if (c == g_theme.tok.constEnd()) qWarning("theme: unknown token %s", qPrintable(m.captured(0)));
        last = m.capturedEnd();
    }
    return out + qss.mid(last);
}

void setRole(QWidget *w, const char *cls, const char *tone)
{
    w->setProperty("cls", cls);
    if (tone) w->setProperty("tone", tone);
}

void setTone(QWidget *w, const char *tone)
{
    if (w->property("tone").toString() == QLatin1String(tone)) return;
    w->setProperty("tone", tone);
    w->style()->unpolish(w);
    w->style()->polish(w);
}

QPixmap linePixmap(const QString &name, const QColor &c, int px)
{
    QString svg = readResource(":/icons/" + name + ".svg");
    svg.replace("currentColor", c.name());
    QSvgRenderer r(svg.toUtf8());
    const qreal dpr = qApp->devicePixelRatio();
    QPixmap pm(QSize(px, px) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    r.render(&p, QRectF(0, 0, px, px));
    return pm;
}

QIcon lineIcon(const QString &name, const QColor &normal, const QColor &disabled, int px)
{
    QIcon i;
    i.addPixmap(linePixmap(name, normal, px), QIcon::Normal);
    i.addPixmap(linePixmap(name, disabled.isValid() ? disabled : theme()("disabledText"), px), QIcon::Disabled);
    return i;
}

// ---------------------------------------------------------------- Caps
Caps::Caps(const QString &text, QWidget *parent) : QLabel(text.toUpper(), parent) { setRole(this, "title"); }

QFont Caps::spaced() const
{
    QFont f = font();
    f.setLetterSpacing(QFont::PercentageSpacing, 108);
    return f;
}

QSize Caps::sizeHint() const
{
    QFontMetrics fm(spaced());
    return { fm.horizontalAdvance(text()) + 2, fm.height() };
}

void Caps::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setFont(spaced());
    p.setPen(palette().color(foregroundRole()));
    p.drawText(rect(), int(alignment() | Qt::AlignVCenter), text());
}

// ---------------------------------------------------------------- ToggleSwitch
ToggleSwitch::ToggleSwitch(const QString &text, bool row, QWidget *parent) : QCheckBox(text, parent), row_(row)
{
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(row ? QSizePolicy::Expanding : QSizePolicy::Preferred, QSizePolicy::Fixed);
    setAccessibleName(text);
}

QSize ToggleSwitch::sizeHint() const
{
    const int tw = text().isEmpty() ? 0 : fontMetrics().horizontalAdvance(text()) + 12;
    return { 34 + tw + 6, row_ ? 44 : std::max(26, fontMetrics().height() + 6) };
}

void ToggleSwitch::paintEvent(QPaintEvent *)
{
    const Palette &t = theme();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (row_ && !first_) p.fillRect(QRect(0, 0, width(), 1), t("divider"));
    const QRectF track = row_ ? QRectF(width() - 37, (height() - 20) / 2.0, 34, 20) : QRectF(3, (height() - 20) / 2.0, 34, 20);
    const bool on = isChecked(), en = isEnabled();
    QColor tr = on ? t("accent") : t("switchOff"), knob = on ? t("onAccent") : t("muted");
    if (!en) { tr.setAlphaF(0.4); knob.setAlphaF(0.5); }
    p.setPen(Qt::NoPen);
    p.setBrush(tr);
    p.drawRoundedRect(track, 10, 10);
    p.setBrush(knob);
    p.drawEllipse(QRectF(track.left() + 3 + (on ? 14 : 0), track.top() + 3, 14, 14));
    if (hasFocus()) {
        p.setPen(QPen(t("accent"), 2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(track.adjusted(-2.5, -2.5, 2.5, 2.5), 12.5, 12.5);
    }
    p.setPen(en ? palette().color(foregroundRole()) : t("disabledText"));
    const QRect tr2 = row_ ? QRect(0, 0, width() - 50, height()) : QRect(int(track.right()) + 10, 0, width(), height());
    p.drawText(tr2, Qt::AlignLeft | Qt::AlignVCenter, text());
}

// ---------------------------------------------------------------- SegmentButton
SegmentButton::SegmentButton(const QString &text, QWidget *parent) : QRadioButton(text, parent)
{
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QSize SegmentButton::sizeHint() const { return { fontMetrics().horizontalAdvance(text()) + 32, 34 }; }

void SegmentButton::paintEvent(QPaintEvent *)
{
    const Palette &t = theme();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
    if (isChecked()) {
        p.setPen(Qt::NoPen);
        p.setBrush(t("selected"));
        p.drawRoundedRect(r, 8, 8);
    }
    if (hasFocus()) {
        p.setPen(QPen(t("accent"), 2));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r, 8, 8);
    }
    p.setPen(!isEnabled() ? t("disabledText") : isChecked() ? t("text") : t("secondary2"));
    p.drawText(rect(), Qt::AlignCenter, text());
}

// ---------------------------------------------------------------- ClickFrame
ClickFrame::ClickFrame(QWidget *parent) : QFrame(parent)
{
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
}

void ClickFrame::mouseReleaseEvent(QMouseEvent *e)
{
    if (rect().contains(e->position().toPoint()) && onClick) onClick();
}

void ClickFrame::keyPressEvent(QKeyEvent *e)
{
    if ((e->key() == Qt::Key_Space || e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) && onClick) onClick();
    else QFrame::keyPressEvent(e);
}

// ---------------------------------------------------------------- MemoryBar
MemoryBar::MemoryBar(QWidget *parent) : QWidget(parent)
{
    setFixedHeight(10);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName("Test size and available memory");
}

void MemoryBar::setValues(double total, double test, double avail)
{
    if (total == total_ && test == test_ && avail == avail_) return;
    total_ = total, test_ = test, avail_ = avail;
    update();
}

void MemoryBar::paintEvent(QPaintEvent *)
{
    const Palette &t = theme();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(rect()), 5, 5);
    p.setClipPath(clip);
    p.fillRect(rect(), t("track"));
    if (total_ <= 0) return;
    const double w = width(), test = std::clamp(test_ / total_, 0.0, 1.0), avail = std::clamp(avail_ / total_, 0.0, 1.0);
    p.fillRect(QRectF(0, 0, w * test, height()), t("accent"));
    if (avail > test) p.fillRect(QRectF(w * test, 0, w * (avail - test), height()), t("accentMuted"));
}

// ---------------------------------------------------------------- ResponsiveRow
ResponsiveRow::ResponsiveRow(QWidget *left, QWidget *right, int breakpoint, int leftStretch, int rightStretch)
    : box_(new QBoxLayout(QBoxLayout::LeftToRight, this)), bp_(breakpoint)
{
    box_->setContentsMargins(0, 0, 0, 0);
    box_->setSpacing(16);
    box_->addWidget(left, leftStretch, Qt::AlignTop);
    box_->addWidget(right, rightStretch, Qt::AlignTop);
}

void ResponsiveRow::resizeEvent(QResizeEvent *e)
{
    const auto dir = width() < bp_ ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight;
    if (box_->direction() != dir) box_->setDirection(dir);
    QWidget::resizeEvent(e);
}

// ---------------------------------------------------------------- tables
namespace {
class RowHover : public QStyledItemDelegate {
public:
    explicit RowHover(QTableWidget *t) : QStyledItemDelegate(t), t_(t)
    {
        t->viewport()->installEventFilter(this);
    }
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override
    {
        if (i.row() == row_) p->fillRect(o.rect, theme()("hover"));
        QStyledItemDelegate::paint(p, o, i);
    }
    bool eventFilter(QObject *, QEvent *e) override
    {
        int r = row_;
        if (e->type() == QEvent::MouseMove) r = t_->rowAt(static_cast<QMouseEvent *>(e)->position().toPoint().y());
        else if (e->type() == QEvent::Leave) r = -1;
        if (r != row_) { row_ = r; t_->viewport()->update(); }
        return false;
    }
private:
    QTableWidget *t_;
    int row_ = -1;
};
}   // namespace

void styleTable(QTableWidget *t)
{
    t->setItemDelegate(new RowHover(t));
    t->setMouseTracking(true);
    t->viewport()->setMouseTracking(true);
    t->verticalHeader()->hide();
    t->verticalHeader()->setDefaultSectionSize(38);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionMode(QAbstractItemView::NoSelection);
    t->setFocusPolicy(Qt::TabFocus);   // keyboard users can still reach and scroll it
    t->setShowGrid(false);
    t->setWordWrap(false);
    t->horizontalHeader()->setStretchLastSection(true);
    t->horizontalHeader()->setHighlightSections(false);
    t->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    t->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
}

// ---------------------------------------------------------------- RateGraph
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

static QString niceRate(double v) { return QString::number(v, 'f', 0); }

void RateGraph::paintEvent(QPaintEvent *)
{
    const Palette &t = theme();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QFont mono("JetBrains Mono");
    mono.setPixelSize(11);
    p.setFont(mono);
    const QRectF r = QRectF(rect()).adjusted(46, 7, -2, -24);

    double tmax = pts_.empty() ? 60 : std::max(60.0, pts_.back().x());
    double tmin = pts_.empty() ? 0 : pts_.front().x();
    double vmax = 1000;
    for (const auto &q : pts_) vmax = std::max(vmax, q.y());
    double step = std::pow(10, std::floor(std::log10(vmax)));   // round the scale to 1/2/5 steps
    for (double m : { 1.0, 2.0, 5.0, 10.0 }) if (vmax <= step * m) { vmax = step * m; break; }

    for (int i = 0; i <= 4; i++) {
        const double y = std::round(r.bottom() - r.height() * i / 4) + 0.5;
        QPen grid(i ? t("panelBorder") : t("innerBorder"), 1, i ? Qt::DashLine : Qt::SolidLine);
        p.setPen(grid);
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        p.setPen(t("dim"));
        p.drawText(QRectF(0, y - 8, r.left() - 12, 16), Qt::AlignRight | Qt::AlignVCenter, niceRate(vmax * i / 4));
    }
    p.setPen(t("dim"));
    p.drawText(QRectF(r.left(), r.bottom() + 8, r.width(), 16), Qt::AlignLeft, QString::fromStdString(kaworu::format_duration(tmin)));
    p.drawText(QRectF(r.left(), r.bottom() + 8, r.width(), 16), Qt::AlignRight, QString::fromStdString(kaworu::format_duration(tmax)));

    auto X = [&](double v) { return r.left() + (v - tmin) / std::max(1e-9, tmax - tmin) * r.width(); };
    auto Y = [&](double v) { return r.bottom() - v / vmax * r.height(); };
    for (const auto &[pt, label] : phases_) {
        if (pt < tmin) continue;   // scrolled out with the oldest samples
        p.setPen(QPen(t("muted"), 1, Qt::DashLine));
        p.drawLine(QPointF(X(pt), r.top()), QPointF(X(pt), r.bottom()));
        p.setPen(t("muted"));
        p.drawText(QPointF(X(pt) + 4, r.top() + 11), label);
    }
    if (pts_.size() >= 2) {
        QPainterPath line;
        line.moveTo(X(pts_[0].x()), Y(pts_[0].y()));
        for (size_t i = 1; i < pts_.size(); i++) line.lineTo(X(pts_[i].x()), Y(pts_[i].y()));
        p.setPen(QPen(t("accent"), 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(Qt::NoBrush);
        p.drawPath(line);
    } else {   // centred pill
        QFont f = font();
        f.setPixelSize(13);
        p.setFont(f);
        const QString msg = pts_.empty() && phases_.empty() ? "Start a test to see live throughput" : "Collecting samples…";
        const QFontMetricsF fm(f);
        QRectF pill(0, 0, fm.horizontalAdvance(msg) + 26, 30);
        pill.moveCenter(r.center());
        p.setPen(QPen(t("pillBorder"), 1));
        p.setBrush(t("panel"));
        p.drawRoundedRect(pill, 15, 15);
        p.setPen(t("secondary2"));
        p.drawText(pill, Qt::AlignCenter, msg);
    }
    p.setPen(QPen(t("error"), 2));
    for (double e : errors_) if (e >= tmin) p.drawLine(QPointF(X(e), r.top()), QPointF(X(e), r.bottom()));
}

// ---------------------------------------------------------------- ThreadGrid
ThreadGrid::ThreadGrid(QWidget *parent) : QWidget(parent)
{
    setAccessibleName("Per-thread coverage");
    QSizePolicy sp(QSizePolicy::Expanding, QSizePolicy::Preferred);
    sp.setHeightForWidth(true);
    setSizePolicy(sp);
}

void ThreadGrid::setThreads(const std::vector<kaworu::ThreadStats> &t)
{
    const int before = count();
    t_ = t;
    if (count() != before) updateGeometry();
    update();
}

void ThreadGrid::setIdleCount(int n)
{
    if (n == idle_) return;
    const int before = count();
    idle_ = n;
    if (count() != before) updateGeometry();
    update();
}

int ThreadGrid::heightForWidth(int) const
{
    const int rows = std::max(1, (count() + perRow - 1) / perRow);
    return rows * cellH + (rows - 1) * gap;
}

QSize ThreadGrid::sizeHint() const { return { 600, heightForWidth(600) }; }

QRectF ThreadGrid::cell(int i) const
{
    const double w = (width() - (perRow - 1) * gap) / double(perRow);
    return { (i % perRow) * (w + gap), double((i / perRow) * (cellH + gap)), w, double(cellH) };
}

void ThreadGrid::paintEvent(QPaintEvent *)
{
    const Palette &t = theme();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    for (int i = 0; i < count(); i++) {
        const QRectF c = cell(i).adjusted(0.5, 0.5, -0.5, -0.5);
        const bool has = !t_.empty(), bad = has && t_[i].errors > 0, active = has && t_[i].active;
        p.setPen(QPen(bad ? t("errorBorder") : active ? t("cellActiveBorder") : t("panelBorder"), 1));
        p.setBrush(bad ? t("errorTint") : active ? t("cellActive") : t("inner"));
        p.drawRoundedRect(c, 6, 6);
        if (has && t_[i].coverage > 0) {   // progress through the current pass, as a hairline at the bottom
            const double frac = t_[i].coverage - std::floor(t_[i].coverage);
            p.setPen(Qt::NoPen);
            p.setBrush(bad ? t("error") : t("accent"));
            p.drawRoundedRect(QRectF(c.left() + 4, c.bottom() - 5, (c.width() - 8) * frac, 2), 1, 1);
        }
    }
}

bool ThreadGrid::event(QEvent *e)
{
    if (e->type() != QEvent::ToolTip) return QWidget::event(e);
    auto *h = static_cast<QHelpEvent *>(e);
    for (int i = 0; i < count(); i++) {
        if (!cell(i).contains(h->pos())) continue;
        QString tip;
        if (t_.empty()) tip = QString("CPU %1").arg(i);
        else {
            const auto &s = t_[(size_t)i];
            tip = (s.cpu >= 0 ? QString("CPU %1 · thread %2").arg(s.cpu).arg(i) : QString("Thread %1 (not pinned)").arg(i)) +
                  QString("\n%1 % coverage · %2 error(s)").arg(s.coverage * 100, 0, 'f', 0).arg(s.errors);
        }
        QToolTip::showText(h->globalPos(), tip, this, cell(i).toRect());
        return true;
    }
    QToolTip::hideText();
    e->ignore();
    return true;
}
