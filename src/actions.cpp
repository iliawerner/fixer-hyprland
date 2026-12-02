#include "actions.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <utility>

#include "paths.h"
#include "starters.h"
#include "textutil.h"

namespace fixer {

namespace {

const QString actionSuffix = ".txt";
const QString headerFence = "---";
const QString textPlaceholder = "{text}";
const QString voicePlaceholder = "{voice}";

// File names go into problems and errors; a name with a line break in it
// must not break the one-sentence rule.
constexpr int maxShownNameChars = 80;

// The reason a parse failed, before it is turned into an Error.
struct ParseFailure {
    int line = 0;    // 1-based; 0 for the file as a whole
    QString what;    // lower-case start, no final period
};

QString fileWithoutSuffix(const QString &fileName) {
    return fileName.endsWith(actionSuffix) ? fileName.chopped(actionSuffix.size()) : fileName;
}

// "a.txt, line 3: what." or "a.txt: what.", the form every action error takes.
QString failureMessage(const QString &fileName, const ParseFailure &failure) {
    const QString where = failure.line > 0 ? QString("%1, line %2").arg(fileName).arg(failure.line) : fileName;
    return QString("%1: %2.").arg(where, failure.what);
}

Error failureError(const QString &fileName, const ParseFailure &failure, ActionProblem *problem) {
    if (problem)
        *problem = ActionProblem{fileName, failure.line, failure.what + "."};
    return Error{ErrorCode::ActionInvalid, failureMessage(fileName, failure), {}};
}

// The lines of a file with the byte order mark and Windows line ends gone,
// so line numbers still match what an editor shows.
QStringList splitLines(QString text) {
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    text.replace("\r\n", "\n");
    return text.split('\n');
}

bool isBlank(const QString &line) {
    return line.trimmed().isEmpty();
}

// The body without its leading and trailing blank lines. Lines in between,
// blank or not, are kept exactly, because they are part of the prompt.
QString bodyFrom(const QStringList &lines, qsizetype first) {
    qsizetype begin = first;
    qsizetype end = lines.size();
    while (begin < end && isBlank(lines.at(begin)))
        ++begin;
    while (end > begin && isBlank(lines.at(end - 1)))
        --end;
    return lines.mid(begin, end - begin).join('\n');
}

// Applies one known header key to the action. Returns the reason the value
// is not acceptable, or an empty string.
QString applyKnownKey(const QString &key, const QString &value, Action &action) {
    if (key == "name") {
        // An empty name would leave nothing to show in lists; the file name
        // is what the header's absence means too.
        if (!value.isEmpty())
            action.name = value;
    } else if (key == "model") {
        if (!value.isEmpty() && !isValidModelId(value))
            return "the model must be a model id such as models/gemini-3.6-flash";
        action.model = value;
    } else if (key == "output") {
        const std::optional<OutputMode> mode = outputModeFromName(value);
        if (!mode)
            return "output must be replace or append";
        action.output = *mode;
    } else if (key == "enabled") {
        if (value.compare("true", Qt::CaseInsensitive) == 0)
            action.enabled = true;
        else if (value.compare("false", Qt::CaseInsensitive) == 0)
            action.enabled = false;
        else
            return "enabled must be true or false";
    } else if (key == "id") {
        action.id = value;
    }
    return {};
}

bool isKnownKey(const QString &key) {
    static const QSet<QString> known{"name", "model", "output", "enabled", "id"};
    return known.contains(key);
}

// Reads the header lines between the two fences (indices first..last-1) into
// the action. Known keys are matched without regard to case, so "Output:"
// typed by hand is not silently kept as an unknown key.
std::optional<ParseFailure> parseHeader(const QStringList &lines, qsizetype first, qsizetype last, Action &action) {
    QSet<QString> seen;
    for (qsizetype index = first; index < last; ++index) {
        const int lineNumber = static_cast<int>(index) + 1;
        const QString &line = lines.at(index);
        if (isBlank(line))
            continue;
        const qsizetype colon = line.indexOf(':');
        const QString key = colon < 0 ? QString() : line.left(colon).trimmed();
        if (key.isEmpty())
            return ParseFailure{lineNumber, "a header line must read key: value"};
        const QString value = line.mid(colon + 1).trimmed();
        const QString knownKey = key.toLower();
        if (!isKnownKey(knownKey)) {
            action.extraHeader.append({key, value});
            continue;
        }
        if (seen.contains(knownKey))
            return ParseFailure{lineNumber, QString("%1 is given twice").arg(knownKey)};
        seen.insert(knownKey);
        const QString reason = applyKnownKey(knownKey, value, action);
        if (!reason.isEmpty())
            return ParseFailure{lineNumber, reason};
    }
    return std::nullopt;
}

// Where the header closes, or -1 when it never does.
qsizetype closingFence(const QStringList &lines) {
    for (qsizetype index = 1; index < lines.size(); ++index)
        if (lines.at(index) == headerFence)
            return index;
    return -1;
}

Result<Action> readActionFile(const QString &path, const QString &fileName, ActionProblem *problem) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return failureError(fileName, ParseFailure{0, "the file could not be read"}, problem);
    return parseAction(fileName, QString::fromUtf8(file.readAll()), problem);
}

QString shownName(const QString &name) {
    return singleLine(name, maxShownNameChars);
}

QString unusableNameWhat(const QString &name) {
    return QString("\"%1\" is not a usable action name: use Latin letters, digits and dashes").arg(shownName(name));
}

// Sorted the way a person reads a list: "Bullets" next to "bullets", with
// the exact spelling only breaking ties so the order is always the same. The
// names are compared without ".txt", so "alpha" comes before "alpha-2".
bool fileNameLess(const QFileInfo &a, const QFileInfo &b) {
    const QString left = fileWithoutSuffix(a.fileName());
    const QString right = fileWithoutSuffix(b.fileName());
    const int folded = QString::compare(left, right, Qt::CaseInsensitive);
    return folded != 0 ? folded < 0 : left < right;
}

QList<QFileInfo> actionFiles(const QString &directory) {
    QList<QFileInfo> files;
    const QFileInfoList entries = QDir(directory).entryInfoList(QDir::Files);
    for (const QFileInfo &entry : entries)
        if (entry.fileName().endsWith(actionSuffix))
            files.append(entry);
    std::sort(files.begin(), files.end(), fileNameLess);
    return files;
}

} // namespace

bool Action::usesSelection() const {
    return prompt.contains(textPlaceholder);
}

bool Action::usesVoice() const {
    return prompt.contains(voicePlaceholder);
}

Result<Action> parseAction(const QString &fileName, const QString &text, ActionProblem *problem) {
    const QStringList lines = splitLines(text);
    Action action;
    action.file = fileWithoutSuffix(fileName);
    action.name = action.file;

    qsizetype bodyStart = 0;
    if (lines.first() == headerFence) {
        const qsizetype fence = closingFence(lines);
        if (fence < 0)
            return failureError(fileName, ParseFailure{1, "the header is not closed with ---"}, problem);
        if (const std::optional<ParseFailure> failure = parseHeader(lines, 1, fence, action))
            return failureError(fileName, *failure, problem);
        bodyStart = fence + 1;
    }

    action.prompt = bodyFrom(lines, bodyStart);
    if (action.prompt.isEmpty())
        return failureError(fileName, ParseFailure{0, "the prompt is empty"}, problem);
    return action;
}

QString serializeAction(const Action &action) {
    QString text = headerFence + "\n";
    text += "name: " + (action.name.isEmpty() ? action.file : action.name) + "\n";
    if (!action.model.isEmpty())
        text += "model: " + action.model + "\n";
    text += "output: " + outputModeFileName(action.output) + "\n";
    text += QString("enabled: ") + (action.enabled ? "true" : "false") + "\n";
    if (!action.id.isEmpty())
        text += "id: " + action.id + "\n";
    for (const auto &[key, value] : action.extraHeader)
        text += key + ": " + value + "\n";
    text += headerFence + "\n";
    text += action.prompt + "\n";
    return text;
}

QString buildPrompt(const Action &action, const QString &selection) {
    // QString::replace scans the original text once and never looks inside
    // what it inserted, so a "{text}" in the selection stays as it is.
    QString prompt = action.prompt;
    prompt.replace(textPlaceholder, selection);
    return prompt;
}

QString composeOutput(OutputMode mode, const std::optional<QString> &source, const QString &answer) {
    // An empty source counts as none: a lone line break in front of the
    // answer would be the only thing the user did not ask for.
    if (mode == OutputMode::Append && source && !source->isEmpty())
        return *source + "\n" + answer;
    return answer;
}

ActionStore::ActionStore(QString directory) : m_directory(std::move(directory)) {}

QString ActionStore::pathFor(const QString &name) const {
    return m_directory + "/" + name + actionSuffix;
}

Result<Action> ActionStore::load(const QString &name) const {
    const Error notFound{ErrorCode::ActionNotFound,
                         QString("There is no action named \"%1\". Run fixer actions to see them.").arg(shownName(name)),
                         {}};
    // The name is checked before it becomes part of a path, so "../x" can
    // never reach a file outside the folder.
    if (!isValidActionName(name))
        return notFound;
    const QString path = pathFor(name);
    if (!QFileInfo(path).isFile())
        return notFound;
    return readActionFile(path, name + actionSuffix, nullptr);
}

ActionStore::Listing ActionStore::list() const {
    Listing listing;
    for (const QFileInfo &info : actionFiles(m_directory)) {
        const QString fileName = info.fileName();
        const QString name = fileWithoutSuffix(fileName);
        if (!isValidActionName(name)) {
            listing.problems.append(ActionProblem{fileName, 0, unusableNameWhat(name) + "."});
            continue;
        }
        ActionProblem problem;
        Result<Action> action = readActionFile(info.filePath(), fileName, &problem);
        if (action.ok())
            listing.actions.append(action.take());
        else
            listing.problems.append(problem);
    }
    return listing;
}

VoidResult ActionStore::save(const Action &action, bool overwrite) const {
    if (!isValidActionName(action.file)) {
        const QString what = unusableNameWhat(action.file);
        return Error{ErrorCode::Usage, what.at(0).toUpper() + what.mid(1) + ".", {}};
    }
    const QString path = pathFor(action.file);
    if (!overwrite && QFileInfo::exists(path))
        return Error{ErrorCode::Usage, QString("%1%2 already exists.").arg(action.file, actionSuffix), {}};
    return writeFileAtomically(path, serializeAction(action).toUtf8(), false);
}

Result<bool> ActionStore::ensureFirstRun() const {
    const QDir dir(m_directory);
    // Anything at all in the folder means the user has been here: even a
    // file Fixer cannot use is theirs, and no starter is added beside it.
    const QDir::Filters everything = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System;
    if (dir.exists() && !dir.entryList(everything).isEmpty())
        return false;
    const VoidResult saved = save(firstStarterAction(), false);
    if (!saved.ok())
        return saved.error();
    return true;
}

} // namespace fixer
