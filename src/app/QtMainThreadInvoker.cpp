// SPDX-License-Identifier: GPL-3.0-or-later

#include "app/QtMainThreadInvoker.hpp"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <utility>

#include <QMetaObject>
#include <QObject>
#include <QThread>

namespace palmier::app {
namespace {

using Clock = std::chrono::steady_clock;
using Outcome = Result<services::Json>;
using Work = std::function<Outcome()>;

struct PendingCall {
    explicit PendingCall(Work callback) : work(std::move(callback)) {}

    Work work;
    bool started = false;
    std::optional<Outcome> outcome;
};

Error dispatcherClosed() {
    return Error(ErrorCode::Cancelled, "MCP main-thread dispatcher is closed");
}

Error queueDeadlineExpired() {
    return Error(ErrorCode::Timeout, "MCP tool did not reach the Qt thread before its deadline");
}

Outcome runWork(const Work& work) {
    try {
        return work();
    } catch (...) {
        return Error(ErrorCode::Internal, "MCP main-thread tool execution threw an exception");
    }
}

}  // namespace

struct QtMainThreadInvoker::State {
    explicit State(QObject& target) : receiver(&target) {}

    void dispatch(PendingCall& call, Clock::time_point deadline) {
        {
            std::lock_guard lock(mutex);
            if (receiver == nullptr || Clock::now() >= deadline) {
                return;
            }
            call.started = true;
        }

        auto outcome = runWork(call.work);
        {
            std::lock_guard lock(mutex);
            call.outcome.emplace(std::move(outcome));
        }
        changed.notify_all();
    }

    std::mutex mutex;
    std::condition_variable changed;
    QObject* receiver;
};

QtMainThreadInvoker::QtMainThreadInvoker(QObject& receiver)
    : state_(std::make_shared<State>(receiver)) {}

QtMainThreadInvoker::~QtMainThreadInvoker() {
    close();
}

services::MainThreadInvoker QtMainThreadInvoker::asInvoker() const {
    return [state = state_](Work work, std::chrono::milliseconds budget) -> Outcome {
        const auto deadline = Clock::now() + budget;
        std::shared_ptr<PendingCall> call;
        std::unique_lock lock(state->mutex);
        if (state->receiver == nullptr) {
            return dispatcherClosed();
        }
        if (Clock::now() >= deadline) {
            return queueDeadlineExpired();
        }
        if (state->receiver->thread() == QThread::currentThread()) {
            lock.unlock();
            return runWork(work);
        }

        call = std::make_shared<PendingCall>(std::move(work));
        // Keep the callback alive only while its caller is still waiting or the
        // Qt thread is executing it. Old events can be drained after timeout.
        const auto run = [state, pending = std::weak_ptr(call), deadline] {
            if (const auto waiting = pending.lock()) {
                state->dispatch(*waiting, deadline);
            }
        };
        if (!QMetaObject::invokeMethod(state->receiver, run, Qt::QueuedConnection)) {
            return Error(ErrorCode::Internal, "Could not queue MCP tool work on the Qt thread");
        }

        if (!state->changed.wait_until(lock, deadline, [&] {
                return call->started || state->receiver == nullptr;
            })) {
            return queueDeadlineExpired();
        }
        if (!call->started) {
            return dispatcherClosed();
        }

        // Once execution starts, report the actual outcome so that an edit
        // which commits after the queue deadline cannot be reported as timed out.
        state->changed.wait(lock, [&] { return call->outcome.has_value(); });
        return std::move(*call->outcome);
    };
}

void QtMainThreadInvoker::close() {
    {
        std::lock_guard lock(state_->mutex);
        state_->receiver = nullptr;
    }
    state_->changed.notify_all();
}

}  // namespace palmier::app
