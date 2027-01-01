#include "family_labeller.hpp"

#include "mouse_cli.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <utility>

namespace mouse {

namespace {

/// Exit code of the command line parser: this `mouse` does not know the subcommand.
constexpr int kUsageError = 2;
/// Maximum time to wait for one link answer before cancelling the stalled request.
constexpr int kPerLinkTimeoutMs = 30'000;

[[nodiscard]] QString error_message(const QJsonObject& error, const QString& provider) {
    const QString kind = error.value(QStringLiteral("kind")).toString();
    if (kind == QLatin1String("no_key")) {
        return QStringLiteral("Mouse has no API key for %1 yet.").arg(provider);
    }
    if (kind == QLatin1String("unknown_model")) {
        return QStringLiteral("%1 no longer offers this model. Choose another in Settings.")
            .arg(provider);
    }
    if (kind == QLatin1String("key_rejected")) {
        return QStringLiteral("%1 rejected the API key. Check it in Settings.").arg(provider);
    }
    if (kind == QLatin1String("no_credit")) {
        return QStringLiteral("Not enough credit at %1. Add some on its website.").arg(provider);
    }
    if (kind == QLatin1String("rate_limited")) {
        return QStringLiteral("%1 is getting too many requests. Try again in a minute.")
            .arg(provider);
    }
    if (kind == QLatin1String("network")) {
        return QStringLiteral("Could not reach %1.").arg(provider);
    }
    if (kind == QLatin1String("status")) {
        return QStringLiteral("%1 answered with error %2.")
            .arg(provider)
            .arg(error.value(QStringLiteral("status")).toInt());
    }
    if (kind == QLatin1String("bad_answer")) {
        return QStringLiteral("%1 sent an answer Mouse could not read.").arg(provider);
    }
    return QStringLiteral("Labelling failed.");
}

[[nodiscard]] QJsonObject link_end(const FamilyPaper& paper) {
    QJsonObject o{
        {QStringLiteral("title"), paper.title},
        {QStringLiteral("first_author"), paper.authors.section(QLatin1Char(','), 0, 0)
                                             .remove(QStringLiteral("et al."))
                                             .trimmed()
                                             .section(QLatin1Char(' '), -1)},
        {QStringLiteral("abstract"), paper.abstract_text},
    };
    if (paper.year) {
        o.insert(QStringLiteral("year"), *paper.year);
    }
    if (paper.in_library) {
        o.insert(QStringLiteral("id"), paper.id);
    }
    return o;
}

}  // namespace

std::optional<FamilyLabelAnswer> parse_label_answer(const QJsonObject& line) {
    using Status = FamilyLabelAnswer::Status;
    const QString status = line.value(QStringLiteral("status")).toString();
    FamilyLabelAnswer answer;
    answer.index = line.value(QStringLiteral("index")).toInt(-1);
    if (status == QLatin1String("ready")) {
        answer.status = Status::Ready;
    } else if (status == QLatin1String("no_text")) {
        answer.status = Status::NoText;
    } else if (status == QLatin1String("not_a_paper")) {
        answer.status = Status::NotAPaper;
    } else if (status == QLatin1String("labelled")) {
        answer.status = Status::Labelled;
    } else if (status == QLatin1String("no_clear_connection")) {
        answer.status = Status::NoClearConnection;
    } else if (status == QLatin1String("cut_off")) {
        answer.status = Status::CutOff;
    } else if (status == QLatin1String("rejected")) {
        answer.status = Status::Unusable;
    } else {
        return std::nullopt;
    }
    answer.words = line.value(QStringLiteral("words")).toString().simplified();
    answer.summary = line.value(QStringLiteral("summary")).toString().simplified();
    answer.sentence = line.value(QStringLiteral("sentence")).toString().simplified();
    answer.from_text = line.value(QStringLiteral("source")).toString() == QLatin1String("text");
    answer.abstract_only = line.value(QStringLiteral("abstract_only")).toBool();
    answer.provider = line.value(QStringLiteral("provider")).toString();
    answer.model = line.value(QStringLiteral("model")).toString();
    if (answer.status == Status::Labelled && answer.words.isEmpty()) {
        answer.status = Status::Unusable;
    }
    return answer.index < 0 ? std::nullopt : std::optional(std::move(answer));
}

FamilyLabeller::FamilyLabeller(QObject* parent) : QObject(parent) {
    timeout_timer_ = new QTimer(this);
    timeout_timer_->setSingleShot(true);
    connect(timeout_timer_, &QTimer::timeout, this, [this]() {
        if (process_.isNull()) {
            return;
        }
        const QString provider = provider_name_.isEmpty() ? QStringLiteral("The model")
                                                          : provider_name_;
        const int secs = std::max(1, timeout_ms_ / 1000);
        cancel();
        emit failed(QStringLiteral("%1 took too long to answer (over %2s). Try again or pick a "
                                   "faster model.")
                        .arg(provider)
                        .arg(secs),
                    false);
    });
}

FamilyLabeller::~FamilyLabeller() {
    cancel();
}

void FamilyLabeller::set_command_for_test(const QString& program, const QStringList& arguments) {
    program_ = program;
    leading_arguments_ = arguments;
}

void FamilyLabeller::check(const std::filesystem::path& db_path,
                           const std::vector<FamilyLinkEnds>& links) {
    timeout_ms_ = 0;
    start(db_path, links, {QStringLiteral("label-links"), QStringLiteral("--check")});
}

void FamilyLabeller::label(const std::filesystem::path& db_path,
                           const std::vector<FamilyLinkEnds>& links,
                           const LinkLabelChoice& choice) {
    provider_name_ = link_label_provider_name(choice.provider);
    timeout_ms_ = kPerLinkTimeoutMs;
    start(db_path, links,
          {QStringLiteral("--provider=") + choice.provider, QStringLiteral("label-links"),
           QStringLiteral("--model=") + choice.model});
}

void FamilyLabeller::cancel() {
    timeout_timer_->stop();
    if (process_.isNull()) {
        return;
    }
    QProcess* process = std::exchange(process_, nullptr);
    disconnect(process, nullptr, this, nullptr);
    // The command writes no files, so there is nothing to finish cleanly.
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    process->setParent(nullptr);
    process->kill();
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
    }
}

void FamilyLabeller::start(const std::filesystem::path& db_path,
                           const std::vector<FamilyLinkEnds>& links,
                           const QStringList& options) {
    cancel();
    error_.clear();
    needs_key_ = false;
    QJsonArray list;
    for (const FamilyLinkEnds& link : links) {
        list.append(QJsonObject{{QStringLiteral("earlier"), link_end(link.earlier)},
                                {QStringLiteral("later"), link_end(link.later)}});
    }

    auto* process = new QProcess(this);
    configure_hidden_console(process);
    process_ = process;
    connect(process, &QProcess::readyReadStandardOutput, this, &FamilyLabeller::read_lines);
    connect(process, &QProcess::finished, this,
            [this](int exit_code, QProcess::ExitStatus status) {
                command_finished(status == QProcess::NormalExit, exit_code);
            });
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process_->deleteLater();
            process_.clear();
            emit failed(QStringLiteral("Could not find the mouse command."), false);
        }
    });
    process->start(program_.isEmpty() ? resolve_mouse_cli() : program_,
                   leading_arguments_ + options +
                       QStringList{QStringLiteral("--db"),
                                   QString::fromStdU16String(db_path.u16string())});
    process->write(QJsonDocument(QJsonObject{{QStringLiteral("links"), list}})
                       .toJson(QJsonDocument::Compact));
    process->closeWriteChannel();
    if (timeout_ms_ > 0) {
        timeout_timer_->start(timeout_ms_);
    }
}

void FamilyLabeller::read_lines() {
    // Whoever receives an answer may cancel.
    const QPointer<QProcess> process = process_;
    while (!process.isNull() && process == process_ && process->canReadLine()) {
        const QJsonObject line = QJsonDocument::fromJson(process->readLine()).object();
        if (const QJsonValue error = line.value(QStringLiteral("error")); error.isObject()) {
            error_ = error_message(error.toObject(), provider_name_);
            needs_key_ = error.toObject().value(QStringLiteral("kind")).toString() ==
                         QLatin1String("no_key");
        } else if (const auto answer = parse_label_answer(line)) {
            if (timeout_ms_ > 0) {
                timeout_timer_->start(timeout_ms_);
            }
            emit answered(*answer);
        }
    }
}

void FamilyLabeller::command_finished(bool exited_normally, int exit_code) {
    timeout_timer_->stop();
    const QPointer<QProcess> process = process_;
    read_lines();
    if (process.isNull() || process != process_) {
        return;
    }
    process_->deleteLater();
    process_.clear();
    if (!error_.isEmpty()) {
        emit failed(error_, needs_key_);
    } else if (exited_normally && exit_code == kUsageError) {
        emit failed(QStringLiteral("The installed mouse command is older than this app and cannot "
                                   "label connections yet. Update it."),
                    false);
    } else if (!exited_normally || exit_code != 0) {
        emit failed(QStringLiteral("Labelling stopped unexpectedly."), false);
    } else {
        emit finished();
    }
}

}  // namespace mouse
