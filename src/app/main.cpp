// SPDX-License-Identifier: GPL-3.0-or-later
//
// app/main.cpp — Palmier Pro application entry point (application shell).
//
// Launch sequence (Requirement 1):
//   0. Resolve the runtime configuration with app::AppSettings — built-in defaults,
//      then the key=value config file, then the PALMIER_* environment variables,
//      then the command line (Requirements 10.2, 16.3) — and hand the resulting
//      AppConfig to the composition root, so every configurable option (the MCP
//      endpoint, remote access, the agent interpreter, the generative backend) is
//      reachable from the shipped binary. `--help` prints the accepted options and
//      exits here; anything the resolver could not use is reported on stderr and
//      ignored, leaving the safe default in place, and the editor still starts.
//   1. Run the Qt-free platform compatibility check (PlatformCompatibility):
//      verify CPU architecture, glibc >= 2.31, and that each required runtime
//      dependency is loadable. This performs NO network activity, so the editor
//      starts without a network connection (Requirements 1.3, 13.3, 13.4).
//   2. If the host is an unsupported platform (architecture / glibc) or is
//      missing required dependencies, show a message that names EACH unmet item
//      and exit WITHOUT constructing the editor (Requirements 1.4, 1.5).
//   3. Otherwise construct and show the editor main window (Requirement 1.3).
//
// The decision logic lives entirely in the Qt-free checker; this entry point is
// a thin shell around it. The whole file compiles both with and without Qt:
// when Qt 6 is present (PALMIER_HAVE_QT) it uses QApplication + QMessageBox +
// MainWindow; otherwise it degrades to a console shell that still runs the check
// and reports the verdict on stderr, so the application target is buildable and
// the launch gate is exercisable even where Qt is not installed.

#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "app/AppSettings.hpp"
#include "app/ApplicationComposition.hpp"
#include "app/ComponentConstructionError.hpp"
#include "app/PlatformCompatibility.hpp"
#include "core/Logging.hpp"
#include "core/Result.hpp"
#include "services/HealthMonitor.hpp"

#ifdef PALMIER_HAVE_QT
#include <QApplication>
#include <QMessageBox>
#include <QString>

#include "app/QtMainThreadInvoker.hpp"
#include "ui/MainWindow.hpp"
#include "ui/QtImageEncoder.hpp"
#include "ui/QtTextRasterizer.hpp"
#endif

namespace {

using palmier::app::AppConfig;
using palmier::app::ApplicationComposition;
using palmier::app::AppSettings;
using palmier::app::CompatibilityReport;
using palmier::core::LogFormat;
using palmier::core::LogLevel;
using palmier::core::sharedLogger;

/// Configure the process-wide logger from the environment, before anything else has a
/// chance to report something.
///
/// This runs FIRST in main — ahead of even settings resolution — because a diagnostic
/// produced while resolving settings is itself worth logging, and a logger configured
/// afterwards would have missed it. The two variables are read directly with
/// `std::getenv` rather than through `AppSettings`: the logger has to be usable before
/// settings exist, and adding two keys to the settings table would make the logger
/// depend on the thing it is meant to be able to report failures in.
///
/// The sink writes to stderr, which is where every diagnostic went before this existed,
/// so redirecting `2>` still captures everything. Standard output stays reserved for
/// `--help`.
/// Configure the shared logger from the environment and return the tally that now
/// counts everything it carries, so the composition can report failures on /health.
std::shared_ptr<palmier::services::LogTally> configureLoggingFromEnvironment() {
    const char* rawLevel = std::getenv(palmier::core::kLogLevelEnvironmentVariable);
    const char* rawFormat = std::getenv(palmier::core::kLogFormatEnvironmentVariable);

    const auto configuration = palmier::core::resolveLoggingConfiguration(
        rawLevel != nullptr ? std::optional<std::string_view>(rawLevel) : std::nullopt,
        rawFormat != nullptr ? std::optional<std::string_view>(rawFormat) : std::nullopt);

    sharedLogger().setThreshold(configuration.level);
    // Count every record on its way out, so the health endpoint can answer "has
    // anything failed?" from the same records the log carries. The tally is installed
    // BEFORE any component is built, because the failures raised during composition are
    // exactly the ones worth counting, and it is handed to the composition so the
    // monitor and the sink share one set of counters rather than two that disagree.
    auto logTally = std::make_shared<palmier::services::LogTally>();
    sharedLogger().setSink(palmier::services::makeCountingLogSink(
        logTally, palmier::core::makeStreamSink(std::cerr, configuration.format)));

    // A rejected value is reported rather than silently defaulted, so a typo in
    // PALMIER_LOG_LEVEL does not quietly hide output the operator asked for. Reported
    // AFTER the sink is installed, so the report itself is a log record.
    for (const std::string& diagnostic : configuration.diagnostics) {
        sharedLogger().warning("startup", diagnostic);
    }
    return logTally;
}

/// Report the incompatibility report (used on every build, and as the only channel in a
/// headless build without Qt). Critical rather than error: the caller exits after this.
void reportToConsole(const CompatibilityReport& report) {
    sharedLogger().critical("startup", report.message());
}

/// Report every input `AppSettings` could not make sense of — a malformed config
/// line, an unknown key, an unknown option, an out-of-range value — on stderr,
/// followed by the accepted-option list so the operator can see what was expected.
///
/// Rejected input is NOT fatal, by design: the resolver ignores what it cannot use
/// and leaves the lower-precedence (ultimately the safe default) value in place, so
/// the editor still starts. Reporting it here is what keeps that from being silent.
/// Diagnostics never contain a value, so this is safe with a bearer token
/// configured (Requirements 10.3, 10.8).
void reportSettingsDiagnostics(const AppSettings& settings) {
    if (settings.diagnostics().empty()) {
        return;
    }
    for (const std::string& diagnostic : settings.diagnostics()) {
        sharedLogger().warning("startup", diagnostic);
    }
    // The accepted-option list stays a direct stderr write rather than a log record: it
    // is a multi-line help block, and prefixing each of its lines with a timestamp and
    // a level would make it unreadable for no gain.
    std::cerr << '\n' << AppSettings::usage();
}

/// Report the composition's non-fatal startup errors — a rejected agent
/// interpreter id (Requirement 11.8), a rejected generative backend id
/// (Requirement 12.8) — and, once `start()` has run, every unmet remote-access
/// prerequisite (Requirement 10.12) and the unencrypted-traffic warning
/// (Requirement 10.7). Each names the rejected id or the unmet requirement and
/// never a credential value; in every case the application is already up with the
/// safe fallback installed.
void reportStartupErrors(const ApplicationComposition& composition) {
    for (const std::string& error : composition.startupErrors()) {
        sharedLogger().error("startup", error);
    }
    if (!composition.remoteAccessStartupError().empty()) {
        sharedLogger().error("remote", composition.remoteAccessStartupError());
    }
    if (!composition.remoteAccessWarning().empty()) {
        // A warning rather than an error: the endpoint is up, but traffic is
        // unencrypted (Requirement 10.7).
        sharedLogger().warning("remote", composition.remoteAccessWarning());
    }
}

}  // namespace

int main(int argc, char** argv) {
    // Configure the log before anything else can report something: a diagnostic
    // produced while resolving settings below is itself worth logging, and a logger
    // configured afterwards would have missed it.
    const std::shared_ptr<palmier::services::LogTally> logTally = configureLoggingFromEnvironment();

    // Resolve the runtime configuration BEFORE anything else: built-in defaults,
    // then $XDG_CONFIG_HOME/palmier-pro/config, then the PALMIER_* environment
    // variables, then the command line (Requirements 10.2, 16.3). This is what
    // makes every configurable option — the MCP endpoint, remote access, the agent
    // interpreter and the generative backend — reachable from the shipped binary.
    // Resolution reads a file and named environment variables only; it touches no
    // network and constructs nothing.
    const AppSettings settings = AppSettings::fromArgv(argc, argv);

    // `--help` / `-h`: print the accepted options and exit without constructing a
    // project session, a composition or (in the Qt build) a QApplication.
    if (settings.helpRequested()) {
        std::cout << AppSettings::usage();
        return 0;
    }

    reportSettingsDiagnostics(settings);

#ifdef PALMIER_HAVE_QT
    // A QApplication is required before showing any widget (including the message
    // box used for the unsupported/missing-dependency path). Creating it does not
    // touch the network.
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("Palmier Pro"));

    const CompatibilityReport report = palmier::app::checkPlatformCompatibility();
    if (!report.compatible()) {
        // Requirements 1.4 / 1.5: name each unmet item and exit without the editor.
        reportToConsole(report);
        const QString title = report.unsupportedPlatform() ? QStringLiteral("Unsupported platform")
                                                           : QStringLiteral("Missing dependencies");
        QMessageBox::critical(nullptr, title, QString::fromStdString(report.message()));
        return 1;
    }

    // Supported host: compose the application and start the MCP server, then
    // show the editor (Requirements 1.6, 7.1, 7.2). The composition root wires
    // GpuContext, TimelineEngine, the media library, project I/O, auth, the
    // generative client, the MCP server + executor, the agent orchestrator, and
    // localization together; constructing it performs no network activity, so the
    // editor still starts without a network connection (13.3/13.4).
    //
    // Startup construction guard (task 11.7; Requirements 1.1, 1.9): every
    // component the composition owns is designed to degrade gracefully rather
    // than throw (a missing GPU falls back to software, an unconfigured backend
    // falls back offline, ...), so this is not expected to fire on a supported
    // host. It exists for the residual case an exception nonetheless escapes
    // construction, in which case the failure is reported and the editor shell
    // is never constructed or shown.
    // The text/caption rasterizer (usable-editor tasks 12/13; Requirements 9.5,
    // 10.3) is constructed here, BEFORE the composition root, so its function
    // can be handed to BOTH the export-local Compositor (via AppConfig's own
    // exportOptions.textRasterizer, read once at construction) and the live
    // preview Compositor (via the post-construction setTextRasterizer() call
    // below) — the identical QtTextRasterizer instance either way, which is
    // what makes Requirement 9.5's "export produces identical text to preview"
    // literally true rather than merely intended. Declared at this scope so it
    // outlives both composition and app.exec() below, by ordinary C++ scope
    // rules — main() itself does not return until after both have finished.
    // Not owned by ApplicationComposition, because QtTextRasterizer needs Qt
    // and ApplicationComposition (src/app's own Qt-free composition root, see
    // its own header comment) deliberately never touches Qt directly.
    palmier::ui::QtTextRasterizer textRasterizer;
    // The image encoder (usable-editor tasks.md task 14; still-frame capture)
    // is constructed here for the identical reason: QtImageEncoder needs Qt,
    // and it must outlive both composition and app.exec() below since
    // `timeline.capture_frame`'s hook is bound to it for the whole run.
    palmier::ui::QtImageEncoder imageEncoder;
    std::unique_ptr<ApplicationComposition> compositionPtr;
    // The dispatcher closes before the composition can join the MCP thread, even
    // during unwinding. The application is its event receiver for the entire run.
    palmier::app::QtMainThreadInvoker mcpDispatcher(app);
    AppConfig config = settings.config();
    config.exportOptions.textRasterizer = textRasterizer.asRasterizer();
    config.imageEncoder = imageEncoder.asEncoder();
    config.framePreviewEncoder = palmier::ui::QtImageEncoder::previewEncoder();
    config.logTally = logTally;
    config.mainThreadInvoker = mcpDispatcher.asInvoker();
    try {
        compositionPtr = std::make_unique<ApplicationComposition>(std::move(config));
    } catch (const palmier::app::ComponentConstructionError& ex) {
        sharedLogger().critical("startup", ex.what());
        QMessageBox::critical(
            nullptr, QStringLiteral("Startup failed"),
            QStringLiteral("Palmier Pro could not start: failed to construct '%1':\n%2")
                .arg(QString::fromStdString(ex.componentName()),
                     QString::fromStdString(ex.reason())));
        return 1;
    } catch (const std::exception& ex) {
        sharedLogger().critical("startup", std::string("startup failed: ") + ex.what());
        QMessageBox::critical(nullptr, QStringLiteral("Startup failed"),
                              QStringLiteral("Palmier Pro could not start:\n%1")
                                  .arg(QString::fromStdString(ex.what())));
        return 1;
    }
    ApplicationComposition& composition = *compositionPtr;

    // Start the MCP endpoint (127.0.0.1:19789/mcp unless configuration moved it).
    // On a port-in-use conflict the server refuses to start and leaves the project
    // unchanged (Requirement 7.3); we surface a non-blocking warning and continue
    // running the editor, which is fully usable without the agent endpoint.
    if (const palmier::Result<void> started = composition.start(); !started) {
        sharedLogger().error(
            "mcp", "server did not start",
            {palmier::core::LogField{"error", std::string(started.error().toString())}});
        QMessageBox::warning(
            nullptr, QStringLiteral("MCP server unavailable"),
            QString::fromStdString("The MCP server could not start:\n" + started.error().message() +
                                   "\n\nThe editor will run, but external agents cannot connect."));
    }

    // Every non-fatal condition that changed how a component was installed, now
    // that start() has evaluated the remote-access prerequisites too.
    reportStartupErrors(composition);

    // Install the SAME text/caption rasterizer onto the live preview
    // Compositor that was already handed to the export-local one via
    // config.exportOptions.textRasterizer above — one QtTextRasterizer
    // instance, used identically by preview and by every export
    // (Requirements 9.5, 10.3), so a text clip or caption cue renders through
    // the identical path either way rather than needing two implementations
    // kept in sync.
    composition.compositor().setTextRasterizer(textRasterizer.asRasterizer());

    palmier::ui::MainWindow window(composition);
    window.show();
    const int exitCode = app.exec();

    // Release calls waiting for Qt events before stopping and joining the server.
    mcpDispatcher.close();
    composition.stop();
    return exitCode;
#else
    // Headless build (Qt not installed): still run the launch gate so the
    // decision logic is exercisable, and report the verdict on the console.
    const CompatibilityReport report = palmier::app::checkPlatformCompatibility();
    if (!report.compatible()) {
        reportToConsole(report);
        return 1;
    }

    // Exercise the composition root + MCP lifecycle headlessly so the launch/close
    // path is runnable where Qt is not installed (Requirements 1.6, 7.2, 7.9). The
    // resolved configuration reaches the composition on this path too, so the
    // console shell honours the same options as the editor.
    std::unique_ptr<ApplicationComposition> compositionPtr;
    try {
        AppConfig consoleConfig = settings.config();
        consoleConfig.logTally = logTally;
        compositionPtr = std::make_unique<ApplicationComposition>(std::move(consoleConfig));
    } catch (const palmier::app::ComponentConstructionError& ex) {
        sharedLogger().critical("startup", ex.what());
        return 1;
    } catch (const std::exception& ex) {
        sharedLogger().critical("startup", std::string("startup failed: ") + ex.what());
        return 1;
    }
    ApplicationComposition& composition = *compositionPtr;
    if (const palmier::Result<void> started = composition.start(); !started) {
        sharedLogger().error(
            "mcp", "server did not start",
            {palmier::core::LogField{"error", std::string(started.error().toString())}});
    } else {
        std::cout << "MCP server listening on " << settings.config().mcpHost << ":"
                  << composition.mcpBoundPort() << "/mcp\n";
        composition.stop();
    }
    reportStartupErrors(composition);
    std::cout << "Platform supported; editor UI requires a Qt 6 build.\n";
    return 0;
#endif
}
