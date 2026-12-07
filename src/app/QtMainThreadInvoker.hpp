// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef PALMIER_APP_QTMAINTHREADINVOKER_HPP
#define PALMIER_APP_QTMAINTHREADINVOKER_HPP

#include <memory>

#include "services/McpProtocolHandler.hpp"

class QObject;

namespace palmier::app {

/// Dispatches MCP work to the Qt thread that owns the project. The receiver must
/// outlive this dispatcher and keep its thread affinity for the dispatcher's lifetime.
class QtMainThreadInvoker {
public:
    explicit QtMainThreadInvoker(QObject& receiver);
    ~QtMainThreadInvoker();

    QtMainThreadInvoker(const QtMainThreadInvoker&) = delete;
    QtMainThreadInvoker& operator=(const QtMainThreadInvoker&) = delete;

    [[nodiscard]] services::MainThreadInvoker asInvoker() const;

    /// Reject new work and release workers waiting for queued calls. Call before
    /// joining the MCP server thread. A call that already started can finish.
    void close();

private:
    struct State;
    std::shared_ptr<State> state_;
};

}  // namespace palmier::app

#endif  // PALMIER_APP_QTMAINTHREADINVOKER_HPP
