#include "DeviceWorker.hpp"

#include <QMetaObject>
#include <QStringList>

#include <exception>

DeviceWorker::DeviceWorker() : ctx_(new QObject)
{
    ctx_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, ctx_, &QObject::deleteLater);
    thread_.setObjectName("kc705-device");
    thread_.start();
}

DeviceWorker::~DeviceWorker()
{
    QMetaObject::invokeMethod(ctx_, [this] { dev_.reset(); }, Qt::BlockingQueuedConnection);
    thread_.quit();
    thread_.wait();
}

static kc705::Args parseArgs(const QString &s)
{
    kc705::Args a;
    for (const QString &kv : s.split(',', Qt::SkipEmptyParts)) {
        const int eq = kv.indexOf('=');
        if (eq < 0) a[kv.trimmed().toStdString()] = "";
        else a[kv.left(eq).trimmed().toStdString()] = kv.mid(eq + 1).trimmed().toStdString();
    }
    return a;
}

void DeviceWorker::open(const QString &args)
{
    busy_++;
    emit busyChanged(true);
    QMetaObject::invokeMethod(ctx_, [this, args] {
        try {
            dev_.reset();
            open_ = false;
            dev_ = std::make_unique<kc705::Device>(parseArgs(args));
            open_ = true;
            const auto &i = dev_->info();
            emit opened(QString("%1 %2, FPGA %3, serial %4")
                            .arg(QString::fromStdString(i.transport), QString::fromStdString(i.address),
                                 QString::fromStdString(i.fpgaVersionString()), QString::fromStdString(i.serial)));
        } catch (const std::exception &e) {
            dev_.reset();
            emit error("open", e.what());
        }
        if (--busy_ == 0) emit busyChanged(false);
    });
}

void DeviceWorker::close()
{
    QMetaObject::invokeMethod(ctx_, [this] {
        dev_.reset();
        open_ = false;
        emit closed();
    });
}

void DeviceWorker::runTask(const QString &what, const Task &fn)
{
    if (!dev_) {
        emit error(what, "not connected");
    } else {
        try {
            fn(*dev_);
        } catch (const std::exception &e) {
            emit error(what, e.what());
        }
    }
    if (--busy_ == 0) emit busyChanged(false);
}

void DeviceWorker::post(const QString &what, Task fn)
{
    if (busy_++ == 0) emit busyChanged(true);
    QMetaObject::invokeMethod(ctx_, [this, what, fn = std::move(fn)] { runTask(what, fn); });
}

void DeviceWorker::postIfIdle(const QString &what, Task fn)
{
    int expected = 0;
    if (!busy_.compare_exchange_strong(expected, 1)) return;
    QMetaObject::invokeMethod(ctx_, [this, what, fn = std::move(fn)] {
        if (!dev_) { // polling while disconnected is not an error
            busy_--;
            return;
        }
        try {
            fn(*dev_);
        } catch (const std::exception &e) {
            emit error(what, e.what());
        }
        busy_--;
    });
}
