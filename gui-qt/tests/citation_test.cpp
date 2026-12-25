#include "citation.hpp"

#include <cassert>
#include <iostream>

namespace {

void test_bibtex_key_and_formats() {
    mouse::PaperDetails d;
    d.id = QStringLiteral("abcd1234ef567890");
    d.title = QStringLiteral("3D Seismic Migration & Inversion_Study");
    d.document_type = QStringLiteral("journal_article");
    d.authors = {
        {QStringLiteral("John"), QStringLiteral("Smith")},
        {QStringLiteral("Wei"), QStringLiteral("Chan")},
    };
    d.has_et_al = true;
    d.year = 2022;
    d.venue = QStringLiteral("Geophysics");
    d.volume = QStringLiteral("87");
    d.pages = QStringLiteral("S1-S12");
    d.publisher = QStringLiteral("SEG");
    d.doi = QStringLiteral("10.1190/geo2022-0001");

    assert(mouse::make_bibtex_key(d) == QStringLiteral("smith2022seismic"));

    const QString bib = mouse::format_citation(d, mouse::CitationFormat::BibTeX);
    assert(bib.startsWith(QStringLiteral("@article{smith2022seismic,")));
    assert(bib.contains(QStringLiteral("author = {Smith, John and Chan, Wei and others}")));
    assert(bib.contains(QStringLiteral("\\&")));
    assert(bib.contains(QStringLiteral("\\_")));
    assert(bib.contains(QStringLiteral("journal = {Geophysics}")));
    assert(bib.contains(QStringLiteral("year = 2022")));
    assert(bib.contains(QStringLiteral("volume = {87}")));
    assert(bib.contains(QStringLiteral("pages = {S1-S12}")));
    assert(bib.contains(QStringLiteral("doi = {10.1190/geo2022-0001}")));

    const QString apa = mouse::format_citation(d, mouse::CitationFormat::Apa);
    assert(apa.contains(QStringLiteral("Smith, J., Chan, W., et al.")));
    assert(apa.contains(QStringLiteral("(2022).")));
    assert(apa.contains(QStringLiteral("https://dx.doi.org/10.1190/geo2022-0001")));

    const QString apa_custom =
        mouse::format_citation(d, mouse::CitationFormat::Apa, QStringLiteral("doi.org"));
    assert(apa_custom.contains(QStringLiteral("https://doi.org/10.1190/geo2022-0001")));

    const QString ieee = mouse::format_citation(d, mouse::CitationFormat::Ieee);
    assert(ieee.contains(QStringLiteral("J. Smith, W. Chan et al.")));
    assert(ieee.contains(QStringLiteral("vol. 87")));
    assert(ieee.contains(QStringLiteral("pp. S1-S12")));
    assert(ieee.contains(QStringLiteral("doi: 10.1190/geo2022-0001")));
}

void test_inproceedings_and_arxiv() {
    mouse::PaperDetails d;
    d.id = QStringLiteral("1122334455667788");
    d.title = QStringLiteral("Attention Is All You Need");
    d.document_type = QStringLiteral("conference_proceedings");
    d.authors = {
        {QStringLiteral("Ashish"), QStringLiteral("Vaswani")},
        {QStringLiteral("Noam"), QStringLiteral("Shazeer")},
    };
    d.year = 2017;
    d.venue = QStringLiteral("NeurIPS");
    d.arxiv_id = QStringLiteral("1706.03762");

    assert(mouse::make_bibtex_key(d) == QStringLiteral("vaswani2017attention"));

    const QString bib = mouse::format_citation(d, mouse::CitationFormat::BibTeX);
    assert(bib.startsWith(QStringLiteral("@inproceedings{vaswani2017attention,")));
    assert(bib.contains(QStringLiteral("booktitle = {NeurIPS}")));
    assert(bib.contains(QStringLiteral("eprint = {1706.03762}")));
    assert(bib.contains(QStringLiteral("archivePrefix = {arXiv}")));

    const QString apa = mouse::format_citation(d, mouse::CitationFormat::Apa);
    assert(apa.contains(QStringLiteral("Vaswani, A., & Shazeer, N.")));
    assert(apa.contains(QStringLiteral("arXiv:1706.03762")));
}

}  // namespace

int main() {
    test_bibtex_key_and_formats();
    test_inproceedings_and_arxiv();
    std::cout << "All mouse_qt_citation_tests passed.\n";
    return 0;
}
