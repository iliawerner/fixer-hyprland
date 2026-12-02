#include "process.h"

#include <QProcess>
#include <QProcessEnvironment>

#include <optional>

namespace fixer {

namespace {

constexpr int startTimeoutMs = 2000;   // from fork to a running program
constexpr int killWaitMs = 1000;       // for a killed program to be gone
constexpr int unwaitedGraceMs = 1000;  // for a program nobody waited for to end by itself

// What every child sees: our environment without the API key. A tool has no
// use for it, and a notification's button command or an editor would pass it
// on to whatever they start.
QProcessEnvironment childEnvironment() {
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.remove("GEMINI_API_KEY");
    return environment;
}

void prepare(QProcess &process, const QString &program, const QStringList &arguments) {
    process.setProgram(program);
    process.setArguments(arguments);
    process.setProcessEnvironment(childEnvironment());
}

bool waitUntilStarted(QProcess &process) {
    if (process.waitForStarted(startTimeoutMs))
        return true;
    // Not found, not executable, or still not running after the limit: either
    // way nothing of it may stay behind.
    process.kill();
    process.waitForFinished(killWaitMs);
    return false;
}

// Starts the program of `spec`, hands it the input and closes its stdin.
// False when the program could not be started.
bool launch(QProcess &process, const ProcessSpec &spec) {
    prepare(process, spec.program, spec.arguments);
    if (spec.discardOutput) {
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
    }
    process.start();
    if (!waitUntilStarted(process))
        return false;

    process.write(spec.input);
    // QProcess writes from the event loop, and a run has none. Push out what
    // the pipe takes without blocking, so a program that is not waited for
    // yet already has its input; a rest that does not fit goes out while
    // collect() waits.
    while (process.bytesToWrite() > 0 && process.waitForBytesWritten(0)) {
    }
    // Closes at once when everything is written, otherwise after the rest.
    process.closeWriteChannel();
    return true;
}

// Waits for a started program to end, kills it when it takes longer than
// `timeoutMs`, and gathers what it left.
ProcessResult collect(QProcess &process, int timeoutMs) {
    ProcessResult result;
    result.started = true;
    // waitForFinished() also answers false for a program that has already
    // ended, so only the state says whether the time ran out.
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(timeoutMs > 0 ? timeoutMs : 0)
        && process.state() != QProcess::NotRunning) {
        result.timedOut = true;
        process.kill();
        process.waitForFinished(killWaitMs);
    }
    if (!result.timedOut && process.exitStatus() == QProcess::NormalExit)
        result.exitCode = process.exitCode();
    // With discardOutput there are no pipes to read, and QProcess is then open
    // for writing only; reading anyway only prints a warning on our stderr.
    if (process.isReadable()) {
        result.output = process.readAllStandardOutput();
        result.errorOutput = process.readAllStandardError();
    }
    return result;
}

class SystemRunningProcess final : public RunningProcess {
public:
    explicit SystemRunningProcess(const ProcessSpec &spec) {
        if (!launch(m_process, spec))
            m_result = ProcessResult{};
    }

    ~SystemRunningProcess() override {
        // Nobody asked for the result. The program still gets a moment to do
        // its work (a notification that was just sent), but must not outlive
        // the run or hold up its end for long.
        if (!m_result)
            collect(m_process, unwaitedGraceMs);
    }

    ProcessResult wait(int timeoutMs) override {
        if (!m_result)
            m_result = collect(m_process, timeoutMs);
        return *m_result;
    }

private:
    QProcess m_process;
    std::optional<ProcessResult> m_result;
};

} // namespace

ProcessResult SystemProcessRunner::run(const ProcessSpec &spec) {
    QProcess process;
    if (!launch(process, spec))
        return ProcessResult{};
    return collect(process, spec.timeoutMs);
}

std::unique_ptr<RunningProcess> SystemProcessRunner::start(const ProcessSpec &spec) {
    return std::make_unique<SystemRunningProcess>(spec);
}

bool SystemProcessRunner::startDetached(const QString &program, const QStringList &arguments) {
    QProcess process;
    prepare(process, program, arguments);
    // It outlives us, so it must not hold on to our terminal or our pipes.
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    return process.startDetached();
}

int SystemProcessRunner::runAttached(const QString &program, const QStringList &arguments) {
    QProcess process;
    prepare(process, program, arguments);
    // The program talks to the user's terminal directly: an editor needs the
    // real terminal, not pipes.
    process.setProcessChannelMode(QProcess::ForwardedChannels);
    process.setInputChannelMode(QProcess::ForwardedInputChannel);
    process.start();
    if (!waitUntilStarted(process))
        return -1;
    // No limit: the user decides when the editor is done.
    if (process.state() != QProcess::NotRunning)
        process.waitForFinished(-1);
    if (process.state() != QProcess::NotRunning || process.exitStatus() != QProcess::NormalExit)
        return -1;
    return process.exitCode();
}

} // namespace fixer
