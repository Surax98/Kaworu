// Kaworu main window. The engine runs on its own threads; a QTimer (UI refresh interval) polls
// snapshots, so the UI thread never waits on test work.
#pragma once
#include "options.h"
#include "widgets.h"
#include <QMainWindow>
#include <QTimer>
#include <vector>

class QCheckBox;
class QComboBox;
class QFrame;
class QGridLayout;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTableWidget;
class QTabWidget;
class QToolButton;
class QTreeWidget;

class MainWindow : public QMainWindow {
public:
    MainWindow();
    ~MainWindow() override;
    int selfTest(const QString &screenshot);   // scripted start/stop/iterate/error cycles; 0 = all good

protected:
    void closeEvent(QCloseEvent *e) override;

private:
    QWidget *buildTestTab();
    QWidget *buildAdvancedTab();
    QWidget *buildSystemTab();
    QWidget *buildHistoryTab();
    QFrame *card(const QString &title, QLayout *body);

    void applyTheme();
    void settingsToUi();
    void uiToSettings();
    void buildPageOptions();
    void refreshPageStatus();
    void refreshSensors();
    void updateIdle();
    void setRunningUi(bool running);
    void tick();
    void start();
    void stop();
    void finished();
    void log(const QString &kind, const QString &text);
    void reloadHistory();
    void runAsRoot(const QString &what, const QString &cmd);
    void setPill(const QString &text, const QString &state);

    kaworu::Settings s_;
    kaworu::Engine eng_;
    kaworu::History hist_;
    kaworu::RateMeter rate_;
    kaworu::Config runCfg_;
    Palette pal_;
    QTimer poll_, saveTimer_, slowTimer_;
    bool loading_ = false, running_ = false;
    double maxSpeed_ = 0, lastGraphT_ = -1, memUsage_ = 0;
    size_t seenErrors_ = 0;
    uint64_t loggedErrors_ = 0;
    unsigned injectErrors_ = 0;   // self-test only
    std::vector<kaworu::PageOption> pageOpts_;

    // header
    QLabel *pill_ = nullptr;
    QToolButton *themeBtn_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    // test tab
    QLabel *memTotal_ = nullptr, *memFree_ = nullptr, *memTest_ = nullptr, *memThread_ = nullptr, *lockNote_ = nullptr;
    QSpinBox *sizeSpin_ = nullptr, *pctSpin_ = nullptr, *threadsSpin_ = nullptr, *covSpin_ = nullptr, *durSpin_ = nullptr, *rotateSpin_ = nullptr;
    QCheckBox *autoCheck_ = nullptr, *covCheck_ = nullptr, *durCheck_ = nullptr;
    QRadioButton *pageManual_ = nullptr, *pageIterate_ = nullptr;
    QComboBox *pageCombo_ = nullptr;
    QWidget *pageChecksBox_ = nullptr;
    QGridLayout *pageGrid_ = nullptr;
    std::vector<QCheckBox *> pageChecks_;
    QLabel *pageOrder_ = nullptr, *poolNote_ = nullptr;
    QPushButton *startBtn_ = nullptr, *stopBtn_ = nullptr;
    QLabel *covBig_ = nullptr, *durVal_ = nullptr, *speedVal_ = nullptr, *rateVal_ = nullptr, *maxVal_ = nullptr, *errVal_ = nullptr, *pageVal_ = nullptr, *etaVal_ = nullptr, *modeVal_ = nullptr;
    RateGraph *graph_ = nullptr;
    ThreadGrid *threadGrid_ = nullptr;
    QPlainTextEdit *logView_ = nullptr;
    std::vector<QWidget *> settingsWidgets_;   // disabled while a test runs
    // advanced tab
    QComboBox *cacheCombo_ = nullptr, *rngCombo_ = nullptr, *prioCombo_ = nullptr;
    QCheckBox *errCheck_ = nullptr, *fpuCheck_ = nullptr, *beepCheck_ = nullptr, *pinCheck_ = nullptr, *lockCheck_ = nullptr, *histCheck_ = nullptr, *topCheck_ = nullptr, *posCheck_ = nullptr, *tipCheck_ = nullptr, *darkCheck_ = nullptr;
    QSpinBox *errSpin_ = nullptr, *delaySpin_ = nullptr, *pollSpin_ = nullptr;
    QPushButton *pollSet_ = nullptr;
    // system tab
    QTreeWidget *topoTree_ = nullptr;
    QTableWidget *sensorTable_ = nullptr, *dimmTable_ = nullptr, *pagesTable_ = nullptr;
    QLabel *dimmNote_ = nullptr, *privNote_ = nullptr;
    // history tab
    QPlainTextEdit *histView_ = nullptr;
};
