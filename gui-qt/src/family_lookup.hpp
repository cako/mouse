#pragma once

#include "family_tree.hpp"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <expected>

class QProcess;

namespace mouse {

/// Reads the answer of `mouse cited-by --json`. An error is a message to show the user.
[[nodiscard]] std::expected<FamilyOutsideRecord, QString> parse_citing_papers(
    const QByteArray& json);

/// Finds the papers citing one paper by running `mouse cited-by`, so that the request uses
/// Mouse's own OpenAlex client: its API key, and its rate limit shared with other mouse commands.
class FamilyLookup final : public QObject {
    Q_OBJECT

public:
    explicit FamilyLookup(QObject* parent = nullptr);
    ~FamilyLookup() override;

    /// Fetches the most cited papers citing `subject`. Cancels any running lookup.
    void start(const FamilyPaper& subject);
    void cancel();
    [[nodiscard]] bool is_running() const noexcept { return !process_.isNull(); }

    /// Runs `program` with `arguments` before the usual ones, in place of the mouse command.
    void set_command_for_test(const QString& program, const QStringList& arguments);

signals:
    void finished(const mouse::FamilyOutsideRecord& record);
    void failed(const QString& message);

private:
    void command_finished(const QString& subject_id, bool has_answer);

    QPointer<QProcess> process_;
    QString program_;
    QStringList leading_arguments_;
};

}  // namespace mouse
