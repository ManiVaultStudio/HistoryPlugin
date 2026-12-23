#pragma once

#include <QMap>
#include <QStandardItemModel>
#include <QTimer>

namespace history {

// Only display values enter the history. No dataset, plugin or action objects
// are retained after a notification.
class HistoryModel final : public QStandardItemModel
{
    Q_OBJECT

public:
    enum Role { Subtitle = Qt::UserRole + 1, Time, IconName, SearchText };
    static constexpr int maximumEntries = 5000;

    HistoryModel();
    bool isPaused() const { return _paused; }
    void setPaused(bool paused);
    void clearHistory();
    void addEvent(const QString& icon, const QString& title, const QString& subtitle,
                  const QStringList& details = {});
    void addChange(const QString& key, const QString& title, const QString& source,
                   const QString& before, const QString& after);
    void addSelection(const QString& datasetId, const QString& name, const QString& type, int count);
    void flush();

signals:
    void pausedChanged(bool paused);

private:
    void appendEntry(const QString& icon, const QString& title, const QString& subtitle,
                     const QStringList& details);

    bool _paused = false;
    QTimer _timer;
    QString _changeKey;
    QString _title;
    QString _source;
    QString _before;
    QString _after;
    QMap<QString, QString> _selections;
};

} // namespace history
