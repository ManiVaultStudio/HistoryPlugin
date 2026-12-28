#include "HistoryExport.h"
#include "HistoryModel.h"

#include <QFileDialog>
#include <QMenu>
#include <QMessageBox>
#include <QSaveFile>
#include <QTextStream>
#include <QToolButton>
#include <QToolTip>

namespace history {
namespace {

// Model labels and annotations are plain text. Keep embedded Markdown, HTML
// and list markers from changing the structure of the exported document.
QString inlineText(const QString& text)
{
    const auto line = text.trimmed();
    QString result;
    result.reserve(line.size());
    bool digits = true;
    for (qsizetype i = 0; i < line.size(); ++i) {
        const auto c = line.at(i);
        if (c == '&')
            result += "&amp;";
        else if (c == '<')
            result += "&lt;";
        else if (c == '>')
            result += "&gt;";
        else if (c == '\n' || c == '\r' || c == QChar::LineSeparator || c == QChar::ParagraphSeparator)
            result += ' ';
        else {
            if (QStringLiteral("\\*_[]`|~").contains(c) ||
                (i == 0 && QStringLiteral("#-+=").contains(c)) ||
                (digits && i > 0 && (c == '.' || c == ')') && (i + 1 == line.size() || line.at(i + 1).isSpace())))
                result += '\\';
            result += c;
        }
        digits = digits && c.isDigit();
    }
    return result;
}

void writeAnnotation(QTextStream& out, QString note)
{
    out << "\n> **" << QObject::tr("Annotation") << "**\n>\n";
    const auto lines = note.replace("\r\n", "\n").replace('\r', '\n').split('\n');
    for (qsizetype i = 0; i < lines.size(); ++i) {
        out << '>';
        const auto& line = lines.at(i);
        if (!line.trimmed().isEmpty()) {
            out << ' ';
            for (const auto c : line) {
                if (!c.isSpace())
                    break;
                out << (c == '\t' ? "&nbsp;&nbsp;&nbsp;&nbsp;" : "&nbsp;");
            }
            out << inlineText(line);
            if (i + 1 < lines.size() && !lines.at(i + 1).trimmed().isEmpty())
                out << "  ";
        }
        out << '\n';
    }
}

void writeEntry(QTextStream& out, const QModelIndex& index, const Record& record)
{
    out << "### " << record.timestamp.time().toString("HH:mm:ss") << " · " << inlineText(index.data().toString()) << "\n\n";
    out << "**" << activityLabel(record.activity) << "**";
    if (record.bookmarked)
        out << " · **" << QObject::tr("Bookmarked") << "**";
    if (record.background)
        out << " · " << QObject::tr("Background update");
    const auto subtitle = index.data(HistoryModel::Subtitle).toString();
    if (!subtitle.isEmpty())
        out << "  \n" << inlineText(subtitle);
    out << '\n';

    if (!record.annotation.isEmpty())
        writeAnnotation(out, record.annotation);

    // Include all activity details, even for collapsed entries. The annotation
    // also has a child row for the dock and must only be written once.
    QStringList details;
    for (int i = 0; i < index.model()->rowCount(index); ++i) {
        const auto child = index.model()->index(i, 0, index);
        if (!child.data(HistoryModel::AnnotationRow).toBool())
            details << inlineText(child.data().toString());
    }

    // Shared selections already list each notified dataset. Multi-view
    // interactions already have a related-views detail in the history model.
    const auto labels = subtitle.split(" · ");
    if (record.views.size() == 1 && !labels.contains(record.views.first()))
        details << "**" + QObject::tr("View") + "** · " + inlineText(record.views.first());
    QStringList datasets;
    for (auto it = record.datasets.cbegin(); it != record.datasets.cend(); ++it)
        if (!record.selections.contains(it.key()) && !labels.contains(it.value()))
            datasets << inlineText(it.value());
    if (!datasets.isEmpty())
        details << "**" + QObject::tr("Datasets") + "** · " + datasets.join(", ");

    if (!details.isEmpty())
        out << "\n- " << details.join("\n- ") << '\n';
    out << '\n';
}

QByteArray markdown(const QAbstractItemModel& entries, const QString& scope, bool bookmarksOnly, const QDateTime& now)
{
    QString body;
    QTextStream out(&body);
    QDate day;
    int count = 0;
    for (int row = 0; row < entries.rowCount(); ++row) {
        const auto index = entries.index(row, 0);
        const auto record = index.data(HistoryModel::Entry).value<Record>();
        if (bookmarksOnly && !record.bookmarked)
            continue;

        if (day != record.timestamp.date()) {
            day = record.timestamp.date();
            out << "## " << day.toString(Qt::ISODate) << "\n\n";
        }
        writeEntry(out, index, record);
        ++count;
    }
    if (!count)
        return {};
    const auto total = count == 1 ? QObject::tr("1 entry") : QObject::tr("%1 entries").arg(count);
    const auto captured = now.toOffsetFromUtc(now.offsetFromUtc()).toString(Qt::ISODate);
    const auto header = "# " + QObject::tr("ManiVault exploration history") + "\n\n**" + scope + "** · " +
                        total + "  \n" + QObject::tr("Exported %1").arg(captured) + "\n\n";
    return (header + body).toUtf8();
}

void saveMarkdown(QToolButton* button, HistoryModel& history, const QAbstractItemModel& entries,
                  const QString& scope, bool bookmarksOnly)
{
    // Capture before the file dialog. Analyses and recording can continue
    // while the user is choosing a destination.
    const auto now = QDateTime::currentDateTime();
    const auto contents = markdown(entries, scope, bookmarksOnly, now);
    if (contents.isEmpty())
        return;

    auto* dialog = new QFileDialog(button, QObject::tr("Export history as Markdown"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAcceptMode(QFileDialog::AcceptSave);
    dialog->setNameFilter(QObject::tr("Markdown files (*.md)"));
    dialog->setDefaultSuffix("md");
    dialog->selectFile("ManiVault-history-" + now.toString("yyyy-MM-dd_HHmmss") + ".md");
    QObject::connect(&history, &HistoryModel::modelReset, dialog, &QDialog::reject);
    QObject::connect(dialog, &QFileDialog::fileSelected, button, [button, contents](const QString& path) {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size() || !file.commit()) {
            QMessageBox::warning(button, QObject::tr("Export history"),
                                 QObject::tr("Could not save the Markdown file.\n%1").arg(file.errorString()));
            return;
        }
        QToolTip::showText(button->mapToGlobal(QPoint(0, 0)), QObject::tr("Markdown file saved."), button);
    });
    dialog->open();
}

} // namespace

void installMarkdownExport(QToolButton* button, HistoryModel& history, const QAbstractItemModel& results)
{
    auto* menu = new QMenu(button);
    menu->setToolTipsVisible(true);
    menu->addSection(QObject::tr("Export as Markdown"));
    button->setMenu(menu);
    button->setPopupMode(QToolButton::InstantPopup);
    QObject::connect(menu, &QMenu::aboutToShow, &history, &HistoryModel::flush);
    QObject::connect(&history, &HistoryModel::modelReset, menu, &QMenu::close);

    const auto addScope = [menu, button, &history](const QString& label, const QString& tip,
                                                  const QAbstractItemModel& entries, bool bookmarksOnly = false) {
        auto* action = menu->addAction(label);
        action->setToolTip(tip);
        const auto updateCount = [action, label, &history, &entries, bookmarksOnly] {
            const int count = bookmarksOnly ? history.bookmarkCount() : entries.rowCount();
            action->setText(QObject::tr("%1 (%2)").arg(label).arg(count));
            action->setEnabled(count > 0);
        };
        QObject::connect(menu, &QMenu::aboutToShow, action, updateCount);
        const auto refresh = [menu, updateCount] {
            if (menu->isVisible())
                updateCount();
        };
        QObject::connect(&entries, &QAbstractItemModel::rowsInserted, action, refresh);
        QObject::connect(&entries, &QAbstractItemModel::rowsRemoved, action, refresh);
        if (bookmarksOnly)
            QObject::connect(&history, &QAbstractItemModel::dataChanged, action, refresh);
        QObject::connect(action, &QAction::triggered, button, [button, &history, &entries, label, bookmarksOnly] {
            saveMarkdown(button, history, entries, label, bookmarksOnly);
        });
    };
    addScope(QObject::tr("Current results"), QObject::tr("Entries matching the current search and filters."), results);
    addScope(QObject::tr("All bookmarks"), QObject::tr("All bookmarked entries, including hidden ones."), history, true);
    addScope(QObject::tr("Entire session"), QObject::tr("All retained entries, including background updates."), history);
}

} // namespace history
