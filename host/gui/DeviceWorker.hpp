// Runs every libkc705 call on one worker thread, so long RPC jobs (INIT, calibrations) never block the UI.
#pragma once

#include <QObject>
#include <QThread>

#include <atomic>
#include <functional>
#include <memory>

#include "kc705/Device.hpp"

class DeviceWorker : public QObject {
    Q_OBJECT
public:
    using Task = std::function<void(kc705::Device &)>;

    DeviceWorker();
    ~DeviceWorker() override;

    // Open a device from "key=value,key=value" args (transport=pcie|sfp|mock|auto, dev=, addr=, ...).
    void open(const QString &args);
    void close();
    bool isOpen() const { return open_; }
    bool isBusy() const { return busy_ > 0; }

    // Queue fn on the worker thread. Exceptions are reported through error(what, message).
    void post(const QString &what, Task fn);
    // Like post, but dropped when a task is already queued or running (status polling).
    void postIfIdle(const QString &what, Task fn);

signals:
    void opened(QString description);
    void closed();
    void error(QString what, QString message);
    void log(QString message);
    void busyChanged(bool busy);

private:
    void runTask(const QString &what, const Task &fn);

    QThread thread_;
    QObject *ctx_; // lives in thread_, target of queued tasks
    std::unique_ptr<kc705::Device> dev_;
    std::atomic<bool> open_{false};
    std::atomic<int> busy_{0};
};
