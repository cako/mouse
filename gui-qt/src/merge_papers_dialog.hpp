#pragma once

#include "paper.hpp"

#include <QDialog>
#include <QString>
#include <string>
#include <vector>

class QButtonGroup;
class QComboBox;
class QTableWidget;

namespace mouse {

/// Modal dialog for selecting the primary record and assigning file roles when merging papers.
class MergePapersDialog final : public QDialog {
    Q_OBJECT

public:
    struct Candidate {
        PaperDetails details;
        std::vector<PaperFile> files;
    };

    explicit MergePapersDialog(std::vector<Candidate> candidates, QWidget* parent = nullptr);
    ~MergePapersDialog() override = default;

    [[nodiscard]] QString primary_doc_id() const;
    [[nodiscard]] std::vector<std::string> secondary_doc_ids() const;
    [[nodiscard]] std::vector<MergeFileSpec> final_files() const;

private:
    struct FileRow {
        QString file_path;
        QComboBox* role_combo = nullptr;
    };

    void setup_ui();

    std::vector<Candidate> candidates_;
    QButtonGroup* primary_group_ = nullptr;
    QTableWidget* files_table_ = nullptr;
    std::vector<FileRow> file_rows_;
};

}  // namespace mouse
