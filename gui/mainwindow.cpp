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
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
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
#include <QStandardItemModel>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QThread>
#include <QTime>
#include <QToolButton>
#include <QTreeWidget>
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

QIcon dot(const QColor &c)
{
    QPixmap pm(12, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawEllipse(QRectF(2, 2, 8, 8));
    return QIcon(pm);
}

QLabel *label(const QString &t, const char *obj = nullptr)
{
    auto *l = new QLabel(t);
    if (obj) l->setObjectName(obj);
    return l;
}

QSpinBox *spin(int lo, int hi, const QString &suffix = {})
{
    auto *s = new QSpinBox;
    s->setRange(lo, hi);
    s->setSuffix(suffix);
    s->setAccelerated(true);
    s->setKeyboardTracking(false);   // apply on Enter/focus-out like KGuiX's delayed binding
    s->setButtonSymbols(QAbstractSpinBox::NoButtons);   // KGuiX numeric text boxes; wheel and arrow keys still step
    return s;
}

const char *cacheTips[] = {
    "[Disabled] Non-temporal stores and every line flushed before it is read back:\nreads and writes go to DRAM. Slowest; won't pick up cache instability.",
    "[Write-combine] Non-temporal (write-combining) stores, normal reads.\nCould pick up cache related write errors.",
    "[Default] Normal stores; each block is flushed from the cache before it is verified.\nFast; could pick up cache related read/write errors.",
    "[Enabled] Cache used without restriction.\nFastest; most likely to pick up cache related errors.",
};
}   // namespace

QFrame *MainWindow::card(const QString &title, QLayout *body)
{
    auto *f = new QFrame;
    f->setObjectName("card");
    auto *v = new QVBoxLayout(f);
    v->setContentsMargins(16, 12, 16, 14);
    v->setSpacing(10);
    if (!title.isEmpty()) v->addWidget(label(title.toUpper(), "cardTitle"));
    v->addLayout(body);
    return f;
}

MainWindow::MainWindow()
{
    setWindowTitle("Kaworu");
    setWindowIcon(dot(QColor("#78CCAD")));
    if (!s_.load()) QMessageBox::warning(this, "Kaworu", "Can't read " + qs(Settings::default_path()) + ", using defaults.");
    if (s_.log_history) {
        InstanceLock probe;   // a running CLI test isn't a crash
        if (probe.acquire(nullptr)) hist_.mark_crash();
    }

    auto *root = new QWidget;
    root->setObjectName("root");
    auto *rv = new QVBoxLayout(root);
    rv->setContentsMargins(18, 12, 18, 14);
    rv->setSpacing(8);

    auto *head = new QHBoxLayout;
    auto *title = label("KAWORU", "appTitle");
    head->addWidget(title);
    head->addWidget(label("RAM stability test · v" KAWORU_VERSION, "muted"));
    head->addStretch();
    pill_ = label("Ready", "pill");
    pill_->setAccessibleName("Test status");
    head->addWidget(pill_);
    themeBtn_ = new QToolButton;
    themeBtn_->setObjectName("themeBtn");
    themeBtn_->setToolTip("Switch dark / light theme");
    themeBtn_->setAccessibleName("Switch theme");
    connect(themeBtn_, &QToolButton::clicked, this, [this] { darkCheck_->toggle(); });
    head->addWidget(themeBtn_);
    rv->addLayout(head);

    tabs_ = new QTabWidget;
    tabs_->setDocumentMode(true);
    tabs_->addTab(buildTestTab(), "Testing");
    tabs_->addTab(buildAdvancedTab(), "Advanced");
    tabs_->addTab(buildSystemTab(), "System");
    tabs_->addTab(buildHistoryTab(), "History");
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int i) {
        if (QWidget *f = focusWidget()) f->clearFocus();   // KGuiX ClearFocusOnTabChange
        if (i == 3) reloadHistory();
    });
    rv->addWidget(tabs_, 1);
    setCentralWidget(root);
    resize(1180, 820);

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

// ---------------------------------------------------------------- Testing tab
QWidget *MainWindow::buildTestTab()
{
    auto *w = new QWidget;
    auto *h = new QHBoxLayout(w);
    h->setContentsMargins(0, 10, 0, 0);
    h->setSpacing(14);

    // left: memory, settings, pages, start/stop
    auto *left = new QVBoxLayout;
    left->setSpacing(12);
    {
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(12);
        g->setVerticalSpacing(6);
        memTotal_ = label("-", "value");
        memFree_ = label("-", "value");
        memTest_ = label("-", "value");
        memThread_ = label("-", "value");
        g->addWidget(label("Physical memory"), 0, 0);
        g->addWidget(memTotal_, 0, 1, Qt::AlignRight);
        g->addWidget(label("Available"), 1, 0);
        g->addWidget(memFree_, 1, 1, Qt::AlignRight);
        g->addWidget(label("Test size"), 2, 0);
        g->addWidget(memTest_, 2, 1, Qt::AlignRight);
        g->addWidget(label("Per thread"), 3, 0);
        g->addWidget(memThread_, 3, 1, Qt::AlignRight);
        lockNote_ = label("", "note");
        lockNote_->setWordWrap(true);
        lockNote_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        g->addWidget(lockNote_, 4, 0, 1, 2);
        left->addWidget(card("Memory", g));
    }
    {
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(10);
        g->setVerticalSpacing(8);
        const MemInfo mi = read_meminfo();
        sizeSpin_ = spin(1, (int)std::max<uint64_t>(1, mi.total_kb >> 10), " MB");
        sizeSpin_->setToolTip("Total memory tested across CPU threads.\nTest 95-98% of free memory for best results.");
        autoCheck_ = new QCheckBox("Auto");
        autoCheck_->setToolTip("Calculate the test size as a percentage of available memory,\nrounded evenly across CPU threads.");
        pctSpin_ = spin(1, 99, " %");
        pctSpin_->setToolTip(autoCheck_->toolTip());
        threadsSpin_ = spin(1, (int)sysconf(_SC_NPROCESSORS_ONLN));
        threadsSpin_->setToolTip("Worker threads, pinned one per physical core first, then SMT siblings.\nAt least one thread per core for best results.");
        covCheck_ = new QCheckBox("Max coverage");
        covCheck_->setToolTip("Stop the test at this memory coverage.");
        covSpin_ = spin(1, 1000000, " %");
        covSpin_->setSingleStep(100);
        durCheck_ = new QCheckBox("Max duration");
        durCheck_->setToolTip("Stop the test after this many minutes.");
        durSpin_ = spin(1, 1000000, " min");
        g->addWidget(label("Test size"), 0, 0);
        g->addWidget(sizeSpin_, 0, 1, 1, 2);
        g->addWidget(autoCheck_, 1, 0);
        g->addWidget(pctSpin_, 1, 1, 1, 2);
        g->addWidget(label("CPU threads"), 2, 0);
        g->addWidget(threadsSpin_, 2, 1, 1, 2);
        g->addWidget(covCheck_, 3, 0);
        g->addWidget(covSpin_, 3, 1, 1, 2);
        g->addWidget(durCheck_, 4, 0);
        g->addWidget(durSpin_, 4, 1, 1, 2);
        g->setColumnStretch(1, 1);
        left->addWidget(card("Settings", g));
        for (QWidget *x : std::initializer_list<QWidget *> { sizeSpin_, autoCheck_, pctSpin_, threadsSpin_, covCheck_, covSpin_, durCheck_, durSpin_ })
            settingsWidgets_.push_back(x);
        for (QSpinBox *s : { sizeSpin_, pctSpin_, threadsSpin_, covSpin_, durSpin_ })
            connect(s, &QSpinBox::valueChanged, this, &MainWindow::uiToSettings);
        for (QCheckBox *c : { autoCheck_, covCheck_, durCheck_ }) connect(c, &QCheckBox::toggled, this, &MainWindow::uiToSettings);
    }
    {
        auto *v = new QVBoxLayout;
        v->setSpacing(8);
        auto *modes = new QHBoxLayout;
        pageManual_ = new QRadioButton("Manual");
        pageManual_->setToolTip("Test with one page size");
        pageIterate_ = new QRadioButton("Iterate");
        pageIterate_->setToolTip("Cycle through the checked page sizes: memory is freed and re-allocated\nwith the next size every time the rotation coverage is reached (memtest's per-cycle rotation)");
        modes->addWidget(pageManual_);
        modes->addWidget(pageIterate_);
        modes->addStretch();
        v->addLayout(modes);
        pageCombo_ = new QComboBox;
        pageCombo_->setAccessibleName("Page size");
        v->addWidget(pageCombo_);
        pageChecksBox_ = new QWidget;
        auto *pv = new QVBoxLayout(pageChecksBox_);
        pv->setContentsMargins(0, 0, 0, 0);
        pageGrid_ = new QGridLayout;
        pageGrid_->setHorizontalSpacing(14);
        pageGrid_->setVerticalSpacing(4);
        pv->addLayout(pageGrid_);
        auto *rot = new QHBoxLayout;
        rot->addWidget(label("Switch every"));
        rotateSpin_ = spin(1, 1000000, " % coverage");
        rotateSpin_->setSingleStep(25);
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
        poolNote_ = label("", "note");
        poolNote_->setWordWrap(true);
        poolNote_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(poolNote_);
        auto *fix = new QHBoxLayout;
        auto *reserve = new QPushButton("Reserve hugetlb pages…");
        reserve->setToolTip("Reserve 2 MB hugetlb pages for the current test size (asks for your password via pkexec)");
        connect(reserve, &QPushButton::clicked, this, [this] {
            uint64_t pages = (uint64_t)sizeSpin_->value() / 2 + 64;
            runAsRoot("Reserve " + QString::number(pages) + " hugetlb pages of 2 MB (" + mb((double)pages * 2) + ")",
                      "echo " + QString::number(pages) + " > /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages");
        });
        fix->addWidget(reserve);
        fix->addStretch();
        v->addLayout(fix);
        left->addWidget(card("Page size", v));
        buildPageOptions();
        for (QWidget *x : std::initializer_list<QWidget *> { pageManual_, pageIterate_, pageCombo_, pageChecksBox_, reserve })
            settingsWidgets_.push_back(x);
        connect(pageManual_, &QRadioButton::toggled, this, &MainWindow::uiToSettings);
        connect(pageCombo_, &QComboBox::currentIndexChanged, this, &MainWindow::uiToSettings);
        connect(rotateSpin_, &QSpinBox::valueChanged, this, &MainWindow::uiToSettings);
    }
    auto *buttons = new QHBoxLayout;
    startBtn_ = new QPushButton("Start");
    startBtn_->setObjectName("start");
    startBtn_->setDefault(true);
    stopBtn_ = new QPushButton("Stop");
    stopBtn_->setObjectName("stop");
    connect(startBtn_, &QPushButton::clicked, this, &MainWindow::start);
    connect(stopBtn_, &QPushButton::clicked, this, &MainWindow::stop);
    buttons->addWidget(startBtn_, 1);
    buttons->addWidget(stopBtn_, 1);
    left->addLayout(buttons);
    left->addStretch();
    auto *leftW = new QWidget;
    leftW->setLayout(left);
    left->setContentsMargins(0, 0, 4, 0);
    auto *scroll = new QScrollArea;
    scroll->setWidget(leftW);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFixedWidth(390);
    scroll->setFrameShape(QFrame::NoFrame);
    h->addWidget(scroll);

    // right: status, graph, threads, log
    auto *right = new QVBoxLayout;
    right->setSpacing(12);
    {
        auto *g = new QGridLayout;
        g->setHorizontalSpacing(18);
        g->setVerticalSpacing(4);
        covBig_ = label("0 %", "big");
        covBig_->setAccessibleName("Coverage");
        g->addWidget(label("Coverage", "muted"), 0, 0);
        g->addWidget(covBig_, 1, 0, 3, 1, Qt::AlignLeft | Qt::AlignTop);
        auto stat = [&](int row, int col, const QString &name, QLabel *&val, const QString &tip = {}) {
            auto *n = label(name, "muted");
            val = label("-", "value");
            val->setToolTip(tip);
            n->setToolTip(tip);
            g->addWidget(n, row * 2, col);
            g->addWidget(val, row * 2 + 1, col);
        };
        stat(0, 1, "Duration", durVal_);
        stat(0, 2, "Test speed", speedVal_, "Average: coverage × test size / duration");
        stat(0, 3, "Live rate", rateVal_, "Verified MB/s over the last half second");
        stat(1, 1, "Max speed", maxVal_, "Highest average speed after the max speed delay (Advanced)");
        stat(1, 2, "Error count", errVal_);
        stat(1, 3, "Page size", pageVal_, "Page size of the test memory, and how much of it the kernel really backed with it");
        stat(2, 1, "Next", etaVal_);
        stat(2, 2, "Mode", modeVal_);
        g->setColumnStretch(0, 2);
        for (int c = 1; c <= 3; c++) g->setColumnStretch(c, 2);
        right->addWidget(card("Status", g));
    }
    {
        auto *v = new QVBoxLayout;
        graph_ = new RateGraph;
        graph_->setMinimumHeight(170);
        v->addWidget(graph_);
        right->addWidget(card("Throughput", v), 3);
    }
    {
        auto *v = new QVBoxLayout;
        threadGrid_ = new ThreadGrid;
        v->addWidget(threadGrid_);
        right->addWidget(card("Threads", v));
    }
    {
        auto *v = new QVBoxLayout;
        logView_ = new QPlainTextEdit;
        logView_->setReadOnly(true);
        logView_->setMaximumBlockCount(5000);
        logView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        logView_->setMinimumHeight(120);
        logView_->setAccessibleName("Test log");
        v->addWidget(logView_);
        auto *b = new QHBoxLayout;
        auto *exp = new QPushButton("Export log…");
        connect(exp, &QPushButton::clicked, this, [this] {
            QString f = QFileDialog::getSaveFileName(this, "Export test log", QDir::homePath() + "/kaworu-" +
                                                         QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".log");
            if (f.isEmpty()) return;
            QFile out(f);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Text) || out.write(logView_->toPlainText().toUtf8() + "\n") < 0)
                QMessageBox::warning(this, "Kaworu", "Can't write " + f);
        });
        auto *clr = new QPushButton("Clear");
        connect(clr, &QPushButton::clicked, logView_, &QPlainTextEdit::clear);
        b->addStretch();
        b->addWidget(exp);
        b->addWidget(clr);
        v->addLayout(b);
        right->addWidget(card("Log", v), 2);
    }
    h->addLayout(right, 1);
    return w;
}

// ---------------------------------------------------------------- Advanced tab
QWidget *MainWindow::buildAdvancedTab()
{
    auto *w = new QWidget;
    auto *h = new QHBoxLayout(w);
    h->setContentsMargins(0, 10, 0, 0);
    h->setSpacing(14);
    auto *col1 = new QVBoxLayout, *col2 = new QVBoxLayout;
    {
        auto *g = new QGridLayout;
        g->setVerticalSpacing(8);
        cacheCombo_ = new QComboBox;
        for (int i = 0; i < 4; i++) {
            cacheCombo_->addItem(QStringList { "Disabled", "Write-combine", "Default", "Enabled" }[i]);
            cacheCombo_->setItemData(i, cacheTips[i], Qt::ToolTipRole);
        }
        cacheCombo_->setToolTip(QString("The CPU cache mode used in the test.\n\n") + cacheTips[0] + "\n\n" + cacheTips[1] + "\n\n" + cacheTips[2] + "\n\n" + cacheTips[3]);
        rngCombo_ = new QComboBox;
        rngCombo_->addItems({ "Default", "XORWOW" });
        rngCombo_->setToolTip("The pattern generator.\n[Default] splitmix64 stream, seeded from getrandom() every pass.\n[XORWOW] Marsaglia xorwow, faster on some systems.");
        errCheck_ = new QCheckBox("Stop on error limit");
        errCheck_->setToolTip("Stops the test when the error limit is reached.\nUp to 50 errors are logged to history.");
        errSpin_ = spin(1, 100);
        prioCombo_ = new QComboBox;
        prioCombo_->addItems({ "Idle", "Normal", "High", "Realtime" });
        prioCombo_->setToolTip("Scheduling of the test threads.\nIdle = SCHED_IDLE, High = nice -10 (needs CAP_SYS_NICE),\nRealtime = SCHED_RR (needs root).");
        if (geteuid() != 0) {
            auto *m = qobject_cast<QStandardItemModel *>(prioCombo_->model());
            m->item(3)->setEnabled(false);
            m->item(3)->setToolTip("Needs root");
        }
        pinCheck_ = new QCheckBox("Pin threads to CPUs");
        pinCheck_->setToolTip("One thread per physical core first, then SMT siblings; memory is placed on the thread's NUMA node.");
        lockCheck_ = new QCheckBox("Lock test memory in RAM");
        lockCheck_->setToolTip("mlock() the test memory so none of it is swapped out untested.\nNeeds root, CAP_IPC_LOCK or a large RLIMIT_MEMLOCK.");
        g->addWidget(label("CPU cache"), 0, 0);
        g->addWidget(cacheCombo_, 0, 1);
        g->addWidget(label("RNG mode"), 1, 0);
        g->addWidget(rngCombo_, 1, 1);
        g->addWidget(errCheck_, 2, 0);
        g->addWidget(errSpin_, 2, 1);
        g->addWidget(label("Priority level"), 3, 0);
        g->addWidget(prioCombo_, 3, 1);
        g->addWidget(pinCheck_, 4, 0, 1, 2);
        g->addWidget(lockCheck_, 5, 0, 1, 2);
        g->setColumnStretch(1, 1);
        col1->addWidget(card("Test", g));
    }
    {
        auto *v = new QVBoxLayout;
        fpuCheck_ = new QCheckBox("Stress FPU");
        fpuCheck_->setToolTip("Stresses the floating point unit to increase thermals.\nMay help expose memory controller instability.");
        beepCheck_ = new QCheckBox("Beep on error");
        v->addWidget(fpuCheck_);
        v->addWidget(beepCheck_);
        col1->addWidget(card("Experimental · Sounds", v));
    }
    {
        auto *v = new QVBoxLayout;
        auto *t = label("Drops the page cache and compacts memory so more is free for the test and for huge pages "
                        "(Linux counterpart of KGuiX's \"free system memory\"). Needs root.", "note");
        t->setWordWrap(true);
        v->addWidget(t);
        auto *b = new QPushButton("Drop caches && compact…");
        connect(b, &QPushButton::clicked, this, [this] {
            runAsRoot("Drop caches and compact memory", "sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory");
        });
        v->addWidget(b, 0, Qt::AlignLeft);
        col1->addWidget(card("System memory", v));
        settingsWidgets_.push_back(b);
    }
    col1->addStretch();
    {
        auto *g = new QGridLayout;
        g->setVerticalSpacing(8);
        delaySpin_ = spin(0, 1000, " %");
        delaySpin_->setToolTip("Delays recording max speed until this coverage.\nTest history is not saved until max speed is set.");
        pollSpin_ = spin(10, 1000, " ms");
        pollSpin_->setToolTip("UI refresh interval (10-1000 ms, default 150 ms)");
        pollSet_ = new QPushButton("Set");
        connect(pollSet_, &QPushButton::clicked, this, [this] {
            poll_.setInterval(pollSpin_->value());
            uiToSettings();
        });
        connect(pollSpin_, &QSpinBox::valueChanged, this, [this](int v) { pollSet_->setEnabled(v != poll_.interval()); });
        histCheck_ = new QCheckBox("Log test history");
        histCheck_->setToolTip("Saves test results to the history log. Does not affect existing history.");
        topCheck_ = new QCheckBox("Keep window on top");
        topCheck_->setToolTip("Not honoured by every Wayland compositor");
        posCheck_ = new QCheckBox("Save window position");
        tipCheck_ = new QCheckBox("Show tool tips");
        tipCheck_->setToolTip("Disable to hide me.");
        darkCheck_ = new QCheckBox("Dark theme");
        auto *def = new QPushButton("Set defaults");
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
        g->addWidget(label("Max speed delay"), 0, 0);
        g->addWidget(delaySpin_, 0, 1, 1, 2);
        g->addWidget(label("Refresh interval"), 1, 0);
        g->addWidget(pollSpin_, 1, 1);
        g->addWidget(pollSet_, 1, 2);
        int r = 2;
        for (QCheckBox *c : { histCheck_, topCheck_, posCheck_, tipCheck_, darkCheck_ }) g->addWidget(c, r++, 0, 1, 3);
        g->addWidget(def, r++, 0, 1, 1);
        auto *ver = label("Kaworu v" KAWORU_VERSION "  ·  clean-room Linux successor of KGuiX", "muted");
        g->addWidget(ver, r, 0, 1, 3);
        g->setColumnStretch(1, 1);
        col2->addWidget(card("Options", g));
    }
    col2->addStretch();
    h->addLayout(col1, 1);
    h->addLayout(col2, 1);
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
    return w;
}

// ---------------------------------------------------------------- System tab
QWidget *MainWindow::buildSystemTab()
{
    auto *w = new QWidget;
    auto *h = new QHBoxLayout(w);
    h->setContentsMargins(0, 10, 0, 0);
    h->setSpacing(14);
    auto *col1 = new QVBoxLayout, *col2 = new QVBoxLayout;
    const Topology t = read_topology();
    {
        auto *v = new QVBoxLayout;
        topoTree_ = new QTreeWidget;
        topoTree_->setHeaderLabels({ "Topology", "Details" });
        topoTree_->setAccessibleName("CPU topology");
        auto *cpu = new QTreeWidgetItem(topoTree_, { qs(t.model), QString("%1 threads · %2 cores · %3 NUMA node(s)")
                                                                       .arg(t.cpus.size()).arg(t.physical_cores()).arg(t.nodes) });
        std::map<int, QTreeWidgetItem *> nodes;
        std::map<std::pair<int, int>, QTreeWidgetItem *> cores;
        for (const Cpu &c : t.cpus) {
            auto *&n = nodes[c.node];
            if (!n) n = new QTreeWidgetItem(cpu, { QString("NUMA node %1").arg(c.node), "" });
            auto *&core = cores[{ c.package_id, c.core_id }];
            if (!core) core = new QTreeWidgetItem(n, { QString("Core %1").arg(c.core_id), "" });
            new QTreeWidgetItem(core, { QString("CPU %1").arg(c.id), QString("%1%2").arg(c.smt_primary ? "primary" : "SMT sibling")
                                                                         .arg(c.max_khz ? QString(" · %1 MHz max").arg(c.max_khz / 1000) : "") });
        }
        for (auto &[k, core] : cores) core->setText(1, core->childCount() > 1 ? "SMT" : "");
        auto *caches = new QTreeWidgetItem(topoTree_, { "Caches", "" });
        for (const Cache &c : t.caches)
            new QTreeWidgetItem(caches, { QString("L%1 %2").arg(c.level).arg(qs(c.type)), QString("%1 KB × %2").arg(c.size_kb).arg(c.instances) });
        cpu->setExpanded(true);
        caches->setExpanded(true);
        for (auto &[k, n] : nodes) n->setExpanded(true);
        topoTree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
        v->addWidget(topoTree_);
        col1->addWidget(card("CPU topology", v), 3);
    }
    {
        auto *v = new QVBoxLayout;
        privNote_ = label("", "note");
        privNote_->setWordWrap(true);
        privNote_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->addWidget(privNote_);
        auto *b = new QPushButton("Allow memory locking…");
        b->setToolTip("setcap cap_ipc_lock+ep on kaworu-gui and kaworu-cli (asks for your password via pkexec)");
        connect(b, &QPushButton::clicked, this, [this] {
            QString self = QCoreApplication::applicationFilePath(), cli = QCoreApplication::applicationDirPath() + "/kaworu-cli";
            QString cmd = "setcap cap_ipc_lock+ep '" + self + "'";
            if (QFile::exists(cli)) cmd += " && setcap cap_ipc_lock+ep '" + cli + "'";
            runAsRoot("Allow Kaworu to lock test memory (takes effect after restarting Kaworu)", cmd);
        });
        v->addWidget(b, 0, Qt::AlignLeft);
        col1->addWidget(card("Privileges", v));
    }
    {
        auto *v = new QVBoxLayout;
        sensorTable_ = new QTableWidget(0, 3);
        sensorTable_->setHorizontalHeaderLabels({ "Sensor", "Label", "°C" });
        sensorTable_->setAccessibleName("Temperatures");
        v->addWidget(sensorTable_);
        col2->addWidget(card("Temperatures", v), 3);
    }
    {
        auto *v = new QVBoxLayout;
        std::string why;
        auto dimms = read_dimms(&why);
        dimmTable_ = new QTableWidget((int)dimms.size(), 5);
        dimmTable_->setHorizontalHeaderLabels({ "Slot", "Size", "Type", "Speed", "Part" });
        for (int i = 0; i < (int)dimms.size(); i++) {
            const Dimm &d = dimms[i];
            QStringList cells { qs(d.locator), mb((double)d.size_mb), qs(d.type),
                                QString("%1 MT/s (rated %2)").arg(d.configured_mts).arg(d.speed_mts), qs(d.manufacturer + " " + d.part) };
            for (int c = 0; c < 5; c++) dimmTable_->setItem(i, c, new QTableWidgetItem(cells[c]));
        }
        dimmNote_ = label(dimms.empty() ? qs(why) + ". Run as root to list DIMMs; DIMM temperatures (spd5118/jc42) are under Temperatures." : "", "note");
        dimmNote_->setWordWrap(true);
        dimmNote_->setVisible(dimms.empty());
        dimmTable_->setVisible(!dimms.empty());
        v->addWidget(dimmTable_);
        v->addWidget(dimmNote_);
        col2->addWidget(card("Memory modules", v));
    }
    {
        auto *v = new QVBoxLayout;
        pagesTable_ = new QTableWidget(0, 3);
        pagesTable_->setHorizontalHeaderLabels({ "Page size", "Spec", "Status" });
        pagesTable_->setAccessibleName("Page sizes");
        v->addWidget(pagesTable_);
        col2->addWidget(card("Page sizes", v), 2);
    }
    for (QTableWidget *tw : { sensorTable_, dimmTable_, pagesTable_ }) {
        tw->verticalHeader()->hide();
        tw->setEditTriggers(QAbstractItemView::NoEditTriggers);
        tw->setSelectionMode(QAbstractItemView::NoSelection);
        tw->horizontalHeader()->setStretchLastSection(true);
        tw->setShowGrid(false);
    }
    h->addLayout(col1, 1);
    h->addLayout(col2, 1);
    return w;
}

// ---------------------------------------------------------------- History tab
QWidget *MainWindow::buildHistoryTab()
{
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(0, 10, 0, 0);
    histView_ = new QPlainTextEdit;
    histView_->setReadOnly(true);
    histView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    histView_->setAccessibleName("Test history");
    auto *b = new QHBoxLayout;
    auto *open = new QPushButton("Open log file");
    connect(open, &QPushButton::clicked, this, [this] {
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(qs(hist_.path()))))
            QMessageBox::warning(this, "Kaworu", "Can't open " + qs(hist_.path()));
    });
    auto *exp = new QPushButton("Export…");
    connect(exp, &QPushButton::clicked, this, [this] {
        QString f = QFileDialog::getSaveFileName(this, "Export history", QDir::homePath() + "/kaworu-history.log");
        if (f.isEmpty()) return;
        QFile out(f);
        if (!out.open(QIODevice::WriteOnly) || out.write(QByteArray::fromStdString(hist_.read())) < 0)
            QMessageBox::warning(this, "Kaworu", "Can't write " + f);
    });
    auto *last = new QPushButton("Remove last entry");
    connect(last, &QPushButton::clicked, this, [this] {
        hist_.remove_last();
        reloadHistory();
    });
    auto *all = new QPushButton("Clear all");
    connect(all, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "Kaworu history", "Clear all test history?") != QMessageBox::Yes) return;
        hist_.clear();
        reloadHistory();
    });
    b->addWidget(label(qs(hist_.path()), "muted"), 1);
    for (QPushButton *x : { open, exp, last, all }) b->addWidget(x);
    settingsWidgets_.push_back(last);   // the running test's entry is the last one
    settingsWidgets_.push_back(all);
    v->addLayout(b);
    v->addWidget(card("", [&] {
        auto *l = new QVBoxLayout;
        l->addWidget(histView_);
        return l;
    }()), 1);
    return w;
}

void MainWindow::reloadHistory()
{
    QString t = qs(hist_.read());
    histView_->setPlainText(t.trimmed().isEmpty() ? "No history" : t);
    histView_->verticalScrollBar()->setValue(histView_->verticalScrollBar()->maximum());   // KGuiX ScrollToBottom
}

// ---------------------------------------------------------------- theme
void MainWindow::applyTheme()
{
    pal_ = s_.dark_theme ? Palette::dark() : Palette::light();
    const Palette &p = pal_;
    QPalette qp;
    qp.setColor(QPalette::Window, p.bg);
    qp.setColor(QPalette::WindowText, p.text);
    qp.setColor(QPalette::Base, p.inner);
    qp.setColor(QPalette::AlternateBase, p.panel);
    qp.setColor(QPalette::Text, p.text);
    qp.setColor(QPalette::Button, p.inner);
    qp.setColor(QPalette::ButtonText, p.text);
    qp.setColor(QPalette::Highlight, p.accent);
    qp.setColor(QPalette::HighlightedText, p.bg);
    qp.setColor(QPalette::ToolTipBase, p.panel);
    qp.setColor(QPalette::ToolTipText, p.text);
    qp.setColor(QPalette::PlaceholderText, p.muted);
    qp.setColor(QPalette::Link, p.accent);
    for (auto r : { QPalette::WindowText, QPalette::Text, QPalette::ButtonText }) qp.setColor(QPalette::Disabled, r, p.muted);
    qApp->setPalette(qp);
    auto c = [](const QColor &x) { return x.name(); };
    QString qss = QString(R"(
QWidget#root, QMainWindow { background: %1; }
QLabel#appTitle { font-size: 17pt; font-weight: 800; color: %8; }
QLabel#muted { color: %7; }
QLabel#note { color: %6; font-size: 9pt; }
QLabel#cardTitle { color: %6; font-size: 8.5pt; font-weight: 700; }
QLabel#value { font-size: 12pt; font-weight: 600; }
QLabel#big { font-size: 34pt; font-weight: 800; color: %8; }
QLabel#pill { border-radius: 11px; padding: 3px 14px; font-weight: 700; background: %3; border: 1px solid %4; color: %6; }
QLabel#pill[state="running"] { color: %8; border-color: %8; }
QLabel#pill[state="error"] { color: %10; border-color: %10; }
QLabel#pill[state="pass"] { color: %12; border-color: %12; }
QLabel#pill[state="warn"] { color: %11; border-color: %11; }
QFrame#card { background: %2; border: 1px solid %4; border-radius: 12px; }
QTabWidget::pane { border: none; }
QTabBar::tab { background: transparent; color: %6; padding: 8px 18px; border: none; border-bottom: 2px solid transparent; font-weight: 600; }
QTabBar::tab:selected { color: %5; border-bottom: 2px solid %8; }
QTabBar::tab:hover { color: %5; }
QComboBox, QPlainTextEdit, QTreeWidget, QTableWidget { background: %3; border: 1px solid %4; border-radius: 6px; padding: 3px 6px; selection-background-color: %9; selection-color: %5; }
QComboBox:focus { border-color: %8; }
QSpinBox { min-height: 24px; }
QComboBox QAbstractItemView { background: %2; border: 1px solid %4; selection-background-color: %9; }
QPushButton, QToolButton { background: %3; border: 1px solid %4; border-radius: 6px; padding: 6px 14px; }
QPushButton:hover, QToolButton:hover { border-color: %8; }
QPushButton:focus { border-color: %8; }
QPushButton:disabled { color: %7; border-color: %4; }
QPushButton#start { background: %9; border: 1px solid %8; font-weight: 700; padding: 10px; font-size: 11pt; }
QPushButton#start:disabled { background: %3; border-color: %4; }
QPushButton#stop { font-weight: 700; padding: 10px; font-size: 11pt; }
QPushButton#stop:enabled { border-color: %10; color: %10; }
QHeaderView::section { background: %2; color: %6; border: none; border-bottom: 1px solid %4; padding: 4px; font-weight: 600; }
QToolTip { background: %2; color: %5; border: 1px solid %4; padding: 4px; }
QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }
QScrollBar:vertical { background: %3; width: 10px; margin: 0; border-radius: 5px; }
QScrollBar::handle:vertical { background: %4; border-radius: 5px; min-height: 24px; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; }
)")
                      .arg(c(p.bg), c(p.panel), c(p.inner), c(p.border), c(p.text), c(p.secondary), c(p.muted), c(p.accent),
                           c(p.accentDim), c(p.error), c(p.warn), c(p.ok));
    qApp->setStyleSheet(qss);
    themeBtn_->setText(s_.dark_theme ? "☀" : "☾");
    graph_->setPalette2(p);
    threadGrid_->setPalette2(p);
    refreshPageStatus();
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
    auto *model = qobject_cast<QStandardItemModel *>(pageCombo_->model());
    QStringList pools;
    for (size_t i = 0; i < pageOpts_.size(); i++) {
        const auto &o = pageOpts_[i];
        QColor col = o.usable ? pal_.ok : o.size.kind == PageKind::Hugetlb ? pal_.error : pal_.warn;
        QString tip = qs(o.status);
        if (model && model->item((int)i)) {
            model->item((int)i)->setEnabled(o.usable);
            model->item((int)i)->setIcon(dot(col));
            model->item((int)i)->setToolTip(tip);
        }
        pageChecks_[i]->setIcon(dot(col));
        pageChecks_[i]->setToolTip(tip);
        pageChecks_[i]->setEnabled(o.usable || pageChecks_[i]->isChecked());
        if (o.size.kind == PageKind::Hugetlb)
            pools << QString("%1: %2 of %3 pages free").arg(qs(o.size.name())).arg(o.pool_free).arg(o.pool_total);
    }
    poolNote_->setTextFormat(Qt::RichText);
    poolNote_->setText(QString("<span style='color:%1'>●</span> usable &nbsp; <span style='color:%2'>●</span> needs root &nbsp; "
                               "<span style='color:%3'>●</span> hugetlb pool empty<br>%4")
                           .arg(pal_.ok.name(), pal_.warn.name(), pal_.error.name(), pools.join(" &nbsp;·&nbsp; ")));
    std::string err;
    auto set = Pages::get().parse(s_.page_set, &err);
    QStringList order;
    for (const auto &p : set) order << qs(p.name());
    pageOrder_->setText(err.empty() ? "Order: " + order.join(" → ") + (s_.page_set == "auto" ? "  (auto)" : "") : qs(err));

    if (pagesTable_) {
        pagesTable_->setRowCount((int)pageOpts_.size());
        for (int i = 0; i < (int)pageOpts_.size(); i++) {
            const auto &o = pageOpts_[(size_t)i];
            auto *n = new QTableWidgetItem(dot(o.usable ? pal_.ok : o.size.kind == PageKind::Hugetlb ? pal_.error : pal_.warn), qs(o.size.name()));
            pagesTable_->setItem(i, 0, n);
            pagesTable_->setItem(i, 1, new QTableWidgetItem(qs(o.size.spec())));
            pagesTable_->setItem(i, 2, new QTableWidgetItem(qs(o.status)));
        }
        pagesTable_->resizeColumnsToContents();
    }
}

void MainWindow::refreshSensors()
{
    auto temps = read_temperatures();
    sensorTable_->setRowCount((int)temps.size());
    for (int i = 0; i < (int)temps.size(); i++) {
        sensorTable_->setItem(i, 0, new QTableWidgetItem(qs(temps[(size_t)i].chip)));
        sensorTable_->setItem(i, 1, new QTableWidgetItem(qs(temps[(size_t)i].label)));
        auto *v = new QTableWidgetItem(QString::number(temps[(size_t)i].celsius, 'f', 1));
        v->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        sensorTable_->setItem(i, 2, v);
    }
    sensorTable_->resizeColumnsToContents();
    const Privileges p = read_privileges();
    QString lock = p.root ? "root: test memory is locked in RAM"
                 : p.cap_ipc_lock ? "CAP_IPC_LOCK: test memory is locked in RAM"
                 : p.memlock_cur == UINT64_MAX ? "unlimited RLIMIT_MEMLOCK: test memory is locked in RAM"
                                               : QString("RLIMIT_MEMLOCK is %1 MB and there is no CAP_IPC_LOCK: the kernel may swap test memory out untested.")
                                                     .arg(p.memlock_cur >> 20);
    privNote_->setText(QString("User: %1\nMemory locking: %2\nScheduling: %3")
                           .arg(p.root ? "root" : "unprivileged", lock, p.root || p.cap_sys_nice ? "high and realtime priority available" : "high/realtime priority need root"));
    lockNote_->setText(p.root || p.cap_ipc_lock || p.memlock_cur == UINT64_MAX ? "Memory locking: available"
                                                                                 : "Memory locking unavailable: see System → Privileges");
}

// ---------------------------------------------------------------- idle updates (KGuiX BackgroundUpdater)
void MainWindow::updateIdle()
{
    const MemInfo mi = read_meminfo();
    const double total = (double)(mi.total_kb >> 10), avail = (double)(mi.available_kb >> 10);
    memTotal_->setText(mb(total));
    memFree_->setText(mb(avail) + QString("  (%1 %)").arg(total > 0 ? 100 * avail / total : 0, 0, 'f', 1));
    if (running_) return;
    if (s_.size_auto) {
        QSignalBlocker b(sizeSpin_);
        sizeSpin_->setValue((int)s_.resolved_size_mb((uint64_t)avail));
    }
    const double size = sizeSpin_->value();
    memUsage_ = total > 0 ? 100 * size / total : 0;
    memTest_->setText(mb(size) + QString("  (%1 %)").arg(memUsage_, 0, 'f', 1));
    memThread_->setText(mb(size / std::max(1, threadsSpin_->value())));
    sizeSpin_->setEnabled(!s_.size_auto);
    pctSpin_->setEnabled(s_.size_auto);
    covSpin_->setEnabled(s_.stop_on_coverage);
    durSpin_->setEnabled(s_.stop_on_duration);
    errSpin_->setEnabled(s_.stop_on_error);
    const bool valid = size > 0 && size < avail;
    memTest_->setStyleSheet(valid ? "" : "color:" + pal_.error.name());
    startBtn_->setEnabled(valid);
    startBtn_->setToolTip(valid ? "Start the test" : "Test size must be below the available memory");
    stopBtn_->setEnabled(false);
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
    pill_->style()->unpolish(pill_);
    pill_->style()->polish(pill_);
}

void MainWindow::log(const QString &kind, const QString &text)
{
    QString color = kind == "error" ? pal_.error.name() : kind == "warn" ? pal_.warn.name() : kind == "ok" ? pal_.ok.name() : pal_.secondary.name();
    logView_->appendHtml(QString("<span style='color:%1'>%2</span>&nbsp; <span style='color:%3'>%4</span>")
                             .arg(pal_.muted.name(), QTime::currentTime().toString("HH:mm:ss"), color, text.toHtmlEscaped()));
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
    setPill("Running", "running");
    errVal_->setStyleSheet("");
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
            log("error", QString("ERROR thread %1 · %2 · +0x%3 · expected %4 got %5 · xor %6")
                             .arg(e.thread).arg(qs(e.page)).arg(e.offset, 0, 16)
                             .arg(e.expected, 16, 16, QChar('0')).arg(e.actual, 16, 16, QChar('0'))
                             .arg(e.expected ^ e.actual, 16, 16, QChar('0')));
        graph_->markError(e.time_s);
        seenErrors_++;
    }
    if (s.errors > loggedErrors_) {   // KGuiX error log: first 50, then Game Over
        for (uint64_t n = loggedErrors_ + 1; n <= std::min<uint64_t>(s.errors, 51); n++) {
            if (s_.log_history) hist_.error(n, s.elapsed_s, s.coverage);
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
    errVal_->setStyleSheet(s.errors ? "color:" + pal_.error.name() : "");
    QString page = qs(s.page.name());
    if (s.phases > 1) page += QString(" (%1/%2)").arg(s.phase % s.phases + 1).arg(s.phases);
    if (s.backed_percent >= 0 && s.page.kind == PageKind::Thp) page += QString(" · %1 % backed").arg(s.backed_percent, 0, 'f', 0);
    pageVal_->setText(s.state == State::Allocating ? "allocating…" : page);
    if (s.speed_mb_s > 0) {
        double fin = finish_s(s.coverage, runCfg_.coverage_limit, runCfg_.size_mb, s.speed_mb_s);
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
    if (s_.log_history) hist_.end(s, maxSpeed_, memUsage_);
    threadGrid_->setThreads(s.threads);
    const QString verdict = s.errors ? QString("FAILED: %1 error(s)").arg(s.errors)
                          : s.reason == StopReason::Failure ? "ABORTED"
                          : s.reason == StopReason::User    ? "STOPPED"
                                                            : "PASSED";
    log(s.errors || s.reason == StopReason::Failure ? "error" : "ok",
        QString("%1 · %2 after %3 · coverage %4 % · average %5 MB/s · max %6 MB/s")
            .arg(verdict, qs(to_string(s.reason)), dur(s.elapsed_s)).arg(s.coverage * 100, 0, 'f', 1)
            .arg(QLocale().toString(s.speed_mb_s, 'f', 0), QLocale().toString(maxSpeed_, 'f', 0)));
    setPill(s.errors ? verdict.section(':', 1).trimmed() : verdict == "PASSED" ? "Passed" : verdict == "STOPPED" ? "Stopped" : "Aborted",
            s.errors || s.reason == StopReason::Failure ? "error" : verdict == "PASSED" ? "pass" : "warn");
    setWindowTitle("Kaworu");
    etaVal_->setText("-");
    setRunningUi(false);
    reloadHistory();
    if (QGuiApplication::platformName() != "wayland") activateWindow();   // KGuiX raises the window when a test ends; Wayland forbids it
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    if (eng_.running() &&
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
    check(lastEntry.contains(QRegularExpression(R"(MaxSpeed:\t[0-9]+\.[0-9]{3}$)")), "history numbers use '.' in any locale");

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
    resize(1280, 860);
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
