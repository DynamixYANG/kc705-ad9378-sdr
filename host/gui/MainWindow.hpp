// kc705-gui main window: configuration tool for the KC705 + AD9378-2 board over libkc705.
#pragma once

#include <QMainWindow>

#include <complex>
#include <functional>
#include <vector>

#include "DeviceWorker.hpp"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTabWidget;
class QTableWidget;
class SpectrumView;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(const QString &args, QWidget *parent = nullptr);

private:
    QWidget *buildStatusTab();
    QWidget *buildRfTab();
    QWidget *buildProfileTab();
    QWidget *buildCalTab();
    QWidget *buildJesdTab();
    QWidget *buildBurstTab();
    QWidget *buildRegTab();
    QWidget *buildBistTab();

    // run fn on the UI thread (from a worker task)
    void ui(std::function<void()> fn);
    void logLine(const QString &s);
    void runJob(const QString &what, std::function<void(kc705::Device &, const std::function<void(uint32_t)> &)> fn);

    void onOpened(const QString &desc);
    void pollStatus();
    void refreshAll();
    void refreshRf();
    void refreshProfiles();
    void refreshCals();
    void refreshJesd();
    void doCapture();
    void setConnectedUi(bool on);

    DeviceWorker worker_;
    QTimer *pollTimer_;

    // connection
    QLineEdit *args_;
    QPushButton *connectBtn_;
    QLabel *connState_;
    QTabWidget *tabs_;
    QPlainTextEdit *log_;

    // status
    QLabel *stStep_, *stReady_, *stErr_, *stLo_, *stJesd_, *stTemp_, *stFw_, *stHeartbeat_, *stRate_, *stInfo_;
    QProgressBar *initProgress_;
    QComboBox *initProfile_;
    QCheckBox *autoPoll_;

    // RF
    QDoubleSpinBox *loRf_, *loAux_;
    QLabel *loLock_;
    QDoubleSpinBox *txAtt_[2];
    QComboBox *orxInput_;
    QSpinBox *orxGain_;
    QLabel *orxGainDb_, *rangesLbl_;

    // profile / use case
    QComboBox *profileBox_, *useCaseBox_, *useCaseProfile_;
    QLabel *profileInfo_, *useCaseInfo_;

    // calibration
    QCheckBox *initCal_[16];
    QCheckBox *trackCal_[6];
    QLabel *calStatus_;
    QTableWidget *trackTable_;
    QSpinBox *windowMs_;

    // JESD
    QLabel *jesdStatus_;
    QComboBox *prbsDir_, *prbsOrder_;
    QSpinBox *prbsMs_;
    QLabel *prbsResult_;

    // burst
    QComboBox *capMode_, *capSrc_, *capDecim_, *capView_, *capFft_;
    QSpinBox *capSamples_;
    SpectrumView *spectrum_;
    QLabel *capInfo_;
    std::vector<std::complex<float>> lastCapture_;

    // registers
    QLineEdit *regAddr_, *regValue_;
    QLabel *regResult_;
};
