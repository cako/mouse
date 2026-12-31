#pragma once

#include "family_tree.hpp"

#include <QElapsedTimer>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QUrl>
#include <cstdint>
#include <functional>
#include <vector>

class QNetworkReply;
class QThreadPool;

namespace mouse {

/// One work parsed from an OpenAlex `/works` list response.
struct OpenAlexWork {
    FamilyPaper paper;
    QStringList reference_ids;
};

struct OpenAlexWorkList {
    std::vector<OpenAlexWork> works;
    int total = 0;
};

[[nodiscard]] std::expected<OpenAlexWorkList, QString> parse_openalex_work_list(
    const QByteArray& json);

/// Asks OpenAlex for one paper's ancestors or descendants, one slow request at a time.
/// Sends only titles, DOIs and OpenAlex IDs: no API key, email address or application name.
class FamilyLookup final : public QObject {
    Q_OBJECT

public:
    static constexpr const char* kUserAgent = "academic-metadata-client/1.0";
    static constexpr int kRequestGapMs = 1100;
    static constexpr int kMaxReferences = 200;
    static constexpr std::size_t kMaxTitleLookups = 40;
    static constexpr int kMaxCitedBy = 200;

    explicit FamilyLookup(QObject* parent = nullptr);
    ~FamilyLookup() override;

    /// Fetches the papers citing `subject`, or the ones it cites. Cancels any running lookup.
    void start(const FamilyPaper& subject, FamilyDirection direction);
    /// Looks up references of `subject` that Mouse knows by title only.
    void start_titles(const QString& subject_id, std::vector<FamilyPaper> references);
    void cancel();
    [[nodiscard]] bool is_running() const noexcept { return running_; }

    /// What to tell the user when OpenAlex refuses a request and names a waiting time.
    [[nodiscard]] static QString refusal_message(int retry_after_s);

    void set_endpoint_for_test(const QUrl& endpoint, int request_gap_ms);

signals:
    void progress(const QString& message);
    void finished(const mouse::FamilyOutsideRecord& record);
    void failed(const QString& message);

private:
    using Handler = std::function<void(OpenAlexWorkList)>;

    void request(const QString& filter, int per_page, bool most_cited_first, Handler handler);
    void send(const QUrl& url, Handler handler);
    void begin(const QString& subject_id, FamilyDirection direction);
    void find_subject_by_doi();
    void find_subject_by_title();
    void subject_found(const OpenAlexWork& work);
    void fetch_references(QStringList remaining_ids);
    void fetch_title(std::size_t index);
    void fetch_cited_by();
    void finish();
    void fail(const QString& message);

    QNetworkAccessManager network_;
    QThreadPool* parse_pool_ = nullptr;
    QPointer<QNetworkReply> reply_;
    QUrl endpoint_{QStringLiteral("https://api.openalex.org/works")};
    int request_gap_ms_ = kRequestGapMs;
    QElapsedTimer since_last_request_;
    std::uint64_t generation_ = 0;
    bool running_ = false;

    FamilyPaper subject_;
    std::vector<FamilyPaper> titles_;
    QString subject_index_id_;
    FamilyOutsideRecord record_;
};

}  // namespace mouse
