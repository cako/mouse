#ifdef NDEBUG
#undef NDEBUG
#endif

#include "database.hpp"
#include "family_lookup.hpp"
#include "family_tree.hpp"
#include "family_tree_widget.hpp"
#include "theme.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QMouseEvent>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <algorithm>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <sqlite3.h>

#define MOUSE_CHECK(cond)                                                               \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::cerr << "Check failed: " #cond " at " << __FILE__ << ":" << __LINE__ \
                      << "\n";                                                          \
            std::abort();                                                               \
        }                                                                               \
    } while (false)

namespace {

using mouse::FamilyDirection;
using mouse::FamilyGraph;
using mouse::FamilyLinkKind;
using mouse::FamilyTree;
using mouse::FamilyTreeView;

void add_paper(FamilyGraph& graph, const char* id, int year, bool in_library = true) {
    mouse::FamilyPaper p;
    p.id = QString::fromLatin1(id);
    p.title = QStringLiteral("A long enough title for paper %1").arg(p.id);
    p.authors = QStringLiteral("Author%1").arg(p.id);
    p.year = year;
    p.in_library = in_library;
    graph.add_paper(p);
}

void cite(FamilyGraph& graph, const char* earlier, const char* later, const char* label = "") {
    mouse::FamilyLink l;
    l.earlier = QString::fromLatin1(earlier);
    l.later = QString::fromLatin1(later);
    l.label = QString::fromLatin1(label);
    graph.add_link(l);
}

FamilyTree descendants(const FamilyGraph& graph, const char* root) {
    return FamilyTree::build(graph, QString::fromLatin1(root), FamilyDirection::Descendants);
}

FamilyTree ancestors(const FamilyGraph& graph, const char* root) {
    return FamilyTree::build(graph, QString::fromLatin1(root), FamilyDirection::Ancestors);
}

/// Every paper of the tree reached by walking its branches, in order.
QStringList walk(const FamilyTree& tree) {
    QStringList out{tree.root()};
    for (qsizetype i = 0; i < out.size() && out.size() < 1000; ++i) {
        out += tree.branches(out.at(i));
    }
    return out;
}

void check_each_once(const FamilyTree& tree, qsizetype expected) {
    QStringList all = walk(tree);
    MOUSE_CHECK(all.size() == expected);
    MOUSE_CHECK(tree.size() == expected);
    MOUSE_CHECK(all.removeDuplicates() == 0);
}

void test_each_paper_once_under_main_parent() {
    FamilyGraph g;
    add_paper(g, "a", 1990);
    add_paper(g, "b", 1995);
    add_paper(g, "c", 2000);
    add_paper(g, "d", 2005);
    cite(g, "a", "b");
    cite(g, "a", "c");
    cite(g, "b", "c");
    cite(g, "a", "d");
    cite(g, "c", "d");

    // With no main parent known, a paper hangs from the closest one to the root.
    const FamilyTree plain = descendants(g, "a");
    check_each_once(plain, 4);
    MOUSE_CHECK(plain.attached_to(QStringLiteral("c")) == QStringLiteral("a"));

    g.set_main_parent(QStringLiteral("c"), QStringLiteral("b"));
    const FamilyTree tree = descendants(g, "a");
    check_each_once(tree, 4);
    MOUSE_CHECK(tree.attached_to(QStringLiteral("c")) == QStringLiteral("b"));
    MOUSE_CHECK(tree.attached_to(QStringLiteral("d")) == QStringLiteral("a"));

    // The citation that did not become a branch is still there as a faint link.
    FamilyTreeView view;
    view.reset(tree);
    view.open(tree, QStringLiteral("b"));
    const auto visible = view.visible(g, tree);
    MOUSE_CHECK(visible.generations.size() == 3);
    const auto faint = std::count_if(visible.edges.begin(), visible.edges.end(), [](const auto& e) {
        return !e.main && e.earlier == QStringLiteral("a") && e.later == QStringLiteral("c");
    });
    MOUSE_CHECK(faint == 1);

    // Looking back from c, a sits beside b (its main child), not twice.
    g.set_main_parent(QStringLiteral("b"), QStringLiteral("a"));
    const FamilyTree back = ancestors(g, "c");
    check_each_once(back, 3);
    MOUSE_CHECK(back.attached_to(QStringLiteral("a")) == QStringLiteral("b"));
}

void test_main_parent_needs_a_link_inside_the_tree() {
    FamilyGraph g;
    add_paper(g, "a", 1990);
    add_paper(g, "b", 1995);
    add_paper(g, "x", 1980);
    cite(g, "a", "b");
    cite(g, "x", "b");
    g.set_main_parent(QStringLiteral("b"), QStringLiteral("x"));
    MOUSE_CHECK(descendants(g, "a").attached_to(QStringLiteral("b")) == QStringLiteral("a"));
}

void test_more_than_four() {
    FamilyGraph g;
    add_paper(g, "root", 1990);
    for (const char* id : {"c1", "c2", "c3", "c4", "c5", "c6", "c7", "c8", "c9"}) {
        add_paper(g, id, 2000);
        cite(g, "root", id);
    }
    add_paper(g, "grandchild", 2010);
    cite(g, "c1", "grandchild");

    const FamilyTree tree = descendants(g, "root");
    FamilyTreeView view;
    view.reset(tree);
    auto visible = view.visible(g, tree);
    MOUSE_CHECK(visible.generations.at(1).size() == 4);
    MOUSE_CHECK(visible.more.size() == 1 && visible.more.front().remaining == 5);

    view.show_more(tree.root());
    visible = view.visible(g, tree);
    MOUSE_CHECK(visible.generations.at(1).size() == 8 && visible.more.front().remaining == 1);
    view.show_more(tree.root());
    visible = view.visible(g, tree);
    MOUSE_CHECK(visible.generations.at(1).size() == 9 && visible.more.empty());

    // Opening shows one more generation; closing the root folds everything away.
    view.open(tree, QStringLiteral("c1"));
    MOUSE_CHECK(view.visible(g, tree).generations.size() == 3);
    view.close(tree.root());
    MOUSE_CHECK(view.visible(g, tree).generations.size() == 1);
}

void test_opening_one_closes_the_one_beside_it() {
    FamilyGraph g;
    for (const char* id : {"r", "a", "b", "a1", "b1"}) {
        add_paper(g, id, 2000);
    }
    cite(g, "r", "a");
    cite(g, "r", "b");
    cite(g, "a", "a1");
    cite(g, "b", "b1");
    const FamilyTree tree = descendants(g, "r");
    FamilyTreeView view;
    view.reset(tree);
    view.open(tree, QStringLiteral("a"));
    view.open(tree, QStringLiteral("b"));
    const auto visible = view.visible(g, tree);
    MOUSE_CHECK(visible.generations.size() == 3);
    MOUSE_CHECK(visible.generations.at(2).size() == 1);
    MOUSE_CHECK(visible.generations.at(2).front().id == QStringLiteral("b1"));
}

void test_two_sides() {
    FamilyGraph g;
    add_paper(g, "root", 2000);
    for (const char* id : {"a1", "a2", "a3", "a4", "a5", "a6"}) {
        add_paper(g, id, 1990);
        cite(g, id, "root");
    }
    for (const char* id : {"d1", "d2", "d3", "d4", "d5"}) {
        add_paper(g, id, 2010);
        cite(g, "root", id);
    }
    add_paper(g, "a0", 1980);
    cite(g, "a0", "a1");
    add_paper(g, "d9", 2020);
    cite(g, "d1", "d9");
    // Reachable both ways: the year decides, whichever link says otherwise.
    add_paper(g, "early", 1995);
    cite(g, "early", "root");
    cite(g, "root", "early");
    add_paper(g, "late", 2005);
    cite(g, "late", "root");
    cite(g, "root", "late");

    const auto pair = mouse::FamilyPair::build(g, QStringLiteral("root"));
    check_each_once(pair.ancestors, 9);
    check_each_once(pair.descendants, 8);
    QStringList all = pair.ancestors.papers_beyond_root() + pair.descendants.papers_beyond_root();
    MOUSE_CHECK(all.removeDuplicates() == 0);
    MOUSE_CHECK(pair.ancestors.papers_beyond_root().contains(QStringLiteral("early")));
    MOUSE_CHECK(pair.descendants.papers_beyond_root().contains(QStringLiteral("late")));

    FamilyTreeView left;
    FamilyTreeView right;
    left.reset(pair.ancestors);
    right.reset(pair.descendants);
    const auto before = left.visible(g, pair.ancestors);
    const auto after = right.visible(g, pair.descendants);
    MOUSE_CHECK(before.generations.at(1).size() == 4 && before.more.front().remaining == 3);
    MOUSE_CHECK(after.generations.at(1).size() == 4 && after.more.front().remaining == 2);
    MOUSE_CHECK(before.more.front().outside == 0);

    // The link that lost is drawn faint.
    left.show_more(QStringLiteral("root"));
    const auto edges = left.visible(g, pair.ancestors).edges;
    MOUSE_CHECK(std::any_of(edges.begin(), edges.end(), [](const auto& e) {
        return !e.main && e.earlier == QStringLiteral("root") && e.later == QStringLiteral("early");
    }));
}

void test_order_of_a_side() {
    FamilyGraph g;
    add_paper(g, "root", 1990);
    for (const char* id : {"plain", "abstract", "text"}) {
        add_paper(g, id, 2000);
    }
    cite(g, "root", "plain");
    cite(g, "root", "text", "from the text");
    mouse::FamilyLink l;
    l.earlier = QStringLiteral("root");
    l.later = QStringLiteral("abstract");
    l.label = QStringLiteral("from the abstract");
    l.abstract_only = true;
    g.add_link(l);
    // The main parent and the citation count only matter inside a group.
    g.set_main_parent(QStringLiteral("plain"), QStringLiteral("root"));
    for (const char* id : {"out-plain", "out-label"}) {
        mouse::FamilyPaper p;
        p.id = QString::fromLatin1(id);
        p.title = p.id;
        p.in_library = false;
        p.cited_by_count = 1000;
        g.add_paper(p);
    }
    cite(g, "root", "out-plain");
    cite(g, "root", "out-label", "a label");

    const FamilyTree tree = descendants(g, "root");
    MOUSE_CHECK(tree.branches(tree.root()) ==
                QStringList({QStringLiteral("text"), QStringLiteral("abstract"),
                             QStringLiteral("plain"), QStringLiteral("out-label"),
                             QStringLiteral("out-plain")}));
    FamilyTreeView view;
    view.reset(tree);
    const auto more = view.visible(g, tree).more;
    MOUSE_CHECK(more.size() == 1 && more.front().remaining == 1 && more.front().outside == 1);
}

void test_view_follows_a_rebuilt_tree() {
    FamilyGraph g;
    for (const char* id : {"r", "a", "b"}) {
        add_paper(g, id, 2000);
    }
    FamilyTreeView view;
    view.reset(descendants(g, "r"));
    cite(g, "r", "a");
    cite(g, "a", "b");
    const FamilyTree grown = descendants(g, "r");
    view.prune(grown);
    MOUSE_CHECK(view.visible(g, grown).generations.size() == 2);
    view.open(grown, QStringLiteral("a"));
    view.prune(grown);
    MOUSE_CHECK(view.visible(g, grown).generations.size() == 3);

    cite(g, "r", "b");
    const FamilyTree moved = descendants(g, "r");
    view.prune(moved);
    MOUSE_CHECK(view.visible(g, moved).generations.size() == 2);
}

void test_no_children() {
    FamilyGraph g;
    add_paper(g, "alone", 2000);
    const FamilyTree tree = descendants(g, "alone");
    check_each_once(tree, 1);
    FamilyTreeView view;
    view.reset(tree);
    view.open(tree, tree.root());
    const auto visible = view.visible(g, tree);
    MOUSE_CHECK(visible.generations.size() == 1);
    MOUSE_CHECK(visible.generations.front().front().branch_count == 0);
    MOUSE_CHECK(visible.edges.empty() && visible.more.empty());
}

void test_cycles() {
    FamilyGraph g;
    for (const char* id : {"r", "a", "b", "c"}) {
        add_paper(g, id, 2000);
    }
    cite(g, "r", "a");
    cite(g, "a", "b");
    cite(g, "b", "c");
    cite(g, "c", "a");
    cite(g, "a", "r");
    cite(g, "a", "a");
    // Main parents that go round in a circle and never mention the root.
    g.set_main_parent(QStringLiteral("a"), QStringLiteral("c"));
    g.set_main_parent(QStringLiteral("b"), QStringLiteral("a"));
    g.set_main_parent(QStringLiteral("c"), QStringLiteral("b"));
    for (const char* root : {"r", "a", "b", "c"}) {
        check_each_once(descendants(g, root), 4);
        check_each_once(ancestors(g, root), 4);
    }
}

void test_labels_file() {
    FamilyGraph g;
    add_paper(g, "a", 1990);
    add_paper(g, "b", 1995);
    add_paper(g, "c", 1996);
    cite(g, "a", "b");
    cite(g, "a", "c");
    const auto ok = mouse::parse_family_labels(R"json({"version":1,"links":[
        {"earlier":"a","later":"b","words":"finds later arrivals too","kind":"cited",
         "passage":"Some words.","passage_from":"b"},
        {"earlier":"a","later":"c","kind":"passing"},
        {"earlier":"b","later":"c","words":"moves it to ultrasound","kind":"inferred"}],
        "main_parents":{"b":"a"}})json", g);
    MOUSE_CHECK(ok.has_value());
    const auto* ab = g.link(QStringLiteral("a"), QStringLiteral("b"));
    MOUSE_CHECK(ab->label == QStringLiteral("finds later arrivals too"));
    MOUSE_CHECK(ab->passage_from == QStringLiteral("b"));
    MOUSE_CHECK(g.link(QStringLiteral("b"), QStringLiteral("c"))->kind == FamilyLinkKind::Inferred);
    // A passing mention is not descent: c is reached through b only.
    MOUSE_CHECK(descendants(g, "a").attached_to(QStringLiteral("c")) == QStringLiteral("b"));
    MOUSE_CHECK(!mouse::parse_family_labels("not json", g).has_value());
}

mouse::FamilyPaper outside_paper(const char* title, int year = 0, const char* doi = "") {
    mouse::FamilyPaper p;
    p.title = QString::fromLatin1(title);
    p.doi = QString::fromLatin1(doi);
    p.in_library = false;
    if (year > 0) {
        p.year = year;
    }
    return p;
}

void test_outside_papers() {
    FamilyGraph g;
    add_paper(g, "root", 1993);
    add_paper(g, "known", 1996);
    mouse::FamilyPaper by_doi;
    by_doi.id = QStringLiteral("doi-paper");
    by_doi.title = QStringLiteral("Short");
    by_doi.doi = QStringLiteral("10.1000/ABC");
    g.add_paper(by_doi);

    mouse::FamilyOutsideRecord record;
    record.subject_id = QStringLiteral("root");
    record.total = 3;
    record.tried = {QStringLiteral("x")};
    record.papers = {outside_paper("Never seen before in this library", 2001),
                     outside_paper("A Long Enough Title, for Paper <i>known</i>", 1995),
                     outside_paper("Something else", 0, "https://doi.org/10.1000/abc")};
    record.papers.front().abstract_text = QStringLiteral("An abstract.");

    const auto copy = mouse::family_outside_from_json(mouse::family_outside_to_json(record));
    MOUSE_CHECK(copy.has_value() && copy->papers.size() == 3 && copy->total == 3);
    MOUSE_CHECK(copy->tried == record.tried && copy->direction == FamilyDirection::Descendants);
    g.add_outside(*copy);
    MOUSE_CHECK(g.paper_count() == 4);

    const QString stranger = g.find_by_title(record.papers.front().title);
    MOUSE_CHECK(g.paper(stranger)->abstract_text == QStringLiteral("An abstract."));
    MOUSE_CHECK(!g.paper(stranger)->in_library);
    check_each_once(descendants(g, "root"), 4);
    // Code never writes a label; the labels file can, naming the paper by title.
    MOUSE_CHECK(g.link(QStringLiteral("root"), stranger)->label.isEmpty());
    MOUSE_CHECK(mouse::parse_family_labels(R"({"links":[{"earlier":"root","source":"abstract",
        "later":"title:Never seen before in this library","words":"does more","kind":"cited"},
        {"earlier":"root","later":"title:Nobody knows this one","words":"x"}]})", g));
    MOUSE_CHECK(g.link(QStringLiteral("root"), stranger)->abstract_only);

    // The same outside paper met twice, first without a DOI, stays one paper.
    const QString again = g.add_outside_paper(
        outside_paper("Never Seen Before in This Library", 2002, "10.1000/new"));
    MOUSE_CHECK(again == stranger);
    MOUSE_CHECK(g.add_outside_paper(outside_paper("Other words", 0, "10.1000/NEW")) == stranger);
    mouse::FamilyPaper named = outside_paper("x", 1991);
    named.authors = QStringLiteral("P. Podvin, Isabelle Lecomte");
    MOUSE_CHECK(mouse::family_byline(named) == QStringLiteral("Podvin and Lecomte, 1991"));
    named.authors = QStringLiteral("J.-P. van Trier et al.");
    MOUSE_CHECK(mouse::family_byline(named) == QStringLiteral("van Trier et al., 1991"));
    // Reference lists spell the same title differently.
    const QString fd = g.add_outside_paper(
        outside_paper("Computation of traveltimes in contrasted models", 1991, "10.1000/tt"));
    MOUSE_CHECK(g.add_outside_paper(outside_paper(
                    "Computation of travel times in contrasted model", 1991)) == fd);
    MOUSE_CHECK(g.add_outside_paper(outside_paper(
                    "Computation of traveltimes in contrasted models", 1990, "10.1000/x")) != fd);
    MOUSE_CHECK(g.add_outside_paper(outside_paper("A garbled heading for it", 1991, "10.1000/tt")) ==
                fd);
    MOUSE_CHECK(g.add_outside_paper(outside_paper("A garbled heading for it", 1991)) == fd);
    // Short titles are too common to match on, and years tell them apart.
    MOUSE_CHECK(g.add_outside_paper(outside_paper("Notes", 1980)) !=
                g.add_outside_paper(outside_paper("Notes", 1990)));
}

void wait_until(const std::function<bool()>& done) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        MOUSE_CHECK(timer.elapsed() < 10000);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

/// Answers every request with the first canned body whose key appears in the request line.
class FakeIndex final : public QTcpServer {
public:
    explicit FakeIndex(std::vector<std::pair<QByteArray, QByteArray>> answers)
        : answers_(std::move(answers)) {
        MOUSE_CHECK(listen(QHostAddress::LocalHost));
        connect(this, &QTcpServer::newConnection, this, [this]() {
            QTcpSocket* socket = nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
                const QByteArray request = socket->readAll();
                requests.append(request);
                QByteArray body = R"({"meta":{"count":0},"results":[]})";
                for (const auto& [key, answer] : answers_) {
                    if (request.contains(key)) {
                        body = answer;
                        break;
                    }
                }
                const QByteArray status =
                    body.isEmpty() ? "429 Too Many Requests\r\nRetry-After: 40000" : "200 OK";
                socket->write("HTTP/1.1 " + status + "\r\nConnection: close\r\nContent-Length: " +
                              QByteArray::number(body.size()) + "\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
    }
    [[nodiscard]] QUrl url() const {
        return QUrl(QStringLiteral("http://127.0.0.1:%1/works").arg(serverPort()));
    }
    QList<QByteArray> requests;

private:
    std::vector<std::pair<QByteArray, QByteArray>> answers_;
};

mouse::FamilyPaper subject_paper() {
    mouse::FamilyPaper p;
    p.id = QStringLiteral("root");
    p.title = QStringLiteral("A long enough title for paper root");
    p.doi = QStringLiteral("10.1000/root");
    return p;
}

mouse::FamilyOutsideRecord run_lookup(const FakeIndex& index,
                                      const std::function<void(mouse::FamilyLookup&)>& start) {
    mouse::FamilyLookup lookup;
    lookup.set_endpoint_for_test(index.url(), 0);
    std::optional<mouse::FamilyOutsideRecord> got;
    QObject::connect(&lookup, &mouse::FamilyLookup::finished,
                     [&](const mouse::FamilyOutsideRecord& r) { got = r; });
    start(lookup);
    wait_until([&]() { return got.has_value(); });
    return *got;
}

void test_lookup() {
    const FakeIndex index({
        {"doi%3A", R"({"meta":{"count":1},"results":[{"id":"https://openalex.org/W9",
            "title":"Root","referenced_works":["https://openalex.org/W1"]}]})"},
        {"openalex%3AW1", R"({"meta":{"count":1},"results":[{"id":"https://openalex.org/W1",
            "title":"Parent","publication_year":1980,"cited_by_count":7,
            "abstract_inverted_index":{"world":[1],"Hello":[0]}}]})"},
        {"cites%3AW9", R"({"meta":{"count":321},"results":[{"id":"https://openalex.org/W2",
            "title":"Child"}]})"},
    });
    const auto parents = run_lookup(index, [](mouse::FamilyLookup& lookup) {
        lookup.start(subject_paper(), FamilyDirection::Ancestors);
    });
    MOUSE_CHECK(parents.papers.size() == 1 && parents.total == 1);
    MOUSE_CHECK(parents.papers.front().abstract_text == QStringLiteral("Hello world"));
    MOUSE_CHECK(parents.papers.front().index_id == QStringLiteral("W1"));
    const auto children = run_lookup(index, [](mouse::FamilyLookup& lookup) {
        lookup.start(subject_paper(), FamilyDirection::Descendants);
    });
    MOUSE_CHECK(children.papers.size() == 1 && children.total == 321);
    MOUSE_CHECK(index.requests.size() == 4);
    for (const QByteArray& request : index.requests) {
        const QByteArray lower = request.toLower();
        MOUSE_CHECK(lower.contains("user-agent: academic-metadata-client/1.0"));
        MOUSE_CHECK(!lower.contains("mailto") && !lower.contains("api_key") &&
                    !lower.contains("mouse"));
    }
}

void test_lookup_by_title() {
    const FakeIndex index({
        {"Shortest", R"({"meta":{"count":1},"results":[{"id":"https://openalex.org/W5",
            "title":"Shortest path calculation of seismic rays","publication_year":1991}]})"},
    });
    auto found = outside_paper("Shortest path calculation of seismic rays", 1991);
    found.id = QStringLiteral("one");
    auto missing = outside_paper("Wavefront diagrams in seismic interpretation", 1930);
    missing.id = QStringLiteral("two");
    const auto got = run_lookup(index, [&](mouse::FamilyLookup& lookup) {
        lookup.start_titles(QStringLiteral("root"), {found, missing});
    });
    MOUSE_CHECK(got.papers.size() == 1 && got.papers.front().index_id == QStringLiteral("W5"));
    MOUSE_CHECK(got.papers.front().id == QStringLiteral("one"));
    MOUSE_CHECK(got.tried == QStringList({QStringLiteral("one"), QStringLiteral("two")}));
}

void test_lookup_failure() {
    FakeIndex index({{"works", QByteArray()}});
    mouse::FamilyLookup lookup;
    lookup.set_endpoint_for_test(index.url(), 0);
    QString error;
    QObject::connect(&lookup, &mouse::FamilyLookup::failed, [&](const QString& e) { error = e; });
    lookup.start(subject_paper(), FamilyDirection::Descendants);
    wait_until([&]() { return !error.isEmpty(); });
    MOUSE_CHECK(error.contains(QStringLiteral("free daily limit is used up")));
    MOUSE_CHECK(!lookup.is_running());
}

void create_library(const std::filesystem::path& path) {
    sqlite3* raw = nullptr;
    MOUSE_CHECK(sqlite3_open(path.string().c_str(), &raw) == SQLITE_OK);
    const mouse::SqlitePtr db(raw);
    const char* sql = R"sql(
CREATE TABLE documents (id TEXT PRIMARY KEY, title TEXT, year INTEGER, venue TEXT,
    venue_short TEXT, file_path TEXT, has_et_al INTEGER DEFAULT 0, doi TEXT);
CREATE TABLE document_authors (document_id TEXT, position INTEGER, first_name TEXT, last_name TEXT);
CREATE TABLE references_graph (id TEXT PRIMARY KEY, source_document_id TEXT, raw_citation TEXT,
    title TEXT, year INTEGER, doi TEXT, arxiv_id TEXT, authors_json TEXT, venue TEXT,
    resolved_document_id TEXT, abstract_text TEXT, global_citations INTEGER);
INSERT INTO documents (id, title, year, file_path) VALUES
    ('root', 'Traveltime estimation using wavefront construction', 1993, ''),
    ('k1', 'First child', 1994, ''), ('k2', 'Second child', 1995, ''),
    ('k3', 'Third child', 1996, ''), ('k4', 'Fourth child', 1997, ''),
    ('k5', 'Fifth child', 1998, ''), ('g1', 'Grandchild', 2004, '');
INSERT INTO document_authors VALUES ('root', 0, 'V', 'Vinje'), ('k1', 0, 'G', 'Lambare');
INSERT INTO references_graph (id, source_document_id, resolved_document_id) VALUES
    ('1', 'k1', 'root'), ('2', 'k2', 'root'), ('3', 'k3', 'root'), ('4', 'k4', 'root'),
    ('5', 'k5', 'root'), ('6', 'g1', 'k1');
INSERT INTO references_graph (id, source_document_id, title, year, doi, authors_json,
    abstract_text) VALUES
    ('7', 'root', 'Finite-difference calculation of traveltimes', 1988, '10.1000/fd',
     '[{"first_name":"J","last_name":"Vidale"}]', 'Travel times of the first arriving waves.'),
    ('8', 'root', 'Shortest path calculation of seismic rays', 1991, NULL, NULL, NULL);
)sql";
    MOUSE_CHECK(sqlite3_exec(db.get(), sql, nullptr, nullptr, nullptr) == SQLITE_OK);
}

void click(QWidget* widget, const QPointF& pos) {
    QMouseEvent press(QEvent::MouseButtonPress, pos, widget->mapToGlobal(pos), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, widget->mapToGlobal(pos), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(widget, &press);
    QApplication::sendEvent(widget, &release);
}

void test_tab() {
    using ButtonKind = mouse::FamilyTreeCanvas::ButtonKind;
    using mouse::FamilyShow;
    constexpr auto kLeft = FamilyDirection::Ancestors;
    constexpr auto kRight = FamilyDirection::Descendants;
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    QFile labels(dir.filePath(QStringLiteral("family_tree_labels.json")));
    MOUSE_CHECK(labels.open(QIODevice::WriteOnly));
    labels.write(R"({"links":[{"earlier":"root","later":"k1","words":"spaces the rays evenly",
        "kind":"cited","passage":"A passage.","passage_from":"k1"}],"main_parents":{"k1":"root"}})");
    labels.close();

    const QString root = QStringLiteral("root");
    const QString k1 = QStringLiteral("k1");
    const QString g1 = QStringLiteral("g1");
    const QString vidale = QStringLiteral("doi:10.1000/fd");
    mouse::FamilyTreeTab tab(db_path, root);
    tab.resize(1200, 700);
    tab.show();
    wait_until([&]() { return tab.is_loaded(); });
    mouse::FamilyTreeCanvas* canvas = tab.canvas();
    const auto panel_text = [&tab](const char* name) {
        return tab.findChild<QLabel*>(QString::fromLatin1(name))->text();
    };
    const auto press = [&tab](const QString& text) {
        int found = 0;
        for (QAbstractButton* button : tab.findChildren<QAbstractButton*>()) {
            if (button->text() == text) {
                ++found;
                button->click();
            }
        }
        MOUSE_CHECK(found == 1);
    };

    // Both sides at once: time runs left to right, and papers outside the library need no switch.
    MOUSE_CHECK(tab.showing() == FamilyShow::Both);
    MOUSE_CHECK(canvas->card_rect(vidale).right() < canvas->card_rect(root).left());
    MOUSE_CHECK(canvas->card_rect(root).right() < canvas->card_rect(k1).left());
    MOUSE_CHECK(canvas->arrow_text(vidale, root) == QStringLiteral("not labelled yet"));
    MOUSE_CHECK(canvas->arrow_text(root, k1) == QStringLiteral("spaces the rays evenly"));
    MOUSE_CHECK(canvas->arrow_text(root, QStringLiteral("k5")) == QStringLiteral("not labelled yet"));
    MOUSE_CHECK(canvas->button_rect(root, ButtonKind::More, kRight).isValid());
    MOUSE_CHECK(!canvas->button_rect(root, ButtonKind::More, kLeft).isValid());

    click(canvas, canvas->arrow_point(root, k1));
    MOUSE_CHECK(panel_text("familyPanelTitle") == QStringLiteral("spaces the rays evenly"));
    MOUSE_CHECK(panel_text("familyPanelBody").contains(QStringLiteral("A passage.")));
    MOUSE_CHECK(panel_text("familyPanelNote").contains(QStringLiteral("Lambare, 1994")));

    // Outside papers show Mouse's own abstract, without any request.
    click(canvas, canvas->card_rect(vidale).center());
    MOUSE_CHECK(panel_text("familyPanelKind") == QStringLiteral("Not in your library"));
    wait_until([&]() {
        return panel_text("familyPanelBody").contains(QStringLiteral("first arriving waves"));
    });

    // Each side opens and closes on its own.
    click(canvas, canvas->button_rect(k1, ButtonKind::Open, kRight).center());
    MOUSE_CHECK(canvas->card_rect(g1).isValid());
    click(canvas, canvas->button_rect(root, ButtonKind::Close, kLeft).center());
    MOUSE_CHECK(canvas->card_rect(vidale).isNull() && canvas->card_rect(g1).isValid());
    click(canvas, canvas->button_rect(root, ButtonKind::Open, kLeft).center());
    MOUSE_CHECK(canvas->card_rect(vidale).isValid() && canvas->card_rect(g1).isValid());
    click(canvas, canvas->button_rect(root, ButtonKind::More, kRight).center());
    MOUSE_CHECK(!canvas->button_rect(root, ButtonKind::More, kRight).isValid());

    // The panel leads to one side of another paper; Back restores the view that was left.
    click(canvas, canvas->card_rect(k1).center());
    press(QStringLiteral("See ancestors"));
    MOUSE_CHECK(tab.root_id() == k1 && tab.showing() == FamilyShow::Ancestors);
    MOUSE_CHECK(canvas->card_rect(root).right() < canvas->card_rect(k1).left());
    MOUSE_CHECK(canvas->card_rect(g1).isNull());
    tab.go_back();
    MOUSE_CHECK(tab.root_id() == root && tab.showing() == FamilyShow::Both);
    MOUSE_CHECK(canvas->card_rect(g1).isValid());
    MOUSE_CHECK(!canvas->button_rect(root, ButtonKind::More, kRight).isValid());

    press(QStringLiteral("Descendants"));
    MOUSE_CHECK(canvas->card_rect(vidale).isNull() && canvas->card_rect(k1).isValid());
    MOUSE_CHECK(canvas->search_text(kLeft).isEmpty());
    press(QStringLiteral("Both"));
}

void test_tab_empty_sides() {
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    mouse::FamilyTreeTab tab(db_path, QStringLiteral("g1"));
    tab.show();
    wait_until([&]() { return tab.is_loaded(); });
    mouse::FamilyTreeCanvas* canvas = tab.canvas();

    // One empty side has a short note, with the search under it.
    MOUSE_CHECK(canvas->card_rect(QStringLiteral("k1")).isValid());
    MOUSE_CHECK(canvas->note_texts() ==
                QStringList(QStringLiteral("Mouse knows no descendants of this paper.")));
    MOUSE_CHECK(canvas->search_text(FamilyDirection::Descendants) ==
                QStringLiteral("Find more papers citing this (OpenAlex)"));

    // Two empty sides share one note.
    {
        sqlite3* raw = nullptr;
        MOUSE_CHECK(sqlite3_open(db_path.string().c_str(), &raw) == SQLITE_OK);
        const mouse::SqlitePtr db(raw);
        MOUSE_CHECK(sqlite3_exec(db.get(), "DELETE FROM references_graph WHERE id = '6';", nullptr,
                                 nullptr, nullptr) == SQLITE_OK);
    }
    tab.reload();
    wait_until([&]() { return canvas->card_rect(QStringLiteral("k1")).isNull(); });
    MOUSE_CHECK(canvas->note_texts() ==
                QStringList(QStringLiteral("Mouse knows no ancestors or descendants of this paper.")));
    MOUSE_CHECK(canvas->search_text(FamilyDirection::Ancestors) ==
                QStringLiteral("Find missing references (OpenAlex)"));
}

void test_tab_search() {
    using ButtonKind = mouse::FamilyTreeCanvas::ButtonKind;
    constexpr auto kLeft = FamilyDirection::Ancestors;
    constexpr auto kRight = FamilyDirection::Descendants;
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    mouse::FamilyTreeTab tab(db_path, QStringLiteral("root"));
    tab.resize(1200, 700);
    tab.show();
    wait_until([&]() { return tab.is_loaded(); });
    mouse::FamilyTreeCanvas* canvas = tab.canvas();
    const auto search = [&](FamilyDirection side) {
        click(canvas, canvas->button_rect(QString(), ButtonKind::Search, side).center());
    };
    const auto has_note = [&](const QString& text) {
        return !canvas->note_texts().filter(text).isEmpty();
    };

    // The used-up daily limit is explained in place, and nothing was asked before the click.
    const FakeIndex refusing({{"GET", ""}});
    tab.lookup()->set_endpoint_for_test(refusing.url(), 0);
    QCoreApplication::processEvents();
    MOUSE_CHECK(refusing.requests.isEmpty());
    search(kRight);
    MOUSE_CHECK(canvas->search_text(kRight) == QStringLiteral("Stop searching"));
    MOUSE_CHECK(canvas->search_text(kLeft).isEmpty());
    wait_until([&]() { return has_note(QStringLiteral("free daily limit is used up")); });
    MOUSE_CHECK(canvas->search_text(kRight) ==
                QStringLiteral("Find more papers citing this (OpenAlex)"));

    // What a search finds is drawn and saved, and the search gives way to its result.
    const FakeIndex index({
        {"title.search%3ATravel", R"({"meta":{"count":1},"results":[{"id":"https://openalex.org/W9",
            "title":"Traveltime estimation using wavefront construction","publication_year":1993}]})"},
        {"cites%3AW9", R"({"meta":{"count":1},"results":[{"id":"https://openalex.org/W2",
            "title":"A paper from outside","publication_year":2001}]})"},
    });
    tab.lookup()->set_endpoint_for_test(index.url(), 0);
    search(kRight);
    wait_until([&]() { return has_note(QStringLiteral("1 found")); });
    MOUSE_CHECK(!has_note(QStringLiteral("daily limit")));
    MOUSE_CHECK(canvas->search_text(kRight).isEmpty());
    MOUSE_CHECK(mouse::load_family_outside(db_path).size() == 1);
    // It comes after the five library papers, behind "+n".
    const QString outside = QStringLiteral("title:apaperfromoutside:2001");
    MOUSE_CHECK(canvas->card_rect(outside).isNull());
    MOUSE_CHECK(has_note(QStringLiteral("2 more, 1 not in your library")));
    click(canvas, canvas->button_rect(QStringLiteral("root"), ButtonKind::More, kRight).center());
    MOUSE_CHECK(canvas->card_rect(outside).isValid());

    // On the left, only the reference known by title alone is asked about.
    const qsizetype asked = index.requests.size();
    MOUSE_CHECK(canvas->search_text(kLeft) ==
                QStringLiteral("Find details of 1 reference (OpenAlex)"));
    search(kLeft);
    wait_until([&]() { return has_note(QStringLiteral("Nothing new found")); });
    MOUSE_CHECK(index.requests.size() == asked + 1);
    MOUSE_CHECK(canvas->search_text(kLeft).isEmpty());
    MOUSE_CHECK(canvas->card_rect(outside).isValid());
}

void test_library_without_abstract_column() {
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    {
        sqlite3* raw = nullptr;
        MOUSE_CHECK(sqlite3_open(db_path.string().c_str(), &raw) == SQLITE_OK);
        const mouse::SqlitePtr db(raw);
        MOUSE_CHECK(sqlite3_exec(db.get(),
                                 "ALTER TABLE references_graph DROP COLUMN abstract_text;"
                                 "ALTER TABLE references_graph DROP COLUMN global_citations;",
                                 nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    const auto db = mouse::Database::open_readonly(db_path);
    MOUSE_CHECK(db.has_value());
    auto graph = db->load_citation_graph();
    MOUSE_CHECK(graph.has_value() && db->load_outside_references(*graph).has_value());
    MOUSE_CHECK(graph->paper(QStringLiteral("doi:10.1000/fd")) != nullptr);
    MOUSE_CHECK(db->reference_abstract("7").isEmpty());
}

void test_references_already_looked_up() {
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    {
        sqlite3* raw = nullptr;
        MOUSE_CHECK(sqlite3_open(db_path.string().c_str(), &raw) == SQLITE_OK);
        const mouse::SqlitePtr db(raw);
        MOUSE_CHECK(sqlite3_exec(db.get(),
                                 "ALTER TABLE references_graph ADD COLUMN abstract_checked_at TEXT;"
                                 "INSERT INTO references_graph (id, source_document_id, title, year,"
                                 " abstract_checked_at) VALUES ('9', 'root',"
                                 " 'A reference nobody could find anywhere', 1990, '2026-12-31');",
                                 nullptr, nullptr, nullptr) == SQLITE_OK);
    }
    const auto db = mouse::Database::open_readonly(db_path);
    MOUSE_CHECK(db.has_value());
    auto graph = db->load_citation_graph();
    MOUSE_CHECK(graph.has_value() && db->load_outside_references(*graph).has_value());
    const auto looked_up = [&graph](const char* title) {
        return graph->paper(graph->find_by_title(QString::fromLatin1(title)))->looked_up;
    };
    MOUSE_CHECK(looked_up("A reference nobody could find anywhere"));
    MOUSE_CHECK(looked_up("Finite-difference calculation of traveltimes"));
    MOUSE_CHECK(!looked_up("Shortest path calculation of seismic rays"));
}

}  // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    mouse::init_theme_system(app);

    test_each_paper_once_under_main_parent();
    test_main_parent_needs_a_link_inside_the_tree();
    test_more_than_four();
    test_opening_one_closes_the_one_beside_it();
    test_two_sides();
    test_order_of_a_side();
    test_view_follows_a_rebuilt_tree();
    test_no_children();
    test_cycles();
    test_labels_file();
    test_outside_papers();
    test_lookup();
    test_lookup_by_title();
    test_lookup_failure();
    test_tab();
    test_tab_empty_sides();
    test_tab_search();
    test_library_without_abstract_column();
    test_references_already_looked_up();
    std::cout << "All family tree tests passed\n";
    return 0;
}
