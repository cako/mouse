#pragma once

#include "family_tree.hpp"
#include "settings.hpp"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

class QJsonObject;
class QProcess;
class QTimer;

namespace mouse {

/// The two papers of a link. Outside papers need their abstract filled in.
struct FamilyLinkEnds {
    FamilyPaper earlier;
    FamilyPaper later;
};

/// What `mouse label-links` says about one link.
struct FamilyLabelAnswer {
    enum class Status : std::uint8_t {
        Ready,              ///< There is text to label from.
        NoText,
        NotAPaper,          ///< Books, slides and other documents are never sent.
        Labelled,
        NoClearConnection,
        CutOff,             ///< The model ran out of room before its answer was complete.
        Unusable,           ///< The model's answer did not hold up against the text.
    };
    int index = -1;
    Status status = Status::NoText;
    QString words;
    QString summary;
    QString sentence;
    bool from_text = false;
    bool abstract_only = false;
    QString provider;
    QString model;
};

[[nodiscard]] std::optional<FamilyLabelAnswer> parse_label_answer(const QJsonObject& line);

/// Runs `mouse label-links`, so that requests use Mouse's own text-model client: its API keys,
/// its rate limit shared with other mouse commands, and its rule to send nothing but papers.
class FamilyLabeller final : public QObject {
    Q_OBJECT

public:
    explicit FamilyLabeller(QObject* parent = nullptr);
    ~FamilyLabeller() override;

    /// Finds out which links have text to label from. Sends nothing to anyone.
    void check(const std::filesystem::path& db_path, const std::vector<FamilyLinkEnds>& links);
    /// Asks the chosen model about each link, one at a time.
    void label(const std::filesystem::path& db_path, const std::vector<FamilyLinkEnds>& links,
               const LinkLabelChoice& choice);
    void cancel();
    [[nodiscard]] bool is_running() const noexcept { return !process_.isNull(); }

    /// Runs `program` with `arguments` before the usual ones, in place of the mouse command.
    void set_command_for_test(const QString& program, const QStringList& arguments);

signals:
    void answered(const mouse::FamilyLabelAnswer& answer);
    void finished();
    /// The work stopped early. Answers that came before stay valid.
    void failed(const QString& message, bool needs_key);

private:
    void start(const std::filesystem::path& db_path, const std::vector<FamilyLinkEnds>& links,
               const QStringList& options);
    void read_lines();
    void command_finished(bool exited_normally, int exit_code);

    QPointer<QProcess> process_;
    QTimer* timeout_timer_ = nullptr;
    int timeout_ms_ = 0;
    QString provider_name_;
    QString error_;
    bool needs_key_ = false;
    QString program_;
    QStringList leading_arguments_;
};

}  // namespace mouse
