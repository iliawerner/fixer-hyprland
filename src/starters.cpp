#include "starters.h"

#include "textutil.h"

namespace fixer {

namespace {

Action starter(const QString &name, const QString &prompt, OutputMode output) {
    Action action;
    action.file = slugify(name);
    action.name = name;
    action.output = output;
    action.prompt = prompt;
    // No model and no id: a starter follows the model chosen in the settings,
    // and it was never a Mac action, so it has nothing to be matched by.
    return action;
}

} // namespace

QList<Action> starterActions() {
    // The Mac version's wording, kept word for word so both versions give
    // the same results for the same action.
    return {
        starter("Fix grammar",
                "Fix grammar and make it sound simple and natural: {text}. Return only the corrected text.",
                OutputMode::Replace),
        starter("Translate → English", "Translate this to English: {text}. Return only the translation.",
                OutputMode::Replace),
        starter("Summarize", "Summarize in three short bullet points: {text}", OutputMode::Replace),
        starter("Professional tone",
                "Rewrite in a clear, professional tone: {text}. Return only the rewritten text.",
                OutputMode::Replace),
        starter("Explain simply", "Explain this in plain language: {text}", OutputMode::Replace),
        starter("Shorten", "Make this shorter and tighter without losing meaning: {text}. Return only the result.",
                OutputMode::Replace),
        starter("Bullet points", "Turn this into clear, scannable bullet points: {text}", OutputMode::Replace),
        starter("Reply draft", "Write a concise, friendly reply to this message: {text}", OutputMode::Append),
        starter("Make friendly", "Rewrite this in a warm, friendly tone: {text}. Return only the rewritten text.",
                OutputMode::Replace),
        starter("Key takeaways", "List the key takeaways from this: {text}", OutputMode::Replace),
    };
}

Action firstStarterAction() {
    return starterActions().first();
}

} // namespace fixer
