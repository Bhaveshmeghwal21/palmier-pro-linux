// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/QtMainThreadInvoker.hpp"

#include <chrono>
#include <future>
#include <memory>
#include <utility>

#include <QCoreApplication>
#include <QEvent>
#include <QEventLoop>
#include <QMetaObject>
#include <QThread>
#include <QTimer>
#include <gtest/gtest.h>

namespace palmier::app {
namespace {

using namespace std::chrono_literals;
using services::Json;

class QtMainThreadInvokerTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (QCoreApplication::instance() == nullptr) {
            app_ = std::make_unique<QCoreApplication>(argc_, argv_);
        }
    }

private:
    int argc_ = 1;
    char name_[32] = "qt_main_thread_invoker_test";
    char* argv_[2] = {name_, nullptr};
    std::unique_ptr<QCoreApplication> app_;
};

Result<Json> invokeWhileProcessingEvents(const services::MainThreadInvoker& invoke,
                                         std::function<Result<Json>()> work) {
    QEventLoop loop;
    auto worker = std::async(std::launch::async, [&] {
        auto result = invoke(std::move(work), 2s);
        QMetaObject::invokeMethod(&loop, [&loop] { loop.quit(); }, Qt::QueuedConnection);
        return result;
    });
    QTimer::singleShot(3000, &loop, &QEventLoop::quit);
    loop.exec();
    return worker.get();
}

TEST_F(QtMainThreadInvokerTest, RunsAWorkerCallOnTheQtOwnerThread) {
    QObject receiver;
    QtMainThreadInvoker dispatcher(receiver);
    const auto result = invokeWhileProcessingEvents(dispatcher.asInvoker(), [&] {
        return Json(QThread::currentThread() == receiver.thread());
    });
    ASSERT_TRUE(result.isOk());
    EXPECT_TRUE(result.value().asBool());
}

TEST_F(QtMainThreadInvokerTest, ExpiredQueuedWorkCannotRunLater) {
    QObject receiver;
    QtMainThreadInvoker dispatcher(receiver);
    const auto invoke = dispatcher.asInvoker();
    bool ran = false;
    auto worker = std::async(std::launch::async, [&] {
        return invoke(
            [&] {
                ran = true;
                return Json{};
            },
            5ms);
    });
    const auto result = worker.get();
    ASSERT_TRUE(result.isError());
    EXPECT_EQ(result.error().code(), ErrorCode::Timeout);
    QCoreApplication::sendPostedEvents(&receiver, QEvent::MetaCall);
    EXPECT_FALSE(ran);
}

TEST_F(QtMainThreadInvokerTest, StartedWorkReturnsItsOutcomeAfterTheQueueDeadline) {
    QObject receiver;
    QtMainThreadInvoker dispatcher(receiver);
    const auto result = invokeWhileProcessingEvents(dispatcher.asInvoker(), [] {
        QThread::msleep(2100);
        return Json(true);
    });
    ASSERT_TRUE(result.isOk());
    EXPECT_TRUE(result.value().asBool());
}

class CloseBeforeDispatch : public QObject {
public:
    explicit CloseBeforeDispatch(QtMainThreadInvoker& dispatcher) : dispatcher_(dispatcher) {}

protected:
    bool eventFilter(QObject* target, QEvent* event) override {
        if (event->type() == QEvent::MetaCall) dispatcher_.close();
        return QObject::eventFilter(target, event);
    }

private:
    QtMainThreadInvoker& dispatcher_;
};

TEST_F(QtMainThreadInvokerTest, ClosingReleasesAWaitingWorkerWithoutRunningItsWork) {
    QObject receiver;
    QtMainThreadInvoker dispatcher(receiver);
    CloseBeforeDispatch closeBeforeDispatch(dispatcher);
    receiver.installEventFilter(&closeBeforeDispatch);
    bool ran = false;
    const auto result = invokeWhileProcessingEvents(dispatcher.asInvoker(), [&] {
        ran = true;
        return Json{};
    });
    ASSERT_TRUE(result.isError());
    EXPECT_EQ(result.error().code(), ErrorCode::Cancelled);
    EXPECT_FALSE(ran);
}

}  // namespace
}  // namespace palmier::app
