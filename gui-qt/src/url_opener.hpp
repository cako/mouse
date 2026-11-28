#pragma once

#include <QObject>
#include <QString>

class QUrl;

namespace mouse {

class QuietUrlOpener final : public QObject {
    Q_OBJECT

public:
    static void install(QObject* parent);
    ~QuietUrlOpener() override;

public slots:
    void open_url(const QUrl& url);

private:
    explicit QuietUrlOpener(QString xdg_open_path, QObject* parent = nullptr);

    QString xdg_open_path_;
};

}  // namespace mouse
