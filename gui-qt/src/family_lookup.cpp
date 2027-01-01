#include "family_lookup.hpp"

#include "crossref.hpp"
#include "mouse_cli.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <algorithm>
#include <utility>

namespace mouse {

namespace {

/// Exit code of the command line parser: this `mouse` does not know the subcommand.
constexpr int kUsageError = 2;

[[nodiscard]] QString daily_limit_message(int reset_s) {
    const QString used_up = QStringLiteral("OpenAlex's free daily limit is used up.");
    if (reset_s <= 0) {
        return used_up + QStringLiteral(" Try again tomorrow.");
    }
    const QDateTime now = QDateTime::currentDateTime();
    const QDateTime again = now.addSecs(reset_s);
    const QString day = again.date() == now.date() ? QString() : QStringLiteral(" tomorrow");
    return used_up + QStringLiteral(" Try again%1 after %2.")
                         .arg(day, again.toString(QStringLiteral("HH:mm")));
}

[[nodiscard]] QString error_message(const QJsonObject& error) {
    const QString kind = error.value(QStringLiteral("kind")).toString();
    if (kind == QLatin1String("daily_limit")) {
        return daily_limit_message(error.value(QStringLiteral("retry_after_secs")).toInt());
    }
    if (kind == QLatin1String("rate_limited")) {
        return QStringLiteral("OpenAlex is getting too many requests. Try again in a minute.");
    }
    if (kind == QLatin1String("key_rejected")) {
        return QStringLiteral("OpenAlex rejected the API key. Check it in Preferences.");
    }
    if (kind == QLatin1String("network")) {
        return QStringLiteral("Could not reach OpenAlex.");
    }
    if (kind == QLatin1String("not_found")) {
        return QStringLiteral("OpenAlex does not have this paper.");
    }
    if (kind == QLatin1String("status")) {
        return QStringLiteral("OpenAlex answered with error %1.")
            .arg(error.value(QStringLiteral("status")).toInt());
    }
    return QStringLiteral("OpenAlex sent an answer Mouse could not read.");
}

[[nodiscard]] QString author_line(const QJsonArray& last_names) {
    constexpr qsizetype kShown = 4;
    QStringList names;
    for (const QJsonValue& name : last_names) {
        if (names.size() == kShown) {
            return names.join(QStringLiteral(", ")) + QStringLiteral(" et al.");
        }
        names.append(name.toString().trimmed());
    }
    return names.join(QStringLiteral(", "));
}

}  // namespace

std::expected<FamilyOutsideRecord, QString> parse_citing_papers(const QByteArray& json) {
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    if (!root.value(QStringLiteral("works")).isArray()) {
        return std::unexpected(error_message(root.value(QStringLiteral("error")).toObject()));
    }
    FamilyOutsideRecord record;
    record.total = root.value(QStringLiteral("total")).toInt();
    for (const QJsonValue& value : root.value(QStringLiteral("works")).toArray()) {
        const QJsonObject o = value.toObject();
        FamilyPaper paper;
        paper.title = o.value(QStringLiteral("title")).toString();
        paper.index_id =
            o.value(QStringLiteral("openalex_id")).toString().section(QLatin1Char('/'), -1);
        if (paper.title.isEmpty() || paper.index_id.isEmpty()) {
            continue;
        }
        paper.authors = author_line(o.value(QStringLiteral("authors")).toArray());
        if (const QJsonValue year = o.value(QStringLiteral("year")); year.isDouble()) {
            paper.year = year.toInt();
        }
        paper.doi = o.value(QStringLiteral("doi")).toString();
        paper.abstract_text = o.value(QStringLiteral("abstract")).toString();
        paper.cited_by_count = o.value(QStringLiteral("cited_by_count")).toInt();
        paper.in_library = false;
        record.papers.push_back(std::move(paper));
    }
    return record;
}

FamilyLookup::FamilyLookup(QObject* parent) : QObject(parent) {}

FamilyLookup::~FamilyLookup() {
    cancel();
}

void FamilyLookup::set_command_for_test(const QString& program, const QStringList& arguments) {
    program_ = program;
    leading_arguments_ = arguments;
}

void FamilyLookup::cancel() {
    if (process_.isNull()) {
        return;
    }
    QProcess* process = std::exchange(process_, nullptr);
    disconnect(process, nullptr, this, nullptr);
    // The command only reads from the network, so there is nothing to finish cleanly.
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    process->setParent(nullptr);
    process->kill();
    if (process->state() == QProcess::NotRunning) {
        process->deleteLater();
    }
}

void FamilyLookup::start(const FamilyPaper& subject) {
    cancel();
    const QString doi = normalize_doi(subject.doi);
    const QString query = !subject.index_id.isEmpty() ? subject.index_id
                          : !doi.isEmpty()            ? doi
                                                      : subject.title;
    const QString first_author = subject.authors.section(QLatin1Char(','), 0, 0).trimmed();
    QStringList arguments = leading_arguments_;
    arguments << QStringLiteral("cited-by") << QStringLiteral("--json")
              << QStringLiteral("--title=") + subject.title
              << QStringLiteral("--author=") + first_author.section(QLatin1Char(' '), -1)
              << QStringLiteral("--") << query;

    auto* process = new QProcess(this);
    configure_hidden_console(process);
    process_ = process;
    connect(process, &QProcess::finished, this,
            [this, id = subject.id](int exit_code, QProcess::ExitStatus status) {
                if (status == QProcess::NormalExit && exit_code == kUsageError) {
                    process_->deleteLater();
                    process_.clear();
                    emit failed(QStringLiteral(
                        "The installed mouse command is older than this app and cannot do this "
                        "search yet. Update it."));
                    return;
                }
                command_finished(id, status == QProcess::NormalExit);
            });
    connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            process_->deleteLater();
            process_.clear();
            emit failed(QStringLiteral("Could not find the mouse command."));
        }
    });
    process->start(program_.isEmpty() ? resolve_mouse_cli() : program_, arguments);
}

void FamilyLookup::command_finished(const QString& subject_id, bool has_answer) {
    const QByteArray answer = process_->readAllStandardOutput();
    process_->deleteLater();
    process_.clear();
    if (!has_answer) {
        emit failed(QStringLiteral("The search stopped unexpectedly."));
        return;
    }
    auto record = parse_citing_papers(answer);
    if (!record) {
        emit failed(record.error());
        return;
    }
    record->subject_id = subject_id;
    record->fetched_at = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    emit finished(*record);
}

}  // namespace mouse
