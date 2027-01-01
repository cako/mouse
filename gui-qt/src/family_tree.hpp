#pragma once

#include <QByteArray>
#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <vector>

namespace mouse {

/// Which way the family tree grows from its root paper.
enum class FamilyDirection : std::uint8_t {
    Ancestors,
    Descendants,
};

enum class FamilyLinkKind : std::uint8_t {
    Cited,     ///< The later paper cites the earlier one.
    Inferred,  ///< Nobody found a citation; the link is a judgement.
};

/// One paper in the family graph. Papers outside the library get an ID made from their DOI or title.
struct FamilyPaper {
    QString id;
    QString title;
    QString authors;
    std::optional<int> year;
    QString doi;
    QString abstract_text;
    QString index_id;       ///< OpenAlex ID, when a lookup found one.
    QString reference_row;  ///< `references_graph` row holding Mouse's own abstract, if any.
    bool looked_up = false;  ///< Mouse has already asked an index about this reference.
    bool in_library = true;
    int cited_by_count = 0;
};

/// Link from an earlier paper to a later one. An empty `label` means "not labelled yet":
/// labels come from the labels file or from a text model the user asked, never from code.
struct FamilyLink {
    QString earlier;
    QString later;
    QString label;
    QString passage;
    QString passage_note;
    QString summary;
    QString passage_from;
    FamilyLinkKind kind = FamilyLinkKind::Cited;
    bool passing_mention = false;
    bool abstract_only = false;
    bool from_index = false;

    /// The text model asked about this link. Empty if the label was written by hand.
    QString model;
    QString provider;
    QString answered_at;
    bool no_clear_connection = false;  ///< The model found nothing worth a label.
};

/// A text model's answer about one link. Empty `words` mean it found no clear connection.
struct FamilyModelLabel {
    QString earlier;
    QString later;
    QString words;
    QString sentence;
    QString summary;
    bool from_text = false;      ///< The sentence is from the later paper's text, not an abstract.
    bool abstract_only = false;  ///< The model saw nothing but abstracts.
    QString provider;
    QString model;
    QString answered_at;
};

/// Saved result of asking OpenAlex which papers cite one paper. mouse.db only knows the references
/// of library papers, so it holds no citing papers from outside the library.
struct FamilyOutsideRecord {
    QString subject_id;
    QString fetched_at;
    std::vector<FamilyPaper> papers;
    int total = 0;  ///< How many papers OpenAlex counts, which can be more than it returned.
};

/// Papers and earlier-to-later links, merged from Mouse, the labels file and saved lookups.
class FamilyGraph {
public:
    /// Adds a paper. A library entry is never replaced by an outside one.
    void add_paper(FamilyPaper paper);

    /// Adds a link, merging it into an existing one. Self-links are ignored.
    void add_link(FamilyLink link);

    void set_main_parent(const QString& child, const QString& parent);

    /// Adds a paper that may be new or already known, matching by DOI, then by title and year.
    /// Returns the ID it is stored under, which is a library ID when Mouse has the paper.
    QString add_outside_paper(FamilyPaper paper);

    /// Merges a saved lookup.
    void add_outside(const FamilyOutsideRecord& record);

    /// Writes a model's answer on its link. Hand-written labels always win, and finding no clear
    /// connection does not remove an earlier label.
    void set_model_label(const FamilyModelLabel& label);
    void clear_model_label(const QString& earlier, const QString& later);

    /// The present ID of a paper saved as `id`, which changes when a paper enters the library.
    [[nodiscard]] QString find_saved(const QString& id) const;
    /// The paper with this title, or an empty string.
    [[nodiscard]] QString find_by_title(const QString& title) const;

    [[nodiscard]] const FamilyPaper* paper(const QString& id) const;
    [[nodiscard]] const FamilyLink* link(const QString& earlier, const QString& later) const;
    [[nodiscard]] QString main_parent(const QString& child) const;

    /// Papers one step away from `id` in `direction`, leaving out passing mentions.
    [[nodiscard]] QStringList step(const QString& id, FamilyDirection direction) const;

    [[nodiscard]] qsizetype paper_count() const noexcept { return papers_.size(); }

private:
    [[nodiscard]] QString match_paper(const FamilyPaper& paper) const;
    void index_paper(const FamilyPaper& paper);

    QHash<QString, FamilyPaper> papers_;
    QHash<QPair<QString, QString>, FamilyLink> links_;
    QHash<QString, QStringList> later_;
    QHash<QString, QStringList> earlier_;
    QHash<QString, QString> main_parent_;
    QHash<QString, QString> by_doi_;
    QHash<QString, QStringList> by_title_;
};

/// A graph seen from one root: every reachable paper exactly once, under its main parent.
class FamilyTree {
public:
    /// Papers in `leave_out` are skipped, and so is everything reached only through them.
    [[nodiscard]] static FamilyTree build(const FamilyGraph& graph,
                                          const QString& root,
                                          FamilyDirection direction,
                                          const QSet<QString>& leave_out = {});

    [[nodiscard]] const QString& root() const noexcept { return root_; }
    [[nodiscard]] FamilyDirection direction() const noexcept { return direction_; }
    [[nodiscard]] QStringList branches(const QString& id) const { return branches_.value(id); }
    /// The paper `id` hangs from, one step closer to the root (empty for the root).
    [[nodiscard]] QString attached_to(const QString& id) const { return attached_to_.value(id); }
    [[nodiscard]] qsizetype size() const noexcept { return attached_to_.size() + 1; }
    [[nodiscard]] QStringList papers_beyond_root() const { return attached_to_.keys(); }

private:
    QString root_;
    FamilyDirection direction_ = FamilyDirection::Descendants;
    QHash<QString, QStringList> branches_;
    QHash<QString, QString> attached_to_;
};

/// The ancestors and the descendants of one paper, with no other paper in both.
struct FamilyPair {
    FamilyTree ancestors;
    FamilyTree descendants;

    /// A paper reachable both ways goes to the side its year supports.
    [[nodiscard]] static FamilyPair build(const FamilyGraph& graph, const QString& root);
};

/// What is currently on screen in one direction: one opened paper per generation, a few branches at a time.
class FamilyTreeView {
public:
    static constexpr int kPageSize = 4;

    struct Node {
        QString id;
        int generation = 0;
        int branch_count = 0;
        bool is_open = false;
    };
    struct More {
        QString id;  ///< The opened paper whose branches are not all shown.
        int generation = 0;
        int remaining = 0;
        int outside = 0;  ///< How many of the remaining papers are not in the library.
    };
    struct Edge {
        QString earlier;
        QString later;
        bool main = true;  ///< False for the faint links between papers already on screen.
    };
    struct Visible {
        std::vector<std::vector<Node>> generations;
        std::vector<More> more;
        std::vector<Edge> edges;
    };

    /// Starts again with the root's first branches open.
    void reset(const FamilyTree& tree);
    /// Opens the next generation of `id`, closing the one open beside it.
    void open(const FamilyTree& tree, const QString& id);
    /// Closes `id` and everything opened beyond it.
    void close(const QString& id);
    void show_more(const QString& id);
    /// Fits the view to a rebuilt tree: forgets opened papers that are no longer in the same
    /// place, and opens the root if it only now has branches.
    void prune(const FamilyTree& tree);

    [[nodiscard]] Visible visible(const FamilyGraph& graph, const FamilyTree& tree) const;

private:
    struct Opened {
        QString id;
        int shown = kPageSize;
    };
    std::vector<Opened> opened_;
    bool started_empty_ = false;
};

/// True if the link's label rests on an abstract alone, not on a passage from a paper's text.
[[nodiscard]] bool family_label_from_abstract(const FamilyGraph& graph, const FamilyLink& link);

/// Title reduced to lowercase letters and digits, for matching records of the same paper.
[[nodiscard]] QString family_title_key(const QString& title);

/// Reads labels, passages and main parents into `graph`. A missing file is not an error.
[[nodiscard]] std::expected<void, QString> load_family_labels(const std::filesystem::path& path,
                                                              FamilyGraph& graph);
[[nodiscard]] std::expected<void, QString> parse_family_labels(const QByteArray& json,
                                                               FamilyGraph& graph);

/// Answers of text models, kept apart from the hand-written labels. A missing file is no error.
[[nodiscard]] std::expected<void, QString> load_family_model_labels(
    const std::filesystem::path& db_path, FamilyGraph& graph);
/// Replaces the saved answer for the same link. Never overwrites a file it cannot read.
[[nodiscard]] std::expected<void, QString> save_family_model_label(
    const std::filesystem::path& db_path, const FamilyGraph& graph, const FamilyModelLabel& label);
[[nodiscard]] std::expected<void, QString> remove_family_model_label(
    const std::filesystem::path& db_path, const FamilyGraph& graph, const QString& earlier,
    const QString& later);

[[nodiscard]] QByteArray family_outside_to_json(const FamilyOutsideRecord& record);
[[nodiscard]] std::optional<FamilyOutsideRecord> family_outside_from_json(const QByteArray& json);

/// `family_tree_labels.json` beside the database.
[[nodiscard]] std::filesystem::path family_labels_path(const std::filesystem::path& db_path);
/// `family_tree_model_labels.json` beside the database.
[[nodiscard]] std::filesystem::path family_model_labels_path(const std::filesystem::path& db_path);
/// `cache/family_tree/` beside the database.
[[nodiscard]] std::filesystem::path family_outside_dir(const std::filesystem::path& db_path);
[[nodiscard]] bool save_family_outside(const std::filesystem::path& db_path,
                                       const FamilyOutsideRecord& record);
[[nodiscard]] std::vector<FamilyOutsideRecord> load_family_outside(
    const std::filesystem::path& db_path);

}  // namespace mouse
