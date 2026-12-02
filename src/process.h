#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <memory>

namespace fixer {

// One external program to run. Text that belongs to the user (the selection,
// the result, the API key) is only ever passed in `input`, never in
// `arguments`: any process of the user can read another's command line.
struct ProcessSpec {
    QString program;
    QStringList arguments;
    QByteArray input;            // written to stdin, which is then closed
    int timeoutMs = 2000;        // the program is killed when it takes longer
    // Send stdout and stderr to /dev/null instead of pipes. Required for
    // wl-copy: it leaves a child behind that would keep our pipes open.
    bool discardOutput = false;
};

struct ProcessResult {
    bool started = false;        // false: the program was not found or could not be run
    bool timedOut = false;
    int exitCode = -1;           // -1 unless the program exited normally
    QByteArray output;           // stdout
    QByteArray errorOutput;      // stderr

    bool succeeded() const { return started && !timedOut && exitCode == 0; }
};

// A program that was started and is not waited for yet.
class RunningProcess {
public:
    virtual ~RunningProcess() = default;
    // Waits for the end and returns the result. A second call returns the same result.
    virtual ProcessResult wait(int timeoutMs) = 0;
};

// The only way Fixer starts programs. The real one uses QProcess and removes
// GEMINI_API_KEY from the child's environment; tests script the answers and
// check that no argument ever carried user text.
class ProcessRunner {
public:
    virtual ~ProcessRunner() = default;

    virtual ProcessResult run(const ProcessSpec &spec) = 0;
    // Starts the program and returns at once, for work that overlaps with the
    // run (a notification). The spec's timeout applies from wait().
    virtual std::unique_ptr<RunningProcess> start(const ProcessSpec &spec) = 0;
    // Starts a program that outlives this process. No input, no output.
    virtual bool startDetached(const QString &program, const QStringList &arguments) = 0;
    // Runs a program on this process's own terminal (stdin, stdout and stderr
    // are passed through) and waits for it without a time limit: a text
    // editor. Returns its exit code, or -1 when it could not be started.
    virtual int runAttached(const QString &program, const QStringList &arguments) = 0;
};

class SystemProcessRunner final : public ProcessRunner {
public:
    ProcessResult run(const ProcessSpec &spec) override;
    std::unique_ptr<RunningProcess> start(const ProcessSpec &spec) override;
    bool startDetached(const QString &program, const QStringList &arguments) override;
    int runAttached(const QString &program, const QStringList &arguments) override;
};

} // namespace fixer
