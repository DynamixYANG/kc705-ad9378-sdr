#include "MainWindow.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <chrono>
#include <complex>
#include <cstdio>
#include <fstream>

#include "SpectrumView.hpp"
#include "kc705/Burst.hpp"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"

using kc705::Device;

namespace {

// Talise init calibrations (Talise User Guide v4.11 Table 70), same bits as firmware radio.h
struct CalBit {
    const char *name;
    uint32_t bit;
    const char *tip;
};
const CalBit kInitCals[] = {
    {"TX_BB_FILTER", 0x00000001, "Tx baseband filter"},
    {"ADC_TUNER", 0x00000002, "ADC tuner"},
    {"TIA_3DB_CORNER", 0x00000004, "TIA 3 dB corner"},
    {"DC_OFFSET", 0x00000008, "DC offset"},
    {"TX_ATTEN_DELAY", 0x00000010, "Tx attenuation delay"},
    {"FLASH_CAL", 0x00000040, "ADC flash"},
    {"PATH_DELAY", 0x00000080, "path delay"},
    {"TX_LOL_INTERNAL", 0x00000100, "Tx LO leakage, internal loopback"},
    {"TX_LOL_EXTERNAL", 0x00000200, "Tx LO leakage, external: needs the PA loopback"},
    {"TX_QEC_INIT", 0x00000400, "Tx QEC"},
    {"LB_RX_LO_DELAY", 0x00000800, "loopback Rx LO delay"},
    {"LB_RX_QEC_INIT", 0x00001000, "loopback Rx QEC"},
    {"ORX_LO_DELAY", 0x00010000, "ORx LO delay: should not be used (UG Table 70)"},
    {"ORX_QEC_INIT", 0x00020000, "ORx QEC"},
    {"TX_DAC", 0x00040000, "Tx DAC"},
    {"ADC_STITCHING", 0x00080000, "ADC stitching"},
};
const CalBit kTrackCals[] = {
    {"ORx1 QEC", 0x04, ""}, {"ORx2 QEC", 0x08, ""}, {"Tx1 LOL", 0x10, ""},
    {"Tx2 LOL", 0x20, ""},  {"Tx1 QEC", 0x40, ""},  {"Tx2 QEC", 0x80, ""},
};

QString hex(uint32_t v, int w = 8) { return QString("0x%1").arg(v, w, 16, QChar('0')); }

QString mhz(uint64_t hz) { return QString::number(double(hz) / 1e6, 'f', 3) + " MHz"; }

QWidget *vbox(std::initializer_list<QWidget *> ws)
{
    auto *w = new QWidget;
    auto *l = new QVBoxLayout(w);
    for (QWidget *x : ws) l->addWidget(x);
    l->addStretch(1);
    return w;
}

QWidget *hrow(std::initializer_list<QWidget *> ws)
{
    auto *w = new QWidget;
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(0, 0, 0, 0);
    for (QWidget *x : ws) l->addWidget(x);
    l->addStretch(1);
    return w;
}

QLabel *val()
{
    auto *l = new QLabel("-");
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return l;
}

const char *kJesdTx[] = {"WAIT", "CGS", "ILAS", "DATA"};
const char *kJesdRx[] = {"RESET", "PHY", "CGS", "DATA"};

} // namespace

MainWindow::MainWindow(const QString &args, QWidget *parent) : QMainWindow(parent)
{
    setWindowTitle("KC705 + AD9378-2 配置工具");

    auto *central = new QWidget;
    auto *top = new QVBoxLayout(central);

    // connection row
    args_ = new QLineEdit(args.isEmpty() ? "transport=pcie" : args);
    args_->setToolTip("libkc705 参数: transport=pcie|sfp|mock|auto, dev=/dev/xdma0, addr=192.168.10.2 ...");
    connectBtn_ = new QPushButton("连接");
    connectBtn_->setObjectName("connectButton");
    connState_ = new QLabel("未连接");
    auto *connRow = new QHBoxLayout;
    connRow->addWidget(new QLabel("设备:"));
    connRow->addWidget(args_, 1);
    connRow->addWidget(connectBtn_);
    connRow->addWidget(connState_, 2);
    top->addLayout(connRow);

    tabs_ = new QTabWidget;
    tabs_->addTab(buildStatusTab(), "状态");
    tabs_->addTab(buildRfTab(), "射频 LO / 增益");
    tabs_->addTab(buildProfileTab(), "Profile / Use case");
    tabs_->addTab(buildCalTab(), "校准");
    tabs_->addTab(buildJesdTab(), "JESD");
    tabs_->addTab(buildBurstTab(), "采集 / 频谱");
    tabs_->addTab(buildRegTab(), "寄存器");
    tabs_->addTab(buildBistTab(), "BIST");

    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(5000);
    auto *split = new QSplitter(Qt::Vertical);
    split->addWidget(tabs_);
    split->addWidget(log_);
    split->setStretchFactor(0, 4);
    split->setStretchFactor(1, 1);
    top->addWidget(split, 1);
    setCentralWidget(central);
    resize(1000, 760);

    connect(connectBtn_, &QPushButton::clicked, this, [this] {
        if (worker_.isOpen()) {
            worker_.close();
        } else {
            connState_->setText("连接中...");
            worker_.open(args_->text());
        }
    });
    connect(&worker_, &DeviceWorker::opened, this, &MainWindow::onOpened);
    connect(&worker_, &DeviceWorker::closed, this, [this] {
        connState_->setText("未连接");
        setConnectedUi(false);
        logLine("已断开");
    });
    connect(&worker_, &DeviceWorker::error, this, [this](const QString &what, const QString &msg) {
        logLine(QString("[错误] %1: %2").arg(what, msg));
        if (what == "open") connState_->setText("连接失败");
    });
    connect(&worker_, &DeviceWorker::log, this, &MainWindow::logLine);
    connect(&worker_, &DeviceWorker::busyChanged, this,
            [this](bool b) { statusBar()->showMessage(b ? "设备忙..." : "空闲"); });

    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(1000);
    connect(pollTimer_, &QTimer::timeout, this, &MainWindow::pollStatus);
    pollTimer_->start();
    setConnectedUi(false);
}

void MainWindow::ui(std::function<void()> fn) { QMetaObject::invokeMethod(this, std::move(fn), Qt::QueuedConnection); }

void MainWindow::logLine(const QString &s)
{
    log_->appendPlainText(QDateTime::currentDateTime().toString("hh:mm:ss ") + s);
}

void MainWindow::setConnectedUi(bool on)
{
    for (int i = 0; i < tabs_->count(); i++)
        if (tabs_->tabText(i) != "BIST") tabs_->widget(i)->setEnabled(on);
    connectBtn_->setText(on ? "断开" : "连接");
    args_->setEnabled(!on);
}

void MainWindow::onOpened(const QString &desc)
{
    connState_->setText("已连接: " + desc);
    logLine("已连接 " + desc);
    setConnectedUi(true);
    refreshAll();
}

void MainWindow::runJob(const QString &what,
                        std::function<void(Device &, const std::function<void(uint32_t)> &)> fn)
{
    logLine(what + " ...");
    initProgress_->setValue(0);
    worker_.post(what, [this, what, fn](Device &d) {
        fn(d, [this](uint32_t step) {
            ui([this, step] {
                // the 1 s status poll is skipped while the job holds the worker: show the step here
                stStep_->setText(QString("%1 (%2)").arg(QString::fromStdString(kc705::stepName(step))).arg(step));
                stReady_->setText("<b style='color:#c80'>job 运行中</b>");
                initProgress_->setValue(int(step));
                initProgress_->setFormat(QString("%1 (%2/9)").arg(QString::fromStdString(kc705::stepName(step))).arg(step));
            });
        });
        ui([this, what] {
            initProgress_->setValue(9);
            initProgress_->setFormat("完成");
            logLine(what + " 完成");
            refreshAll();
        });
    });
}

// ---- status ---------------------------------------------------------------------------------------

QWidget *MainWindow::buildStatusTab()
{
    auto *g = new QGroupBox("kc705-cfgd 状态");
    auto *f = new QFormLayout(g);
    f->addRow("步骤", stStep_ = val());
    f->addRow("Ready", stReady_ = val());
    f->addRow("错误", stErr_ = val());
    f->addRow("LO 锁定", stLo_ = val());
    f->addRow("JESD", stJesd_ = val());
    f->addRow("AD9378 温度", stTemp_ = val());
    f->addRow("固件 / API / ARM", stFw_ = val());
    f->addRow("固件心跳", stHeartbeat_ = val());
    f->addRow("采样率", stRate_ = val());
    f->addRow("设备", stInfo_ = val());

    auto *ctl = new QGroupBox("Bring-up");
    auto *cl = new QHBoxLayout(ctl);
    initProfile_ = new QComboBox;
    auto *initBtn = new QPushButton("INIT（完整 bring-up）");
    auto *relinkBtn = new QPushButton("重建 JESD 链路");
    auto *resetBtn = new QPushButton("RESET");
    autoPoll_ = new QCheckBox("每秒刷新");
    autoPoll_->setChecked(true);
    initProgress_ = new QProgressBar;
    initProgress_->setRange(0, 9);
    initProgress_->setFormat("%v/9");
    cl->addWidget(new QLabel("Profile"));
    cl->addWidget(initProfile_);
    cl->addWidget(initBtn);
    cl->addWidget(relinkBtn);
    cl->addWidget(resetBtn);
    cl->addWidget(autoPoll_);
    connect(initBtn, &QPushButton::clicked, this, [this] {
        const std::string p = initProfile_->currentText().toStdString();
        runJob("INIT " + initProfile_->currentText(),
               [p](Device &d, const std::function<void(uint32_t)> &prog) { d.rpc().init(p, 180.0, prog); });
    });
    connect(relinkBtn, &QPushButton::clicked, this, [this] {
        runJob("JESD_RELINK", [](Device &d, const std::function<void(uint32_t)> &prog) {
            d.rpc().callJob(KC705_OP_JESD_RELINK, {}, 30.0, prog);
        });
    });
    connect(resetBtn, &QPushButton::clicked, this, [this] {
        worker_.post("RESET", [this](Device &d) {
            d.rpc().call(KC705_OP_RESET);
            ui([this] { logLine("AD9378 保持复位"); });
        });
    });
    return vbox({g, ctl, initProgress_});
}

void MainWindow::pollStatus()
{
    if (!worker_.isOpen() || !autoPoll_->isChecked()) return;
    worker_.postIfIdle("STATUS", [this](Device &d) {
        kc705::RadioStatus s = d.rpc().status();
        const uint32_t hb = d.transport().read32(KC705_SYS_FW_HEARTBEAT);
        const double fs = d.sampleRate();
        ui([this, s, hb, fs] {
            stStep_->setText(QString("%1 (%2)").arg(QString::fromStdString(kc705::stepName(s.step))).arg(s.step));
            stReady_->setText(s.ready ? "<b style='color:green'>READY</b>" : "<b style='color:#b00'>未就绪</b>");
            stErr_->setText(s.errCode ? QString("步骤 %1, 代码 %2").arg(QString::fromStdString(kc705::stepName(s.errStep)), hex(s.errCode, 4))
                                      : "无");
            stLo_->setText(QString("RF %1, AUX %2").arg(s.loLockedMask & 1 ? "锁定" : "未锁", s.loLockedMask & 2 ? "锁定" : "未锁"));
            stJesd_->setText(QString("Tx %1, ORx %2").arg(s.jesdFlags & 1 ? "DATA" : "DOWN", s.jesdFlags & 2 ? "DATA" : "DOWN"));
            stTemp_->setText(QString::number(s.tempMdegc / 1000.0, 'f', 1) + " °C");
            stHeartbeat_->setText(QString::number(hb));
            stRate_->setText(QString::number(fs / 1e6, 'f', 3) + " MSPS");
        });
    });
}

void MainWindow::refreshAll()
{
    worker_.post("VERSION", [this](Device &d) {
        auto v = d.rpc().version();
        const auto &i = d.info();
        QString fw = QString("%1.%2.%3").arg(v[0] >> 24).arg((v[0] >> 16) & 0xFF).arg(v[0] & 0xFFFF);
        QString api = QString("%1.%2.%3.%4").arg(v[1] >> 24).arg((v[1] >> 16) & 0xFF).arg((v[1] >> 8) & 0xFF).arg(v[1] & 0xFF);
        QString arm = QString("%1.%2.%3").arg(v[2] >> 16).arg((v[2] >> 8) & 0xFF).arg(v[2] & 0xFF);
        QString info = QString("%1 %2, FPGA %3, caps %4")
                           .arg(QString::fromStdString(i.transport), QString::fromStdString(i.address),
                                QString::fromStdString(i.fpgaVersionString()), hex(i.caps, 4));
        ui([this, fw, api, arm, info] {
            stFw_->setText(fw + " / " + api + " / " + arm);
            stInfo_->setText(info);
        });
    });
    refreshProfiles();
    refreshRf();
    refreshCals();
    refreshJesd();
    pollStatus();
}

// ---- RF ------------------------------------------------------------------------------------------

QWidget *MainWindow::buildRfTab()
{
    auto *lo = new QGroupBox("LO（改频时固件先关射频，锁定后再开）");
    auto *lf = new QGridLayout(lo);
    loRf_ = new QDoubleSpinBox;
    loAux_ = new QDoubleSpinBox;
    for (auto *s : {loRf_, loAux_}) {
        s->setRange(75, 6000);
        s->setDecimals(3);
        s->setSuffix(" MHz");
        s->setValue(2400);
    }
    auto *setRf = new QPushButton("设置 RF LO");
    auto *setAux = new QPushButton("设置 AUX LO");
    loLock_ = val();
    lf->addWidget(new QLabel("RF PLL（Tx LO）"), 0, 0);
    lf->addWidget(loRf_, 0, 1);
    lf->addWidget(setRf, 0, 2);
    lf->addWidget(new QLabel("AUX PLL（ORx LO，仅 use case 用 AUX 时）"), 1, 0);
    lf->addWidget(loAux_, 1, 1);
    lf->addWidget(setAux, 1, 2);
    lf->addWidget(loLock_, 2, 0, 1, 3);
    auto setLo = [this](uint32_t which, double mhzv) {
        worker_.post("SET_LO", [this, which, mhzv](Device &d) {
            d.rpc().setLo(which, uint64_t(mhzv * 1e6 + 0.5));
            uint64_t rb = d.rpc().getLo(which);
            ui([this, which, rb] {
                logLine(QString("%1 LO 读回 %2").arg(which ? "AUX" : "RF", mhz(rb)));
                refreshRf();
            });
        });
    };
    connect(setRf, &QPushButton::clicked, this, [this, setLo] { setLo(KC705_LO_RF_PLL, loRf_->value()); });
    connect(setAux, &QPushButton::clicked, this, [this, setLo] { setLo(KC705_LO_AUX_LO, loAux_->value()); });

    auto *gain = new QGroupBox("增益");
    auto *gf = new QGridLayout(gain);
    for (int ch = 0; ch < 2; ch++) {
        txAtt_[ch] = new QDoubleSpinBox;
        txAtt_[ch]->setRange(0, 41.95);
        txAtt_[ch]->setDecimals(2);
        txAtt_[ch]->setSingleStep(0.05);
        txAtt_[ch]->setSuffix(" dB");
        auto *b = new QPushButton("设置");
        gf->addWidget(new QLabel(QString("Tx%1 衰减").arg(ch + 1)), ch, 0);
        gf->addWidget(txAtt_[ch], ch, 1);
        gf->addWidget(b, ch, 2);
        connect(b, &QPushButton::clicked, this, [this, ch] {
            const uint32_t mdb = uint32_t(txAtt_[ch]->value() * 1000 + 0.5);
            worker_.post("SET_TX_ATTEN", [this, ch, mdb](Device &d) {
                d.rpc().setTxAtten(ch, mdb);
                uint32_t rb = d.rpc().getTxAtten(ch);
                ui([this, ch, rb] {
                    logLine(QString("Tx%1 衰减读回 %2 dB").arg(ch + 1).arg(rb / 1000.0, 0, 'f', 2));
                    txAtt_[ch]->setValue(rb / 1000.0);
                });
            });
        });
    }
    orxInput_ = new QComboBox;
    orxInput_->addItems({"ORx1", "ORx2"});
    auto *orxSel = new QPushButton("切换 ORx 输入");
    orxSel->setToolTip("ORx 带宽 > 200 MHz 的 profile 会重新跑 bring-up 步骤 2-8");
    orxGain_ = new QSpinBox;
    orxGain_->setRange(195, 255);
    orxGainDb_ = val();
    auto *orxGainBtn = new QPushButton("设置");
    gf->addWidget(new QLabel("ORx 输入"), 2, 0);
    gf->addWidget(orxInput_, 2, 1);
    gf->addWidget(orxSel, 2, 2);
    gf->addWidget(new QLabel("ORx 增益索引"), 3, 0);
    gf->addWidget(orxGain_, 3, 1);
    gf->addWidget(orxGainBtn, 3, 2);
    gf->addWidget(orxGainDb_, 3, 3);
    connect(orxSel, &QPushButton::clicked, this, [this] {
        const uint32_t in = uint32_t(orxInput_->currentIndex());
        runJob(QString("ORX_SELECT ORx%1").arg(in + 1),
               [in](Device &d, const std::function<void(uint32_t)> &prog) { d.rpc().orxSelect(in, 180.0, prog); });
    });
    connect(orxGainBtn, &QPushButton::clicked, this, [this] {
        const uint32_t in = uint32_t(orxInput_->currentIndex()), idx = uint32_t(orxGain_->value());
        worker_.post("SET_ORX_GAIN", [this, in, idx](Device &d) {
            d.rpc().setOrxGainIndex(in, idx);
            auto g = d.rpc().getOrxGain(in);
            ui([this, in, g] {
                logLine(QString("ORx%1 增益读回 index %2 (%3 dB)").arg(in + 1).arg(g.first).arg(g.second / 1000.0, 0, 'f', 1));
                refreshRf();
            });
        });
    });
    rangesLbl_ = val();
    auto *refresh = new QPushButton("读回全部");
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshRf);
    return vbox({lo, gain, rangesLbl_, hrow({refresh})});
}

void MainWindow::refreshRf()
{
    worker_.post("RF readback", [this](Device &d) {
        auto st = d.rpc().status();
        kc705::Ranges r = d.rpc().ranges();
        auto in = d.rpc().orxInput();
        if (!st.ready) {
            ui([this, r, in] {
                rangesLbl_->setText(QString("范围: Tx 衰减 %1-%2 mdB 步进 %3, ORx 索引 %4-%5, LO %6-%7（射频未就绪，读回跳过）")
                                        .arg(r.txAttenMinMdb).arg(r.txAttenMaxMdb).arg(r.txAttenStepMdb)
                                        .arg(r.orxIndexMin).arg(r.orxIndexMax).arg(mhz(r.loMinHz), mhz(r.loMaxHz)));
                orxInput_->setCurrentIndex(int(in.first));
            });
            return;
        }
        uint64_t lo0 = d.rpc().getLo(KC705_LO_RF_PLL), lo1 = d.rpc().getLo(KC705_LO_AUX_LO);
        uint32_t a0 = d.rpc().getTxAtten(0), a1 = d.rpc().getTxAtten(1);
        auto g = d.rpc().getOrxGain(in.first);
        uint32_t locked = st.loLockedMask;
        ui([this, r, in, lo0, lo1, a0, a1, g, locked] {
            loRf_->setValue(lo0 / 1e6);
            loAux_->setValue(lo1 / 1e6);
            loLock_->setText(QString("读回: RF %1 %2, AUX %3 %4").arg(mhz(lo0), locked & 1 ? "锁定" : "未锁", mhz(lo1), locked & 2 ? "锁定" : "未锁"));
            txAtt_[0]->setRange(r.txAttenMinMdb / 1000.0, r.txAttenMaxMdb / 1000.0);
            txAtt_[1]->setRange(r.txAttenMinMdb / 1000.0, r.txAttenMaxMdb / 1000.0);
            txAtt_[0]->setValue(a0 / 1000.0);
            txAtt_[1]->setValue(a1 / 1000.0);
            orxGain_->setRange(int(r.orxIndexMin), int(r.orxIndexMax));
            orxGain_->setValue(int(g.first));
            orxGainDb_->setText(QString("%1 dB（标称）").arg(g.second / 1000.0, 0, 'f', 1));
            orxInput_->setCurrentIndex(int(in.first));
            rangesLbl_->setText(QString("范围: Tx 衰减 %1-%2 mdB 步进 %3, ORx 索引 %4-%5, LO %6-%7; ORx 输入 %8 %9")
                                    .arg(r.txAttenMinMdb).arg(r.txAttenMaxMdb).arg(r.txAttenStepMdb)
                                    .arg(r.orxIndexMin).arg(r.orxIndexMax).arg(mhz(r.loMinHz), mhz(r.loMaxHz))
                                    .arg(in.first + 1).arg(in.second ? "（可在线切换）" : "（切换需重新初始化）"));
        });
    });
}

// ---- profile / use case ---------------------------------------------------------------------------

QWidget *MainWindow::buildProfileTab()
{
    auto *pg = new QGroupBox("Profile");
    auto *pl = new QGridLayout(pg);
    profileBox_ = new QComboBox;
    profileInfo_ = val();
    auto *load = new QPushButton("加载（重跑步骤 2-8）");
    pl->addWidget(profileBox_, 0, 0);
    pl->addWidget(load, 0, 1);
    pl->addWidget(profileInfo_, 1, 0, 1, 2);
    connect(profileBox_, &QComboBox::currentTextChanged, this, [this](const QString &name) {
        if (name.isEmpty()) return;
        worker_.post("PROFILE_INFO", [this, name](Device &d) {
            auto p = d.rpc().profileInfo(name.toStdString());
            ui([this, p] {
                profileInfo_->setText(QString("采样率 %1 MSPS, Tx BW %2 MHz, ORx BW %3 MHz, lane %4 Gb/s")
                                          .arg(p.sampleRate / 1e6).arg(p.txBw / 1e6).arg(p.orxBw / 1e6).arg(p.laneRateKhz / 1e6));
            });
        });
    });
    connect(load, &QPushButton::clicked, this, [this] {
        const std::string n = profileBox_->currentText().toStdString();
        runJob("PROFILE_LOAD " + profileBox_->currentText(),
               [n](Device &d, const std::function<void(uint32_t)> &prog) { d.rpc().profileLoad(n, 180.0, prog); });
    });

    auto *ug = new QGroupBox("Use case 预设（通道、ORx LO 源、校准掩码）");
    auto *ul = new QGridLayout(ug);
    useCaseBox_ = new QComboBox;
    useCaseProfile_ = new QComboBox;
    useCaseInfo_ = val();
    useCaseInfo_->setWordWrap(true);
    auto *apply = new QPushButton("应用");
    ul->addWidget(new QLabel("Use case"), 0, 0);
    ul->addWidget(useCaseBox_, 0, 1);
    ul->addWidget(new QLabel("Profile（空 = 预设推荐）"), 0, 2);
    ul->addWidget(useCaseProfile_, 0, 3);
    ul->addWidget(apply, 0, 4);
    ul->addWidget(useCaseInfo_, 1, 0, 1, 5);
    connect(useCaseBox_, &QComboBox::currentTextChanged, this, [this](const QString &name) {
        if (name.isEmpty()) return;
        worker_.post("USE_CASE_INFO", [this, name](Device &d) {
            auto u = d.rpc().useCaseInfo(name.toStdString());
            ui([this, u] {
                useCaseInfo_->setText(QString("Tx 掩码 %1, ORx %2, ORx LO %3, init cal %4, tracking %5, 推荐 profile %6")
                                          .arg(u.txMask).arg(u.orxEnable ? "开" : "关").arg(u.orxLo ? "AUX PLL" : "RF PLL")
                                          .arg(hex(u.initCals, 5), hex(u.trackCals, 2), QString::fromStdString(u.profile)));
            });
        });
    });
    connect(apply, &QPushButton::clicked, this, [this] {
        const std::string n = useCaseBox_->currentText().toStdString(), p = useCaseProfile_->currentText().toStdString();
        runJob("USE_CASE_SET " + useCaseBox_->currentText(),
               [n, p](Device &d, const std::function<void(uint32_t)> &prog) { d.rpc().useCaseSet(n, p, 180.0, prog); });
    });
    return vbox({pg, ug});
}

void MainWindow::refreshProfiles()
{
    worker_.post("PROFILE_LIST", [this](Device &d) {
        auto pl = d.rpc().profileList();
        auto ul = d.rpc().useCaseList();
        std::string active;
        try {
            active = d.rpc().profileInfo("").name;
        } catch (...) {
        }
        std::string uc = d.rpc().useCaseInfo("").name;
        ui([this, pl, ul, active, uc] {
            for (QComboBox *b : {profileBox_, initProfile_, useCaseProfile_}) {
                const QString keep = b->currentText();
                b->blockSignals(true);
                b->clear();
                if (b == useCaseProfile_) b->addItem("");
                for (const auto &p : pl) b->addItem(QString::fromStdString(p));
                b->setCurrentText(b == useCaseProfile_ ? keep : QString::fromStdString(active));
                b->blockSignals(false);
            }
            useCaseBox_->blockSignals(true);
            useCaseBox_->clear();
            for (const auto &u : ul) useCaseBox_->addItem(QString::fromStdString(u));
            useCaseBox_->setCurrentText(QString::fromStdString(uc));
            useCaseBox_->blockSignals(false);
            emit profileBox_->currentTextChanged(profileBox_->currentText());
            emit useCaseBox_->currentTextChanged(useCaseBox_->currentText());
        });
    });
}

// ---- calibration ---------------------------------------------------------------------------------

QWidget *MainWindow::buildCalTab()
{
    auto *ig = new QGroupBox("Init 校准掩码（下次 INIT / PROFILE_LOAD 用；“立即运行”只跑勾选项）");
    auto *il = new QGridLayout(ig);
    for (int i = 0; i < 16; i++) {
        initCal_[i] = new QCheckBox(kInitCals[i].name);
        initCal_[i]->setToolTip(QString("%1 (%2)").arg(kInitCals[i].tip, hex(kInitCals[i].bit, 5)));
        il->addWidget(initCal_[i], i / 4, i % 4);
    }
    auto mask = [this] {
        uint32_t m = 0;
        for (int i = 0; i < 16; i++)
            if (initCal_[i]->isChecked()) m |= kInitCals[i].bit;
        return m;
    };
    auto *setMask = new QPushButton("设为 INIT 掩码");
    auto *defMask = new QPushButton("恢复默认");
    auto *runNow = new QPushButton("立即运行（CAL_RUN）");
    il->addWidget(hrow({setMask, defMask, runNow}), 4, 0, 1, 4);
    connect(setMask, &QPushButton::clicked, this, [this, mask] {
        const uint32_t m = mask();
        worker_.post("CAL_INIT_MASK_SET", [this, m](Device &d) {
            auto r = d.rpc().call(KC705_OP_CAL_INIT_MASK_SET, {m});
            ui([this, r] { logLine("INIT 校准掩码 " + hex(r.words.at(0), 5)); refreshCals(); });
        });
    });
    connect(defMask, &QPushButton::clicked, this, [this] {
        worker_.post("CAL_INIT_MASK_SET", [this](Device &d) {
            auto r = d.rpc().call(KC705_OP_CAL_INIT_MASK_SET, {0xFFFFFFFFu});
            ui([this, r] { logLine("INIT 校准掩码恢复默认 " + hex(r.words.at(0), 5)); refreshCals(); });
        });
    });
    connect(runNow, &QPushButton::clicked, this, [this, mask] {
        const uint32_t m = mask();
        runJob("CAL_RUN " + hex(m, 5), [m](Device &d, const std::function<void(uint32_t)> &prog) {
            d.rpc().callJob(KC705_OP_CAL_RUN, {m}, 120.0, prog);
        });
    });

    auto *tg = new QGroupBox("Tracking 校准（Tx QEC / LOL 只在 ORx enable 为低时运行，UG p.113）");
    auto *tl = new QGridLayout(tg);
    for (int i = 0; i < 6; i++) {
        trackCal_[i] = new QCheckBox(kTrackCals[i].name);
        tl->addWidget(trackCal_[i], 0, i);
    }
    auto *setTrack = new QPushButton("使能");
    windowMs_ = new QSpinBox;
    windowMs_->setRange(1, 60000);
    windowMs_->setValue(500);
    windowMs_->setSuffix(" ms");
    auto *window = new QPushButton("ORx-off 窗口");
    auto *refresh = new QPushButton("刷新状态");
    tl->addWidget(hrow({setTrack, new QLabel("Tx tracking 窗口"), windowMs_, window, refresh}), 1, 0, 1, 6);
    trackTable_ = new QTableWidget(6, 6);
    trackTable_->setHorizontalHeaderLabels({"错误码", "完成 %", "指标", "迭代", "更新", "待运行掩码"});
    QStringList rows;
    for (const auto &t : kTrackCals) rows << t.name;
    trackTable_->setVerticalHeaderLabels(rows);
    trackTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    tl->addWidget(trackTable_, 2, 0, 1, 6);
    calStatus_ = val();
    connect(setTrack, &QPushButton::clicked, this, [this] {
        uint32_t m = 0;
        for (int i = 0; i < 6; i++)
            if (trackCal_[i]->isChecked()) m |= kTrackCals[i].bit;
        worker_.post("TRACK_CAL_ENABLE", [this, m](Device &d) {
            uint32_t r = d.rpc().trackCalEnable(m);
            ui([this, r] { logLine("tracking 掩码 " + hex(r, 2)); refreshCals(); });
        });
    });
    connect(window, &QPushButton::clicked, this, [this] {
        const uint32_t ms = uint32_t(windowMs_->value());
        runJob(QString("TRACK_CAL_RUN_WINDOW %1 ms").arg(ms), [ms](Device &d, const std::function<void(uint32_t)> &prog) {
            d.rpc().callJob(KC705_OP_TRACK_CAL_RUN_WINDOW, {ms}, 70.0, prog);
        });
    });
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshCals);
    return vbox({ig, tg, calStatus_});
}

void MainWindow::refreshCals()
{
    worker_.post("calibration readback", [this](Device &d) {
        uint32_t initMask = d.rpc().call(KC705_OP_CAL_INIT_MASK_GET).words.at(0);
        auto st = d.rpc().status();
        uint32_t track = 0, done = 0, err = 0;
        std::vector<std::vector<uint32_t>> rows(6);
        bool haveStatus = false;
        if (st.ready) {
            track = d.rpc().trackCalGet();
            auto cs = d.rpc().call(KC705_OP_CAL_STATUS).words;
            done = cs.at(0);
            err = cs.at(1);
            haveStatus = true;
            for (int i = 0; i < 6; i++) {
                try {
                    rows[i] = d.rpc().call(KC705_OP_TRACK_CAL_STATUS, {kTrackCals[i].bit}).words;
                } catch (const std::exception &) {
                }
            }
        }
        ui([this, initMask, track, done, err, rows, haveStatus] {
            for (int i = 0; i < 16; i++) initCal_[i]->setChecked(initMask & kInitCals[i].bit);
            for (int i = 0; i < 6; i++) trackCal_[i]->setChecked(track & kTrackCals[i].bit);
            calStatus_->setText(haveStatus ? QString("INIT 掩码 %1；上电以来完成 %2，失败 %3").arg(hex(initMask, 5), hex(done, 5), hex(err, 5))
                                           : QString("INIT 掩码 %1（射频未就绪）").arg(hex(initMask, 5)));
            for (int r = 0; r < 6; r++)
                for (int c = 0; c < 6; c++) {
                    QString t = size_t(c) < rows[r].size() ? (c == 5 ? hex(rows[r][c], 2) : QString::number(rows[r][c])) : "-";
                    trackTable_->setItem(r, c, new QTableWidgetItem(t));
                }
        });
    });
}

// ---- JESD ----------------------------------------------------------------------------------------

QWidget *MainWindow::buildJesdTab()
{
    auto *sg = new QGroupBox("链路状态");
    auto *sl = new QVBoxLayout(sg);
    jesdStatus_ = val();
    jesdStatus_->setWordWrap(true);
    auto *refresh = new QPushButton("刷新");
    auto *relink = new QPushButton("重建链路（JESD_RELINK）");
    sl->addWidget(jesdStatus_);
    sl->addWidget(hrow({refresh, relink}));
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshJesd);
    connect(relink, &QPushButton::clicked, this, [this] {
        runJob("JESD_RELINK", [](Device &d, const std::function<void(uint32_t)> &prog) {
            d.rpc().callJob(KC705_OP_JESD_RELINK, {}, 30.0, prog);
        });
    });

    auto *pg = new QGroupBox("PRBS（板上后端暂不支持：需要 FPGA 收发器 PRBS）");
    auto *pl = new QHBoxLayout(pg);
    prbsDir_ = new QComboBox;
    prbsDir_->addItems({"Tx 链路", "ORx 链路"});
    prbsOrder_ = new QComboBox;
    prbsOrder_->addItems({"7", "15", "31"});
    prbsOrder_->setCurrentIndex(2);
    prbsMs_ = new QSpinBox;
    prbsMs_->setRange(1, 60000);
    prbsMs_->setValue(1000);
    prbsMs_->setSuffix(" ms");
    auto *run = new QPushButton("运行");
    prbsResult_ = val();
    pl->addWidget(prbsDir_);
    pl->addWidget(new QLabel("阶数"));
    pl->addWidget(prbsOrder_);
    pl->addWidget(prbsMs_);
    pl->addWidget(run);
    pl->addWidget(prbsResult_, 1);
    connect(run, &QPushButton::clicked, this, [this] {
        const uint32_t dir = uint32_t(prbsDir_->currentIndex()), order = prbsOrder_->currentText().toUInt(),
                       ms = uint32_t(prbsMs_->value());
        worker_.post("JESD_PRBS", [this, dir, order, ms](Device &d) {
            d.rpc().callJob(KC705_OP_JESD_PRBS, {dir, order, ms}, ms / 1000.0 + 30.0);
            auto e = d.rpc().call(KC705_OP_JESD_PRBS_RESULT).words;
            ui([this, e] {
                prbsResult_->setText(QString("误码 lane0-3: %1 %2 %3 %4").arg(e.at(0)).arg(e.at(1)).arg(e.at(2)).arg(e.at(3)));
            });
        });
    });
    return vbox({sg, pg});
}

void MainWindow::refreshJesd()
{
    worker_.post("JESD_STATUS", [this](Device &d) {
        if (!d.rpc().status().ready) {
            ui([this] { jesdStatus_->setText("射频未就绪"); });
            return;
        }
        auto w = d.rpc().call(KC705_OP_JESD_STATUS).words;
        ui([this, w] {
            if (w.size() < 5) return;
            jesdStatus_->setText(QString("FPGA Tx: %1 (%2)；FPGA ORx: %3 (%4)<br>AD9378 deframer A %5（期望 & 0xF7 = 0x86）%6；framer B %7；lane %8")
                                     .arg(kJesdTx[w[0] & 3]).arg(w[0]).arg(kJesdRx[w[1] & 3]).arg(w[1])
                                     .arg(hex(w[2], 4), (w[2] & 0xF7) == 0x86 ? "OK" : "<b style='color:#b00'>异常</b>")
                                     .arg(hex(w[3], 2), hex(w[4], 2)));
        });
    });
}

// ---- burst capture -------------------------------------------------------------------------------

QWidget *MainWindow::buildBurstTab()
{
    auto *g = new QGroupBox("ORx 采集（采集时占用 ORX.SRC / ORX.DECIM，请先停掉其他流）");
    auto *l = new QHBoxLayout(g);
    capMode_ = new QComboBox;
    capMode_->addItems({"ORx 流", "DDR3 burst"});
    capMode_->setToolTip("ORx 流：直接按 ORX.DECIM 速率收 N 个样点（/1 超过 PCIe 能力，用 /2 及以上）。\n"
                         "DDR3 burst：线速采到 DDR3 再读回。");
    capSrc_ = new QComboBox;
    capSrc_->addItems({"0 JESD ORx", "1 时间斜坡", "2 Tx 数字环回", "3 DDR3"});
    capDecim_ = new QComboBox;
    capDecim_->addItems({"/1", "/2", "/4", "/8"});
    capDecim_->setCurrentIndex(3); // 61.44 MSPS: fits the PCIe and UDP links
    capSamples_ = new QSpinBox;
    capSamples_->setRange(1024, 4 * 1024 * 1024);
    capSamples_->setValue(65536);
    capSamples_->setSingleStep(4096);
    capFft_ = new QComboBox;
    for (int n = 1024; n <= 65536; n *= 2) capFft_->addItem(QString::number(n));
    capFft_->setCurrentText("8192");
    capView_ = new QComboBox;
    capView_->addItems({"频谱", "时域 I/Q"});
    auto *cap = new QPushButton("采集");
    auto *save = new QPushButton("保存 .cf32");
    l->addWidget(capMode_);
    l->addWidget(new QLabel("源"));
    l->addWidget(capSrc_);
    l->addWidget(new QLabel("抽取"));
    l->addWidget(capDecim_);
    l->addWidget(new QLabel("样点"));
    l->addWidget(capSamples_);
    l->addWidget(new QLabel("FFT"));
    l->addWidget(capFft_);
    l->addWidget(capView_);
    l->addWidget(cap);
    l->addWidget(save);
    spectrum_ = new SpectrumView;
    capInfo_ = val();
    connect(cap, &QPushButton::clicked, this, &MainWindow::doCapture);
    connect(capView_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int i) {
        spectrum_->setMode(i ? SpectrumView::Mode::Time : SpectrumView::Mode::Spectrum);
    });
    connect(capFft_, &QComboBox::currentTextChanged, this, [this](const QString &t) { spectrum_->setFftSize(t.toInt()); });
    connect(save, &QPushButton::clicked, this, [this] {
        const QString fn = QFileDialog::getSaveFileName(this, "保存采集（complex float32）", "capture.cf32");
        if (fn.isEmpty()) return;
        std::ofstream f(fn.toStdString(), std::ios::binary);
        if (f) f.write(reinterpret_cast<const char *>(lastCapture_.data()), std::streamsize(lastCapture_.size() * sizeof(lastCapture_[0])));
        logLine(f ? "已保存 " + fn : "保存失败 " + fn);
    });
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    v->addWidget(g);
    v->addWidget(spectrum_, 1);
    v->addWidget(capInfo_);
    return w;
}

void MainWindow::doCapture()
{
    const uint32_t src = uint32_t(capSrc_->currentIndex()), log2 = uint32_t(capDecim_->currentIndex());
    const size_t n = size_t(capSamples_->value());
    const int mode = capMode_->currentIndex();
    capInfo_->setText("采集中...");
    worker_.post("capture", [this, src, log2, n, mode](Device &d) {
        auto &t = d.transport();
        const uint32_t oldSrc = t.read32(KC705_ORX_SRC);
        const unsigned oldTx = d.txRateLog2(), oldOrx = d.orxRateLog2();
        t.write32(KC705_ORX_SRC, src);
        if (d.hasResampler()) d.setRateLog2(oldTx, log2);
        const double fs = d.sampleRate() / double(1u << (d.hasResampler() ? log2 : 0));
        const bool burst = mode == 1;
        std::vector<std::complex<float>> x(n + 64);
        void *buffs[1] = {x.data()};
        uint64_t first = 0;
        size_t got = 0;
        auto restore = [&] {
            t.write32(KC705_ORX_SRC, oldSrc);
            if (d.hasResampler()) d.setRateLog2(oldTx, oldOrx);
        };
        try {
            if (burst) {
                kc705::BurstManager b(t);
                kc705::BurstArm a;
                a.play = false;
                a.capture = true;
                a.immediate = true;
                a.captureTimes = n;
                a.captureChans = {0};
                b.arm(a);
                if (!b.waitDone(10.0)) throw kc705::Error("burst capture did not finish (BURST.STATUS " + std::to_string(b.status()) + ")");
                got = b.readback(kc705::HostFormat::CF32, buffs, x.size(), first, 10.0);
            } else {
                auto rx = d.makeRx({0}, kc705::HostFormat::CF32, KC705_FORMAT_SC16);
                rx->start(false, 0, n);
                bool firstPkt = true;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (got < n) {
                    void *p[1] = {x.data() + got};
                    int flags = 0;
                    uint64_t ticks = 0;
                    int r = rx->read(p, n - got, flags, ticks, 100000);
                    if (r == kc705::kTimeout) {
                        if (std::chrono::steady_clock::now() > deadline) throw kc705::Error("ORx capture timed out");
                        continue;
                    }
                    if (r < 0) throw kc705::Error("ORx capture failed (code " + std::to_string(r) + "): try a higher decimation");
                    if (firstPkt) first = ticks;
                    firstPkt = false;
                    got += size_t(r);
                    if (flags & kc705::kFlagEndBurst) break;
                }
                rx->stop();
            }
        } catch (...) {
            restore();
            throw;
        }
        restore();
        x.resize(got);
        ui([this, x = std::move(x), fs, first, got]() mutable {
            lastCapture_ = x;
            spectrum_->setData(std::move(x), fs);
            capInfo_->setText(QString("%1 样点 @ %2 MSPS，首样点时间戳 %3；峰值 %4 dBFS @ %5 MHz")
                                  .arg(got).arg(fs / 1e6, 0, 'f', 3).arg(qulonglong(first))
                                  .arg(spectrum_->peakDbfs(), 0, 'f', 1).arg(spectrum_->peakHz() / 1e6, 0, 'f', 3));
            logLine(QString("采集完成 %1 样点").arg(got));
        });
    });
}

// ---- registers -----------------------------------------------------------------------------------

QWidget *MainWindow::buildRegTab()
{
    auto *g = new QGroupBox("FPGA 寄存器（BAR0 / UDP 控制口偏移，见 docs/regmap/regmap.yaml）");
    auto *l = new QHBoxLayout(g);
    regAddr_ = new QLineEdit("0x00000000");
    regValue_ = new QLineEdit("0x00000000");
    auto *rd = new QPushButton("读");
    auto *wr = new QPushButton("写");
    regResult_ = val();
    l->addWidget(new QLabel("地址"));
    l->addWidget(regAddr_);
    l->addWidget(rd);
    l->addWidget(new QLabel("值"));
    l->addWidget(regValue_);
    l->addWidget(wr);
    l->addWidget(regResult_, 1);
    connect(rd, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const uint32_t a = regAddr_->text().toUInt(&ok, 0);
        if (!ok) return;
        worker_.post("read32", [this, a](Device &d) {
            const uint32_t v = d.transport().read32(a);
            ui([this, a, v] {
                regResult_->setText(hex(a) + " = " + hex(v));
                logLine("读 " + hex(a) + " = " + hex(v));
            });
        });
    });
    connect(wr, &QPushButton::clicked, this, [this] {
        bool ok1 = false, ok2 = false;
        const uint32_t a = regAddr_->text().toUInt(&ok1, 0), v = regValue_->text().toUInt(&ok2, 0);
        if (!ok1 || !ok2) return;
        worker_.post("write32", [this, a, v](Device &d) {
            d.transport().write32(a, v);
            const uint32_t rb = d.transport().read32(a);
            ui([this, a, v, rb] {
                regResult_->setText(hex(a) + " <- " + hex(v) + "，读回 " + hex(rb));
                logLine("写 " + hex(a) + " <- " + hex(v) + "，读回 " + hex(rb));
            });
        });
    });
    auto *note = new QLabel("快捷: SYS.SCRATCH = 0x18，SYS.FW_HEARTBEAT = 0x30，ORX.SRC = 0x4030，ORX.DECIM = 0x4034");
    return vbox({g, note});
}

// ---- BIST (reserved) -----------------------------------------------------------------------------

QWidget *MainWindow::buildBistTab()
{
    // Layout follows docs/handover/bist-debug-plan.md. Everything is disabled until the firmware / FPGA
    // backend exists (BIST work is paused).
    const QString off = "后端未实现（BIST 暂停，见 docs/handover/bist-debug-plan.md）";
    auto disable = [&off](QGroupBox *g) {
        g->setEnabled(false);
        g->setToolTip(off);
        return g;
    };

    auto *p0 = new QGroupBox("P0 不改 FPGA：采集 / FFT、遥测、LO 在线重配、Tx NCO 单音");
    {
        auto *l = new QGridLayout(p0);
        auto *tap = new QComboBox;
        tap->addItems({"orx_jesd（ORX.SRC=0, DECIM=0）", "orx_host（ORX.SRC=0, DECIM=n）", "tx_jesd（ORX.SRC=2, DECIM=0）"});
        auto *n = new QSpinBox;
        n->setRange(1024, 1 << 24);
        n->setValue(65536);
        auto *fftN = new QComboBox;
        for (int k = 1024; k <= 65536; k *= 2) fftN->addItem(QString::number(k));
        auto *win = new QComboBox;
        win->addItems({"blackman-harris", "hann", "flattop", "rect"});
        auto *avg = new QComboBox;
        avg->addItems({"welch", "none"});
        auto *trig = new QComboBox;
        trig->addItems({"now", "时间戳", "PPS"});
        l->addWidget(new QLabel("采集点"), 0, 0);
        l->addWidget(tap, 0, 1);
        l->addWidget(new QLabel("样点"), 0, 2);
        l->addWidget(n, 0, 3);
        l->addWidget(new QLabel("触发"), 0, 4);
        l->addWidget(trig, 0, 5);
        l->addWidget(new QLabel("FFT"), 1, 0);
        l->addWidget(fftN, 1, 1);
        l->addWidget(new QLabel("窗"), 1, 2);
        l->addWidget(win, 1, 3);
        l->addWidget(new QLabel("平均"), 1, 4);
        l->addWidget(avg, 1, 5);
        l->addWidget(new QCheckBox("指标: SFDR / SNR / SINAD / 镜像 / DC / 噪底（--json）"), 2, 0, 1, 3);
        l->addWidget(new QPushButton("采集并分析"), 2, 5);
        auto *mon = new QCheckBox("遥测 mon：温度、衰减、增益、PLL 锁定、Tx JESD 输入功率、AuxADC");
        l->addWidget(mon, 3, 0, 1, 4);
        auto *lo = new QDoubleSpinBox;
        lo->setRange(75, 6000);
        lo->setSuffix(" MHz");
        lo->setValue(2400);
        l->addWidget(new QLabel("LO 在线重配（射频开着）"), 4, 0);
        l->addWidget(lo, 4, 1);
        l->addWidget(new QPushButton("重配"), 4, 2);
        auto *nco = new QDoubleSpinBox;
        nco->setRange(-245, 245);
        nco->setSuffix(" MHz");
        nco->setValue(10);
        auto *ncoLvl = new QDoubleSpinBox;
        ncoLvl->setRange(-60, 0);
        ncoLvl->setSuffix(" dBFS");
        ncoLvl->setValue(-6);
        auto *ncoCh = new QComboBox;
        ncoCh->addItems({"Tx1", "Tx2"});
        l->addWidget(new QLabel("Tx NCO 单音（TALISE_enableTxNco）"), 5, 0);
        l->addWidget(ncoCh, 5, 1);
        l->addWidget(nco, 5, 2);
        l->addWidget(ncoLvl, 5, 3);
        l->addWidget(new QPushButton("开启"), 5, 4);
        l->addWidget(new QPushButton("关闭"), 5, 5);
    }
    auto *p1 = new QGroupBox("P1 FPGA DBG 块：采集点、双点同时采集、环回");
    {
        auto *l = new QGridLayout(p1);
        const QStringList taps = {"0 ORX_JESD", "1 ORX_SRC", "2 ORX_HOST", "3 TX_JESD", "4 TX_HOST", "5 TX_LB_SRC", "6 RAMP"};
        auto *ta = new QComboBox;
        ta->addItems(taps);
        auto *tb = new QComboBox;
        tb->addItems(QStringList{"（单点）"} + taps);
        auto *txch = new QComboBox;
        txch->addItems({"Tx1", "Tx2"});
        l->addWidget(new QLabel("采集点 A"), 0, 0);
        l->addWidget(ta, 0, 1);
        l->addWidget(new QLabel("采集点 B（双点）"), 0, 2);
        l->addWidget(tb, 0, 3);
        l->addWidget(new QLabel("Tx 通道"), 0, 4);
        l->addWidget(txch, 0, 5);
        l->addWidget(new QCheckBox("B/A 复增益、相位、整样点延迟（互相关）"), 1, 0, 1, 3);
        auto *lb = new QComboBox;
        lb->addItems({"关闭", "A ORx→Tx JESD（设备速率）", "B 降采样后→插值前（主机速率）", "C 接口环回 Tx→ORx（主机速率）",
                      "D Tx→ORx（已有，ORX.SRC=2）"});
        auto *gain = new QDoubleSpinBox;
        gain->setRange(0, 1);
        gain->setDecimals(4);
        gain->setValue(0);
        gain->setToolTip("LB_GAIN Q1.15，复位值 0（静音）");
        auto *delay = new QSpinBox;
        delay->setRange(0, 255);
        auto *timeout = new QSpinBox;
        timeout->setRange(0, 3600);
        timeout->setValue(10);
        timeout->setSuffix(" s");
        l->addWidget(new QLabel("环回模式"), 2, 0);
        l->addWidget(lb, 2, 1, 1, 2);
        l->addWidget(new QLabel("LB_GAIN"), 2, 3);
        l->addWidget(gain, 2, 4);
        l->addWidget(new QLabel("LB_DELAY（拍）"), 3, 0);
        l->addWidget(delay, 3, 1);
        l->addWidget(new QLabel("看门狗"), 3, 2);
        l->addWidget(timeout, 3, 3);
        l->addWidget(new QLabel("ARM 前检查 Tx 衰减 ≥ 20 dB"), 3, 4);
        l->addWidget(new QPushButton("LOOPBACK_ARM"), 4, 4);
        l->addWidget(new QPushButton("静音"), 4, 5);
    }
    auto *p2 = new QGroupBox("P2 功率计与 XADC");
    {
        auto *l = new QGridLayout(p2);
        const QStringList pts = {"ORX_JESD", "ORX_HOST", "TX1_JESD", "TX2_JESD", "TX_HOST"};
        auto *tbl = new QTableWidget(int(pts.size()), 5);
        tbl->setHorizontalHeaderLabels({"平均 dBFS", "峰值", "削波计数", "DC I", "DC Q"});
        tbl->setVerticalHeaderLabels(pts);
        tbl->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        tbl->setMaximumHeight(180);
        auto *log2n = new QSpinBox;
        log2n->setRange(10, 24);
        log2n->setValue(16);
        auto *clip = new QSpinBox;
        clip->setRange(1, 32767);
        clip->setValue(32767);
        l->addWidget(tbl, 0, 0, 1, 6);
        l->addWidget(new QLabel("PM_LOG2N"), 1, 0);
        l->addWidget(log2n, 1, 1);
        l->addWidget(new QLabel("PM_CLIP"), 1, 2);
        l->addWidget(clip, 1, 3);
        l->addWidget(new QCheckBox("与 TALISE_getTxSamplePower 交叉验证"), 1, 4, 1, 2);
        l->addWidget(new QLabel("XADC: FPGA 温度 / VCCINT / VCCAUX / VCCBRAM"), 2, 0, 1, 4);
        l->addWidget(new QPushButton("读取"), 2, 5);
    }
    auto *note = new QLabel("<i>" + off + "。选项按设计文档预留，后端完成后接到 RPC / DBG / MON 寄存器。</i>");
    note->setWordWrap(true);
    return vbox({note, disable(p0), disable(p1), disable(p2)});
}
