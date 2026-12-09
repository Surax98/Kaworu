#include "mainwindow.h"
#include "sysinfo.h"
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>
#include <QTime>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <cmath>
#include <functional>
#include <map>
#include <unistd.h>

using namespace kaworu;

namespace {
QString qs(const std::string &s) { return QString::fromStdString(s); }
QString dur(double s) { return qs(format_duration(s)); }
QString mb(double v) { return QLocale().toString(v, 'f', 0) + " MB"; }

// Drops tooltips when "Show Tool Tips" is off (KGuiX option).
class TipFilter : public QObject {
public:
    bool on = true;
    bool eventFilter(QObject *o, QEvent *e) override { return !on && e->type() == QEvent::ToolTip ? true : QObject::eventFilter(o, e); }
};
TipFilter *tipFilter()
{
    static TipFilter *f = [] {
        auto *t = new TipFilter;
        qApp->installEventFilter(t);
        return t;
    }();
    return f;
}

QIcon dot(const QColor &c)   // status dot for combo items and page checkboxes
{
    const qreal dpr = qApp->devicePixelRatio();
    QPixmap pm(QSize(12, 12) * dpr);
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawEllipse(QRectF(2, 2, 8, 8));
    return QIcon(pm);
}

QLabel *label(const QString &t, const char *cls = nullptr)
{
    auto *l = new QLabel(t);
    if (cls) setRole(l, cls);
    return l;
}

QFrame *marker(const char *cls, const char *tone, int size = 8)   // dot / swatch
{
    auto *f = new QFrame;
    f->setFixedSize(size, size);
    setRole(f, cls, tone);
    return f;
}

QHBoxLayout *legendItem(const char *cls, const char *tone, const QString &text)
{
    auto *h = new QHBoxLayout;
    h->setSpacing(6);
    h->addWidget(marker(cls, tone));
    h->addWidget(label(text, "note"));
    return h;
}

QFont mono(int px = 13)
{
    QFont f("JetBrains Mono");
    f.setPixelSize(px);
    return f;
}

QSpinBox *spin(int lo, int hi, const QString &suffix = {})
{
    auto *s = new QSpinBox;
    s->setRange(lo, hi);
    s->setSuffix(suffix);
    s->setAccelerated(true);
    s->setKeyboardTracking(false);   // apply on Enter/focus-out like KGuiX's delayed binding
    s->setButtonSymbols(QAbstractSpinBox::NoButtons);   // KGuiX numeric text boxes; wheel and arrow keys still step
    if (auto *e = s->findChild<QLineEdit *>()) e->setTextMargins(11, 0, 11, 0);   // QSS padding doesn't reach a spin box's edit field
    return s;
}

QWidget *scrollPage(QWidget *content)   // a tab page that scrolls vertically when the window is short
{
    auto *sc = new QScrollArea;
    sc->setWidget(content);
    sc->setWidgetResizable(true);
    sc->setFrameShape(QFrame::NoFrame);
    sc->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    return sc;
}

QWidget *column(std::initializer_list<QWidget *> cards, int minWidth = 0)
{
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(16);
    for (QWidget *c : cards) v->addWidget(c);
    v->addStretch();
    if (minWidth) w->setMinimumWidth(minWidth);
    return w;
}

void fitTable(QTableWidget *t, int maxRows)   // tall enough for its rows (up to maxRows), then it scrolls
{
    const int rows = std::min(std::max(1, t->rowCount()), maxRows);
    t->setFixedHeight(t->horizontalHeader()->sizeHint().height() + rows * t->verticalHeader()->defaultSectionSize() + 4);
}

QString logHtml(const QString &time, const QString &kind, const QString &text)
{
    const Palette &t = theme();
    const QColor c = kind == "error" ? t("error") : kind == "warn" ? t("warn") : kind == "ok" ? t("ok") : t("secondary");
    return QString("<span style='color:%1'>%2</span>&nbsp;&nbsp;<span style='color:%3'>%4</span>")
        .arg(t("dim").name(), time, c.name(), text.toHtmlEscaped());
}

const char *cacheTips[] = {
    "[Disabled] Non-temporal stores and every line flushed before it is read back:\nreads and writes go to DRAM. Slowest; won't pick up cache instability.",
    "[Write-combine] Non-temporal (write-combining) stores, normal reads.\nCould pick up cache related write errors.",
    "[Default] Normal stores; each block is flushed from the cache before it is verified.\nFast; could pick up cache related read/write errors.",
    "[Enabled] Cache used without restriction.\nFastest; most likely to pick up cache related errors.",
};
}   // namespace

QFrame *MainWindow::card(const QString &title, QLayout *body, QWidget *right, QWidget *badge)
{
    auto *f = new QFrame;
    setRole(f, "card");
    auto *v = new QVBoxLayout(f);
    v->setContentsMargins(20, 18, 20, 20);
    v->setSpacing(14);
    if (!title.isEmpty()) {
        auto *h = new QHBoxLayout;
        h->setSpacing(8);
        h->addWidget(new Caps(title));
        if (badge) h->addWidget(badge);
        h->addStretch();
        if (right) h->addWidget(right);
        v->addLayout(h);
    }
    v->addLayout(body);
    return f;
}

void MainWindow::bindIcon(QAbstractButton *b, const QString &name, const char *token, const char *disabledToken, int px)
{
    themeHooks_.push_back([=] { b->setIcon(lineIcon(name, theme()(token), theme()(disabledToken), px)); });
    b->setIconSize(QSize(px, px));
}

void MainWindow::bindPixmap(QLabel *l, const QString &name, const char *token, int px)
{
    themeHooks_.push_back([=] { l->setPixmap(linePixmap(name, theme()(token), px)); });
    l->setFixedSize(px, px);
}

MainWindow::MainWindow()
{
    setWindowTitle("Kaworu");
    setWindowIcon(QIcon(":/icons/ram.svg"));
    if (!s_.load()) QMessageBox::warning(this, "Kaworu", "Can't read " + qs(Settings::default_path()) + ", using defaults.");
    if (s_.log_history) {
        InstanceLock probe;   // a running CLI test isn't a crash
        if (probe.acquire(nullptr)) hist_.mark_crash();
    }
    loadTheme(s_.dark_theme);   // tokens for widgets built below; applyTheme() installs the stylesheet

    auto *root = new QWidget;
    root->setObjectName("root");
    auto *rv = new QVBoxLayout(root);
    rv->setContentsMargins(24, 18, 24, 24);
    rv->setSpacing(16);

    tabs_ = new QTabWidget;
    tabs_->addTab(buildTestTab(), "Testing");
    tabs_->addTab(buildAdvancedTab(), "Advanced");
    tabs_->addTab(buildSystemTab(), "System");
    tabs_->addTab(buildHistoryTab(), "History");
    tabs_->tabBar()->hide();   // the header's segmented bar (nav_) drives it
    rv->addWidget(buildHeader());
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int i) {
        nav_->setCurrentIndex(i);
        if (QWidget *f = focusWidget(); f && f != nav_) f->clearFocus();   // KGuiX ClearFocusOnTabChange
        if (i == 3) reloadHistory();
    });
    rv->addWidget(tabs_, 1);
    setCentralWidget(root);
    resize(1280, 900);

    settingsToUi();
    setWindowFlag(Qt::WindowStaysOnTopHint, s_.topmost);
    applyTheme();
    if (s_.save_window_pos && !s_.window_geometry.empty())
        restoreGeometry(QByteArray::fromBase64(QByteArray::fromStdString(s_.window_geometry)));

    saveTimer_.setSingleShot(true);
    saveTimer_.setInterval(300);
    connect(&saveTimer_, &QTimer::timeout, this, [this] {
        if (!s_.save()) log("warn", "can't write " + qs(Settings::default_path()));
    });
    connect(&poll_, &QTimer::timeout, this, &MainWindow::tick);
    poll_.start((int)s_.poll_ms);
    connect(&slowTimer_, &QTimer::timeout, this, [this] {
        refreshSensors();
        Pages::get().refresh();
        refreshPageStatus();
    });
    slowTimer_.start(2000);
    refreshSensors();
    updateIdle();
    reloadHistory();
    log("info", "Kaworu ready · " + QString::number(sysconf(_SC_NPROCESSORS_ONLN)) + " CPUs");
}

MainWindow::~MainWindow()
{
    eng_.stop();
    eng_.wait();
}

// ---------------------------------------------------------------- header
QWidget *MainWindow::buildHeader()
{
    auto *w = new QWidget;
    auto *g = new QGridLayout(w);
    g->setContentsMargins(0, 0, 0, 0);
    g->setHorizontalSpacing(14);

    auto *brand = new QHBoxLayout;
    brand->setSpacing(12);
    auto *logo = new QFrame;
    setRole(logo, "logo");
    logo->setFixedSize(38, 38);
    auto *ll = new QHBoxLayout(logo);
    ll->setContentsMargins(0, 0, 0, 0);
    auto *logoIcon = new QLabel;
    bindPixmap(logoIcon, "ram", "accent", 20);
    ll->addWidget(logoIcon, 0, Qt::AlignCenter);
    brand->addWidget(logo);
    auto *names = new QVBoxLayout;
    names->setSpacing(1);
    auto *title = new Caps("Kaworu");
    setRole(title, "appTitle");
    names->addWidget(title);
    names->addWidget(label("RAM stability test · v" KAWORU_VERSION, "appSub"));
    brand->addLayout(names);
    g->addLayout(brand, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);

    auto *navFrame = new QFrame;
    setRole(navFrame, "nav");
    auto *nl = new QHBoxLayout(navFrame);
    nl->setContentsMargins(4, 4, 4, 4);
    nav_ = new QTabBar;
    nav_->setDrawBase(false);
    nav_->setExpanding(false);
    nav_->setDocumentMode(true);
    nav_->setUsesScrollButtons(false);
    nav_->setAccessibleName("Sections");
    for (int i = 0; i < tabs_->count(); i++) nav_->addTab(tabs_->tabText(i));
    connect(nav_, &QTabBar::currentChanged, tabs_, &QTabWidget::setCurrentIndex);
    nl->addWidget(nav_);
    g->addWidget(navFrame, 0, 1, Qt::AlignCenter);

    auto *right = new QHBoxLayout;
    right->setSpacing(8);
    auto *pill = new QFrame;
    setRole(pill, "pill");
    pill->setFixedHeight(38);
    auto *pl = new QHBoxLayout(pill);
    pl->setContentsMargins(14, 0, 16, 0);
    pl->setSpacing(8);
    pillDot_ = marker("dot", "idle");
    pl->addWidget(pillDot_);
    pill_ = new QLabel("Ready");
    pill_->setAccessibleName("Test status");
    pl->addWidget(pill_);
    right->addWidget(pill);
    themeBtn_ = new QToolButton;
    setRole(themeBtn_, "iconBtn");
    themeBtn_->setFixedSize(38, 38);
    themeHooks_.push_back([this] {
        const QString tip = s_.dark_theme ? "Switch to light theme" : "Switch to dark theme";
        themeBtn_->setIcon(lineIcon(s_.dark_theme ? "sun" : "moon", theme()("secondary"), theme()("disabledText"), 16));
        themeBtn_->setToolTip(tip);
        themeBtn_->setAccessibleName(tip);
    });
    connect(themeBtn_, &QToolButton::clicked, this, [this] { darkCheck_->toggle(); });
    right->addWidget(themeBtn_);
    g->addLayout(right, 0, 2, Qt::AlignRight | Qt::AlignVCenter);
    g->setColumnStretch(0, 1);
    g->setColumnStretch(2, 1);
    return w;
}

// ---------------------------------------------------------------- Testing tab
QWidget *MainWindow::buildTestTab()
{
    QFrame *memCard, *setCard, *pageCard;
    {
        auto *v = new QVBoxLayout;
        v->setSpacing(14);
        auto *top = new QHBoxLayout;
        top->setSpacing(10);
        memTotal_ = label("-", "bigmem");
        memTotal_->setAccessibleName("Physical memory, MB");
        top->addWidget(memTotal_, 0, Qt::AlignBaseline);
        top->addWidget(label("MB", "unit"), 0, Qt::AlignBaseline);
        top->addStretch();
        top->addWidget(label("Physical memory", "caption"), 0, Qt::AlignBaseline);
        v->addLayout(top);
        memBar_ = new MemoryBar;
        v->addWidget(memBar_);
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(12);
        g->setVerticalSpacing(12);
        auto stat = [&](int r, int c, const QString &name, const char *swatch, QLabel *&val, QLabel **pc) {
            auto *box = new QVBoxLayout;
            box->setSpacing(3);
            auto *n = new QHBoxLayout;
            n->setSpacing(6);
            if (swatch) n->addWidget(marker("swatch", swatch));
            n->addWidget(label(name, "caption"));
            n->addStretch();
            box->addLayout(n);
            auto *vl = new QHBoxLayout;
            vl->setSpacing(8);
            val = label("-", "value");
            val->setAccessibleName(name);
            vl->addWidget(val);
            if (pc) vl->addWidget(*pc = label("", "pct"));
            vl->addStretch();
            box->addLayout(vl);
            g->addLayout(box, r, c);
        };
        stat(0, 0, "Available", "accentMuted", memFree_, &memFreePct_);
        stat(0, 1, "Test size", "accent", memTest_, &memTestPct_);
        stat(1, 0, "Per thread", nullptr, memThread_, nullptr);
        g->setColumnStretch(0, 1);
        g->setColumnStretch(1, 1);
        v->addLayout(g);
        lockNotice_ = new ClickFrame;
        setRole(lockNotice_, "notice");
        lockNotice_->setAccessibleName("Memory locking unavailable: open System, Privileges");
        lockNotice_->setToolTip("Show System → Privileges");
        lockNotice_->onClick = [this] { tabs_->setCurrentIndex(2); };
        auto *nl = new QHBoxLayout(lockNotice_);
        nl->setContentsMargins(12, 9, 12, 9);
        nl->setSpacing(8);
        auto *warnIcon = new QLabel;
        bindPixmap(warnIcon, "warning", "notice", 14);
        nl->addWidget(warnIcon, 0, Qt::AlignVCenter);
        lockNote_ = new QLabel("Memory locking unavailable: see System → Privileges");
        lockNote_->setWordWrap(true);
        nl->addWidget(lockNote_, 1);
        v->addWidget(lockNotice_);
        memCard = card("Memory", v);
    }
    {
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(12);
        g->setVerticalSpacing(10);
        g->setColumnMinimumWidth(0, 150);
        g->setColumnStretch(1, 1);
        const MemInfo mi = read_meminfo();
        sizeSpin_ = spin(1, (int)std::max<uint64_t>(1, mi.total_kb >> 10), " MB");
        sizeSpin_->setToolTip("Total memory tested across CPU threads.\nTest 95-98% of free memory for best results.");
        autoCheck_ = new ToggleSwitch("Auto");
        autoCheck_->setToolTip("Calculate the test size as a percentage of available memory,\nrounded evenly across CPU threads.");
        pctSpin_ = spin(1, 99, " %");
        pctSpin_->setToolTip(autoCheck_->toolTip());
        pctSpin_->setAccessibleName("Auto test size percent");
        threadsSpin_ = spin(1, (int)sysconf(_SC_NPROCESSORS_ONLN));
        threadsSpin_->setToolTip("Worker threads, pinned one per physical core first, then SMT siblings.\nAt least one thread per core for best results.");
        covCheck_ = new ToggleSwitch("Max coverage");
        covCheck_->setToolTip("Stop the test at this memory coverage.");
        covSpin_ = spin(1, 1000000, " %");
        covSpin_->setSingleStep(100);
        covSpin_->setAccessibleName("Max coverage percent");
        durCheck_ = new ToggleSwitch("Max duration");
        durCheck_->setToolTip("Stop the test after this many minutes.");
        durSpin_ = spin(1, 1000000, " min");
        durSpin_->setAccessibleName("Max duration minutes");
        auto indented = [](const QString &t, QWidget *buddy) {   // lines up with the labels of the switches
            auto *l = label(t, "label");
            l->setIndent(47);
            l->setBuddy(buddy);
            return l;
        };
        g->addWidget(indented("Test size", sizeSpin_), 0, 0);
        g->addWidget(sizeSpin_, 0, 1);
        g->addWidget(autoCheck_, 1, 0);
        g->addWidget(pctSpin_, 1, 1);
        g->addWidget(indented("CPU threads", threadsSpin_), 2, 0);
        g->addWidget(threadsSpin_, 2, 1);
        g->addWidget(covCheck_, 3, 0);
        g->addWidget(covSpin_, 3, 1);
        g->addWidget(durCheck_, 4, 0);
        g->addWidget(durSpin_, 4, 1);
        setCard = card("Settings", g);
        for (QWidget *x : std::initializer_list<QWidget *> { sizeSpin_, autoCheck_, pctSpin_, threadsSpin_, covCheck_, covSpin_, durCheck_, durSpin_ })
            settingsWidgets_.push_back(x);
        for (QSpinBox *s : { sizeSpin_, pctSpin_, threadsSpin_, covSpin_, durSpin_ })
            connect(s, &QSpinBox::valueChanged, this, &MainWindow::uiToSettings);
        for (QCheckBox *c : { autoCheck_, covCheck_, durCheck_ }) connect(c, &QCheckBox::toggled, this, &MainWindow::uiToSettings);
    }
    {
        auto *v = new QVBoxLayout;
        v->setSpacing(12);
        auto *seg = new QFrame;
        setRole(seg, "seg");
        seg->setAccessibleName("Page size mode");
        auto *sl = new QHBoxLayout(seg);
        sl->setContentsMargins(3, 3, 3, 3);
        sl->setSpacing(4);
        pageManual_ = new SegmentButton("Manual");
        pageManual_->setToolTip("Test with one page size");
        pageIterate_ = new SegmentButton("Iterate");
        pageIterate_->setToolTip("Cycle through the checked page sizes: memory is freed and re-allocated\nwith the next size every time the rotation coverage is reached (memtest's per-cycle rotation)");
        sl->addWidget(pageManual_);
        sl->addWidget(pageIterate_);
        v->addWidget(seg);
        pageCombo_ = new QComboBox;
        pageCombo_->setAccessibleName("Page size");
        v->addWidget(pageCombo_);
        pageChecksBox_ = new QWidget;
        auto *pv = new QVBoxLayout(pageChecksBox_);
        pv->setContentsMargins(0, 0, 0, 0);
        pv->setSpacing(10);
        pageGrid_ = new QGridLayout;
        pageGrid_->setHorizontalSpacing(14);
        pageGrid_->setVerticalSpacing(6);
        pv->addLayout(pageGrid_);
        auto *rot = new QHBoxLayout;
        rot->setSpacing(8);
        rot->addWidget(label("Switch every", "label"));
        rotateSpin_ = spin(1, 1000000, " % coverage");
        rotateSpin_->setSingleStep(25);
        rotateSpin_->setAccessibleName("Switch page size every, coverage percent");
        rot->addWidget(rotateSpin_, 1);
        auto *autoBtn = new QPushButton("Auto set");
        autoBtn->setToolTip("memtest's rotation: the current THP size and 4 KB, as root every THP size");
        connect(autoBtn, &QPushButton::clicked, this, [this] {
            s_.page_set = "auto";
            settingsToUi();
            uiToSettings();
        });
        rot->addWidget(autoBtn);
        pv->addLayout(rot);
        pageOrder_ = label("", "note");
        pageOrder_->setWordWrap(true);
        pv->addWidget(pageOrder_);
        v->addWidget(pageChecksBox_);
        auto *legend = new QHBoxLayout;
        legend->setSpacing(14);
        legend->addLayout(legendItem("dot", "ok", "usable"));
        legend->addLayout(legendItem("dot", "warn", "needs root"));
        legend->addLayout(legendItem("dot", "error", "hugetlb pool empty"));
        legend->addStretch();
        v->addLayout(legend);
        poolBox_ = new QWidget;
        poolGrid_ = new QGridLayout(poolBox_);
        poolGrid_->setContentsMargins(0, 0, 0, 0);
        poolGrid_->setSpacing(8);
        v->addWidget(poolBox_);
        auto *reserve = new QPushButton("Reserve hugetlb pages…");
        reserve->setToolTip("Reserve 2 MB hugetlb pages for the current test size (asks for your password via pkexec)");
        connect(reserve, &QPushButton::clicked, this, [this] {
            uint64_t pages = (uint64_t)sizeSpin_->value() / 2 + 64;
            runAsRoot("Reserve " + QString::number(pages) + " hugetlb pages of 2 MB (" + mb((double)pages * 2) + ")",
                      "echo " + QString::number(pages) + " > /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages");
        });
        v->addWidget(reserve);
        pageCard = card("Page size", v);
        buildPageOptions();
        for (QWidget *x : std::initializer_list<QWidget *> { pageManual_, pageIterate_, pageCombo_, pageChecksBox_, reserve })
            settingsWidgets_.push_back(x);
        connect(pageManual_, &QRadioButton::toggled, this, &MainWindow::uiToSettings);
        connect(pageCombo_, &QComboBox::currentIndexChanged, this, &MainWindow::uiToSettings);
        connect(rotateSpin_, &QSpinBox::valueChanged, this, &MainWindow::uiToSettings);
    }
    auto *buttons = new QWidget;
    auto *bl = new QHBoxLayout(buttons);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(10);
    startBtn_ = new QPushButton("Start");
    startBtn_->setObjectName("start");
    startBtn_->setDefault(true);
    bindIcon(startBtn_, "play", "onAccent", "dim", 14);
    stopBtn_ = new QPushButton("Stop");
    stopBtn_->setObjectName("stop");
    bindIcon(stopBtn_, "stop", "error", "dim", 13);
    connect(startBtn_, &QPushButton::clicked, this, &MainWindow::start);
    connect(stopBtn_, &QPushButton::clicked, this, &MainWindow::stop);
    bl->addWidget(startBtn_, 1);
    bl->addWidget(stopBtn_, 1);
    QWidget *left = column({ memCard, setCard, pageCard, buttons }, 360);

    // right: status, graph, threads, log
    QFrame *statusCard;
    {
        statusCard = new QFrame;
        setRole(statusCard, "card");
        auto *h = new QHBoxLayout(statusCard);
        h->setContentsMargins(20, 18, 20, 20);
        h->setSpacing(28);
        auto *cv = new QVBoxLayout;
        cv->setSpacing(6);
        cv->addWidget(new Caps("Status"));
        cv->addSpacing(6);
        cv->addWidget(label("Coverage", "caption"));
        covBig_ = label("0 %", "big");
        covBig_->setAccessibleName("Coverage");
        covBig_->setMinimumWidth(170);
        cv->addWidget(covBig_);
        cv->addStretch();
        h->addLayout(cv);
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(18);
        g->setVerticalSpacing(16);
        int n = 0;
        auto stat = [&](const QString &name, QLabel *&val, const QString &tip = {}) {
            auto *box = new QVBoxLayout;
            box->setSpacing(4);
            auto *nl = label(name, "caption");
            val = label("—", "value");
            val->setWordWrap(true);   // values wrap instead of being cut off
            val->setAccessibleName(name);
            val->setToolTip(tip);
            nl->setToolTip(tip);
            box->addWidget(nl);
            box->addWidget(val);
            box->addStretch();
            g->addLayout(box, n / 4, n % 4);
            n++;
        };
        stat("Duration", durVal_);
        stat("Test speed", speedVal_, "Average: coverage × test size / duration");
        stat("Live rate", rateVal_, "Verified MB/s over the last half second");
        stat("Max speed", maxVal_, "Highest average speed after the max speed delay (Advanced)");
        stat("Error count", errVal_);
        stat("Page size", pageVal_, "Page size of the test memory, and how much of it the kernel really backed with it");
        stat("Next", etaVal_);
        stat("Mode", modeVal_);
        for (int c = 0; c < 4; c++) g->setColumnStretch(c, 1);
        h->addLayout(g, 1);
    }
    QFrame *graphCard, *threadCard, *logCard;
    {
        auto *v = new QVBoxLayout;
        graph_ = new RateGraph;
        graph_->setMinimumHeight(200);
        v->addWidget(graph_);
        graphCard = card("Throughput", v, label("MB/s", "caption"));
    }
    {
        auto *v = new QVBoxLayout;
        threadGrid_ = new ThreadGrid;
        v->addWidget(threadGrid_);
        threadNote_ = label("", "caption");
        threadCard = card("Threads", v, threadNote_);
    }
    {
        auto *v = new QVBoxLayout;
        logView_ = new QPlainTextEdit;
        setRole(logView_, "console");
        logView_->setReadOnly(true);
        logView_->setMaximumBlockCount(5000);
        logView_->setMinimumHeight(150);
        logView_->setAccessibleName("Test log");
        v->addWidget(logView_);
        auto *b = new QWidget;
        auto *bh = new QHBoxLayout(b);
        bh->setContentsMargins(0, 0, 0, 0);
        bh->setSpacing(6);
        auto *exp = new QPushButton("Export log…");
        setRole(exp, "small");
        bindIcon(exp, "download", "text", "disabledText", 13);
        connect(exp, &QPushButton::clicked, this, [this] {
            QString f = QFileDialog::getSaveFileName(this, "Export test log", QDir::homePath() + "/kaworu-" +
                                                         QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".log");
            if (f.isEmpty()) return;
            QFile out(f);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Text) || out.write(logView_->toPlainText().toUtf8() + "\n") < 0)
                QMessageBox::warning(this, "Kaworu", "Can't write " + f);
        });
        auto *clr = new QPushButton("Clear");
        setRole(clr, "small");
        clr->setProperty("outline", true);
        connect(clr, &QPushButton::clicked, this, [this] {
            logLines_.clear();
            logView_->clear();
        });
        bh->addWidget(exp);
        bh->addWidget(clr);
        logCard = card("Log", v, b);
    }
    QWidget *right = column({ statusCard, graphCard, threadCard, logCard });
    return scrollPage(new ResponsiveRow(left, right, 900, 0, 1));
}

// ---------------------------------------------------------------- Advanced tab
QWidget *MainWindow::buildAdvancedTab()
{
    auto row = [](const QString &text, bool first = false) {
        auto *t = new ToggleSwitch(text, true);
        setRole(t, "row");
        t->setFirstRow(first);
        return t;
    };
    auto rows = [](std::initializer_list<QCheckBox *> list) {
        auto *v = new QVBoxLayout;
        v->setSpacing(0);
        for (QCheckBox *c : list) v->addWidget(c);
        return v;
    };
    QFrame *testCard, *expCard, *memCard, *optCard;
    {
        auto *v = new QVBoxLayout;
        v->setSpacing(4);
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(14);
        g->setVerticalSpacing(10);
        g->setColumnMinimumWidth(0, 170);
        cacheCombo_ = new QComboBox;
        for (int i = 0; i < 4; i++) {
            cacheCombo_->addItem(QStringList { "Disabled", "Write-combine", "Default", "Enabled" }[i]);
            cacheCombo_->setItemData(i, cacheTips[i], Qt::ToolTipRole);
        }
        cacheCombo_->setToolTip(QString("The CPU cache mode used in the test.\n\n") + cacheTips[0] + "\n\n" + cacheTips[1] + "\n\n" + cacheTips[2] + "\n\n" + cacheTips[3]);
        rngCombo_ = new QComboBox;
        rngCombo_->addItems({ "Default", "XORWOW" });
        rngCombo_->setToolTip("The pattern generator.\n[Default] splitmix64 stream, seeded from getrandom() every pass.\n[XORWOW] Marsaglia xorwow, faster on some systems.");
        errCheck_ = new ToggleSwitch("Stop on error limit");
        errCheck_->setToolTip("Stops the test when the error limit is reached.\nUp to 50 errors are logged to history.");
        errSpin_ = spin(1, 100);
        errSpin_->setAccessibleName("Error limit");
        prioCombo_ = new QComboBox;
        prioCombo_->addItems({ "Idle", "Normal", "High", "Realtime" });
        prioCombo_->setToolTip("Scheduling of the test threads.\nIdle = SCHED_IDLE, High = nice -10 (needs CAP_SYS_NICE),\nRealtime = SCHED_RR (needs root).");
        if (geteuid() != 0) {
            auto *m = qobject_cast<QStandardItemModel *>(prioCombo_->model());
            m->item(3)->setEnabled(false);
            m->item(3)->setToolTip("Needs root");
        }
        auto lbl = [](const QString &t, QWidget *buddy) {
            auto *l = label(t, "label");
            l->setBuddy(buddy);
            return l;
        };
        g->addWidget(lbl("CPU cache", cacheCombo_), 0, 0);
        g->addWidget(cacheCombo_, 0, 1);
        g->addWidget(lbl("RNG mode", rngCombo_), 1, 0);
        g->addWidget(rngCombo_, 1, 1);
        g->addWidget(errCheck_, 2, 0);
        g->addWidget(errSpin_, 2, 1);
        g->addWidget(lbl("Priority level", prioCombo_), 3, 0);
        g->addWidget(prioCombo_, 3, 1);
        g->setColumnStretch(1, 1);
        v->addLayout(g);
        v->addSpacing(12);
        pinCheck_ = row("Pin threads to CPUs");
        pinCheck_->setToolTip("One thread per physical core first, then SMT siblings; memory is placed on the thread's NUMA node.");
        lockCheck_ = row("Lock test memory in RAM");
        lockCheck_->setToolTip("mlock() the test memory so none of it is swapped out untested.\nNeeds root, CAP_IPC_LOCK or a large RLIMIT_MEMLOCK.");
        v->addLayout(rows({ pinCheck_, lockCheck_ }));
        testCard = card("Test", v);
    }
    {
        fpuCheck_ = row("Stress FPU", true);
        fpuCheck_->setToolTip("Stresses the floating point unit to increase thermals.\nMay help expose memory controller instability.");
        beepCheck_ = row("Beep on error");
        expCard = card("Experimental · Sounds", rows({ fpuCheck_, beepCheck_ }), nullptr, label("BETA", "badge"));
        for (QLabel *b : expCard->findChildren<QLabel *>()) if (b->text() == "BETA") setTone(b, "notice");
    }
    {
        auto *h = new QHBoxLayout;
        h->setSpacing(16);
        auto *t = label("Drops the page cache and compacts memory so more is free for the test and for huge pages "
                        "(Linux counterpart of KGuiX's \"free system memory\").", "secondary");
        t->setWordWrap(true);
        h->addWidget(t, 1);
        auto *b = new QPushButton("Drop caches && compact…");
        b->setToolTip("Needs root: asks for your password via pkexec");
        bindIcon(b, "trash", "text", "disabledText", 15);
        connect(b, &QPushButton::clicked, this, [this] {
            runAsRoot("Drop caches and compact memory", "sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory");
        });
        h->addWidget(b, 0, Qt::AlignVCenter);
        auto *badge = label("NEEDS ROOT", "badge");
        setTone(badge, "warn");
        memCard = card("System memory", h, nullptr, badge);
        settingsWidgets_.push_back(b);
    }
    {
        auto *v = new QVBoxLayout;
        v->setSpacing(4);
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(14);
        g->setVerticalSpacing(10);
        g->setColumnMinimumWidth(0, 150);
        delaySpin_ = spin(0, 1000, " %");
        delaySpin_->setToolTip("Delays recording max speed until this coverage.\nTest history is not saved until max speed is set.");
        pollSpin_ = spin(10, 1000, " ms");
        pollSpin_->setToolTip("UI refresh interval (10-1000 ms, default 150 ms)");
        pollSet_ = new QPushButton("Set");
        pollSet_->setToolTip("Apply the refresh interval");
        connect(pollSet_, &QPushButton::clicked, this, [this] {
            poll_.setInterval(pollSpin_->value());
            uiToSettings();
        });
        connect(pollSpin_, &QSpinBox::valueChanged, this, [this](int v) { pollSet_->setEnabled(v != poll_.interval()); });
        auto *l1 = label("Max speed delay", "label");
        l1->setBuddy(delaySpin_);
        auto *l2 = label("Refresh interval", "label");
        l2->setBuddy(pollSpin_);
        g->addWidget(l1, 0, 0);
        g->addWidget(delaySpin_, 0, 1, 1, 2);
        g->addWidget(l2, 1, 0);
        g->addWidget(pollSpin_, 1, 1);
        g->addWidget(pollSet_, 1, 2);
        g->setColumnStretch(1, 1);
        v->addLayout(g);
        v->addSpacing(12);
        histCheck_ = row("Log test history");
        histCheck_->setToolTip("Saves test results to the history log. Does not affect existing history.");
        topCheck_ = row("Keep window on top");
        topCheck_->setToolTip("Not honoured by every Wayland compositor");
        posCheck_ = row("Save window position");
        tipCheck_ = row("Show tool tips");
        tipCheck_->setToolTip("Disable to hide me.");
        darkCheck_ = row("Dark theme");
        v->addLayout(rows({ histCheck_, topCheck_, posCheck_, tipCheck_, darkCheck_ }));
        auto *div = new QFrame;
        setRole(div, "divider");
        div->setFixedHeight(1);
        v->addSpacing(10);
        v->addWidget(div);
        v->addSpacing(10);
        auto *foot = new QHBoxLayout;
        foot->addWidget(label("Kaworu v" KAWORU_VERSION "  ·  clean-room Linux successor of KGuiX", "muted"), 1);
        auto *def = new QPushButton("Set defaults");
        setRole(def, "outline");
        def->setToolTip("Reset to default settings. History is not cleared.");
        connect(def, &QPushButton::clicked, this, [this] {
            std::string geo = s_.window_geometry;
            s_ = Settings {};
            s_.window_geometry = geo;
            settingsToUi();
            uiToSettings();
            poll_.setInterval((int)s_.poll_ms);
            applyTheme();
        });
        foot->addWidget(def);
        v->addLayout(foot);
        optCard = card("Options", v);
    }
    for (QComboBox *c : { cacheCombo_, rngCombo_, prioCombo_ }) connect(c, &QComboBox::currentIndexChanged, this, &MainWindow::uiToSettings);
    for (QCheckBox *c : { errCheck_, fpuCheck_, beepCheck_, pinCheck_, lockCheck_, histCheck_, topCheck_, posCheck_, tipCheck_ })
        connect(c, &QCheckBox::toggled, this, &MainWindow::uiToSettings);
    connect(darkCheck_, &QCheckBox::toggled, this, [this] {
        uiToSettings();
        applyTheme();
    });
    for (QSpinBox *s : { errSpin_, delaySpin_ }) connect(s, &QSpinBox::valueChanged, this, &MainWindow::uiToSettings);
    for (QWidget *x : std::initializer_list<QWidget *> { cacheCombo_, rngCombo_, errCheck_, errSpin_, prioCombo_, pinCheck_, lockCheck_, fpuCheck_, histCheck_ })
        settingsWidgets_.push_back(x);
    return scrollPage(new ResponsiveRow(column({ testCard, expCard, memCard }), column({ optCard }), 980));
}

// ---------------------------------------------------------------- System tab
QWidget *MainWindow::buildSystemTab()
{
    const Topology t = read_topology();
    // A collapsible sub-card: a disclosure button in the header shows/hides the body (keyboard: Tab + Space).
    auto collapsible = [this](const QString &title, QWidget *body, QLayout *headerRight) {
        auto *f = new QFrame;
        setRole(f, "sub");
        auto *v = new QVBoxLayout(f);
        v->setContentsMargins(14, 12, 14, 14);
        v->setSpacing(12);
        auto *h = new QHBoxLayout;
        auto *b = new QToolButton;
        setRole(b, "disclosure");
        b->setText(title);
        b->setCheckable(true);
        b->setChecked(true);
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        b->setIconSize(QSize(14, 14));
        b->setAccessibleName(title);
        b->setToolTip("Show or hide " + title);
        auto icon = [b] { b->setIcon(lineIcon(b->isChecked() ? "chevron-down" : "chevron-right", theme()("muted"), theme()("disabledText"), 14)); };
        themeHooks_.push_back(icon);
        connect(b, &QToolButton::toggled, body, &QWidget::setVisible);
        connect(b, &QToolButton::toggled, b, icon);
        h->addWidget(b);
        h->addStretch();
        if (headerRight) h->addLayout(headerRight);
        v->addLayout(h);
        v->addWidget(body);
        return f;
    };
    QFrame *topoCard, *privCard, *tempCard, *dimmCard, *pagesCard;
    {
        auto *v = new QVBoxLayout;
        v->setSpacing(14);
        auto *model = label(qs(t.model), "topoModel");
        model->setWordWrap(true);
        v->addWidget(model);
        auto *pills = new QHBoxLayout;
        pills->setSpacing(8);
        for (const QString &p : { QString("%1 threads").arg(t.cpus.size()), QString("%1 cores").arg(t.physical_cores()),
                                  QString("%1 NUMA node(s)").arg(t.nodes) })
            pills->addWidget(label(p, "mpill"));
        pills->addStretch();
        v->addLayout(pills);
        // node -> (package, core) -> CPUs
        std::map<int, std::map<std::pair<int, int>, std::vector<Cpu>>> nodes;
        for (const Cpu &c : t.cpus) nodes[c.node][{ c.package_id, c.core_id }].push_back(c);
        for (const auto &[node, cores] : nodes) {
            auto *body = new QWidget;
            auto *g = new QGridLayout(body);
            g->setContentsMargins(0, 0, 0, 0);
            g->setSpacing(6);
            int i = 0;
            for (const auto &[key, cpus] : cores) {
                const bool smt = cpus.size() > 1;
                auto *chip = new QFrame;
                setRole(chip, "chip");
                chip->setProperty("smt", smt);
                auto *ch = new QHBoxLayout(chip);
                ch->setContentsMargins(8, 6, 8, 6);
                ch->setSpacing(4);
                ch->addWidget(label(QString("Core %1").arg(key.second), "chipText"));
                ch->addStretch();
                if (smt) ch->addWidget(label("SMT", "smtTag"));
                QStringList tip { QString("Package %1, core %2").arg(key.first).arg(key.second) };
                for (const Cpu &c : cpus)
                    tip << QString("CPU %1: %2%3").arg(c.id).arg(c.smt_primary ? "primary" : "SMT sibling")
                               .arg(c.max_khz ? QString(" · %1 MHz max").arg(c.max_khz / 1000) : "");
                chip->setToolTip(tip.join('\n'));
                chip->setAccessibleName(tip.join(", "));
                g->addWidget(chip, i / 6, i % 6);
                i++;
            }
            for (int c = 0; c < 6; c++) g->setColumnStretch(c, 1);
            auto *legend = new QHBoxLayout;
            legend->setSpacing(12);
            legend->addLayout(legendItem("swatch", "accent", "SMT"));
            legend->addLayout(legendItem("swatch", "noSmt", "No SMT"));
            v->addWidget(collapsible(QString("NUMA node %1").arg(node), body, legend));
        }
        auto *cb = new QWidget;
        auto *cv = new QVBoxLayout(cb);
        cv->setContentsMargins(22, 0, 0, 0);
        cv->setSpacing(6);
        for (const Cache &c : t.caches) {
            auto *h = new QHBoxLayout;
            h->addWidget(label(QString("L%1 %2").arg(c.level).arg(qs(c.type)), "label"));
            h->addStretch();
            h->addWidget(label(QString("%1 KB × %2").arg(c.size_kb).arg(c.instances), "mono"));
            cv->addLayout(h);
        }
        v->addWidget(collapsible("Caches", cb, nullptr));
        topoCard = card("CPU topology", v);
    }
    {
        auto *v = new QVBoxLayout;
        v->setSpacing(0);
        auto addRow = [&](const QString &key, QWidget *value, bool last) {
            auto *f = new QFrame;
            if (!last) setRole(f, "privRow");
            auto *h = new QHBoxLayout(f);
            h->setContentsMargins(0, 10, 0, 10);
            h->setSpacing(12);
            auto *k = label(key, "privKey");
            k->setFixedWidth(120);
            h->addWidget(k, 0, Qt::AlignTop);
            h->addWidget(value, 1);
            v->addWidget(f);
        };
        auto *user = new QWidget;
        auto *uh = new QHBoxLayout(user);
        uh->setContentsMargins(0, 0, 0, 0);
        uh->setSpacing(8);
        privDot_ = marker("dot", "warn");
        uh->addWidget(privDot_);
        privUser_ = label("", "privValue");
        uh->addWidget(privUser_);
        uh->addStretch();
        addRow("User", user, false);
        privLock_ = label("", "privValue");
        privLock_->setWordWrap(true);
        privLock_->setTextFormat(Qt::RichText);
        privLock_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        addRow("Memory locking", privLock_, false);
        privSched_ = label("", "privValue");
        privSched_->setWordWrap(true);
        addRow("Scheduling", privSched_, true);
        v->addSpacing(12);
        auto *b = new QPushButton("Allow memory locking…");
        setRole(b, "primary");
        bindIcon(b, "lock", "onAccent", "disabledText", 15);
        b->setToolTip("setcap cap_ipc_lock+ep on kaworu-gui and kaworu-cli (asks for your password via pkexec)");
        connect(b, &QPushButton::clicked, this, [this] {
            QString self = QCoreApplication::applicationFilePath(), cli = QCoreApplication::applicationDirPath() + "/kaworu-cli";
            QString cmd = "setcap cap_ipc_lock+ep '" + self + "'";
            if (QFile::exists(cli)) cmd += " && setcap cap_ipc_lock+ep '" + cli + "'";
            runAsRoot("Allow Kaworu to lock test memory (takes effect after restarting Kaworu)", cmd);
        });
        v->addWidget(b, 0, Qt::AlignLeft);
        privCard = card("Privileges", v);
    }
    {
        auto *v = new QVBoxLayout;
        sensorTable_ = new QTableWidget(0, 3);
        sensorTable_->setHorizontalHeaderLabels({ "SENSOR", "LABEL", "°C" });
        sensorTable_->horizontalHeaderItem(2)->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        sensorTable_->setAccessibleName("Temperatures");
        styleTable(sensorTable_);
        sensorTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        v->addWidget(sensorTable_);
        tempCard = card("Temperatures", v, label("°C", "caption"));
    }
    {
        auto *v = new QVBoxLayout;
        std::string why;
        auto dimms = read_dimms(&why);
        dimmTable_ = new QTableWidget((int)dimms.size(), 5);
        dimmTable_->setHorizontalHeaderLabels({ "SLOT", "SIZE", "TYPE", "SPEED", "PART" });
        dimmTable_->setAccessibleName("Memory modules");
        styleTable(dimmTable_);
        for (int i = 0; i < (int)dimms.size(); i++) {
            const Dimm &d = dimms[(size_t)i];
            QStringList cells { qs(d.locator), mb((double)d.size_mb), qs(d.type),
                                QString("%1 MT/s (rated %2)").arg(d.configured_mts).arg(d.speed_mts), qs(d.manufacturer + " " + d.part) };
            for (int c = 0; c < 5; c++) {
                auto *it = new QTableWidgetItem(cells[c]);
                if (c == 1 || c == 3) it->setFont(mono());
                dimmTable_->setItem(i, c, it);
            }
        }
        dimmTable_->resizeColumnsToContents();
        fitTable(dimmTable_, 8);
        auto *note = new QFrame;
        setRole(note, "dashed");
        auto *nh = new QHBoxLayout(note);
        nh->setContentsMargins(14, 12, 14, 12);
        nh->setSpacing(12);
        auto *lock = new QLabel;
        bindPixmap(lock, "lock", "muted", 18);
        nh->addWidget(lock, 0, Qt::AlignTop);
        dimmNote_ = label("", "secondary");
        dimmNote_->setWordWrap(true);
        dimmNote_->setTextFormat(Qt::RichText);
        dimmNote_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        nh->addWidget(dimmNote_, 1);
        const QString w = qs(why), path = w.section(' ', 0, 0);
        themeHooks_.push_back([this, w, path] {   // the DMI path in mono
            const QString rest = path.startsWith('/') ? w.mid(path.size()).toHtmlEscaped() : " " + w.toHtmlEscaped();
            dimmNote_->setText((path.startsWith('/') ? QString("<span style=\"font-family:'JetBrains Mono'; color:%1\">%2</span>")
                                                           .arg(theme()("secondary").name(), path.toHtmlEscaped())
                                                     : QString()) +
                               rest + ". Run as root to list DIMMs; DIMM temperatures (spd5118/jc42) are under Temperatures.");
        });
        note->setVisible(dimms.empty());
        dimmTable_->setVisible(!dimms.empty());
        v->addWidget(dimmTable_);
        v->addWidget(note);
        dimmCard = card("Memory modules", v);
    }
    {
        auto *v = new QVBoxLayout;
        pagesTable_ = new QTableWidget(0, 3);
        pagesTable_->setHorizontalHeaderLabels({ "PAGE SIZE", "SPEC", "STATUS" });
        pagesTable_->setAccessibleName("Page sizes");
        styleTable(pagesTable_);
        v->addWidget(pagesTable_);
        pagesCard = card("Page sizes", v);
    }
    return scrollPage(new ResponsiveRow(column({ topoCard, privCard }), column({ tempCard, dimmCard, pagesCard }), 1000));
}

// ---------------------------------------------------------------- History tab
QWidget *MainWindow::buildHistoryTab()
{
    auto *panel = new QFrame;
    setRole(panel, "card");
    auto *v = new QVBoxLayout(panel);
    v->setContentsMargins(20, 18, 20, 20);
    v->setSpacing(14);
    auto *head = new QHBoxLayout;
    head->setSpacing(12);
    auto *tl = new QVBoxLayout;
    tl->setSpacing(6);
    tl->addWidget(new Caps("Test history"));
    auto *ph = new QHBoxLayout;
    ph->setSpacing(8);
    auto *fileIcon = new QLabel;
    bindPixmap(fileIcon, "file", "muted", 14);
    ph->addWidget(fileIcon);
    auto *path = label(qs(hist_.path()), "path");
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    path->setAccessibleName("History log file");
    ph->addWidget(path, 1);
    tl->addLayout(ph);
    head->addLayout(tl, 1);

    histView_ = new QPlainTextEdit;
    setRole(histView_, "console");
    histView_->setProperty("bare", true);
    histView_->setReadOnly(true);
    histView_->setAccessibleName("Test history");
    auto *open = new QPushButton("Open log file");
    bindIcon(open, "external", "text", "disabledText", 14);
    connect(open, &QPushButton::clicked, this, [this] {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(qs(hist_.path()))))
            QMessageBox::warning(this, "Kaworu", "Can't open " + qs(hist_.path()));
    });
    auto *exp = new QPushButton("Export…");
    bindIcon(exp, "download", "text", "disabledText", 14);
    connect(exp, &QPushButton::clicked, this, [this] {
        QString f = QFileDialog::getSaveFileName(this, "Export history", QDir::homePath() + "/kaworu-history.log");
        if (f.isEmpty()) return;
        QFile out(f);
        if (!out.open(QIODevice::WriteOnly) || out.write(QByteArray::fromStdString(hist_.read())) < 0)
            QMessageBox::warning(this, "Kaworu", "Can't write " + f);
    });
    auto *last = new QPushButton("Remove last entry");
    setRole(last, "outline");
    connect(last, &QPushButton::clicked, this, [this] {
        hist_.remove_last();
        reloadHistory();
    });
    auto *all = new QPushButton("Clear all");
    setRole(all, "danger");
    connect(all, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "Kaworu history", "Clear all test history?") != QMessageBox::Yes) return;
        hist_.clear();
        reloadHistory();
    });
    for (QPushButton *x : { open, exp, last, all }) head->addWidget(x, 0, Qt::AlignTop);
    settingsWidgets_.push_back(last);   // the running test's entry is the last one
    settingsWidgets_.push_back(all);
    v->addLayout(head);

    auto *body = new QFrame;
    setRole(body, "body");
    auto *bl = new QVBoxLayout(body);
    bl->setContentsMargins(1, 1, 1, 1);
    histStack_ = new QStackedWidget;
    auto *empty = new QWidget;
    auto *ev = new QVBoxLayout(empty);
    ev->setSpacing(14);
    ev->addStretch();
    auto *tile = new QFrame;
    setRole(tile, "emptyTile");
    tile->setFixedSize(56, 56);
    auto *tlay = new QHBoxLayout(tile);
    tlay->setContentsMargins(0, 0, 0, 0);
    auto *hi = new QLabel;
    bindPixmap(hi, "history", "muted", 26);
    tlay->addWidget(hi, 0, Qt::AlignCenter);
    ev->addWidget(tile, 0, Qt::AlignHCenter);
    auto *et = label("No history", "emptyTitle");
    ev->addWidget(et, 0, Qt::AlignHCenter);
    ev->addWidget(label("Finished test runs will be listed here.", "muted"), 0, Qt::AlignHCenter);
    auto *go = new QPushButton("Go to Testing");
    setRole(go, "primary");
    bindIcon(go, "play", "onAccent", "disabledText", 13);
    connect(go, &QPushButton::clicked, this, [this] { tabs_->setCurrentIndex(0); });
    ev->addWidget(go, 0, Qt::AlignHCenter);
    ev->addStretch();
    histStack_->addWidget(empty);
    histStack_->addWidget(histView_);
    bl->addWidget(histStack_);
    body->setMinimumHeight(360);
    v->addWidget(body, 1);

    auto *w = new QWidget;
    auto *wl = new QVBoxLayout(w);
    wl->setContentsMargins(0, 0, 0, 0);
    wl->addWidget(panel);
    return w;
}

void MainWindow::reloadHistory()
{
    QString t = qs(hist_.read());
    const bool empty = t.trimmed().isEmpty();
    histView_->setPlainText(empty ? "No history" : t);
    histStack_->setCurrentIndex(empty ? 0 : 1);
    histView_->verticalScrollBar()->setValue(histView_->verticalScrollBar()->maximum());   // KGuiX ScrollToBottom
}

// ---------------------------------------------------------------- theme
void MainWindow::applyTheme()
{
    const QString qss = loadTheme(s_.dark_theme);
    const Palette &t = theme();
    QPalette qp;   // for what QSS doesn't reach: popups, selection, disabled roles
    qp.setColor(QPalette::Window, t("bg"));
    qp.setColor(QPalette::WindowText, t("text"));
    qp.setColor(QPalette::Base, t("inner"));
    qp.setColor(QPalette::AlternateBase, t("panel"));
    qp.setColor(QPalette::Text, t("text"));
    qp.setColor(QPalette::Button, t("button"));
    qp.setColor(QPalette::ButtonText, t("text"));
    qp.setColor(QPalette::Highlight, t("accent"));
    qp.setColor(QPalette::HighlightedText, t("onAccent"));
    qp.setColor(QPalette::ToolTipBase, t("panel"));
    qp.setColor(QPalette::ToolTipText, t("text"));
    qp.setColor(QPalette::PlaceholderText, t("muted"));
    qp.setColor(QPalette::Link, t("accent"));
    for (auto r : { QPalette::WindowText, QPalette::Text, QPalette::ButtonText }) qp.setColor(QPalette::Disabled, r, t("disabledText"));
    qApp->setPalette(qp);
    qApp->setStyleSheet(qss);
    for (auto &hook : themeHooks_) hook();
    logView_->clear();   // re-colour the log for this theme
    for (const LogLine &l : logLines_) logView_->appendHtml(logHtml(l.time, l.kind, l.text));
    graph_->update();
    threadGrid_->update();
    refreshPageStatus();
    if (privLock_) refreshSensors();
}

// ---------------------------------------------------------------- settings <-> UI
void MainWindow::settingsToUi()
{
    loading_ = true;
    autoCheck_->setChecked(s_.size_auto);
    pctSpin_->setValue((int)s_.size_percent);
    sizeSpin_->setValue((int)std::min<uint64_t>(s_.size_mb, (uint64_t)sizeSpin_->maximum()));
    threadsSpin_->setValue((int)s_.resolved_threads());
    covCheck_->setChecked(s_.stop_on_coverage);
    covSpin_->setValue((int)std::max(1u, s_.coverage_limit));
    durCheck_->setChecked(s_.stop_on_duration);
    durSpin_->setValue((int)std::max(1u, (s_.duration_s + 59) / 60));
    pageIterate_->setChecked(s_.iterate_pages);
    pageManual_->setChecked(!s_.iterate_pages);
    rotateSpin_->setValue((int)s_.rotate_percent);
    std::string err;
    auto manual = Pages::get().parse(s_.page_size, &err);
    for (int i = 0; i < pageCombo_->count(); i++)
        if (!manual.empty() && pageOpts_[(size_t)i].size == manual[0]) pageCombo_->setCurrentIndex(i);
    auto set = Pages::get().parse(s_.page_set, &err);
    for (size_t i = 0; i < pageChecks_.size(); i++)
        pageChecks_[i]->setChecked(std::find(set.begin(), set.end(), pageOpts_[i].size) != set.end());
    cacheCombo_->setCurrentIndex((int)s_.cache);
    rngCombo_->setCurrentIndex((int)s_.rng);
    errCheck_->setChecked(s_.stop_on_error);
    errSpin_->setValue((int)std::max(1u, s_.error_limit));
    prioCombo_->setCurrentIndex((int)s_.priority);
    pinCheck_->setChecked(s_.pin_threads);
    lockCheck_->setChecked(s_.lock_memory);
    fpuCheck_->setChecked(s_.stress_fpu);
    beepCheck_->setChecked(s_.beep_on_error);
    delaySpin_->setValue((int)s_.max_speed_delay);
    pollSpin_->setValue((int)s_.poll_ms);
    pollSet_->setEnabled(false);
    histCheck_->setChecked(s_.log_history);
    topCheck_->setChecked(s_.topmost);
    posCheck_->setChecked(s_.save_window_pos);
    tipCheck_->setChecked(s_.tooltips);
    darkCheck_->setChecked(s_.dark_theme);
    tipFilter()->on = s_.tooltips;
    pageCombo_->setVisible(!s_.iterate_pages);
    pageChecksBox_->setVisible(s_.iterate_pages);
    loading_ = false;
    refreshPageStatus();
}

void MainWindow::uiToSettings()
{
    if (loading_) return;
    s_.size_auto = autoCheck_->isChecked();
    s_.size_percent = (unsigned)pctSpin_->value();
    if (!s_.size_auto) s_.size_mb = (uint64_t)sizeSpin_->value();
    s_.threads = (unsigned)threadsSpin_->value();
    s_.stop_on_coverage = covCheck_->isChecked();
    s_.coverage_limit = (unsigned)covSpin_->value();
    s_.stop_on_duration = durCheck_->isChecked();
    s_.duration_s = (unsigned)durSpin_->value() * 60;
    s_.iterate_pages = pageIterate_->isChecked();
    s_.rotate_percent = rotateSpin_->value();
    int ci = pageCombo_->currentIndex();
    if (ci >= 0 && ci < (int)pageOpts_.size()) s_.page_size = pageOpts_[(size_t)ci].current ? "current" : pageOpts_[(size_t)ci].size.spec();
    s_.cache = (CacheMode)cacheCombo_->currentIndex();
    s_.rng = (RngMode)rngCombo_->currentIndex();
    s_.stop_on_error = errCheck_->isChecked();
    s_.error_limit = (unsigned)errSpin_->value();
    s_.priority = (Priority)prioCombo_->currentIndex();
    s_.pin_threads = pinCheck_->isChecked();
    s_.lock_memory = lockCheck_->isChecked();
    s_.stress_fpu = fpuCheck_->isChecked();
    s_.beep_on_error = beepCheck_->isChecked();
    s_.max_speed_delay = (unsigned)delaySpin_->value();
    s_.poll_ms = (unsigned)poll_.interval();
    s_.log_history = histCheck_->isChecked();
    s_.save_window_pos = posCheck_->isChecked();
    s_.tooltips = tipCheck_->isChecked();
    s_.dark_theme = darkCheck_->isChecked();
    s_.topmost = topCheck_->isChecked();
    if (windowFlags().testFlag(Qt::WindowStaysOnTopHint) != s_.topmost) {   // the flag, not s_: settingsToUi already set s_
        setWindowFlag(Qt::WindowStaysOnTopHint, s_.topmost);
        show();
    }
    tipFilter()->on = s_.tooltips;
    pageCombo_->setVisible(!s_.iterate_pages);
    pageChecksBox_->setVisible(s_.iterate_pages);
    s_.clamp();
    saveTimer_.start();
    refreshPageStatus();
    updateIdle();
}

// ---------------------------------------------------------------- page sizes
void MainWindow::buildPageOptions()
{
    pageOpts_ = Pages::get().options();
    pageCombo_->clear();
    for (QCheckBox *c : pageChecks_) delete c;
    pageChecks_.clear();
    for (size_t i = 0; i < pageOpts_.size(); i++) {
        const auto &o = pageOpts_[i];
        pageCombo_->addItem(qs(o.size.name()) + (o.current ? "  (THP now)" : ""));
        auto *c = new QCheckBox(qs(o.size.name()));
        pageGrid_->addWidget(c, (int)i / 3, (int)i % 3);
        connect(c, &QCheckBox::toggled, this, [this] {
            if (loading_) return;
            QStringList specs;   // iteration order = list order (small to large)
            for (size_t k = 0; k < pageChecks_.size(); k++)
                if (pageChecks_[k]->isChecked()) specs << qs(pageOpts_[k].size.spec());
            s_.page_set = specs.join(',').toStdString();
            uiToSettings();
        });
        pageChecks_.push_back(c);
    }
}


void MainWindow::refreshPageStatus()
{
    if (!pageCombo_ || pageOpts_.empty()) return;
    auto now = Pages::get().options();
    if (now.size() == pageOpts_.size()) pageOpts_ = now;   // same sizes: refresh pool/usable state in place
    const Palette &t = theme();
    auto tone = [](const PageOption &o) { return o.usable ? "ok" : o.size.kind == PageKind::Hugetlb ? "error" : "warn"; };
    auto colour = [&](const PageOption &o) { return o.usable ? t("ok") : o.size.kind == PageKind::Hugetlb ? t("poolEmpty") : t("warn"); };
    auto *model = qobject_cast<QStandardItemModel *>(pageCombo_->model());
    int pools = 0;
    for (size_t i = 0; i < pageOpts_.size(); i++) {
        const auto &o = pageOpts_[i];
        QString tip = qs(o.status);
        if (model && model->item((int)i)) {
            model->item((int)i)->setEnabled(o.usable);
            model->item((int)i)->setIcon(dot(colour(o)));
            model->item((int)i)->setToolTip(tip);
        }
        pageChecks_[i]->setIcon(dot(colour(o)));
        pageChecks_[i]->setToolTip(tip);
        pageChecks_[i]->setEnabled(o.usable || pageChecks_[i]->isChecked());
        if (o.size.kind != PageKind::Hugetlb) continue;
        if (pools == (int)poolCards_.size()) {   // one small card per hugetlb pool
            auto *f = new QFrame;
            setRole(f, "poolCard");
            auto *v = new QVBoxLayout(f);
            v->setContentsMargins(12, 9, 12, 10);
            v->setSpacing(2);
            auto *n = label("", "caption"), *val = label("", "mono");
            v->addWidget(n);
            v->addWidget(val);
            poolGrid_->addWidget(f, pools / 2, pools % 2);
            poolCards_.emplace_back(n, val);
        }
        poolCards_[(size_t)pools].first->setText(qs(o.size.name()));
        poolCards_[(size_t)pools].second->setText(QString("%1 of %2 free").arg(o.pool_free).arg(o.pool_total));
        poolCards_[(size_t)pools].second->setAccessibleName(qs(o.size.name()) + " hugetlb pages free of total");
        pools++;
    }
    poolBox_->setVisible(pools > 0);
    std::string err;
    auto set = Pages::get().parse(s_.page_set, &err);
    QStringList order;
    for (const auto &p : set) order << qs(p.name());
    pageOrder_->setText(err.empty() ? "Order: " + order.join(" → ") + (s_.page_set == "auto" ? "  (auto)" : "") : qs(err));

    if (pagesTable_) {
        pagesTable_->setRowCount((int)pageOpts_.size());
        for (int i = 0; i < (int)pageOpts_.size(); i++) {
            const auto &o = pageOpts_[(size_t)i];
            auto *n = new QTableWidgetItem(qs(o.size.name()));
            n->setFont(mono());
            pagesTable_->setItem(i, 0, n);
            auto *sp = new QTableWidgetItem(qs(o.size.spec()));
            sp->setForeground(t("muted"));
            pagesTable_->setItem(i, 1, sp);
            // status: the verdict before the first ':' as a coloured pill, the explanation after it muted
            const QString st = qs(o.status), head = st.section(':', 0, 0).trimmed(), rest = st.section(':', 1).trimmed();
            QWidget *cell = pagesTable_->cellWidget(i, 2);
            if (!cell) {   // built once per row, then updated in place every refresh
                pagesTable_->setItem(i, 2, new QTableWidgetItem);
                cell = new QWidget;
                auto *h = new QHBoxLayout(cell);
                h->setContentsMargins(12, 0, 12, 0);
                h->setSpacing(10);
                auto *pill = label("", "statusPill");
                pill->setObjectName("pill");
                h->addWidget(pill, 0, Qt::AlignVCenter);
                auto *r = label("", "note");
                r->setObjectName("rest");
                h->addWidget(r, 1, Qt::AlignVCenter);
                pagesTable_->setCellWidget(i, 2, cell);
            }
            auto *pill = cell->findChild<QLabel *>("pill");
            auto *r = cell->findChild<QLabel *>("rest");
            pill->setText(head);
            setTone(pill, tone(o));
            r->setText(rest);
            r->setToolTip(st);
            cell->setAccessibleName(st);
            pagesTable_->item(i, 2)->setData(Qt::AccessibleTextRole, st);
        }
        pagesTable_->setColumnWidth(0, 108);
        pagesTable_->setColumnWidth(1, 72);
        fitTable(pagesTable_, 32);   // every size, no inner scrolling
    }
}

void MainWindow::refreshSensors()
{
    auto temps = read_temperatures();
    sensorTable_->setRowCount((int)temps.size());
    for (int i = 0; i < (int)temps.size(); i++) {
        auto *chip = new QTableWidgetItem(qs(temps[(size_t)i].chip));
        chip->setForeground(theme()("muted"));
        sensorTable_->setItem(i, 0, chip);
        auto *lab = new QTableWidgetItem(qs(temps[(size_t)i].label));
        lab->setForeground(theme()("text"));
        sensorTable_->setItem(i, 1, lab);
        auto *v = new QTableWidgetItem(QString::number(temps[(size_t)i].celsius, 'f', 1));
        v->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        v->setFont(mono());
        v->setForeground(theme()("text"));
        sensorTable_->setItem(i, 2, v);
    }
    fitTable(sensorTable_, 10);
    const Privileges p = read_privileges();
    const bool canLock = p.root || p.cap_ipc_lock || p.memlock_cur == UINT64_MAX;
    privUser_->setText(p.root ? "root" : "unprivileged");
    setTone(privDot_, p.root ? "ok" : "warn");
    privLock_->setText(p.root ? "root: test memory is locked in RAM"
                     : p.cap_ipc_lock ? "CAP_IPC_LOCK: test memory is locked in RAM"
                     : p.memlock_cur == UINT64_MAX ? "unlimited RLIMIT_MEMLOCK: test memory is locked in RAM"
                                                   : QString("<span style=\"color:%2\">RLIMIT_MEMLOCK is %1 MB and there is no CAP_IPC_LOCK</span>: "
                                                             "the kernel may swap test memory out untested.")
                                                         .arg(p.memlock_cur >> 20).arg(theme()("warn").name()));
    privSched_->setText(p.root || p.cap_sys_nice ? "high and realtime priority available" : "high/realtime priority need root");
    lockNote_->setText(canLock ? "Memory locking: available" : "Memory locking unavailable: see System → Privileges");
    lockNotice_->setVisible(!canLock);
}

// ---------------------------------------------------------------- idle updates (KGuiX BackgroundUpdater)
void MainWindow::updateIdle()
{
    const MemInfo mi = read_meminfo();
    const double total = (double)(mi.total_kb >> 10), avail = (double)(mi.available_kb >> 10);
    memTotal_->setText(QLocale().toString(total, 'f', 0));
    memFree_->setText(mb(avail));
    memFreePct_->setText(QString("%1 %").arg(total > 0 ? 100 * avail / total : 0, 0, 'f', 1));
    if (running_) return;
    if (s_.size_auto) {
        QSignalBlocker b(sizeSpin_);
        sizeSpin_->setValue((int)s_.resolved_size_mb((uint64_t)avail));
    }
    const double size = sizeSpin_->value();
    memUsage_ = total > 0 ? 100 * size / total : 0;
    memTest_->setText(mb(size));
    memTestPct_->setText(QString("%1 %").arg(memUsage_, 0, 'f', 1));
    memBar_->setValues(total, size, avail);
    memThread_->setText(mb(size / std::max(1, threadsSpin_->value())));
    sizeSpin_->setEnabled(!s_.size_auto);
    pctSpin_->setEnabled(s_.size_auto);
    covSpin_->setEnabled(s_.stop_on_coverage);
    durSpin_->setEnabled(s_.stop_on_duration);
    errSpin_->setEnabled(s_.stop_on_error);
    const bool valid = size > 0 && size < avail;
    setTone(memTest_, valid ? "" : "error");
    startBtn_->setEnabled(valid);
    startBtn_->setToolTip(valid ? "Start the test" : "Test size must be below the available memory");
    stopBtn_->setEnabled(false);
    threadGrid_->setIdleCount(threadsSpin_->value());
    threadNote_->setText(QString("%1 threads").arg(threadsSpin_->value()));
    modeVal_->setText(QString("%1 · %2%3").arg(cacheCombo_->currentText(), rngCombo_->currentText(), s_.stress_fpu ? " · FPU" : ""));
}

void MainWindow::setRunningUi(bool on)
{
    running_ = on;
    for (QWidget *w : settingsWidgets_) w->setEnabled(!on);
    startBtn_->setEnabled(!on);
    stopBtn_->setEnabled(on);
    if (!on) {
        refreshPageStatus();
        updateIdle();
    }
}

void MainWindow::setPill(const QString &text, const QString &state)
{
    pill_->setText(text);
    pill_->setProperty("state", state);
    setTone(pillDot_, state == "running" ? "accent" : state == "pass" ? "ok" : state == "warn" ? "warn" : state == "error" ? "error" : "");
}

void MainWindow::log(const QString &kind, const QString &text)
{
    logLines_.push_back({ QTime::currentTime().toString("HH:mm:ss"), kind, text });
    if (logLines_.size() > 5000) logLines_.erase(logLines_.begin(), logLines_.begin() + 1000);   // matches the view's block limit
    logView_->appendHtml(logHtml(logLines_.back().time, kind, text));
}

void MainWindow::runAsRoot(const QString &what, const QString &cmd)
{
    if (geteuid() == 0) {
        int rc = QProcess::execute("sh", { "-c", cmd });
        log(rc == 0 ? "ok" : "error", what + (rc == 0 ? ": done" : ": failed"));
        Pages::get().refresh();
        refreshPageStatus();
        return;
    }
    QMessageBox box(QMessageBox::Question, "Kaworu", what + "?", QMessageBox::NoButton, this);
    box.setInformativeText("Runs as root:\n" + cmd);
    box.setTextInteractionFlags(Qt::TextSelectableByMouse);
    QPushButton *run = box.addButton("Run with pkexec", QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != run) return;
    auto *p = new QProcess(this);
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::finished, this, [this, p, what](int code, QProcess::ExitStatus st) {
        QString out = QString::fromLocal8Bit(p->readAll()).trimmed();
        log(code == 0 && st == QProcess::NormalExit ? "ok" : "error", what + (code == 0 ? ": done" : ": failed " + out));
        p->deleteLater();
        Pages::get().refresh();
        refreshPageStatus();
        refreshSensors();
    });
    connect(p, &QProcess::errorOccurred, this, [this, what](QProcess::ProcessError) { log("error", what + ": pkexec is not available"); });
    p->start("pkexec", { "sh", "-c", cmd });
}

// ---------------------------------------------------------------- running a test
void MainWindow::start()
{
    if (eng_.running()) return;
    uiToSettings();
    const MemInfo mi = read_meminfo();
    std::string err;
    Settings s = s_;
    s.size_mb = (uint64_t)sizeSpin_->value();
    s.size_auto = false;   // the size shown is what runs
    runCfg_ = s.to_config(mi.available_kb >> 10, &err);
    if (!err.empty()) { QMessageBox::warning(this, "Kaworu", "Page size: " + qs(err)); return; }
    runCfg_.inject_errors = injectErrors_;
    for (const auto &p : runCfg_.pages)
        if (p.kind == PageKind::Hugetlb) {
            auto o = Pages::get().find(p);
            uint64_t need = runCfg_.size_mb * 1024 / p.kb + 1;
            if (o && o->pool_free < need)
                log("warn", qs(p.name()) + QString(" pool has %1 free pages, the test needs ~%2: falls back to THP (use Reserve hugetlb pages)")
                                .arg(o->pool_free).arg(need));
        }
    if (!eng_.start(runCfg_, &err)) {
        QMessageBox::warning(this, "Kaworu", "Can't start the test: " + qs(err));
        return;
    }
    graph_->clear();
    rate_ = RateMeter {};
    maxSpeed_ = 0;
    lastGraphT_ = -1;
    seenErrors_ = 0;
    loggedErrors_ = 0;
    QStringList pages;
    for (const auto &p : runCfg_.pages) pages << qs(p.name());
    log("info", QString("Started: %1 on %2 threads · pages %3 · cache %4, rng %5%6")
                    .arg(mb((double)runCfg_.size_mb)).arg(runCfg_.threads).arg(pages.join(" → "), cacheCombo_->currentText(),
                                                                                rngCombo_->currentText(), runCfg_.stress_fpu ? ", FPU" : ""));
    if (s_.log_history) hist_.begin(runCfg_);
    setRunningUi(true);
    setPill("Testing", "running");
    setTone(errVal_, "ok");
}

void MainWindow::stop()
{
    if (!eng_.running()) return;
    eng_.stop();
    setPill("Stopping…", "warn");
    stopBtn_->setEnabled(false);
}

void MainWindow::tick()
{
    if (!running_) { updateIdle(); return; }
    const Snapshot s = eng_.snapshot();
    for (const auto &m : eng_.take_messages()) {
        QString t = qs(m);
        log(t.contains("warning") || t.contains("not locked") || t.contains("can't") || t.contains("needs") ? "warn" : "info", t);
        if (t.startsWith("phase ")) graph_->markPhase(s.elapsed_s, t.section(':', 1).section('(', 0, 0).trimmed());
    }
    for (const auto &e : eng_.errors(seenErrors_)) {
        if (seenErrors_ < 200)
            log("error", QString("ERROR thread %1 · %2 · +0x%3 · expected %4 got %5 · xor %6 · %7%8%9")
                             .arg(e.thread).arg(qs(e.page)).arg(e.offset, 0, 16)
                             .arg(e.expected, 16, 16, QChar('0')).arg(e.actual, 16, 16, QChar('0'))
                             .arg(e.expected ^ e.actual, 16, 16, QChar('0'))
                             .arg(e.repeatable ? "stored" : "read-only")
                             .arg(e.phys ? QString(" · phys 0x%1").arg(e.phys, 0, 16) : QString())
                             .arg(e.dimm_c >= 0 ? QString(" · DIMM %1 °C").arg(e.dimm_c, 0, 'f', 1) : QString()));
        graph_->markError(e.time_s);
        seenErrors_++;
    }
    if (s.errors > loggedErrors_) {   // KGuiX error log: first 50, then Game Over
        for (uint64_t n = loggedErrors_ + 1; n <= std::min<uint64_t>(s.errors, 51); n++) {
            if (s_.log_history) hist_.error(n, s.elapsed_s, s.coverage, s.dimm_now_c);
            log("error", n <= 50 ? QString("Error %1: %2 (%3 %)").arg(n).arg(dur(s.elapsed_s)).arg(s.coverage * 100, 0, 'f', 0) : "Game Over ☠");
        }
        if (s_.beep_on_error) QApplication::beep();
        loggedErrors_ = s.errors;
    }
    if (s.coverage * 100 > s_.max_speed_delay) maxSpeed_ = std::max(maxSpeed_, s.speed_mb_s);
    const double rate = rate_.add(s.elapsed_s, s.verified_bytes);
    if (s.state == State::Running && s.elapsed_s - lastGraphT_ >= 0.5) {
        graph_->add(s.elapsed_s, rate);
        lastGraphT_ = s.elapsed_s;
    }
    covBig_->setText(QString("%1 %").arg(s.coverage * 100, 0, 'f', s.coverage < 10 ? 1 : 0));
    durVal_->setText(dur(s.elapsed_s));
    speedVal_->setText(s.speed_mb_s > 0 ? QLocale().toString(s.speed_mb_s, 'f', 0) + " MB/s" : "Calculating…");
    rateVal_->setText(QLocale().toString(rate, 'f', 0) + " MB/s");
    maxVal_->setText(maxSpeed_ > 0 ? QLocale().toString(maxSpeed_, 'f', 3) + " MB/s" : "-");
    errVal_->setText(QString::number(s.errors));
    setTone(errVal_, s.errors ? "error" : "ok");
    QString page = qs(s.page.name());
    if (s.phases > 1) page += QString(" (%1/%2)").arg(s.phase % s.phases + 1).arg(s.phases);
    if (s.backed_percent >= 0 && s.page.kind == PageKind::Thp) page += QString(" · %1 % backed").arg(s.backed_percent, 0, 'f', 0);
    pageVal_->setText(s.state == State::Allocating ? "allocating…" : page);
    if (s.speed_mb_s > 0) {
        double fin = finish_s(s.min_thread_coverage, runCfg_.coverage_limit, runCfg_.size_mb, s.speed_mb_s);   // the slowest thread decides
        double next = next_full_coverage_s(s.coverage, runCfg_.size_mb, s.speed_mb_s);
        etaVal_->setText(fin >= 0 ? "finished in " + dur(fin) : QString("%1 % in %2").arg(std::floor(s.coverage + 1) * 100, 0, 'f', 0).arg(dur(next)));
        setWindowTitle(fin >= 0 ? "Kaworu · finished in " + dur(fin) : QString("Kaworu · %1 %").arg(s.coverage * 100, 0, 'f', 0));
    }
    threadGrid_->setThreads(s.threads);
    if (s.state == State::Stopping) setPill("Stopping…", "warn");
    else if (s.errors) setPill(QString("%1 error%2").arg(s.errors).arg(s.errors > 1 ? "s" : ""), "error");
    if (s.state == State::Finished) finished();
}

void MainWindow::finished()
{
    eng_.wait();
    const Snapshot s = eng_.snapshot();
    const auto recs = eng_.errors();
    if (s_.log_history) hist_.end(s, maxSpeed_, memUsage_, recs);
    threadGrid_->setThreads(s.threads);
    const QString verdict = s.errors ? QString("FAILED: %1 error(s)").arg(s.errors)
                          : s.reason == StopReason::Failure ? "ABORTED"
                          : s.reason == StopReason::User    ? "STOPPED"
                                                            : "PASSED";
    log(s.errors || s.reason == StopReason::Failure ? "error" : "ok",
        QString("%1 · %2 after %3 · coverage %4 % (slowest thread %7 %) · average %5 MB/s · max %6 MB/s")
            .arg(verdict, qs(to_string(s.reason)), dur(s.elapsed_s)).arg(s.coverage * 100, 0, 'f', 1)
            .arg(QLocale().toString(s.speed_mb_s, 'f', 0), QLocale().toString(maxSpeed_, 'f', 0))
            .arg(s.min_thread_coverage * 100, 0, 'f', 1));
    if (const std::string sum = error_summary(recs); !sum.empty()) log("error", "Errors: " + qs(sum));
    if (s.dimm_max_c >= 0)
        log("info", QString("DIMM temperature: %1 → %2 °C (max %3)").arg(s.dimm_start_c, 0, 'f', 1).arg(s.dimm_now_c, 0, 'f', 1).arg(s.dimm_max_c, 0, 'f', 1));
    if (s.ecc_ce > 0 || s.ecc_ue > 0)
        log("warn", QString("ECC corrected %1 memory error(s) and caught %2 uncorrectable one(s) during the test: the memory is not stable")
                        .arg(s.ecc_ce).arg(s.ecc_ue));
    setPill(s.errors ? verdict.section(':', 1).trimmed() : verdict == "PASSED" ? "Passed" : verdict == "STOPPED" ? "Stopped" : "Aborted",
            s.errors || s.reason == StopReason::Failure ? "error" : verdict == "PASSED" ? "pass" : "warn");
    setWindowTitle("Kaworu");
    etaVal_->setText("-");
    setRunningUi(false);
    reloadHistory();
    if (QGuiApplication::platformName() != "wayland") activateWindow();   // KGuiX raises the window when a test ends; Wayland forbids it
}

void MainWindow::closeBySignal()
{
    signalled_ = true;
    close();
    QCoreApplication::quit();
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    if (eng_.running() && !signalled_ &&
        QMessageBox::question(this, "RAM test is running", "Stop the test and close?", QMessageBox::Ok | QMessageBox::Cancel) != QMessageBox::Ok) {
        e->ignore();
        return;
    }
    if (running_) {   // not eng_.running(): the engine may have ended since the last tick, unreported
        eng_.stop();
        eng_.wait();
        finished();
    }
    if (s_.save_window_pos) s_.window_geometry = saveGeometry().toBase64().toStdString();
    saveTimer_.stop();
    s_.save();
    e->accept();
}

// ---------------------------------------------------------------- self-test (ctest, offscreen)
int MainWindow::selfTest(const QString &screenshot)
{
    int fails = 0;
    auto check = [&](bool ok, const QString &what) {
        fprintf(stderr, "selftest: %s %s\n", ok ? "ok  " : "FAIL", qPrintable(what));
        fails += !ok;
    };
    auto waitFor = [&](const std::function<bool()> &pred, int ms) {
        QElapsedTimer t;
        t.start();
        while (!pred() && t.elapsed() < ms) {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(5);
        }
        return pred();
    };
    auto runOnce = [&](const QString &name, int ms) {
        startBtn_->click();
        check(running_, name + ": started");
        bool done = waitFor([&] { return !running_; }, ms);
        check(done, name + ": finished");
        return eng_.snapshot();
    };
    auto button = [&](const QString &text) {
        for (QPushButton *b : findChildren<QPushButton *>()) if (b->text() == text) return b;
        return (QPushButton *)nullptr;
    };
    auto onTop = [&] { return windowFlags().testFlag(Qt::WindowStaysOnTopHint); };
    check(onTop() == s_.topmost, "keep on top: saved setting applied at startup");
    show();
    QApplication::processEvents();
    for (int i = 0; i < tabs_->count(); i++) {
        tabs_->setCurrentIndex(i);
        QApplication::processEvents();
    }
    tabs_->setCurrentIndex(0);

    autoCheck_->setChecked(false);
    sizeSpin_->setValue(64);
    threadsSpin_->setValue(std::min(4, threadsSpin_->maximum()));
    covCheck_->setChecked(true);
    covSpin_->setValue(300);
    errCheck_->setChecked(true);
    errSpin_->setValue(1);
    lockCheck_->setChecked(false);
    pageManual_->setChecked(true);
    Snapshot s = runOnce("manual run", 60000);
    check(s.reason == StopReason::Coverage && s.errors == 0 && s.coverage >= 3.0, "manual run: passed at 300 %");
    check(pill_->text() == "Passed", "manual run: status pill says Passed (" + pill_->text() + ")");

    covCheck_->setChecked(false);   // runs until Stop
    startBtn_->click();
    waitFor([&] { return eng_.snapshot().state == State::Running; }, 10000);
    waitFor([] { return false; }, 400);
    if (!screenshot.isEmpty()) {   // the Testing tab mid-run, with a few graph samples
        waitFor([] { return false; }, 3000);
        grab().save(screenshot.left(screenshot.lastIndexOf('.')) + "-testing-running.png");
    }
    check(stopBtn_->isEnabled() && !startBtn_->isEnabled() && !sizeSpin_->isEnabled(), "running: settings locked, stop enabled");
    check(!histCheck_->isEnabled() && !button("Remove last entry")->isEnabled() && !button("Clear all")->isEnabled(),
          "running: history of the running test can't be changed");
    stopBtn_->click();
    check(waitFor([&] { return !running_; }, 10000), "stop: finished");
    check(eng_.snapshot().reason == StopReason::User && pill_->text() == "Stopped", "stop: stopped by user");

    pageIterate_->setChecked(true);
    s_.page_set = "auto";
    settingsToUi();
    uiToSettings();
    rotateSpin_->setValue(50);
    covCheck_->setChecked(true);
    covSpin_->setValue(200);
    s = runOnce("iterate run", 60000);
    check(s.reason == StopReason::Coverage && s.errors == 0, "iterate run: passed");
    check(logView_->toPlainText().contains("phase 2:"), "iterate run: switched page size");

    injectErrors_ = 3;
    pageManual_->setChecked(true);
    s = runOnce("error run", 60000);
    injectErrors_ = 0;
    check(s.errors >= 1 && s.reason == StopReason::Errors, "error run: stopped at the error limit");
    check(logView_->toPlainText().contains("Error 1:") && pill_->property("state").toString() == "error", "error run: error logged and shown");
    check(qs(hist_.read()).contains("Error 1:"), "error run: in history");
    const QString lastEntry = qs(hist_.read()).section(" \n\n", -1);
    check(lastEntry.contains(QRegularExpression(R"(MaxSpeed:\t[0-9]+\.[0-9]{3}(\n|$))")), "history numbers use '.' in any locale");

    for (int i = 0; i < 2; i++) {
        darkCheck_->toggle();
        QApplication::processEvents();
    }
    for (int i = 0; i < tabs_->count(); i++) {
        tabs_->setCurrentIndex(i);
        QApplication::processEvents();
    }
    tabs_->setCurrentIndex(0);
    resize(900, 600);
    QApplication::processEvents();
    resize(1280, 1120);   // the size of the design references
    QApplication::processEvents();
    if (!screenshot.isEmpty()) {
        check(grab().save(screenshot), "screenshot saved to " + screenshot);
        QString stem = screenshot.left(screenshot.lastIndexOf('.'));
        for (int theme = 0; theme < 2; theme++) {
            for (int i = 0; i < tabs_->count(); i++) {
                tabs_->setCurrentIndex(i);
                QApplication::processEvents();
                grab().save(QString("%1-%2-%3.png").arg(stem, tabs_->tabText(i).toLower(), s_.dark_theme ? "dark" : "light"));
            }
            darkCheck_->toggle();
        }
        tabs_->setCurrentIndex(0);
    }

    topCheck_->setChecked(true);
    check(onTop(), "keep on top: on");
    button("Set defaults")->click();
    QApplication::processEvents();
    check(!topCheck_->isChecked() && !onTop(), "set defaults: keep on top off");

    // a run that ends between two UI polls must still get its result in the history when the window closes
    autoCheck_->setChecked(false);
    sizeSpin_->setValue(64);
    threadsSpin_->setValue(std::min(4, threadsSpin_->maximum()));
    lockCheck_->setChecked(false);
    covCheck_->setChecked(true);
    covSpin_->setValue(100);
    startBtn_->click();
    check(running_, "close race: started");
    QElapsedTimer t;
    t.start();
    while (eng_.running() && t.elapsed() < 60000) QThread::msleep(5);   // no event processing: tick() misses the end
    close();
    check(qs(hist_.read()).section(" \n\n", -1).contains("STOPPED"), "close right after the end: result in history");
    return fails;
}
