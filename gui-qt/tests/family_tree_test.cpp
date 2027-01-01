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
#include <QContextMenuEvent>
#include <QDate>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QAction>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QShortcut>
#include <QSplitter>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QWheelEvent>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>
#include <sqlite3.h>
#include <string_view>
#include <thread>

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
    record.papers = {outside_paper("Never seen before in this library", 2001),
                     outside_paper("A Long Enough Title, for Paper <i>known</i>", 1995),
                     outside_paper("Something else", 0, "https://doi.org/10.1000/abc")};
    record.papers.front().abstract_text = QStringLiteral("An abstract.");

    const auto copy = mouse::family_outside_from_json(mouse::family_outside_to_json(record));
    MOUSE_CHECK(copy.has_value() && copy->papers.size() == 3 && copy->total == 3);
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

/// What `fake_command` prints for a search that finds one paper.
constexpr const char* kOneCitingPaper = R"({"openalex_id":"W9","total":321,"works":[
    {"openalex_id":"https://openalex.org/W2","doi":"10.1000/new","title":"A paper from outside",
     "authors":["A","B","C","D","E"],"year":2001,"cited_by_count":7,"abstract":"Hello world"}]})";

/// Stands in for the mouse command when this test program starts itself: writes its arguments
/// beside the answer file, then prints the answer. An empty answer never comes.
int fake_command(const QStringList& arguments) {
    const QString& path = arguments.at(2);
    QFile log(path + QStringLiteral(".log"));
    QFile answer(path);
    if (!log.open(QIODevice::WriteOnly | QIODevice::Append) || !answer.open(QIODevice::ReadOnly)) {
        return 3;
    }
    log.write(arguments.mid(3).join(QLatin1Char('|')).toUtf8() + '\n');
    log.close();
    const QByteArray text = answer.readAll();
    if (text.isEmpty()) {
        std::this_thread::sleep_for(std::chrono::seconds(60));
    }
    if (text == "old") {
        return 2;
    }
    std::cout << text.toStdString();
    return text.contains("\"error\"") ? 1 : 0;
}

class FakeCommand {
public:
    explicit FakeCommand(mouse::FamilyLookup& lookup) {
        lookup.set_command_for_test(QCoreApplication::applicationFilePath(),
                                    {QStringLiteral("--fake-command"), path()});
    }
    void answer_with(const QByteArray& text) const {
        QFile file(path());
        MOUSE_CHECK(file.open(QIODevice::WriteOnly));
        file.write(text);
    }
    [[nodiscard]] QStringList calls() const {
        QFile file(path() + QStringLiteral(".log"));
        return file.open(QIODevice::ReadOnly)
                   ? QString::fromUtf8(file.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts)
                   : QStringList();
    }

private:
    [[nodiscard]] QString path() const { return dir_.filePath(QStringLiteral("answer.json")); }
    QTemporaryDir dir_;
};

void test_lookup() {
    mouse::FamilyLookup lookup;
    const FakeCommand command(lookup);
    std::optional<mouse::FamilyOutsideRecord> got;
    QString error;
    QObject::connect(&lookup, &mouse::FamilyLookup::finished,
                     [&](const mouse::FamilyOutsideRecord& r) { got = r; });
    QObject::connect(&lookup, &mouse::FamilyLookup::failed, [&](const QString& e) { error = e; });
    mouse::FamilyPaper subject;
    subject.id = QStringLiteral("root");
    subject.title = QStringLiteral("--A title");
    subject.authors = QStringLiteral("Vetle Vinje, Einar Iversen");
    subject.doi = QStringLiteral("https://doi.org/10.1000/root");

    command.answer_with(kOneCitingPaper);
    lookup.start(subject);
    MOUSE_CHECK(lookup.is_running());
    wait_until([&]() { return got.has_value(); });
    MOUSE_CHECK(!lookup.is_running() && error.isEmpty());
    MOUSE_CHECK(command.calls() ==
                QStringList(QStringLiteral(
                    "cited-by|--json|--title=--A title|--author=Vinje|--|10.1000/root")));
    MOUSE_CHECK(got->subject_id == subject.id && got->total == 321 && got->papers.size() == 1);
    const mouse::FamilyPaper& paper = got->papers.front();
    MOUSE_CHECK(paper.index_id == QStringLiteral("W2") && paper.year == 2001);
    MOUSE_CHECK(paper.authors == QStringLiteral("A, B, C, D et al.") && !paper.in_library);
    MOUSE_CHECK(paper.abstract_text == QStringLiteral("Hello world"));

    const auto error_for = [&](const QByteArray& answer) {
        command.answer_with(answer);
        error.clear();
        lookup.start(subject);
        wait_until([&]() { return !error.isEmpty(); });
        MOUSE_CHECK(!lookup.is_running());
        return error;
    };
    // Only the provider's own word makes it the daily limit.
    MOUSE_CHECK(error_for(R"({"error":{"kind":"daily_limit","retry_after_secs":40000}})")
                    .contains(QStringLiteral("free daily limit is used up")));
    MOUSE_CHECK(!error_for(R"({"error":{"kind":"rate_limited","status":429}})")
                     .contains(QStringLiteral("daily limit")));
    MOUSE_CHECK(error_for(R"({"error":{"kind":"network"}})")
                    .contains(QStringLiteral("Could not reach")));
    MOUSE_CHECK(error_for("old").contains(QStringLiteral("older than this app")));

    // Cancelling reports nothing.
    command.answer_with("");
    got.reset();
    error.clear();
    lookup.start(subject);
    lookup.cancel();
    QCoreApplication::processEvents();
    MOUSE_CHECK(!lookup.is_running() && !got && error.isEmpty());
}

/// Stands in for `mouse label-links`. Every link has text to read, except one title. Labels come
/// from the lines of `answers`; "wait" never answers, and links beyond the last line get "fine".
int fake_labels(const QStringList& arguments) {
    const QDir dir(arguments.at(2));
    const QStringList rest = arguments.mid(3);
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) {
        return 3;
    }
    const QByteArray input = in.readAll();
    const bool check = rest.contains(QStringLiteral("--check"));
    if (!check) {
        QFile log(dir.filePath(QStringLiteral("log")));
        QFile sent(dir.filePath(QStringLiteral("sent")));
        if (!log.open(QIODevice::WriteOnly | QIODevice::Append) ||
            !sent.open(QIODevice::WriteOnly)) {
            return 3;
        }
        log.write(rest.join(QLatin1Char('|')).toUtf8() + '\n');
        sent.write(input);
    }
    QFile file(dir.filePath(QStringLiteral("answers")));
    const QList<QByteArray> answers =
        file.open(QIODevice::ReadOnly) ? file.readAll().split('\n') : QList<QByteArray>();
    const QJsonArray links =
        QJsonDocument::fromJson(input).object().value(QStringLiteral("links")).toArray();
    for (qsizetype i = 0; i < links.size(); ++i) {
        const QString title = links.at(i)[QStringLiteral("earlier")][QStringLiteral("title")].toString();
        QByteArray text = answers.value(i);
        if (check) {
            text = title.startsWith(QStringLiteral("Shortest")) ? R"({"status":"no_text"})"
                                                                : R"({"status":"ready"})";
        } else if (text.isEmpty()) {
            text = R"({"status":"labelled","words":"fine","sentence":"Yes.","source":"text"})";
        }
        if (text == "wait") {
            std::this_thread::sleep_for(std::chrono::seconds(60));
        }
        QJsonObject line = QJsonDocument::fromJson(text).object();
        const bool error = line.contains(QStringLiteral("error"));
        line.insert(QStringLiteral("index"), i);
        line.insert(QStringLiteral("provider"), QStringLiteral("OpenRouter"));
        line.insert(QStringLiteral("model"),
                    rest.filter(QStringLiteral("--model=")).value(0).mid(8));
        std::cout << QJsonDocument(line).toJson(QJsonDocument::Compact).toStdString() << std::endl;
        if (error) {
            return 1;
        }
    }
    return 0;
}

class FakeLabels {
public:
    explicit FakeLabels(mouse::FamilyTreeTab& tab) { serve(tab); }
    void serve(mouse::FamilyTreeTab& tab) const {
        tab.set_label_command_for_test(QCoreApplication::applicationFilePath(),
                                       {QStringLiteral("--fake-labels"), dir_.path()});
    }
    void answer_with(const QByteArray& lines) const {
        QFile file(dir_.filePath(QStringLiteral("answers")));
        MOUSE_CHECK(file.open(QIODevice::WriteOnly));
        file.write(lines);
    }
    [[nodiscard]] QString read(const char* name) const {
        QFile file(dir_.filePath(QString::fromLatin1(name)));
        return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    }

private:
    QTemporaryDir dir_;
};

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

void click(QWidget* widget, const QPointF& pos, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QMouseEvent press(QEvent::MouseButtonPress, pos, widget->mapToGlobal(pos), Qt::LeftButton,
                      Qt::LeftButton, mods);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, widget->mapToGlobal(pos), Qt::LeftButton,
                        Qt::NoButton, mods);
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
    const FakeLabels tab_labels(tab);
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

    // No horizontal right panel or duplicate See ancestors/descendants buttons.
    auto* splitter = tab.findChild<QSplitter*>(QStringLiteral("familyTreeSplitter"));
    MOUSE_CHECK(splitter != nullptr && splitter->orientation() == Qt::Vertical);
    auto* details_bar = tab.findChild<QFrame*>(QStringLiteral("familyDetailsBar"));
    MOUSE_CHECK(details_bar != nullptr && details_bar->isHidden());
    for (QAbstractButton* button : tab.findChildren<QAbstractButton*>()) {
        MOUSE_CHECK(button->text() != QStringLiteral("See ancestors"));
        MOUSE_CHECK(button->text() != QStringLiteral("See descendants"));
    }

    // Both sides at once: time runs left to right, and papers outside the library need no switch.
    MOUSE_CHECK(tab.showing() == FamilyShow::Both);
    MOUSE_CHECK(tab.orientation() == mouse::FamilyOrientation::Horizontal);
    MOUSE_CHECK(canvas->card_rect(vidale).right() < canvas->card_rect(root).left());
    MOUSE_CHECK(canvas->card_rect(root).right() < canvas->card_rect(k1).left());
    MOUSE_CHECK(canvas->arrow_text(vidale, root).isEmpty());
    MOUSE_CHECK(!canvas->arrow_point(vidale, root).isNull());
    MOUSE_CHECK(canvas->arrow_text(root, k1) == QStringLiteral("spaces the rays evenly"));
    MOUSE_CHECK(canvas->arrow_text(root, QStringLiteral("k5")).isEmpty());
    MOUSE_CHECK(canvas->button_rect(root, ButtonKind::More, kRight).isValid());
    MOUSE_CHECK(!canvas->button_rect(root, ButtonKind::More, kLeft).isValid());

    // Orientation switches cleanly between horizontal and vertical.
    press(QStringLiteral("Vertical"));
    MOUSE_CHECK(tab.orientation() == mouse::FamilyOrientation::Vertical);
    MOUSE_CHECK(canvas->card_rect(vidale).bottom() < canvas->card_rect(root).top());
    MOUSE_CHECK(canvas->card_rect(root).bottom() < canvas->card_rect(k1).top());
    press(QStringLiteral("Horizontal"));
    MOUSE_CHECK(tab.orientation() == mouse::FamilyOrientation::Horizontal);
    MOUSE_CHECK(canvas->card_rect(vidale).right() < canvas->card_rect(root).left());
    MOUSE_CHECK(canvas->card_rect(root).right() < canvas->card_rect(k1).left());

    // Double-clicking a library paper opens it.
    QString opened_id;
    QObject::connect(&tab, &mouse::FamilyTreeTab::paper_open_requested,
                     [&](const QString& id) { opened_id = id; });
    const QPointF k1_pos = canvas->card_rect(k1).center();
    QMouseEvent dbl(QEvent::MouseButtonDblClick, k1_pos, canvas->mapToGlobal(k1_pos),
                    Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &dbl);
    MOUSE_CHECK(opened_id == k1);

    // Right-clicking a library paper offers Show in Library.
    QString revealed_id;
    QObject::connect(&tab, &mouse::FamilyTreeTab::paper_reveal_in_library_requested,
                     [&](const QString& id) { revealed_id = id; });
    QTimer::singleShot(50, [&]() {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (menu == nullptr) {
            for (QMenu* m : tab.findChildren<QMenu*>()) {
                if (m->isVisible()) {
                    menu = m;
                    break;
                }
            }
        }
        MOUSE_CHECK(menu != nullptr);
        for (QAction* act : menu->actions()) {
            if (act->text() == QStringLiteral("Show in Library")) {
                act->trigger();
                menu->close();
                return;
            }
        }
        menu->close();
    });
    QContextMenuEvent ctx(QContextMenuEvent::Mouse, k1_pos.toPoint(),
                          canvas->mapToGlobal(k1_pos.toPoint()));
    QApplication::sendEvent(canvas, &ctx);
    MOUSE_CHECK(revealed_id == k1);

    // Right-clicking another paper offers "Focus tree here", keeping view mode & Back history.
    QTimer::singleShot(50, [&]() {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (menu == nullptr) {
            for (QMenu* m : tab.findChildren<QMenu*>()) {
                if (m->isVisible()) {
                    menu = m;
                    break;
                }
            }
        }
        MOUSE_CHECK(menu != nullptr);
        for (QAction* act : menu->actions()) {
            if (act->text() == QStringLiteral("Focus tree here")) {
                act->trigger();
                menu->close();
                return;
            }
        }
        menu->close();
    });
    const QPointF focus_pos = canvas->card_rect(k1).center();
    QContextMenuEvent focus_ctx(QContextMenuEvent::Mouse, focus_pos.toPoint(),
                                canvas->mapToGlobal(focus_pos.toPoint()));
    QApplication::sendEvent(canvas, &focus_ctx);
    MOUSE_CHECK(tab.root_id() == k1 && tab.showing() == FamilyShow::Both);
    tab.go_back();
    MOUSE_CHECK(tab.root_id() == root && tab.showing() == FamilyShow::Both);

    click(canvas, canvas->arrow_point(root, k1));
    MOUSE_CHECK(!details_bar->isHidden());
    MOUSE_CHECK(panel_text("familyPanelTitle") == QStringLiteral("spaces the rays evenly"));
    MOUSE_CHECK(panel_text("familyPanelBody").contains(QStringLiteral("A passage.")));
    MOUSE_CHECK(panel_text("familyPanelNote").contains(QStringLiteral("Lambare, 1994")));
    click(canvas, canvas->arrow_point(root, QStringLiteral("k5")));
    MOUSE_CHECK(panel_text("familyPanelTitle") == QStringLiteral("No label yet"));
    MOUSE_CHECK(panel_text("familyPanelMeta").contains(QStringLiteral(" cites Vinje, 1993.")));

    // Outside papers show Mouse's own abstract, without any request.
    click(canvas, canvas->card_rect(vidale).center());
    MOUSE_CHECK(!details_bar->isHidden());
    MOUSE_CHECK(panel_text("familyPanelKind") == QStringLiteral("Not in your library"));
    wait_until([&]() {
        return panel_text("familyPanelBody").contains(QStringLiteral("first arriving waves"));
    });

    // Clicking a library paper shows the bottom details bar and loads its abstract status.
    click(canvas, canvas->card_rect(k1).center());
    MOUSE_CHECK(!details_bar->isHidden());
    MOUSE_CHECK(panel_text("familyPanelKind") == QStringLiteral("In your library"));
    wait_until([&]() {
        return !panel_text("familyPanelBody").isEmpty();
    });
    // Clicking empty background hides the details bar.
    click(canvas, QPointF(5.0, 5.0));
    MOUSE_CHECK(details_bar->isHidden());

    // Scroll-wheel zoom anchors at the cursor and drag panning moves freely like a 2D map.
    const double initial_zoom = canvas->zoom();
    const QPointF anchor = canvas->card_rect(k1).center();
    QWheelEvent zoom_in(anchor, canvas->mapToGlobal(anchor), QPoint(), QPoint(0, 120),
                        Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(canvas, &zoom_in);
    MOUSE_CHECK(canvas->zoom() > initial_zoom);
    MOUSE_CHECK((canvas->card_rect(k1).center() - anchor).manhattanLength() < 1.5);

    QWheelEvent zoom_out(anchor, canvas->mapToGlobal(anchor), QPoint(), QPoint(0, -120),
                         Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(canvas, &zoom_out);
    MOUSE_CHECK(std::abs(canvas->zoom() - initial_zoom) < 0.01);

    // Drag panning translates the canvas smoothly.
    const QPointF before_pan = canvas->card_rect(root).topLeft();
    const QPointF drag_start(10.0, 10.0);
    const QPointF drag_end(90.0, 60.0);
    QMouseEvent press_ev(QEvent::MouseButtonPress, drag_start, canvas->mapToGlobal(drag_start),
                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent move_ev(QEvent::MouseMove, drag_end, canvas->mapToGlobal(drag_end),
                        Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent rel_ev(QEvent::MouseButtonRelease, drag_end, canvas->mapToGlobal(drag_end),
                       Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(canvas, &press_ev);
    QApplication::sendEvent(canvas, &move_ev);
    QApplication::sendEvent(canvas, &rel_ev);
    MOUSE_CHECK((canvas->card_rect(root).topLeft() - before_pan - QPointF(80.0, 50.0)).manhattanLength() < 1.0);

    // Fit restores the tree into view.
    press(QStringLiteral("Fit"));
    MOUSE_CHECK(canvas->zoom() <= 1.0);

    // Each side opens and closes on its own.
    click(canvas, canvas->button_rect(k1, ButtonKind::Open, kRight).center());
    MOUSE_CHECK(canvas->card_rect(g1).isValid());
    click(canvas, canvas->button_rect(root, ButtonKind::Close, kLeft).center());
    MOUSE_CHECK(canvas->card_rect(vidale).isNull() && canvas->card_rect(g1).isValid());
    click(canvas, canvas->button_rect(root, ButtonKind::Open, kLeft).center());
    MOUSE_CHECK(canvas->card_rect(vidale).isValid() && canvas->card_rect(g1).isValid());
    click(canvas, canvas->button_rect(root, ButtonKind::More, kRight).center());
    MOUSE_CHECK(!canvas->button_rect(root, ButtonKind::More, kRight).isValid());

    // Switching sides works from the top bar, and Back restores the view that was left.
    press(QStringLiteral("Ancestors"));
    MOUSE_CHECK(canvas->card_rect(k1).isNull() && canvas->search_text().isEmpty());
    press(QStringLiteral("Descendants"));
    MOUSE_CHECK(canvas->card_rect(vidale).isNull() && canvas->card_rect(k1).isValid());
    tab.go_back();
    MOUSE_CHECK(tab.showing() == FamilyShow::Ancestors);
    tab.go_back();
    MOUSE_CHECK(tab.root_id() == root && tab.showing() == FamilyShow::Both);
    MOUSE_CHECK(canvas->card_rect(g1).isValid());
    MOUSE_CHECK(!canvas->button_rect(root, ButtonKind::More, kRight).isValid());
}

void test_tab_empty_sides() {
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    mouse::FamilyTreeTab tab(db_path, QStringLiteral("g1"));
    const FakeLabels tab_labels(tab);
    tab.show();
    wait_until([&]() { return tab.is_loaded(); });
    mouse::FamilyTreeCanvas* canvas = tab.canvas();

    // One empty side has a short note, with the search under it.
    MOUSE_CHECK(canvas->card_rect(QStringLiteral("k1")).isValid());
    MOUSE_CHECK(canvas->note_texts() ==
                QStringList(QStringLiteral("Mouse knows no later paper citing this one.")));
    MOUSE_CHECK(canvas->search_text() ==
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
    MOUSE_CHECK(canvas->note_texts().size() == 1);
    MOUSE_CHECK(canvas->note_texts().front().contains(QStringLiteral("no reference list")));
    MOUSE_CHECK(canvas->note_texts().front().contains(QStringLiteral("no later paper")));
}

void test_tab_search() {
    using ButtonKind = mouse::FamilyTreeCanvas::ButtonKind;
    constexpr auto kRight = FamilyDirection::Descendants;
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    const QString root = QStringLiteral("root");
    const auto open_tab = [&](mouse::FamilyTreeTab& tab) {
        tab.resize(1200, 700);
        tab.show();
        wait_until([&]() { return tab.is_loaded(); });
    };
    mouse::FamilyTreeTab tab(db_path, root);
    const FakeLabels tab_labels(tab);
    const FakeCommand command(*tab.lookup());
    open_tab(tab);
    mouse::FamilyTreeCanvas* canvas = tab.canvas();
    const auto search = [&]() {
        click(canvas, canvas->button_rect(QString(), ButtonKind::Search, kRight).center());
    };
    const auto has_note = [&](const QString& text) {
        return !canvas->note_texts().filter(text).isEmpty();
    };
    const QString offer = QStringLiteral("Find more papers citing this (OpenAlex)");
    MOUSE_CHECK(canvas->search_text() == offer);

    // It can be stopped.
    command.answer_with("");
    search();
    MOUSE_CHECK(canvas->search_text() == QStringLiteral("Stop searching"));
    search();
    MOUSE_CHECK(canvas->search_text() == offer && !tab.lookup()->is_running());

    // The used-up daily limit is explained in place.
    command.answer_with(R"({"error":{"kind":"daily_limit","retry_after_secs":40000}})");
    search();
    wait_until([&]() { return has_note(QStringLiteral("free daily limit is used up")); });
    MOUSE_CHECK(canvas->search_text() == offer);

    // What a search finds is drawn and saved, with its date.
    command.answer_with(kOneCitingPaper);
    search();
    wait_until([&]() { return has_note(QStringLiteral("1 found among the 1 most cited of 321")); });
    MOUSE_CHECK(!has_note(QStringLiteral("daily limit")));
    MOUSE_CHECK(has_note(QString::number(QDate::currentDate().year())));
    MOUSE_CHECK(canvas->search_text() == QStringLiteral("Search again"));
    // It comes after the five library papers, behind "+n".
    const QString outside = QStringLiteral("doi:10.1000/new");
    MOUSE_CHECK(canvas->card_rect(outside).isNull());
    MOUSE_CHECK(has_note(QStringLiteral("2 more, 1 not in your library")));
    click(canvas, canvas->button_rect(root, ButtonKind::More, kRight).center());
    MOUSE_CHECK(canvas->card_rect(outside).isValid());

    // Double-clicking a paper outside the library asks to resolve it via resolvers.
    QString opened_outside_id;
    mouse::FamilyPaper resolved_outside;
    QObject::connect(&tab, &mouse::FamilyTreeTab::paper_open_requested,
                     [&](const QString& id) { opened_outside_id = id; });
    QObject::connect(&tab, &mouse::FamilyTreeTab::outside_paper_resolve_requested,
                     [&](const mouse::FamilyPaper& p) { resolved_outside = p; });
    const QPointF outside_pos = canvas->card_rect(outside).center();
    QMouseEvent dbl_outside(QEvent::MouseButtonDblClick, outside_pos,
                            canvas->mapToGlobal(outside_pos), Qt::LeftButton, Qt::LeftButton,
                            Qt::NoModifier);
    QApplication::sendEvent(canvas, &dbl_outside);
    MOUSE_CHECK(opened_outside_id.isEmpty());
    MOUSE_CHECK(!resolved_outside.in_library);
    MOUSE_CHECK(resolved_outside.doi == QStringLiteral("10.1000/new"));

    // Opening the paper again shows it without a new search.
    mouse::FamilyTreeTab again(db_path, root);
    const FakeLabels again_labels(again);
    const FakeCommand unused(*again.lookup());
    open_tab(again);
    MOUSE_CHECK(again.canvas()->search_text() == QStringLiteral("Search again"));
    MOUSE_CHECK(unused.calls().isEmpty());
}

void test_model_labels() {
    FamilyGraph g;
    add_paper(g, "a", 1990);
    add_paper(g, "b", 1995);
    add_paper(g, "c", 1996);
    cite(g, "a", "b", "by hand");
    cite(g, "a", "c");
    const QString a = QStringLiteral("a");
    const QString b = QStringLiteral("b");
    const QString c = QStringLiteral("c");
    mouse::FamilyModelLabel label;
    label.earlier = a;
    label.later = b;
    label.words = QStringLiteral("by model");
    label.model = QStringLiteral("m");
    g.set_model_label(label);
    MOUSE_CHECK(g.link(a, b)->label == QStringLiteral("by hand") && g.link(a, b)->model.isEmpty());
    g.clear_model_label(a, b);
    MOUSE_CHECK(g.link(a, b)->label == QStringLiteral("by hand"));

    label.later = c;
    g.set_model_label(label);
    MOUSE_CHECK(g.link(a, c)->label == QStringLiteral("by model"));
    label.words.clear();
    g.set_model_label(label);  // Finding nothing does not remove an older label.
    MOUSE_CHECK(g.link(a, c)->label == QStringLiteral("by model"));
    g.clear_model_label(a, c);
    g.set_model_label(label);
    MOUSE_CHECK(g.link(a, c)->label.isEmpty() && g.link(a, c)->no_clear_connection);

    // A label stays with its paper when the paper enters the library.
    mouse::FamilyPaper bought = outside_paper("Never seen before in this library", 2001, "10.1/x");
    bought.id = QStringLiteral("new");
    bought.in_library = true;
    g.add_paper(bought);
    MOUSE_CHECK(g.find_saved(QStringLiteral("doi:10.1/x")) == bought.id);
    MOUSE_CHECK(g.find_saved(QStringLiteral("title:%1:2001").arg(
                    mouse::family_title_key(bought.title))) == bought.id);
    MOUSE_CHECK(g.find_saved(QStringLiteral("gone")).isEmpty());
}

void test_tab_labels() {
    const QTemporaryDir dir;
    const std::filesystem::path db_path =
        std::filesystem::path(dir.path().toStdU16String()) / "mouse.db";
    create_library(db_path);
    QFile by_hand(dir.filePath(QStringLiteral("family_tree_labels.json")));
    MOUSE_CHECK(by_hand.open(QIODevice::WriteOnly));
    by_hand.write(R"({"links":[{"earlier":"root","later":"k1","words":"by hand"}]})");
    by_hand.close();
    const QString root = QStringLiteral("root");
    const QString k1 = QStringLiteral("k1");
    const QString vidale = QStringLiteral("doi:10.1000/fd");

    mouse::FamilyTreeTab tab(db_path, root);
    const FakeLabels command(tab);
    std::optional<bool> settings_asked;
    QObject::connect(&tab, &mouse::FamilyTreeTab::label_settings_requested,
                     [&](bool needs_key) { settings_asked = needs_key; });
    tab.resize(1200, 700);
    tab.show();
    auto* button = tab.findChild<QToolButton*>(QStringLiteral("familyLabelButton"));
    auto* menu = tab.findChild<QToolButton*>(QStringLiteral("familyLabelMenu"));
    auto* link_button = tab.findChild<QAbstractButton*>(QStringLiteral("familyLabelLink"));
    const auto shows = [&](const char* text) { return button->text() == QLatin1String(text); };
    const auto status = [&]() {
        return tab.findChild<QLabel*>(QStringLiteral("topicMapStatus"))->text();
    };
    const auto panel = [&](const char* name) {
        return tab.findChild<QLabel*>(QString::fromLatin1(name))->text();
    };
    const auto labels_on_screen = [&](const QString& text) {
        int count = 0;
        for (const char* child : {"k1", "k2", "k3", "k4", "k5"}) {
            count += tab.canvas()->arrow_text(root, QString::fromLatin1(child)) == text ? 1 : 0;
        }
        return count + (tab.canvas()->arrow_text(vidale, root) == text ? 1 : 0);
    };

    // Opening a tree only looks for text. The hand-labelled link and the one without text
    // do not count.
    wait_until([&]() { return shows("Label 4 connections"); });
    MOUSE_CHECK(button->isEnabled() && command.read("log").isEmpty());
    button->click();
    MOUSE_CHECK(settings_asked == false && command.read("log").isEmpty());
    tab.set_label_choice({QStringLiteral("openrouter"), QStringLiteral("model-a")});
    MOUSE_CHECK(button->toolTip().contains(QStringLiteral("model-a through OpenRouter")));
    MOUSE_CHECK(button->toolTip().contains(QStringLiteral("abstracts of these papers are sent")));

    // Labels appear as they arrive, and stopping keeps them.
    command.answer_with(R"({"status":"labelled","words":"first","sentence":"S.","source":"text"}
{"status":"no_clear_connection"}
wait)");
    button->click();
    MOUSE_CHECK(shows("Stop (1 of 4)") && labels_on_screen(QStringLiteral("writing...")) == 1);
    wait_until([&]() { return shows("Stop (3 of 4)"); });
    MOUSE_CHECK(labels_on_screen(QStringLiteral("first")) == 1);
    MOUSE_CHECK(labels_on_screen(QStringLiteral("writing...")) == 1);
    button->click();
    MOUSE_CHECK(shows("Label 2 connections"));
    MOUSE_CHECK(labels_on_screen(QStringLiteral("writing...")) == 0);
    MOUSE_CHECK(status() == QStringLiteral("1 labelled, 1 with no clear connection"));
    MOUSE_CHECK(command.read("log").startsWith(
        QStringLiteral("--provider=openrouter|label-links|--model=model-a|--db|")));
    MOUSE_CHECK(command.read("sent").contains(QStringLiteral("first arriving waves")));

    // They are saved, and another tab reads them without asking again.
    command.answer_with("");
    {
        mouse::FamilyTreeTab again(db_path, root);
        command.serve(again);
        const auto* other = again.findChild<QToolButton*>(QStringLiteral("familyLabelButton"));
        wait_until([&]() { return other->text() == QStringLiteral("Label 2 connections"); });
    }
    button->click();
    wait_until([&]() { return shows("No text to label from"); });
    MOUSE_CHECK(!button->isEnabled() && status() == QStringLiteral("2 labelled"));
    MOUSE_CHECK(labels_on_screen(QStringLiteral("fine")) == 2 && menu->isHidden());

    // After a change of model, an old label stays until a new one has come.
    tab.set_label_choice({QStringLiteral("openrouter"), QStringLiteral("model-b")});
    QAction* relabel = menu->menu()->actions().front();
    MOUSE_CHECK(!menu->isHidden());
    MOUSE_CHECK(relabel->text() == QStringLiteral("Relabel 4 with model-b"));
    command.answer_with(R"({"error":{"kind":"unknown_model","status":404}})");
    relabel->trigger();
    wait_until([&]() { return !status().isEmpty() && !button->text().startsWith(QStringLiteral("Stop")); });
    MOUSE_CHECK(status() == QStringLiteral(
                                "OpenRouter no longer offers this model. Choose another in Settings."));
    MOUSE_CHECK(labels_on_screen(QStringLiteral("fine")) == 2);
    MOUSE_CHECK(labels_on_screen(QStringLiteral("first")) == 1);
    command.answer_with("");
    relabel->trigger();
    wait_until([&]() { return status() == QStringLiteral("4 labelled"); });
    MOUSE_CHECK(labels_on_screen(QStringLiteral("fine")) == 4 && menu->isHidden());
    MOUSE_CHECK(tab.canvas()->arrow_text(root, k1) == QStringLiteral("by hand"));

    // The side panel names the model, and can delete a label or ask again.
    auto* remove = [&]() -> QAbstractButton* {
        for (QAbstractButton* b : tab.findChildren<QAbstractButton*>()) {
            if (b->text() == QStringLiteral("Delete label")) {
                return b;
            }
        }
        return nullptr;
    }();
    click(tab.canvas(), tab.canvas()->arrow_point(root, k1));
    MOUSE_CHECK(remove->isHidden() && link_button->isHidden());
    click(tab.canvas(), tab.canvas()->arrow_point(vidale, root));
    MOUSE_CHECK(panel("familyPanelNote").contains(QStringLiteral("model-b through OpenRouter")));
    MOUSE_CHECK(panel("familyPanelBody").contains(QStringLiteral("Yes.")));
    MOUSE_CHECK(link_button->text() == QStringLiteral("Relabel"));
    remove->click();
    MOUSE_CHECK(panel("familyPanelTitle") == QStringLiteral("No label yet"));
    MOUSE_CHECK(shows("Label 1 connection"));

    // Ctrl-clicking multiple arrows lets the user label/relabel only the selected connections.
    QPointF second_arrow;
    for (const char* child : {"k2", "k3", "k4", "k5"}) {
        const QPointF pt = tab.canvas()->arrow_point(root, QString::fromLatin1(child));
        if (!pt.isNull()) {
            second_arrow = pt;
            break;
        }
    }
    MOUSE_CHECK(!second_arrow.isNull());
    click(tab.canvas(), tab.canvas()->arrow_point(vidale, root));
    click(tab.canvas(), second_arrow, Qt::ControlModifier);
    MOUSE_CHECK(panel("familyPanelTitle") == QStringLiteral("2 connections selected"));
    MOUSE_CHECK(!link_button->isHidden() && link_button->text() == QStringLiteral("Label 1 selected"));
    // Clicking one again with Ctrl toggles it off; clicking empty canvas clears selection.
    click(tab.canvas(), second_arrow, Qt::ControlModifier);
    MOUSE_CHECK(link_button->text() == QStringLiteral("Label this connection"));
    // Ctrl+A selects all visible connections; Escape clears selection.
    auto* select_all = tab.findChild<QShortcut*>();
    MOUSE_CHECK(select_all != nullptr);
    emit select_all->activated();
    MOUSE_CHECK(panel("familyPanelTitle").endsWith(QStringLiteral("connections selected")));
    MOUSE_CHECK(!link_button->isHidden());

    // Clear selection and continue.
    click(tab.canvas(), QPointF(5.0, 5.0));
    MOUSE_CHECK(link_button->isHidden());
    click(tab.canvas(), tab.canvas()->arrow_point(vidale, root));

    command.answer_with(R"({"error":{"kind":"no_key","status":null}})");
    link_button->click();
    wait_until([&]() { return settings_asked == true; });
    MOUSE_CHECK(status() == QStringLiteral("Mouse has no API key for OpenRouter yet."));

    // A labels file Mouse cannot read is left as it is.
    const QString saved = dir.filePath(QStringLiteral("family_tree_model_labels.json"));
    QFile damaged(saved);
    MOUSE_CHECK(damaged.open(QIODevice::WriteOnly));
    damaged.write("damaged");
    damaged.close();
    command.answer_with("");
    link_button->click();
    wait_until([&]() { return status().contains(QStringLiteral("Could not read the labels")); });
    MOUSE_CHECK(damaged.open(QIODevice::ReadOnly) && damaged.readAll() == "damaged");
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
    if (argc > 2 && std::string_view(argv[1]) == "--fake-command") {
        const QCoreApplication app(argc, argv);
        return fake_command(QCoreApplication::arguments());
    }
    if (argc > 2 && std::string_view(argv[1]) == "--fake-labels") {
        const QCoreApplication app(argc, argv);
        return fake_labels(QCoreApplication::arguments());
    }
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
    test_tab();
    test_tab_empty_sides();
    test_tab_search();
    test_model_labels();
    test_tab_labels();
    test_library_without_abstract_column();
    test_references_already_looked_up();
    std::cout << "All family tree tests passed\n";
    return 0;
}
