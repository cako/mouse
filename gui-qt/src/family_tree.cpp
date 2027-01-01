#include "family_tree.hpp"

#include "crossref.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <tuple>
#include <utility>

namespace mouse {

namespace {

constexpr QLatin1StringView kOutsideSuffix("-descendants");

constexpr qsizetype kMinTitleKeyLength = 15;
constexpr int kMaxTitleYearGap = 2;

[[nodiscard]] QString qpath(const std::filesystem::path& path) {
    return QString::fromStdU16String(path.u16string());
}

[[nodiscard]] QJsonObject paper_to_json(const FamilyPaper& p) {
    QJsonObject o;
    if (!p.id.isEmpty()) {
        o.insert(QStringLiteral("id"), p.id);
    }
    o.insert(QStringLiteral("title"), p.title);
    o.insert(QStringLiteral("authors"), p.authors);
    if (p.year) {
        o.insert(QStringLiteral("year"), *p.year);
    }
    o.insert(QStringLiteral("doi"), p.doi);
    o.insert(QStringLiteral("index_id"), p.index_id);
    o.insert(QStringLiteral("abstract"), p.abstract_text);
    o.insert(QStringLiteral("cited_by_count"), p.cited_by_count);
    return o;
}

[[nodiscard]] FamilyPaper paper_from_json(const QJsonObject& o) {
    FamilyPaper p;
    p.id = o.value(QStringLiteral("id")).toString();
    p.title = o.value(QStringLiteral("title")).toString();
    p.authors = o.value(QStringLiteral("authors")).toString();
    if (const int year = o.value(QStringLiteral("year")).toInt(); year > 0) {
        p.year = year;
    }
    p.doi = o.value(QStringLiteral("doi")).toString();
    p.index_id = o.value(QStringLiteral("index_id")).toString();
    p.abstract_text = o.value(QStringLiteral("abstract")).toString();
    p.cited_by_count = o.value(QStringLiteral("cited_by_count")).toInt();
    p.in_library = false;
    return p;
}

[[nodiscard]] std::vector<FamilyPaper> papers_from_json(const QJsonArray& array) {
    std::vector<FamilyPaper> papers;
    papers.reserve(static_cast<std::size_t>(array.size()));
    for (const QJsonValue& value : array) {
        FamilyPaper p = paper_from_json(value.toObject());
        if (!p.title.isEmpty()) {
            papers.push_back(std::move(p));
        }
    }
    return papers;
}

[[nodiscard]] int year_gap(const FamilyPaper* a, const FamilyPaper* b) {
    if (a == nullptr || b == nullptr || !a->year || !b->year) {
        return std::numeric_limits<int>::max();
    }
    return std::abs(*a->year - *b->year);
}

/// The link between `near` (closer to the root) and `far`, whichever way time runs.
[[nodiscard]] const FamilyLink* link_between(const FamilyGraph& graph,
                                             const QString& near_id,
                                             const QString& far_id,
                                             FamilyDirection direction) {
    return direction == FamilyDirection::Descendants ? graph.link(near_id, far_id)
                                                     : graph.link(far_id, near_id);
}

}  // namespace

QString family_title_key(const QString& title) {
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    QString plain = title;
    if (plain.contains(QLatin1Char('<'))) {
        plain.remove(tags);
    }
    plain = plain.normalized(QString::NormalizationForm_KD).toLower();
    QString key;
    key.reserve(plain.size());
    // Reference lists disagree on plurals ("velocity model", "velocity models"), so drop them.
    qsizetype word_start = 0;
    const auto end_word = [&]() {
        if (key.size() - word_start > 3 && key.endsWith(QLatin1Char('s'))) {
            key.chop(1);
        }
        word_start = key.size();
    };
    for (const QChar ch : std::as_const(plain)) {
        if (ch.isLetterOrNumber()) {
            key.append(ch);
        } else if (!ch.isMark()) {
            end_word();
        }
    }
    end_word();
    return key;
}

void FamilyGraph::add_paper(FamilyPaper paper) {
    if (paper.id.isEmpty()) {
        return;
    }
    if (const auto it = papers_.constFind(paper.id);
        it != papers_.cend() && it->in_library && !paper.in_library) {
        return;
    }
    index_paper(paper);
    const QString id = paper.id;
    papers_.insert(id, std::move(paper));
}

void FamilyGraph::index_paper(const FamilyPaper& paper) {
    const QString doi = normalize_doi(paper.doi).toLower();
    if (!doi.isEmpty() && (paper.in_library || !by_doi_.contains(doi))) {
        by_doi_.insert(doi, paper.id);
    }
    if (const QString key = family_title_key(paper.title); !key.isEmpty()) {
        QStringList& ids = by_title_[key];
        if (!ids.contains(paper.id)) {
            ids.append(paper.id);
        }
    }
}

void FamilyGraph::add_link(FamilyLink link) {
    if (link.earlier.isEmpty() || link.later.isEmpty() || link.earlier == link.later) {
        return;
    }
    const QPair<QString, QString> key(link.earlier, link.later);
    const auto it = links_.find(key);
    if (it == links_.end()) {
        later_[link.earlier].append(link.later);
        earlier_[link.later].append(link.earlier);
        links_.insert(key, std::move(link));
        return;
    }
    FamilyLink& known = it.value();
    // A citation found anywhere settles the question of whether there is one.
    if (link.kind == FamilyLinkKind::Cited) {
        known.kind = FamilyLinkKind::Cited;
    }
    known.passing_mention = known.passing_mention || link.passing_mention;
    known.from_index = known.from_index && link.from_index;
    if (known.label.isEmpty() && !link.label.isEmpty()) {
        known.label = std::move(link.label);
        known.passage = std::move(link.passage);
        known.passage_note = std::move(link.passage_note);
        known.passage_from = std::move(link.passage_from);
        known.abstract_only = link.abstract_only;
    }
}

void FamilyGraph::set_main_parent(const QString& child, const QString& parent) {
    if (!child.isEmpty() && !parent.isEmpty() && child != parent) {
        main_parent_.insert(child, parent);
    }
}

QString FamilyGraph::match_paper(const FamilyPaper& paper) const {
    if (const QString doi = normalize_doi(paper.doi).toLower(); !doi.isEmpty()) {
        if (const auto it = by_doi_.constFind(doi); it != by_doi_.cend()) {
            return it.value();
        }
    }
    const QString key = family_title_key(paper.title);
    if (key.size() < kMinTitleKeyLength) {
        return {};
    }
    for (const QString& id : by_title_.value(key)) {
        const FamilyPaper* candidate = this->paper(id);
        if (candidate == nullptr) {
            continue;
        }
        // An abstract and its journal version share a title but not a DOI.
        const bool other_doi = !candidate->in_library && !candidate->doi.isEmpty() &&
                               !paper.doi.isEmpty();
        const bool year_ok = !candidate->year || !paper.year ||
                             year_gap(candidate, &paper) <= kMaxTitleYearGap;
        if (year_ok && !other_doi) {
            return id;
        }
    }
    return {};
}

QString FamilyGraph::add_outside_paper(FamilyPaper paper) {
    paper.in_library = false;
    // A lookup made for one known reference keeps that reference's ID.
    const QString known_id = papers_.contains(paper.id) ? paper.id : match_paper(paper);
    if (!known_id.isEmpty()) {
        FamilyPaper& known = papers_[known_id];
        if (!known.in_library) {
            const auto fill = [](QString& to, QString& from) {
                if (to.isEmpty()) {
                    to = std::move(from);
                }
            };
            // Many reference lists name the first author only; keep the fullest list.
            if (known.authors.isEmpty() ||
                paper.authors.count(QLatin1Char(',')) > known.authors.count(QLatin1Char(','))) {
                known.authors = paper.authors;
            }
            if (known.doi.isEmpty()) {
                known.doi = paper.doi;
            }
            fill(known.abstract_text, paper.abstract_text);
            fill(known.index_id, paper.index_id);
            fill(known.reference_row, paper.reference_row);
            known.looked_up = known.looked_up || paper.looked_up;
            known.cited_by_count = std::max(known.cited_by_count, paper.cited_by_count);
            if (!known.year) {
                known.year = paper.year;
            }
            // Remember this spelling of the title, and the DOI if it is new.
            paper.id = known_id;
            paper.doi = known.doi;
            index_paper(paper);
        }
        return known_id;
    }
    const QString doi = normalize_doi(paper.doi).toLower();
    paper.id = doi.isEmpty() ? QStringLiteral("title:%1:%2")
                                   .arg(family_title_key(paper.title))
                                   .arg(paper.year.value_or(0))
                             : QStringLiteral("doi:") + doi;
    const QString id = paper.id;
    if (!papers_.contains(id)) {
        add_paper(std::move(paper));
    }
    return id;
}

void FamilyGraph::add_outside(const FamilyOutsideRecord& record) {
    if (record.subject_id.isEmpty()) {
        return;
    }
    for (const FamilyPaper& paper : record.papers) {
        const QString id = add_outside_paper(paper);
        FamilyLink link;
        link.earlier = record.subject_id;
        link.later = id;
        link.from_index = true;
        add_link(std::move(link));
    }
}

void FamilyGraph::set_model_label(const FamilyModelLabel& label) {
    const auto it = links_.find(qMakePair(label.earlier, label.later));
    if (it == links_.end()) {
        return;
    }
    FamilyLink& link = it.value();
    const bool written_by_hand = !link.label.isEmpty() && link.model.isEmpty();
    if (written_by_hand || (label.words.isEmpty() && !link.label.isEmpty())) {
        return;
    }
    link.label = label.words;
    link.passage = label.sentence;
    link.summary = label.summary;
    link.passage_from = label.from_text ? label.later : QString();
    link.abstract_only = label.abstract_only;
    link.provider = label.provider;
    link.model = label.model;
    link.answered_at = label.answered_at;
    link.no_clear_connection = label.words.isEmpty();
}

void FamilyGraph::clear_model_label(const QString& earlier, const QString& later) {
    const auto it = links_.find(qMakePair(earlier, later));
    if (it == links_.end() || it->model.isEmpty()) {
        return;
    }
    FamilyLink& link = it.value();
    for (QString* field : {&link.label, &link.passage, &link.passage_from, &link.provider,
                           &link.model, &link.answered_at}) {
        field->clear();
    }
    link.abstract_only = false;
    link.no_clear_connection = false;
}

QString FamilyGraph::find_saved(const QString& id) const {
    if (papers_.contains(id)) {
        return id;
    }
    if (id.startsWith(QStringLiteral("doi:"))) {
        return by_doi_.value(id.mid(4));
    }
    if (id.startsWith(QStringLiteral("title:"))) {
        return by_title_.value(id.section(QLatin1Char(':'), 1, 1)).value(0);
    }
    return {};
}

QString FamilyGraph::find_by_title(const QString& title) const {
    return by_title_.value(family_title_key(title)).value(0);
}

const FamilyPaper* FamilyGraph::paper(const QString& id) const {
    const auto it = papers_.constFind(id);
    return it == papers_.cend() ? nullptr : &it.value();
}

const FamilyLink* FamilyGraph::link(const QString& earlier, const QString& later) const {
    const auto it = links_.constFind(qMakePair(earlier, later));
    return it == links_.cend() ? nullptr : &it.value();
}

QString FamilyGraph::main_parent(const QString& child) const {
    return main_parent_.value(child);
}

QStringList FamilyGraph::step(const QString& id, FamilyDirection direction) const {
    const bool forward = direction == FamilyDirection::Descendants;
    const QStringList all = forward ? later_.value(id) : earlier_.value(id);
    QStringList out;
    out.reserve(all.size());
    for (const QString& other : all) {
        const FamilyLink* l = link_between(*this, id, other, direction);
        if (l != nullptr && !l->passing_mention && papers_.contains(other)) {
            out.append(other);
        }
    }
    return out;
}

FamilyTree FamilyTree::build(const FamilyGraph& graph,
                             const QString& root,
                             FamilyDirection direction,
                             const QSet<QString>& leave_out) {
    FamilyTree tree;
    tree.root_ = root;
    tree.direction_ = direction;

    // Breadth-first distances, remembering every way in that is one step shorter.
    QHash<QString, int> distance;
    QHash<QString, QStringList> ways_in;
    std::vector<QString> order;
    distance.insert(root, 0);
    order.push_back(root);
    for (std::size_t i = 0; i < order.size(); ++i) {
        const QString current = order[i];
        const int next = distance.value(current) + 1;
        for (const QString& other : graph.step(current, direction)) {
            const FamilyPaper* p = graph.paper(other);
            if (p == nullptr || leave_out.contains(other)) {
                continue;
            }
            const auto it = distance.constFind(other);
            if (it == distance.cend()) {
                distance.insert(other, next);
                order.push_back(other);
                ways_in[other].append(current);
            } else if (it.value() == next) {
                ways_in[other].append(current);
            }
        }
    }

    const auto is_labelled = [&](const QString& near_id, const QString& far_id) {
        const FamilyLink* l = link_between(graph, near_id, far_id, direction);
        return l != nullptr && !l->label.isEmpty();
    };
    const auto nearest = [&](const QString& id, const QStringList& candidates) {
        const FamilyPaper* self = graph.paper(id);
        return *std::min_element(
            candidates.cbegin(), candidates.cend(), [&](const QString& a, const QString& b) {
                return std::make_tuple(!is_labelled(a, id), year_gap(self, graph.paper(a)), a) <
                       std::make_tuple(!is_labelled(b, id), year_gap(self, graph.paper(b)), b);
            });
    };

    QSet<QString> main_line;
    if (direction == FamilyDirection::Ancestors) {
        for (QString id = root; !id.isEmpty() && !main_line.contains(id);
             id = graph.main_parent(id)) {
            main_line.insert(id);
        }
    }

    QHash<QString, QString> shortest;
    for (const QString& id : order) {
        if (id == root) {
            continue;
        }
        const QString fallback = nearest(id, ways_in.value(id));
        shortest.insert(id, fallback);

        QString chosen = fallback;
        if (direction == FamilyDirection::Descendants) {
            const QString main = graph.main_parent(id);
            const FamilyLink* l = graph.link(main, id);
            if (distance.contains(main) && l != nullptr && !l->passing_mention) {
                chosen = main;
            }
        } else {
            // Looking back, a paper belongs beside the closest paper it is the main parent of.
            std::optional<std::tuple<bool, int, int, QString>> best;
            for (const QString& child : graph.step(id, FamilyDirection::Descendants)) {
                if (graph.main_parent(child) != id || !distance.contains(child)) {
                    continue;
                }
                const auto rank = std::make_tuple(!main_line.contains(child),
                                                  distance.value(child),
                                                  year_gap(graph.paper(child), graph.paper(id)),
                                                  child);
                if (!best || rank < *best) {
                    best = rank;
                    chosen = child;
                }
            }
        }
        tree.attached_to_.insert(id, chosen);
    }

    // Main parents may lead round in a circle (two papers can cite each other). Any circle has a
    // paper not yet on its shortest way in; moving that one there makes every walk reach the root.
    QSet<QString> settled{root};
    for (const QString& id : order) {
        while (!settled.contains(id)) {
            QStringList walk;
            QSet<QString> seen;
            QString at = id;
            while (!settled.contains(at) && !seen.contains(at)) {
                seen.insert(at);
                walk.append(at);
                at = tree.attached_to_.value(at);
            }
            if (settled.contains(at)) {
                for (const QString& step_id : std::as_const(walk)) {
                    settled.insert(step_id);
                }
                break;
            }
            const QStringList circle = walk.mid(walk.indexOf(at));
            QString closest;
            for (const QString& member : circle) {
                if (tree.attached_to_.value(member) != shortest.value(member) &&
                    (closest.isEmpty() || distance.value(member) < distance.value(closest))) {
                    closest = member;
                }
            }
            tree.attached_to_.insert(closest, shortest.value(closest));
        }
    }

    for (const QString& id : order) {
        if (id != root) {
            tree.branches_[tree.attached_to_.value(id)].append(id);
        }
    }

    for (auto it = tree.branches_.begin(); it != tree.branches_.end(); ++it) {
        const QString& from = it.key();
        // The library comes first. Then labels from a paper's text, labels from an abstract, the rest.
        const auto label_group = [&](const QString& id) {
            const FamilyLink* l = link_between(graph, from, id, direction);
            if (l == nullptr || l->label.isEmpty()) {
                return 2;
            }
            return family_label_from_abstract(graph, *l) ? 1 : 0;
        };
        const auto rank = [&](const QString& id) {
            const FamilyPaper* p = graph.paper(id);
            const FamilyLink* l = link_between(graph, from, id, direction);
            const bool is_main = direction == FamilyDirection::Descendants
                                     ? graph.main_parent(id) == from
                                     : graph.main_parent(from) == id;
            const bool inferred = l != nullptr && l->kind == FamilyLinkKind::Inferred;
            return std::make_tuple(!p->in_library, label_group(id), !is_main, inferred,
                                   -p->cited_by_count, -p->year.value_or(0), id);
        };
        QStringList& ids = it.value();
        std::sort(ids.begin(), ids.end(),
                  [&](const QString& a, const QString& b) { return rank(a) < rank(b); });
    }
    return tree;
}

FamilyPair FamilyPair::build(const FamilyGraph& graph, const QString& root) {
    const auto side = [&](FamilyDirection direction, const QSet<QString>& leave_out) {
        return FamilyTree::build(graph, root, direction, leave_out);
    };
    FamilyPair pair{side(FamilyDirection::Ancestors, {}), side(FamilyDirection::Descendants, {})};

    const QStringList before = pair.ancestors.papers_beyond_root();
    const QSet<QString> ancestors(before.cbegin(), before.cend());
    const FamilyPaper* self = graph.paper(root);
    QSet<QString> not_ancestors;
    QSet<QString> not_descendants;
    for (const QString& id : pair.descendants.papers_beyond_root()) {
        if (!ancestors.contains(id)) {
            continue;
        }
        const FamilyPaper* p = graph.paper(id);
        bool later = graph.link(root, id) != nullptr && graph.link(id, root) == nullptr;
        if (self != nullptr && self->year && p->year && *p->year != *self->year) {
            later = *p->year > *self->year;
        }
        (later ? not_ancestors : not_descendants).insert(id);
    }
    if (!not_ancestors.isEmpty()) {
        pair.ancestors = side(FamilyDirection::Ancestors, not_ancestors);
    }
    if (!not_descendants.isEmpty()) {
        pair.descendants = side(FamilyDirection::Descendants, not_descendants);
    }
    return pair;
}

void FamilyTreeView::reset(const FamilyTree& tree) {
    opened_.clear();
    started_empty_ = tree.branches(tree.root()).isEmpty();
    if (!started_empty_) {
        opened_.push_back({tree.root(), kPageSize});
    }
}

void FamilyTreeView::open(const FamilyTree& tree, const QString& id) {
    if (tree.branches(id).isEmpty()) {
        return;
    }
    std::size_t keep = 0;
    if (id != tree.root()) {
        const QString from = tree.attached_to(id);
        const auto it = std::find_if(opened_.begin(), opened_.end(),
                                     [&](const Opened& o) { return o.id == from; });
        if (it == opened_.end()) {
            return;
        }
        keep = static_cast<std::size_t>(std::distance(opened_.begin(), it)) + 1;
    }
    opened_.resize(keep);
    opened_.push_back({id, kPageSize});
}

void FamilyTreeView::close(const QString& id) {
    const auto it = std::find_if(opened_.begin(), opened_.end(),
                                 [&](const Opened& o) { return o.id == id; });
    opened_.erase(it, opened_.end());
}

void FamilyTreeView::show_more(const QString& id) {
    for (Opened& o : opened_) {
        if (o.id == id) {
            o.shown += kPageSize;
        }
    }
}

void FamilyTreeView::prune(const FamilyTree& tree) {
    if (started_empty_) {
        reset(tree);
        return;
    }
    QString from;
    const auto gone = std::find_if(opened_.begin(), opened_.end(), [&](const Opened& o) {
        const bool in_place = from.isEmpty() ? o.id == tree.root() : tree.attached_to(o.id) == from;
        from = o.id;
        return !in_place || tree.branches(o.id).isEmpty();
    });
    opened_.erase(gone, opened_.end());
}

FamilyTreeView::Visible FamilyTreeView::visible(const FamilyGraph& graph,
                                                const FamilyTree& tree) const {
    Visible out;
    const auto is_open = [this](const QString& id) {
        return std::any_of(opened_.begin(), opened_.end(),
                           [&](const Opened& o) { return o.id == id; });
    };
    const auto make_node = [&](const QString& id, int generation) {
        return Node{id, generation, static_cast<int>(tree.branches(id).size()), is_open(id)};
    };
    const bool forward = tree.direction() == FamilyDirection::Descendants;

    out.generations.push_back({make_node(tree.root(), 0)});
    for (const Opened& o : opened_) {
        const int generation = static_cast<int>(out.generations.size());
        const QStringList ids = tree.branches(o.id);
        std::vector<Node> column;
        for (const QString& id : ids.first(std::min<qsizetype>(ids.size(), o.shown))) {
            column.push_back(make_node(id, generation));
            out.edges.push_back(forward ? Edge{o.id, id, true} : Edge{id, o.id, true});
        }
        if (ids.size() > o.shown) {
            const auto outside = std::count_if(
                ids.cbegin() + o.shown, ids.cend(), [&graph](const QString& id) {
                    const FamilyPaper* p = graph.paper(id);
                    return p != nullptr && !p->in_library;
                });
            out.more.push_back({o.id, generation, static_cast<int>(ids.size()) - o.shown,
                                static_cast<int>(outside)});
        }
        out.generations.push_back(std::move(column));
    }

    QStringList shown;
    for (const auto& column : out.generations) {
        for (const Node& node : column) {
            shown.append(node.id);
        }
    }
    const std::size_t main_edges = out.edges.size();
    for (const QString& earlier : std::as_const(shown)) {
        for (const QString& later : std::as_const(shown)) {
            const FamilyLink* l = graph.link(earlier, later);
            if (l == nullptr || l->passing_mention) {
                continue;
            }
            const bool already = std::any_of(
                out.edges.begin(), out.edges.begin() + static_cast<std::ptrdiff_t>(main_edges),
                [&](const Edge& e) { return e.earlier == earlier && e.later == later; });
            if (!already) {
                out.edges.push_back({earlier, later, false});
            }
        }
    }
    return out;
}

bool family_label_from_abstract(const FamilyGraph& graph, const FamilyLink& link) {
    const auto outside = [&graph](const QString& id) {
        const FamilyPaper* p = graph.paper(id);
        return p != nullptr && !p->in_library;
    };
    if (!link.model.isEmpty()) {
        return !link.label.isEmpty() && link.abstract_only;
    }
    return !link.label.isEmpty() &&
           (link.abstract_only || outside(link.earlier) || outside(link.later));
}

std::expected<void, QString> parse_family_labels(const QByteArray& json, FamilyGraph& graph) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return std::unexpected(
            QStringLiteral("The family tree labels file is not valid JSON: %1").arg(err.errorString()));
    }
    // Papers outside the library have no lasting ID, so the file names them by title.
    const auto endpoint = [&graph](const QJsonValue& value) {
        const QString id = value.toString();
        const QString prefix = QStringLiteral("title:");
        return id.startsWith(prefix) ? graph.find_by_title(id.mid(prefix.size())) : id;
    };
    const QJsonObject root = doc.object();
    for (const QJsonValue& value : root.value(QStringLiteral("links")).toArray()) {
        const QJsonObject o = value.toObject();
        FamilyLink link;
        link.earlier = endpoint(o.value(QStringLiteral("earlier")));
        link.later = endpoint(o.value(QStringLiteral("later")));
        link.label = o.value(QStringLiteral("words")).toString().simplified();
        link.passage = o.value(QStringLiteral("passage")).toString().simplified();
        link.passage_note = o.value(QStringLiteral("passage_note")).toString().simplified();
        link.passage_from = o.value(QStringLiteral("passage_from")).toString();
        const QString kind = o.value(QStringLiteral("kind")).toString();
        link.kind = kind == QStringLiteral("inferred") ? FamilyLinkKind::Inferred
                                                       : FamilyLinkKind::Cited;
        link.passing_mention = kind == QStringLiteral("passing");
        link.abstract_only =
            o.value(QStringLiteral("source")).toString() == QStringLiteral("abstract");
        graph.add_link(std::move(link));
    }
    const QJsonObject parents = root.value(QStringLiteral("main_parents")).toObject();
    for (auto it = parents.constBegin(); it != parents.constEnd(); ++it) {
        graph.set_main_parent(it.key(), it.value().toString());
    }
    return {};
}

std::expected<void, QString> load_family_labels(const std::filesystem::path& path,
                                                FamilyGraph& graph) {
    QFile file(qpath(path));
    if (!file.exists()) {
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(
            QStringLiteral("Could not read the family tree labels file: %1").arg(file.errorString()));
    }
    return parse_family_labels(file.readAll(), graph);
}

namespace {

[[nodiscard]] std::expected<QJsonArray, QString> read_model_labels(const QString& path) {
    QFile file(path);
    if (!file.exists()) {
        return QJsonArray();
    }
    const QString trouble = QStringLiteral("Could not read the labels written by a model: %1");
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(trouble.arg(file.errorString()));
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    const QJsonValue links = doc.object().value(QStringLiteral("links"));
    if (!links.isArray()) {
        return std::unexpected(trouble.arg(err.error != QJsonParseError::NoError
                                               ? err.errorString()
                                               : QStringLiteral("it has no list of links")));
    }
    return links.toArray();
}

/// Rewrites the file without the answer for one link, adding `replacement` if it is not empty.
[[nodiscard]] std::expected<void, QString> replace_model_label(const std::filesystem::path& db_path,
                                                               const FamilyGraph& graph,
                                                               const QString& earlier,
                                                               const QString& later,
                                                               const QJsonObject& replacement) {
    constexpr int kLockWaitMs = 1000;
    const QString path = qpath(family_model_labels_path(db_path));
    // A second Mouse window may be writing labels too.
    QLockFile lock(path + QStringLiteral(".lock"));
    if (!lock.tryLock(kLockWaitMs)) {
        return std::unexpected(QStringLiteral("Could not save the label: the file is in use."));
    }
    auto links = read_model_labels(path);
    if (!links) {
        return std::unexpected(links.error());
    }
    QJsonArray kept;
    for (const QJsonValue& value : std::as_const(*links)) {
        const QJsonObject o = value.toObject();
        if (graph.find_saved(o.value(QStringLiteral("earlier")).toString()) != earlier ||
            graph.find_saved(o.value(QStringLiteral("later")).toString()) != later) {
            kept.append(value);
        }
    }
    if (!replacement.isEmpty()) {
        kept.append(replacement);
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return std::unexpected(QStringLiteral("Could not save the label: %1").arg(file.errorString()));
    }
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                         {QStringLiteral("links"), kept}})
                   .toJson());
    if (!file.commit()) {
        return std::unexpected(QStringLiteral("Could not save the label: %1").arg(file.errorString()));
    }
    return {};
}

}  // namespace

std::expected<void, QString> load_family_model_labels(const std::filesystem::path& db_path,
                                                      FamilyGraph& graph) {
    const auto links = read_model_labels(qpath(family_model_labels_path(db_path)));
    if (!links) {
        return std::unexpected(links.error());
    }
    for (const QJsonValue& value : *links) {
        const QJsonObject o = value.toObject();
        const auto text = [&o](const char* key) {
            return o.value(QLatin1String(key)).toString().simplified();
        };
        FamilyModelLabel label;
        label.earlier = graph.find_saved(text("earlier"));
        label.later = graph.find_saved(text("later"));
        label.words = text("words");
        label.sentence = text("sentence");
        label.summary = text("summary");
        label.from_text = text("source") == QLatin1String("text");
        label.abstract_only = o.value(QStringLiteral("abstract_only")).toBool();
        label.provider = text("provider");
        label.model = text("model");
        label.answered_at = text("answered_at");
        if (!label.model.isEmpty()) {
            graph.set_model_label(label);
        }
    }
    return {};
}

std::expected<void, QString> save_family_model_label(const std::filesystem::path& db_path,
                                                     const FamilyGraph& graph,
                                                     const FamilyModelLabel& label) {
    QJsonObject o{
        {QStringLiteral("earlier"), label.earlier},
        {QStringLiteral("later"), label.later},
        {QStringLiteral("provider"), label.provider},
        {QStringLiteral("model"), label.model},
        {QStringLiteral("answered_at"), label.answered_at},
        {QStringLiteral("abstract_only"), label.abstract_only},
    };
    if (label.words.isEmpty()) {
        o.insert(QStringLiteral("no_clear_connection"), true);
    } else {
        o.insert(QStringLiteral("words"), label.words);
        o.insert(QStringLiteral("sentence"), label.sentence);
        if (!label.summary.isEmpty()) {
            o.insert(QStringLiteral("summary"), label.summary);
        }
        o.insert(QStringLiteral("source"), label.from_text ? QStringLiteral("text")
                                                            : QStringLiteral("abstract"));
    }
    return replace_model_label(db_path, graph, label.earlier, label.later, o);
}

std::expected<void, QString> remove_family_model_label(const std::filesystem::path& db_path,
                                                       const FamilyGraph& graph,
                                                       const QString& earlier,
                                                       const QString& later) {
    return replace_model_label(db_path, graph, earlier, later, {});
}

QByteArray family_outside_to_json(const FamilyOutsideRecord& record) {
    QJsonArray papers;
    for (const FamilyPaper& p : record.papers) {
        papers.append(paper_to_json(p));
    }
    QJsonObject o;
    o.insert(QStringLiteral("version"), 1);
    o.insert(QStringLiteral("subject_id"), record.subject_id);
    o.insert(QStringLiteral("fetched_at"), record.fetched_at);
    o.insert(QStringLiteral("papers"), papers);
    o.insert(QStringLiteral("total"), record.total);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

std::optional<FamilyOutsideRecord> family_outside_from_json(const QByteArray& json) {
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    FamilyOutsideRecord record;
    record.subject_id = o.value(QStringLiteral("subject_id")).toString();
    if (record.subject_id.isEmpty() || o.value(QStringLiteral("version")).toInt() != 1) {
        return std::nullopt;
    }
    record.fetched_at = o.value(QStringLiteral("fetched_at")).toString();
    record.papers = papers_from_json(o.value(QStringLiteral("papers")).toArray());
    record.total = o.value(QStringLiteral("total")).toInt();
    return record;
}

std::filesystem::path family_labels_path(const std::filesystem::path& db_path) {
    return db_path.parent_path() / "family_tree_labels.json";
}

std::filesystem::path family_model_labels_path(const std::filesystem::path& db_path) {
    return db_path.parent_path() / "family_tree_model_labels.json";
}

std::filesystem::path family_outside_dir(const std::filesystem::path& db_path) {
    return db_path.parent_path() / "cache" / "family_tree";
}

bool save_family_outside(const std::filesystem::path& db_path, const FamilyOutsideRecord& record) {
    // Outside IDs hold slashes and can be long, so name the file by a hash.
    const QString name =
        QString::fromLatin1(
            QCryptographicHash::hash(record.subject_id.toUtf8(), QCryptographicHash::Sha1).toHex())
            .left(16) +
        kOutsideSuffix;
    const QDir dir(qpath(family_outside_dir(db_path)));
    if (record.subject_id.isEmpty() || !dir.mkpath(QStringLiteral("."))) {
        return false;
    }
    QSaveFile file(dir.filePath(name + QStringLiteral(".json")));
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    file.write(family_outside_to_json(record));
    return file.commit();
}

std::vector<FamilyOutsideRecord> load_family_outside(const std::filesystem::path& db_path) {
    std::vector<FamilyOutsideRecord> records;
    const QDir dir(qpath(family_outside_dir(db_path)));
    const QFileInfoList files =
        dir.entryInfoList({QLatin1Char('*') + kOutsideSuffix + QStringLiteral(".json")}, QDir::Files, QDir::Name);
    for (const QFileInfo& info : files) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly)) {
            continue;
        }
        if (auto record = family_outside_from_json(file.readAll())) {
            records.push_back(std::move(*record));
        }
    }
    return records;
}

}  // namespace mouse
