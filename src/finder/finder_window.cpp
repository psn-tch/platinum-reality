#include "finder_window.hpp"
#include "finder_preferences.hpp"
#include "balloon_help.hpp"
#include "view_options_dialog.hpp"
#include <QDirIterator>
#include <QFutureWatcher>
#include <sys/xattr.h>
#include "menu_shortcuts.hpp"
#include <QJsonArray>
#include <QMimeDatabase>
#include <QJsonDocument>
#include <QJsonObject>
#include "favorites.hpp"
#include <QStandardPaths>
#include <QLocale>
#include <QTimer>
#include <QPushButton>
#include <QTreeWidget>
#include <QThread>
#include <QDirIterator>
#include "clipboard_window.hpp"
#include <QClipboard>
#include <QGuiApplication>
#include "file_details.hpp"
#include "file_drag.hpp"
#include "platinum_style.hpp"
#include "list_view_parts.hpp"
#include "window_surface_id.hpp"
#include <QActionGroup>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QActionGroup>
#include <QApplication>
#include <QCache>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QDrag>
#include <QPointingDevice>
#include <QMouseEvent>
#include <QLineEdit>
#include <QSplitter>
#include <QListWidget>
#include <QToolButton>
#include <QProcess>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileIconProvider>
#include <QFormLayout>
#include <QFrame>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QStyledItemDelegate>
#include <QStyleOptionHeader>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include "file_labels.hpp"
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QPixmapCache>
#include <QProgressDialog>
#include <QScrollBar>
#include <QShortcut>
#include <QSet>
#include <QStorageInfo>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <algorithm>

namespace
{
QStyledItemDelegate *makeFolderIconDelegate(QListView *view);
}

FolderIcons::FolderIcons(QWidget *parent) : QListView(parent)
{
    m_spring.opened = [this](const QString &folder) { emit springOpen(folder); };
    setViewMode(QListView::IconMode);
    setIconSize({32, 32});
    setItemDelegate(makeFolderIconDelegate(this));
    setGridSize({96, 78});
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Free);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setSelectionRectVisible(true);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setSpacing(8);
}
namespace
{
class FolderIconDelegate final : public QStyledItemDelegate
{
  public:
    explicit FolderIconDelegate(QListView *view) : QStyledItemDelegate(view),m_view(view) {}
    QSize sizeHint(const QStyleOptionViewItem &option,const QModelIndex &index) const override
    {
        auto size=QStyledItemDelegate::sizeHint(option,index);
        // A button is taller and wider than its icon (paint()).
        if(m_view->property("platinumButtons").toBool() && m_view->viewMode()==QListView::IconMode)
            size+=QSize(12,12);
        return size;
    }
    void paint(QPainter *painter,const QStyleOptionViewItem &option,const QModelIndex &index) const override
    {
        auto styled=option;initStyleOption(&styled,index);
        const bool highlight=styled.state.testFlag(QStyle::State_Selected) && m_view->window()->isActiveWindow();
        styled.state &= ~(QStyle::State_Selected | QStyle::State_HasFocus);
        styled.backgroundBrush=Qt::white;
        if(highlight && !styled.icon.isNull())
            styled.icon=selectedFolderIcon(styled.icon,styled.decorationSize,m_view->devicePixelRatioF());
        auto *style=styled.widget ? styled.widget->style() : QApplication::style();
        // View ▸ as Buttons (9.2.2): the icon on a raised square button, its name below; one click opens it.
        if(m_view->property("platinumButtons").toBool() && m_view->viewMode()==QListView::IconMode){
            // The icon's place is the button's size, so the icon sits in it and the name clears it.
            styled.decorationSize+=QSize(12,10);
            styled.rect.adjust(0,2,0,0);
            const QRect button=style->subElementRect(QStyle::SE_ItemViewItemDecoration,&styled,styled.widget);
            painter->save();
            painter->fillRect(button,highlight ? QColor("#7a7aa6") : QColor("#dddddd"));
            painter->setPen(Qt::black);painter->drawRect(button.adjusted(0,0,-1,-1));
            painter->setPen(highlight ? QColor("#555577") : QColor(Qt::white));
            painter->drawLine(button.left()+1,button.top()+1,button.right()-2,button.top()+1);
            painter->drawLine(button.left()+1,button.top()+1,button.left()+1,button.bottom()-2);
            painter->setPen(highlight ? QColor("#aaaacc") : QColor("#888888"));
            painter->drawLine(button.left()+2,button.bottom()-1,button.right()-1,button.bottom()-1);
            painter->drawLine(button.right()-1,button.top()+2,button.right()-1,button.bottom()-1);
            painter->restore();
            styled.backgroundBrush=Qt::NoBrush;
        }
        style->drawControl(QStyle::CE_ItemViewItem,&styled,painter,styled.widget);
        if(highlight && !styled.text.isEmpty()){
            const int margin=style->pixelMetric(QStyle::PM_FocusFrameHMargin,&styled,styled.widget)+1;
            const auto area=style->subElementRect(QStyle::SE_ItemViewItemText,&styled,styled.widget)
                .adjusted(margin,0,-margin,0);
            const auto text=styled.fontMetrics.elidedText(styled.text,styled.textElideMode,qMax(0,area.width()));
            const auto label=style->itemTextRect(styled.fontMetrics,area,
                styled.displayAlignment | Qt::TextSingleLine,true,text).adjusted(-1,0,1,0).intersected(option.rect);
            painter->save();painter->setCompositionMode(QPainter::CompositionMode_Difference);
            painter->fillRect(label,Qt::white);painter->restore();
        }
    }
  private:
    QListView *m_view;
};
QStyledItemDelegate *makeFolderIconDelegate(QListView *view)
{
    return new FolderIconDelegate(view);
}
// A finger held still for 0.6 s on a folder view opens its menu, as a right click does: the
// handheld's touchscreen has no right button (Lily Hewitt, 2026-10-29). Touch arrives here as Qt's
// synthesized mouse events from a touchscreen device; moving more than a few pixels cancels.
class LongPressMenu final : public QObject
{
  public:
    explicit LongPressMenu(QAbstractItemView *view) : QObject(view), m_view(view)
    {
        m_timer.setSingleShot(true);
        m_timer.setInterval(600);
        connect(&m_timer, &QTimer::timeout, this, [this] {
            m_fired = true;
            emit m_view->customContextMenuRequested(m_at);
        });
        view->viewport()->installEventFilter(this);
    }

  protected:
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseMove &&
            event->type() != QEvent::MouseButtonRelease)
            return false;
        auto *mouse = static_cast<QMouseEvent *>(event);
        const bool finger = mouse->pointingDevice() &&
                            mouse->pointingDevice()->type() == QInputDevice::DeviceType::TouchScreen;
        if (event->type() == QEvent::MouseButtonPress)
        {
            m_fired = false;
            if (finger && mouse->button() == Qt::LeftButton)
            {
                m_at = mouse->position().toPoint();
                m_timer.start();
            }
            return false;
        }
        if (event->type() == QEvent::MouseMove)
        {
            if (m_timer.isActive() && (mouse->position().toPoint() - m_at).manhattanLength() > 12)
                m_timer.stop();
            return m_fired; // The menu is open: no drag or rubber band from the same finger.
        }
        m_timer.stop();
        const bool fired = m_fired;
        m_fired = false;
        return fired; // The finger that opened the menu does not also click.
    }

  private:
    QAbstractItemView *m_view;
    QTimer m_timer;
    QPoint m_at;
    bool m_fired = false;
};

// Labelled items (Label menu, FileLabels): the icon tinted with the label's colour, as Mac OS 9
// draws it, and in the list the name in that colour. Labels are read when first shown.
class LabelledFileModel final : public QFileSystemModel
{
  public:
    // Columns after QFileSystemModel's Name, Size, Kind and Date Modified, as 9.2.2's View Options can show.
    enum Column
    {
        createdColumn = 4,
        labelColumn,
        commentsColumn,
        versionColumn
    };
    LabelledFileModel(QString profile, QObject *parent) : QFileSystemModel(parent), m_profile(std::move(profile))
    {
        connect(this, &QFileSystemModel::directoryLoaded, this, [this] { m_labels.clear(); m_icons.clear(); });
    }
    int columnCount(const QModelIndex &parent = {}) const override
    {
        const int base = QFileSystemModel::columnCount(parent);
        return base > 0 ? base + 4 : base;
    }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        static const QStringList names{"Name", "Size", "Kind", "Date Modified", "Date Created", "Label", "Comments", "Version"};
        if (orientation == Qt::Horizontal && role == Qt::DisplayRole && section >= 0 && section < names.size())
            return names.at(section);
        return QFileSystemModel::headerData(section, orientation, role);
    }
    void sort(int column, Qt::SortOrder order) override
    {
        // QFileSystemModel sorts its own four columns; the rest go by name.
        QFileSystemModel::sort(column < createdColumn ? column : 0, order);
    }
    void setRelativeDates(bool on)
    {
        if (on != m_relative)
            m_relative = on, refreshColumns();
    }
    void setFolderSizes(bool on)
    {
        if (on != m_folderSizes)
            m_folderSizes = on, m_sizes.clear(), refreshColumns();
    }
    void setLabelNames(const QStringList &names)
    {
        if (names != m_labelNames)
            m_labelNames = names, refreshColumns();
    }
    // "Today, 3:42 PM", as 9.2.2's relative dates; other days as the locale writes them.
    QString when(const QDateTime &time) const
    {
        if (!time.isValid())
            return "--";
        const auto day = time.date(), today = QDate::currentDate();
        const auto clock = QLocale().toString(time.time(), QLocale::ShortFormat);
        if (m_relative && day == today)
            return "Today, " + clock;
        if (m_relative && day == today.addDays(-1))
            return "Yesterday, " + clock;
        return QLocale().toString(time, QLocale::ShortFormat);
    }
    int labelOf(const QString &path) const
    {
        if (const auto *known = m_labels.object(path))
            return *known;
        const auto label = FileLabels::label(path, m_profile);
        m_labels.insert(path, new int(label));
        return label;
    }
    void forget(const QString &path)
    {
        m_labels.remove(path);
        m_icons.remove(path);
        const auto at = index(path);
        if (at.isValid())
            emit dataChanged(at, at.siblingAtColumn(columnCount(at.parent()) - 1));
    }
    QVariant data(const QModelIndex &at, int role) const override
    {
        if (at.isValid() && (role == Qt::DisplayRole || role == Qt::EditRole))
        {
            const auto info = fileInfo(at);
            switch (at.column())
            {
            case 1:
                if (m_folderSizes && info.isDir() && !info.isSymLink())
                    return folderSize(info.absoluteFilePath());
                break;
            case 3:
                return when(info.lastModified());
            case createdColumn:
                return when(info.birthTime());
            case labelColumn:
            {
                const auto label = labelOf(info.absoluteFilePath());
                return label ? m_labelNames.value(label - 1, FileLabels::name(label)) : QString("-");
            }
            case commentsColumn:
                return comment(info.absoluteFilePath());
            case versionColumn:
                return QString("-");
            default:
                break;
            }
        }
        if (at.column() >= createdColumn)
            return role == Qt::TextAlignmentRole ? QVariant(Qt::AlignLeft | Qt::AlignVCenter) : QVariant();
        if (at.column() == 0 && (role == Qt::DecorationRole || role == Qt::ForegroundRole))
            if (const auto label = labelOf(filePath(at)); label)
            {
                if (role == Qt::ForegroundRole)
                    return QColor(FileLabels::color(label));
                const auto path = filePath(at);
                if (const auto *cached = m_icons.object(path))
                    return *cached;
                const auto icon = tinted(QFileSystemModel::data(at, role).value<QIcon>(), QColor(FileLabels::color(label)));
                m_icons.insert(path, new QIcon(icon));
                return icon;
            }
        return QFileSystemModel::data(at, role);
    }
    // A file's comment, as Get Info keeps it (the freedesktop user.xdg.comment attribute).
    static QString comment(const QString &path)
    {
        char value[1024];
        const auto length = getxattr(QFile::encodeName(path).constData(), "user.xdg.comment", value, sizeof value);
        return length > 0 ? QString::fromUtf8(value, int(length)).simplified() : QString();
    }
    // View Options ▸ Calculate folder sizes: counted once in the background (at most 100,000 files).
    QVariant folderSize(const QString &path) const
    {
        if (const auto known = m_sizes.constFind(path); known != m_sizes.cend())
            return known.value() < 0 ? QString("--") : QLocale().formattedDataSize(known.value(), 1, QLocale::DataSizeTraditionalFormat);
        if (!m_measuring.contains(path))
        {
            m_measuring.insert(path);
            auto *watcher = new QFutureWatcher<qint64>(const_cast<LabelledFileModel *>(this));
            connect(watcher, &QFutureWatcher<qint64>::finished, this, [this, watcher, path]
            {
                watcher->deleteLater();
                m_measuring.remove(path);
                if (!m_folderSizes)
                    return;
                m_sizes.insert(path, watcher->result());
                const auto at = index(path, 1);
                if (at.isValid())
                    emit const_cast<LabelledFileModel *>(this)->dataChanged(at, at);
            });
            watcher->setFuture(QtConcurrent::run([path]
            {
                qint64 total = 0;
                int count = 0;
                QDirIterator files(path, QDir::Files | QDir::Hidden | QDir::System | QDir::NoSymLinks,
                                   QDirIterator::Subdirectories);
                while (files.hasNext())
                {
                    if (++count > 100000)
                        return qint64(-1);
                    total += files.nextFileInfo().size();
                }
                return total;
            }));
        }
        return QString("…");
    }
    void refreshColumns()
    {
        const auto top = index(rootPath());
        if (rowCount(top) > 0)
            emit dataChanged(index(0, 0, top), index(rowCount(top) - 1, columnCount(top) - 1, top));
    }
    static QIcon tinted(const QIcon &icon, const QColor &color)
    {
        QIcon result;
        for (const int size : {16, 32, 64, 128})
        {
            auto image = icon.pixmap(size, size).toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
            if (image.isNull())
                continue;
            const auto original = image;
            QPainter painter(&image);
            // Darken the drawing by the colour, then keep only the drawing's own shape.
            painter.setCompositionMode(QPainter::CompositionMode_Multiply);
            painter.fillRect(image.rect(), color);
            painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
            painter.drawImage(0, 0, original);
            painter.end();
            result.addPixmap(QPixmap::fromImage(image));
        }
        return result.isNull() ? icon : result;
    }

  private:
    QString m_profile;
    bool m_relative = true, m_folderSizes = false;
    QStringList m_labelNames;
    mutable QHash<QString, qint64> m_sizes;
    mutable QSet<QString> m_measuring;
    mutable QCache<QString, int> m_labels{4096};
    // Four pixmaps per tinted icon, up to about 11 MiB of pixel data per model.
    mutable QCache<QString, QIcon> m_icons{128};
};

QPointer<QDrag> activeFileDrag;
void startFileDrag(QAbstractItemView *view, const QModelIndexList &indexes)
{
    auto *model = qobject_cast<QFileSystemModel *>(view->model());
    if (!model)
        return;
    QList<QUrl> urls;
    QSet<QString> seen;
    for (const auto &index : indexes)
    {
        const auto path = model->filePath(index.siblingAtColumn(0));
        if (!seen.contains(path))
        {
            seen.insert(path);
            urls.push_back(QUrl::fromLocalFile(path));
        }
    }
    if (urls.isEmpty() || urls.size() > 128)
        return;
    auto *mime = new QMimeData;
    mime->setUrls(urls);
    const auto token = QUuid::createUuid().toString(QUuid::WithoutBraces);
    mime->setData(finderDragMime, token.toUtf8());
    mime->setData(finderFileUrlsMime, mime->data("text/uri-list"));
    QPointer<QDrag> drag = new QDrag(view);
    drag->setProperty("frankensteinFileDragToken", token);
    activeFileDrag = drag;
    drag->setMimeData(mime);
    QPixmap preview(160, 40);
    preview.fill(Qt::transparent);
    QPainter painter(&preview);
    painter.setPen(Qt::black);
    painter.setBrush(QColor(238, 238, 238, 230));
    painter.drawRect(0, 0, 159, 39);
    painter.drawPixmap(4, 4, model->fileIcon(indexes.first()).pixmap(32, 32));
    const auto label = urls.size() == 1 ? QFileInfo(urls.first().toLocalFile()).fileName()
                                        : QString("%1 items").arg(urls.size());
    painter.drawText(QRect(42, 4, 113, 32), Qt::AlignVCenter,
                     painter.fontMetrics().elidedText(label, Qt::ElideRight, 113));
    painter.end();
    drag->setPixmap(preview);
    drag->setHotSpot({12, 12});
    // The destination performs the move. Never delete originals based on the
    // protocol result: the asynchronous file job can still fail or collide.
    drag->exec(Qt::CopyAction | Qt::MoveAction, Qt::MoveAction);
    if (activeFileDrag == drag)
        activeFileDrag.clear();
    if (drag)
        drag->deleteLater();
}
Qt::DropAction fileDropAction(const QDropEvent *event)
{
    const bool copy = event->modifiers().testFlag(Qt::AltModifier) ||
                      event->modifiers().testFlag(Qt::ControlModifier) ||
                      !event->mimeData()->hasFormat(finderDragMime);
    if (copy && event->possibleActions().testFlag(Qt::CopyAction))
        return Qt::CopyAction;
    if (!copy && event->possibleActions().testFlag(Qt::MoveAction))
        return Qt::MoveAction;
    return event->possibleActions().testFlag(Qt::CopyAction) ? Qt::CopyAction : Qt::IgnoreAction;
}
void acceptFileDrag(QDropEvent *event)
{
    const auto action = fileDropAction(event);
    if (action != Qt::IgnoreAction && event->mimeData()->hasUrls())
    {
        event->setDropAction(action);
        event->accept();
    }
    else
        event->ignore();
}
QString dropDirectory(QAbstractItemView *view, QPoint point)
{
    auto *model = qobject_cast<QFileSystemModel *>(view->model());
    const auto index = view->indexAt(point).siblingAtColumn(0);
    return index.isValid() && model->isDir(index) ? model->filePath(index)
                                                  : model->filePath(view->rootIndex());
}
} // namespace
bool FinderWindow::finishFileDrag(const QString &token)
{
    if (token.isEmpty() || token.size() > 64 || !activeFileDrag ||
        activeFileDrag->property("frankensteinFileDragToken").toString() != token)
        return false;
    // The desktop has already decoded the URLs. Older data-device protocols
    // may not notify the source that another process finished its drop. Cancel
    // only this matching transport loop; the destination owns the file job.
    QDrag::cancel();
    return true;
}
void FolderIcons::startDrag(Qt::DropActions)
{
    startFileDrag(this, selectedIndexes());
}
void FolderIcons::dragEnterEvent(QDragEnterEvent *e)
{
    acceptFileDrag(e);
}
SpringLoading::SpringLoading(QAbstractItemView *view) : m_view(view)
{
    m_timer.setSingleShot(true);
    m_timer.setInterval(delay);
    QObject::connect(&m_timer, &QTimer::timeout, view, [this]
    {
        auto *model = qobject_cast<QFileSystemModel *>(m_view->model());
        if (!m_target.isValid() || !model || !model->isDir(m_target))
            return;
        const auto path = model->filePath(m_target);
        m_target = QPersistentModelIndex();
        if (opened)
            opened(path);
    });
}
void SpringLoading::hover(QPoint at)
{
    auto *model = qobject_cast<QFileSystemModel *>(m_view->model());
    const auto index = m_view->indexAt(at).siblingAtColumn(0);
    // A folder being dragged does not open under itself.
    const bool dragged = m_view->selectionModel() && m_view->selectionModel()->isSelected(index) && activeFileDrag;
    if (!index.isValid() || !model || !model->isDir(index) || dragged)
    {
        cancel();
        return;
    }
    if (!enabled)
    {
        cancel();
        return;
    }
    if (QPersistentModelIndex(index) == m_target && m_timer.isActive())
        return;
    m_timer.setInterval(delay);
    m_target = index;
    m_timer.start();
}
void SpringLoading::cancel()
{
    m_timer.stop();
    m_target = QPersistentModelIndex();
}
void FolderIcons::dragMoveEvent(QDragMoveEvent *e)
{
    acceptFileDrag(e);
    if (e->isAccepted())
        m_spring.hover(e->position().toPoint());
    else
        m_spring.cancel();
}
void FolderIcons::dragLeaveEvent(QDragLeaveEvent *e)
{
    m_spring.cancel();
    QListView::dragLeaveEvent(e);
}
void FolderIcons::dropEvent(QDropEvent *e)
{
    m_spring.cancel();
    auto *model = qobject_cast<QFileSystemModel *>(this->model());
    const auto target = indexAt(e->position().toPoint());
    const bool folder = target.isValid() && model->isDir(target);
    if (e->source() == this && !folder &&
        !(e->modifiers() & (Qt::AltModifier | Qt::ControlModifier)))
    {
        QPoint position = e->position().toPoint() +
                          QPoint(horizontalScrollBar()->value(), verticalScrollBar()->value());
        for (const auto &index : selectedIndexes())
        {
            if (index.column() != 0)
                continue;
            setPositionForIndex(position, index);
            position += QPoint(15, 15);
        }
        emit placementChanged();
        e->setDropAction(Qt::MoveAction);
        e->accept();
        return;
    }
    const auto paths = fileDragPaths(e->mimeData());
    if (paths.isEmpty())
    {
        e->ignore();
        return;
    }
    acceptFileDrag(e);
    if (e->isAccepted())
        emit filesDropped(paths, dropDirectory(this, e->position().toPoint()),
                          e->dropAction() == Qt::CopyAction);
}
FolderList::FolderList(QWidget *parent) : QTreeView(parent)
{
    setHeader(new FolderColumnHeader(this));
    m_spring.opened = [this](const QString &folder) { emit springOpen(folder); };
    setDragEnabled(true);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setDefaultDropAction(Qt::MoveAction);
    setIconSize({16,16});
    setUniformRowHeights(true);
    setItemDelegate(new FolderListDelegate(this));
    header()->setFixedHeight(qMax(21, fontMetrics().height()+4));
    connect(header(), &QHeaderView::sortIndicatorChanged, viewport(), qOverload<>(&QWidget::update));
}
void FolderList::drawBranches(QPainter *painter, const QRect &rect, const QModelIndex &index) const
{
    const QColor field(header()->sortIndicatorSection()==0 ? "#dddddd" : "#eeeeee");
    painter->fillRect(rect, field);
    QTreeView::drawBranches(painter, rect, index);
    painter->save();
    if (model() && (model()->hasChildren(index) || model()->canFetchMore(index)) &&
        (rootIsDecorated() || index.parent()!=rootIndex()) && rect.width()>=indentation())
    {
        // Measured blue triangles, including their one-pixel gray shadows.
        // Keep Qt's branch hit testing, indentation and expansion logic.
        painter->fillRect(rect.right()-indentation()+1,rect.top(),indentation(),rect.height()-1,field);
        const bool expanded=isExpanded(index);
        const QPoint origin(rect.right()-indentation()/2-(expanded ? 5 : 1),
                            rect.center().y()-(expanded ? 2 : 6));
        static constexpr const char *closedRows[]={"K......","KK.....","KLK....","KLMK...",
            "KLMMK..","KLMMDK.","KLMDKSs","KLDKSs.","KMKSs..","KKSs...","KSs....",".s....."};
        static constexpr const char *expandedRows[]={"KKKKKKKKKKK.",".KLLLLLLMKSs",
            "..KMMMMDKSs.","...KMMDKSs..","....KDKSs...",".....KSs....","......s....."};
        const auto rows=expanded ? expandedRows : closedRows;
        for (int y=0;y<(expanded ? 7 : 12);++y)for (int x=0;x<(expanded ? 12 : 7);++x)
        {
            QColor color;
            switch(rows[y][x]){
            case 'K':color=Qt::black;break;
            case 'L':color=QColor("#ccccff");break;
            case 'M':color=QColor("#9999ff");break;
            case 'D':color=QColor("#6666cc");break;
            case 'S':color=QColor("#888888");break;
            case 's':color=QColor("#bbbbbb");break;
            default:continue;
            }
            painter->fillRect(origin.x()+x,origin.y()+y,1,1,color);
        }
    }
    painter->fillRect(rect.left(), rect.bottom(), rect.width(), 1, Qt::white);
    painter->restore();
}
void FolderList::startDrag(Qt::DropActions)
{
    startFileDrag(this, selectedIndexes());
}
void FolderList::dragEnterEvent(QDragEnterEvent *e)
{
    acceptFileDrag(e);
}
void FolderList::dragMoveEvent(QDragMoveEvent *e)
{
    acceptFileDrag(e);
    if (e->isAccepted())
        m_spring.hover(e->position().toPoint());
    else
        m_spring.cancel();
}
void FolderList::dragLeaveEvent(QDragLeaveEvent *e)
{
    m_spring.cancel();
    QTreeView::dragLeaveEvent(e);
}
void FolderList::dropEvent(QDropEvent *e)
{
    m_spring.cancel();
    const auto paths = fileDragPaths(e->mimeData());
    if (paths.isEmpty())
    {
        e->ignore();
        return;
    }
    acceptFileDrag(e);
    if (e->isAccepted())
        emit filesDropped(paths, dropDirectory(this, e->position().toPoint()),
                          e->dropAction() == Qt::CopyAction);
}
FinderWindow::FinderWindow(QString root, QString profile, QString directory, QWidget *parent)
    : QMainWindow(parent), m_root(std::move(root)), m_profile(std::move(profile)),
      m_directory(QDir::cleanPath(std::move(directory))),
      m_operations(m_root, FinderPlaces::trashFor(m_profile), FinderPlaces::volumes), m_model(new LabelledFileModel(m_profile, this)),
      m_icons(new FolderIcons), m_list(new FolderList), m_views(new QStackedWidget)
{
    setAttribute(Qt::WA_DeleteOnClose);
    updateTitle();
    setObjectName("finderWindow");
    QDir().mkpath(m_profile);
    m_settings = std::make_unique<QSettings>(m_profile + "/finder.ini", QSettings::IniFormat);
    m_stateKey = QString::fromLatin1(
        QCryptographicHash::hash(m_directory.toUtf8(), QCryptographicHash::Sha256).toHex());
    m_settings->beginGroup(m_stateKey);
    resize(640, 430);
    restoreGeometry(m_settings->value("geometry").toByteArray());
    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    // Navigation, as in Dolphin: Back, Forward, Enclosing Folder and the folder's path (type a path
    // and press Return to go there). Then Mac OS 9's folder window header, "19 items, 47.32 GB
    // available", centred (docs/historical-fidelity-review.md F05).
    auto *navigation = new QHBoxLayout;
    navigation->setContentsMargins(4, 3, 4, 3);
    navigation->setSpacing(3);
    const auto arrowButton = [&](Qt::ArrowType arrow, const char *name, const QString &tip)
    {
        auto *button = new QToolButton;
        button->setArrowType(arrow);
        button->setObjectName(name);
        button->setToolTip(tip);
        button->setAutoRaise(false);
        navigation->addWidget(button);
        return button;
    };
    m_backButton = arrowButton(Qt::LeftArrow, "backButton", "Back");
    m_forwardButton = arrowButton(Qt::RightArrow, "forwardButton", "Forward");
    m_upButton = arrowButton(Qt::UpArrow, "upButton", "Enclosing Folder");
    m_path = new QLineEdit;
    m_path->setObjectName("pathField");
    navigation->addWidget(m_path, 1);
    layout->addLayout(navigation);
    m_header = new FolderHeader(this);
    layout->addWidget(m_header);
    updateHeader();
    installPlatinumIcons(m_model);
    m_model->setReadOnly(true);
    m_model->setFilter(QSettings(m_profile + "/finder.ini", QSettings::IniFormat).value("showHiddenFiles", false).toBool()
                           ? QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden
                           : QDir::AllEntries | QDir::NoDotAndDotDot);
    m_model->setRootPath(m_directory);
    m_icons->setObjectName("iconView");
    m_list->setObjectName("listView");
    // A 9.2.2 Finder window always shows both scroll bars, idle when there is nothing to scroll.
    for (QAbstractScrollArea *view : {static_cast<QAbstractScrollArea *>(m_icons), static_cast<QAbstractScrollArea *>(m_list)})
    {
        view->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    }
    m_icons->setModel(m_model);
    m_list->setModel(m_model);
    const auto rootIndex = m_model->index(m_directory);
    m_icons->setRootIndex(rootIndex);
    m_list->setRootIndex(rootIndex);
    const auto updateCount = [this] { updateHeader(); };
    connect(m_model, &QFileSystemModel::rowsInserted, this, updateCount);
    connect(m_model, &QFileSystemModel::rowsRemoved, this, updateCount);
    connect(m_model, &QFileSystemModel::modelReset, this, updateCount);
    connect(m_model, &QFileSystemModel::directoryLoaded, this,
            [this, updateCount](const QString &path)
            {
                if (path == m_directory)
                    updateCount();
            });
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_list->setSortingEnabled(true);
    m_list->sortByColumn(0, Qt::AscendingOrder);
    m_list->setColumnWidth(0, 214);
    // Name, Date Modified, then the remaining modern filesystem metadata.
    m_list->header()->moveSection(m_list->header()->visualIndex(3), 1);
    m_list->header()->moveSection(m_list->header()->visualIndex(LabelledFileModel::createdColumn), 2);
    m_views->addWidget(m_icons);
    m_views->addWidget(m_list);
    // Places, as in Dolphin's sidebar: the home disk and its standard folders, drives, Trash.
    m_places = new QListWidget;
    m_places->setObjectName("placesList");
    m_places->setIconSize(QSize(16, 16));
    m_places->setMinimumWidth(110);
    m_places->setFrameShape(QFrame::NoFrame);
    connect(m_places, &QListWidget::itemClicked, this, [this](QListWidgetItem *item)
            { navigate(item->data(Qt::UserRole).toString()); });
    auto *split = new QSplitter;
    split->setObjectName("placesSplitter");
    split->addWidget(m_places);
    split->addWidget(m_views);
    split->setStretchFactor(1, 1);
    split->setSizes({140, 500});
    split->setChildrenCollapsible(false);
    layout->addWidget(split, 1); // The folder takes the height, not the header.
    updatePlaces();
    connect(m_backButton, &QToolButton::clicked, this, [this] {
        if (!m_back.isEmpty()) { m_forward.prepend(m_directory); navigate(m_back.takeLast(), false); }
    });
    connect(m_forwardButton, &QToolButton::clicked, this, [this] {
        if (!m_forward.isEmpty()) { m_back.append(m_directory); navigate(m_forward.takeFirst(), false); }
    });
    connect(m_upButton, &QToolButton::clicked, this, [this] { navigate(QFileInfo(m_directory).absolutePath()); });
    connect(m_path, &QLineEdit::returnPressed, this, [this] {
        auto path = m_path->text().trimmed();
        if (path == "~" || path.startsWith("~/"))
            path = QDir::homePath() + path.mid(1);
        if (!navigate(QDir(m_directory).absoluteFilePath(path)))
            m_path->setText(QDir::toNativeSeparators(m_directory));
    });
    setCentralWidget(content);
    m_preferences = new FinderPreferences(m_profile, this);
    setView(m_settings->value("view", m_settings->value("list", false).toBool() ? "list" : "icon").toString());
    m_path->setText(QDir::toNativeSeparators(m_directory));
    m_backButton->setEnabled(false);
    m_forwardButton->setEnabled(false);
    m_upButton->setEnabled(m_directory != "/" && m_operations.readableDirectory(QFileInfo(m_directory).absolutePath()));
    new LongPressMenu(m_icons);
    new LongPressMenu(m_list);
    connect(m_icons, &QListView::doubleClicked, this, &FinderWindow::openIndex);
    // A button opens with one click.
    connect(m_icons, &QListView::clicked, this, [this](const QModelIndex &index)
            { if (m_viewKind == "button" && !(QGuiApplication::keyboardModifiers() & (Qt::ShiftModifier | Qt::ControlModifier))) openIndex(index); });
    connect(m_list, &QTreeView::doubleClicked, this, &FinderWindow::openIndex);
    connect(m_model, &QFileSystemModel::directoryLoaded, this,
            [this](const QString &path)
            {
                if (path == m_directory)
                {
                    m_directoryReady = true;
                    restorePositions();
                }
            });
    connect(m_icons, &FolderIcons::placementChanged, this, &FinderWindow::saveState);
    const auto receiveFiles = [this](QStringList paths, QString destination, bool copy)
    {
        if (paths.isEmpty())
            return;
        // To another disk a plain drag copies (the flash drive keeps its files), as in Mac OS.
        copy = copy || !FileOperations::sameVolume(paths, destination);
        const auto ops = m_operations;
        auto bytes = copy ? std::make_shared<CopyProgress>() : std::shared_ptr<CopyProgress>();
        auto cancel = std::make_shared<std::atomic_bool>(false);
        perform(copy ? "Copying…" : "Moving…",
                [ops, paths, destination, copy, bytes, cancel]
                {
                    if (bytes)
                        bytes->total.store(FileOperations::measure(paths));
                    FileResult result{true, {}, {}};
                    int completed = 0;
                    for (const auto &path : paths)
                    {
                        result = copy ? ops.copy(path, destination, cancel, bytes) : ops.move(path, destination);
                        if (!result.ok)
                        {
                            result.error = QString("%1 of %2 items completed.\n\n")
                                               .arg(completed)
                                               .arg(paths.size()) +
                                           result.error;
                            break;
                        }
                        ++completed;
                    }
                    return result;
                }, bytes, cancel);
    };
    m_receiveFiles = receiveFiles;
    connect(m_icons, &FolderIcons::filesDropped, this, receiveFiles);
    connect(m_list, &FolderList::filesDropped, this, receiveFiles);
    // A spring-loaded folder opens in this window, as a click on it does.
    const auto spring = [this](const QString &folder)
    {
        if (m_operations.readableDirectory(folder))
            navigate(folder);
    };
    connect(m_icons, &FolderIcons::springOpen, this, spring);
    connect(m_list, &FolderList::springOpen, this, spring);
    // Paste follows the clipboard (files copied here, in another Finder or another file manager).
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, &FinderWindow::updateActions);
    auto action = [this](QMenu *menu, QString text, QString name, QKeySequence shortcut, auto fn)
    {
        auto *a = menu->addAction(text);
        a->setObjectName(name);
        setClassicShortcuts(a, shortcut);
        connect(a, &QAction::triggered, this, fn);
        return a;
    };
    auto *file = menuBar()->addMenu("File");
    action(file, "New Folder", "newFolder", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_N),
           [this]
           {
               bool ok = false;
               auto name = QInputDialog::getText(this, "New Folder", "Name:", QLineEdit::Normal,
                                                 "untitled folder", &ok);
               if (ok)
               {
                   auto ops = m_operations;
                   auto dir = m_directory;
                   perform("Creating folder…",
                           [ops, dir, name] { return ops.createFolder(dir, name); });
               }
           });
    auto *openAction = action(file, "Open", "open", QKeySequence(Qt::CTRL | Qt::Key_O),
           [this]
           {
               const auto paths = selectedPaths();
               for (const auto &p : paths)
                   if (paths.size() == 1 || !QFileInfo(p).isDir())
                       openIndex(m_model->index(p));
           });
    openAction->setShortcuts(openAction->shortcuts() << QKeySequence(Qt::Key_Return) << QKeySequence(Qt::Key_Enter)
                                         << QKeySequence(Qt::CTRL | Qt::Key_Down));
    action(file, "Close Window", "closeWindow", QKeySequence(Qt::CTRL | Qt::Key_W),
           [this] { close(); });
    action(file, "Open With…", "openWith", {},
           [this]
           {
               const auto paths = selectedPaths();
               if (paths.size() == 1 && m_operations.readableFile(paths.first()))
                   emit openDocument(paths.first(), true);
           });
    file->addSeparator();
    // Get Info ▸, as 9.2.2's: General Information (its Info window); no file sharing or application memory here.
    auto *info = file->addMenu("Get Info");
    info->setObjectName("getInfoSubmenu");
    info->menuAction()->setObjectName("getInfoMenu");
    action(
        info, "General Information", "getInfo", QKeySequence(Qt::CTRL | Qt::Key_I),
        [this]
        {
            const auto paths = selectedPaths();
            if (paths.size() == 1)
                showInfo(paths.first());
        });
    action(info, "Sharing…", "sharing", {}, [] {})->setEnabled(false);
    action(info, "Memory", "memory", {}, [] {})->setEnabled(false);
    // Label ▸ None and the seven colours, each with its swatch (Mac OS 9's File ▸ Label).
    auto *labels = file->addMenu("Label");
    labels->setObjectName("labelMenu");
    labels->menuAction()->setObjectName("label");
    const auto addLabel = [this, labels](int number, const QString &name)
    {
        auto *a = labels->addAction(name);
        a->setObjectName("label" + QString::number(number));
        a->setCheckable(true);
        if (number)
        {
            QPixmap swatch(12, 12);
            swatch.fill(QColor(FileLabels::color(number)));
            QPainter frame(&swatch);
            frame.setPen(Qt::black);
            frame.drawRect(0, 0, 11, 11);
            frame.end();
            a->setIcon(QIcon(swatch));
        }
        connect(a, &QAction::triggered, this, [this, number] { setLabel(number); });
    };
    addLabel(0, "None");
    labels->addSeparator();
    for (const auto &label : FileLabels::labels())
        addLabel(label.index, label.name);
    // The current label is ticked when every selected item has it.
    connect(labels, &QMenu::aboutToShow, this, [this, labels]
    {
        const auto paths = selectedPaths();
        int shared = -1;
        for (const auto &path : paths)
        {
            const auto label = static_cast<LabelledFileModel *>(m_model)->labelOf(path);
            shared = shared == -1 || shared == label ? label : -2;
        }
        for (int n = 0; n <= 7; ++n)
            if (auto *a = labels->findChild<QAction *>("label" + QString::number(n)))
                a->setChecked(n == shared);
    });
    action(file, "Duplicate", "duplicate", QKeySequence(Qt::CTRL | Qt::Key_D),
           [this]
           {
               auto p = selectedPaths();
               if (p.size() == 1)
               {
                   auto ops = m_operations;
                   perform("Duplicating…", [ops, path = p.first()] { return ops.duplicate(path); });
               }
           });
    action(file, "Make Alias", "makeAlias", QKeySequence(Qt::CTRL | Qt::Key_M),
           [this]
           {
               const auto p = selectedPaths();
               if (p.isEmpty())
                   return;
               auto ops = m_operations;
               perform("Making alias…", [ops, p] {
                   FileResult r{true, {}, {}};
                   for (const auto &path : p)
                       if (!(r = ops.makeAlias(path)).ok)
                           break;
                   return r;
               });
           });
    // Add To Favorites, as 9.2.2's: the selected items, or this window's folder when none is selected.
    action(file, "Add To Favorites", "addToFavorites", {},
           [this]
           {
               auto items = selectedPaths();
               if (items.isEmpty())
                   items << m_directory;
               Favorites::add(m_profile, items);
           });
    // Add To Launcher, the same way; the Launcher shows its new buttons at once.
    action(file, "Add To Launcher", "addToLauncher", {},
           [this]
           {
               auto items = selectedPaths();
               if (items.isEmpty())
                   items << m_directory;
               LauncherItems::add(m_profile, items);
           });
    action(file, "New Text File", "newFile", {},
           [this]
           {
               auto ops = m_operations;
               perform("Creating file…", [ops, dir = m_directory] { return ops.createFile(dir, "untitled.txt"); });
           });
    action(file, "Open in Terminal", "openTerminal", QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_T),
           [this]
           {
               // The selected folder, else this window's folder.
               const auto p = selectedPaths();
               const auto folder = p.size() == 1 && QFileInfo(p.first()).isDir() ? p.first() : m_directory;
               QProcess::startDetached("konsole", {"--separate", "--workdir", folder});
           });
    // Find… opens Sherlock on the desktop, as the 9.2.2 Finder did; without a desktop to answer (a
    // Finder started on its own), it finds in this window instead.
    action(file, "Find…", "find", QKeySequence(Qt::CTRL | Qt::Key_F),
           [this]
           {
               const auto findHere = [this]
               {
                   bool ok = false;
                   const auto text = QInputDialog::getText(this, "Find", "Find items whose name contains:",
                                                           QLineEdit::Normal, {}, &ok).trimmed();
                   if (ok && !text.isEmpty())
                       findItems(text);
               };
               auto message = QDBusMessage::createMethodCall("org.frankenstein.Desktop", "/Desktop",
                                                             "org.frankenstein.Desktop", "OpenSherlock");
               auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message, 2000), this);
               connect(watcher, &QDBusPendingCallWatcher::finished, this, [watcher, findHere]
               {
                   const QDBusPendingReply<bool> reply = *watcher;
                   watcher->deleteLater();
                   if (reply.isError() || !reply.value())
                       findHere();
               });
           });
    action(file, "Rename…", "rename", QKeySequence(Qt::Key_F2),
           [this]
           {
               auto p = selectedPaths();
               if (p.size() != 1)
                   return;
               bool ok = false;
               auto name = QInputDialog::getText(this, "Rename", "Name:", QLineEdit::Normal,
                                                 QFileInfo(p.first()).fileName(), &ok);
               if (ok)
               {
                   auto ops = m_operations;
                   perform("Renaming…",
                           [ops, path = p.first(), name] { return ops.rename(path, name); });
               }
           });
    file->addSeparator();
    auto *trashAction = action(file, "Move To Trash", "trash", QKeySequence(Qt::CTRL | Qt::Key_Backspace),
           [this]
           {
               auto p = selectedPaths();
               if (p.isEmpty())
                   return;
               auto ops = m_operations;
               perform("Moving to Trash…",
                       [ops, p]
                       {
                           FileResult r{true, {}, {}};
                           for (auto path : p)
                           {
                               r = ops.trash(path);
                               if (!r.ok)
                                   break;
                           }
                           return r;
                       });
           });
    // Delete, as in Dolphin and other Linux file managers, besides Command-Delete.
    trashAction->setShortcuts(trashAction->shortcuts() << QKeySequence(Qt::Key_Delete));
    action(file, "Put Away", "restore", QKeySequence(Qt::CTRL | Qt::Key_Y),
           [this]
           {
               auto p = selectedPaths();
               if (p.size() != 1)
                   return;
               auto ops = m_operations;
               perform("Putting away…", [ops, path = p.first()] { return ops.restore(path); });
           });
    // Mac OS 9's Finder has no Quit command (docs/historical-fidelity-review.md F07).
    // Edit as in the 9.2.2 Finder (checked in Lily Hewitt's 9.2.2 VM): with items selected, Copy copies
    // their names as text, one per line in display order. Native adaptation: the items themselves
    // travel too (text/uri-list, and the GNOME and KDE copy/cut markers), so Cut, Copy and Paste
    // work with other file managers; Paste copies, or after Cut moves, into this folder.
    auto *edit = menuBar()->addMenu("Edit");
    const auto unavailable = [&](QString text, QString name, QKeySequence shortcut)
    {
        auto *a = action(edit, text, name, shortcut, [] {});
        a->setEnabled(false);
    };
    unavailable("Undo", "undo", QKeySequence::Undo);
    edit->addSeparator();
    const auto putOnClipboard = [this](bool cut)
    {
        const auto paths = selectedPaths();
        if (paths.isEmpty())
            return;
        auto *mime = new QMimeData;
        QList<QUrl> urls;
        QByteArray gnome(cut ? "cut" : "copy");
        for (const auto &path : paths)
        {
            urls << QUrl::fromLocalFile(path);
            gnome += "\n" + QUrl::fromLocalFile(path).toEncoded();
        }
        mime->setUrls(urls);
        mime->setText(selectedNames().join('\n'));
        mime->setData("x-special/gnome-copied-files", gnome);
        mime->setData("application/x-kde-cutselection", cut ? "1" : "0");
        QGuiApplication::clipboard()->setMimeData(mime);
    };
    action(edit, "Cut", "cut", QKeySequence::Cut, [putOnClipboard] { putOnClipboard(true); });
    action(edit, "Copy", "copy", QKeySequence::Copy, [putOnClipboard] { putOnClipboard(false); });
    action(edit, "Paste", "paste", QKeySequence::Paste, [this] { pasteInto(m_directory); });
    action(edit, "Copy Path", "copyPath", QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_C),
           [this]
           {
               const auto paths = selectedPaths();
               QGuiApplication::clipboard()->setText(paths.isEmpty() ? m_directory : paths.join('\n'));
           });
    unavailable("Clear", "clear", {});
    action(edit, "Select All", "selectAll", QKeySequence::SelectAll,
           [this]
           {
               if (m_views->currentIndex() == 0)
                   m_icons->selectAll();
               else
                   m_list->selectAll();
           });
    action(edit, "Show Clipboard", "showClipboard", {}, [this] { ClipboardWindow::show(this); });
    auto *view = menuBar()->addMenu("View");
    action(view, "as Icons", "icons", {}, [this] { setViewMode(false); });
    action(view, "as Buttons", "buttons", {}, [this] { setView("button"); });
    action(view, "as List", "list", {}, [this] { setView("list"); });
    // as Window / as Pop-up Window (9.2.2): the desktop draws the window, so it makes the change.
    // Only inside Platinum Dreams's own session, where that desktop is there to ask.
    if (qEnvironmentVariable("FRANKENSTEIN_ISOLATED") == "1")
    {
        view->addSeparator();
        auto *kinds = new QActionGroup(view);
        for (const bool popUp : {false, true})
        {
            auto *kind = action(view, popUp ? "as Pop-up Window" : "as Window",
                                popUp ? "asPopUpWindow" : "asWindow", {},
                                [this, popUp] { askDesktopPopUp("SetPopUpWindow", popUp); });
            kind->setCheckable(true);
            kind->setChecked(!popUp);
            kinds->addAction(kind);
        }
        connect(view, &QMenu::aboutToShow, this, [this] { askDesktopPopUp("IsPopUpWindow", false); });
    }
    view->addSeparator();
    auto *hidden = action(view, "Show Hidden Files", "showHidden", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Period),
                          [this] { setShowHidden(!(m_model->filter() & QDir::Hidden)); });
    hidden->setCheckable(true);
    hidden->setChecked(m_model->filter() & QDir::Hidden);
    view->addSeparator();
    action(view, "Clean Up", "cleanUp", {},
           [this]
           {
               m_icons->setMovement(QListView::Static);
               m_icons->doItemsLayout();
               m_icons->setMovement(QListView::Free);
               saveState();
           });
    // Go: a native adaptation (Mac OS 9 reached places through the desktop, the Apple menu and
    // Favorites). The user's standard folders and mounted drives, and a typed path, each opened
    // in its own window only when it is readable inside the places this Finder may work in.
    auto *go = menuBar()->addMenu("Go");
    const auto place = [this](const QString &path)
    {
        if (!navigate(path))
            QMessageBox::information(this, "Go", "“" + QDir::toNativeSeparators(path) +
                                                     "” is not available.");
    };
    action(go, FinderPlaces::diskName(m_profile), "goHome", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_H),
           [this, place] { place(m_root); });
    action(go, "Desktop", "goDesktop", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_D),
           [this, place] { place(m_root + "/Desktop"); });
    const QList<std::pair<QString, QStandardPaths::StandardLocation>> standard{
        {"Documents", QStandardPaths::DocumentsLocation}, {"Downloads", QStandardPaths::DownloadLocation},
        {"Pictures", QStandardPaths::PicturesLocation}, {"Music", QStandardPaths::MusicLocation},
        {"Videos", QStandardPaths::MoviesLocation}};
    QList<QAction *> folders;
    for (const auto &[label, location] : standard)
        folders << action(go, label, "go" + label, {}, [place, location]
                          { place(QStandardPaths::writableLocation(location)); });
    auto *drivesStart = go->addSeparator();
    auto *drivesEnd = go->addSeparator();
    action(go, "Go to Folder…", "goToFolder", QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_G),
           [this, place]
           {
               bool ok = false;
               auto path = QInputDialog::getText(this, "Go to Folder", "Folder:", QLineEdit::Normal,
                                                 QDir::toNativeSeparators(m_directory), &ok).trimmed();
               if (!ok || path.isEmpty())
                   return;
               if (path == "~" || path.startsWith("~/"))
                   path = QDir::homePath() + path.mid(1);
               place(QDir(m_directory).absoluteFilePath(path));
           });
    // Folders that are not there are hidden; drives are listed as they are mounted now.
    connect(go, &QMenu::aboutToShow, this,
            [this, go, folders, standard, drivesStart, drivesEnd, place]
            {
                for (qsizetype i = 0; i < folders.size(); ++i)
                    folders[i]->setVisible(
                        m_operations.readableDirectory(QStandardPaths::writableLocation(standard[i].second)));
                const auto actions = go->actions();
                for (auto i = actions.indexOf(drivesStart) + 1; i < actions.indexOf(drivesEnd); ++i)
                {
                    go->removeAction(actions[i]);
                    actions[i]->deleteLater();
                }
                QList<QAction *> drives;
                for (const auto &volumes : FinderPlaces::volumes)
                    for (const auto &drive : QDir(volumes).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
                        if (drives.size() < 32 && m_operations.readableDirectory(drive.absoluteFilePath()))
                        {
                            auto *entry = new QAction(drive.fileName(), go);
                            entry->setObjectName("goDrive");
                            connect(entry, &QAction::triggered, this, [place, path = drive.absoluteFilePath()] { place(path); });
                            drives << entry;
                        }
                go->insertActions(drivesEnd, drives);
                drivesEnd->setVisible(!drives.isEmpty());
            });
    auto *window = menuBar()->addMenu("Window");
    action(window, "Open Parent", "parent", QKeySequence(Qt::CTRL | Qt::Key_Up),
           [this] { navigate(QFileInfo(m_directory).absolutePath()); });
    auto *back = action(go, "Back", "back", QKeySequence(Qt::CTRL | Qt::Key_BracketLeft), [this] { m_backButton->click(); });
    back->setShortcuts(back->shortcuts() << QKeySequence(Qt::ALT | Qt::Key_Left) << QKeySequence(Qt::Key_Backspace));
    auto *forward = action(go, "Forward", "forward", QKeySequence(Qt::CTRL | Qt::Key_BracketRight), [this] { m_forwardButton->click(); });
    forward->setShortcuts(forward->shortcuts() << QKeySequence(Qt::ALT | Qt::Key_Right));
    findChild<QAction *>("parent")->setShortcuts(findChild<QAction *>("parent")->shortcuts() << QKeySequence(Qt::ALT | Qt::Key_Up));
    action(window, "Open in New Window", "openNewWindow", QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_O),
           [this]
           {
               const auto p = selectedPaths();
               emit openFolder(p.size() == 1 && QFileInfo(p.first()).isDir() ? p.first() : m_directory);
           });
    // The open Finder windows, rebuilt each time the menu opens (Mac OS 9.1 Window menu).
    auto *windowList = window->addSeparator();
    connect(window, &QMenu::aboutToShow, this,
            [this, window, windowList]
            {
                const auto actions = window->actions();
                for (auto i = actions.indexOf(windowList) + 1; i < actions.size(); ++i)
                {
                    window->removeAction(actions[i]);
                    actions[i]->deleteLater();
                }
                emit windowMenuRequested(window);
            });
    auto *special = menuBar()->addMenu("Special");
    action(special, "Empty Trash…", "emptyTrash", {},
           [this]
           {
               const auto items = m_operations.trashedItems();
               if (items.isEmpty())
               {
                   QMessageBox::information(this, "Empty Trash", "The Trash is empty.");
                   return;
               }
               QMessageBox ask(QMessageBox::Warning, "Empty Trash",
                               QString("The Trash contains %1 item%2. Are you sure you want to "
                                       "permanently remove %3?")
                                   .arg(items.size())
                                   .arg(items.size() == 1 ? "" : "s")
                                   .arg(items.size() == 1 ? "this item" : "these items"),
                               QMessageBox::Ok | QMessageBox::Cancel, this);
               ask.setDefaultButton(QMessageBox::Cancel); // Destructive: Cancel is the default.
               keepReturnOnTheDefault(ask);
               if (ask.exec() != QMessageBox::Ok)
                   return;
               auto ops = m_operations;
               perform("Emptying Trash…",
                       [ops, items]
                       {
                           for (const auto &item : items)
                               if (auto result = ops.removeFromTrash(item); !result.ok)
                                   return result;
                           return FileResult{true, ops.trashBase(), {}};
                       });
           });
    // As in the 9.2.2 Finder (Eject and Erase Disk aside). Only inside the desktop session, which
    // performs them: Log Out closes applications first; Sleep, Restart and Shut Down where offered.
    if (qEnvironmentVariable("FRANKENSTEIN_ISOLATED") == "1")
    {
        special->addSeparator();
        m_powerActions << action(special, "Sleep", "sleep", {}, [this] { emit sessionRequested("sleep"); })
                       << action(special, "Restart", "restart", {}, [this] { emit sessionRequested("restart"); })
                       << action(special, "Shut Down", "shutDown", {}, [this] { emit sessionRequested("shut-down"); })
                       << special->addSeparator();
        action(special, "Log Out", "logOut", {}, [this] { emit sessionRequested("log-out"); });
        setPowerAvailable(false);
    }
    auto *help = menuBar()->addMenu("Help");
    // 9.2.2's Help menu; the desktop shows its Help Center. About Finder is this Finder's own.
    action(help, "Help Center", "helpCenter", {}, [this] { askDesktop("FinderCommand", {"help"}); });
    action(help, "Show Balloons", "showBalloons", {}, [this] { m_preferences->setBalloons(!m_preferences->balloons()); });
    action(help, "Mac Help", "macHelp", QKeySequence(Qt::CTRL | Qt::Key_Question), [this] { askDesktop("FinderCommand", {"help"}); });
    action(help, "About Finder…", "about", {},
           [this]
           {
               QMessageBox::about(
                   this, "Finder",
                   "Platinum Reality\nA native Linux spatial file manager, after the Mac OS 9.2.2 Finder.");
           });
    // The 9.2.2 Finder's commands this window didn't have yet: printing, the Internet and aliases go
    // through the desktop, which has the printer and the browser; the rest are shown as 9.2.2 shows a
    // command that can't be chosen.
    action(file, "Print", "print", QKeySequence(Qt::CTRL | Qt::Key_P),
           [this]
           {
               QStringList files;
               for (const auto &path : selectedPaths())
                   if (m_operations.readableFile(path))
                       files << path;
               if (!files.isEmpty())
                   askDesktop("PrintFiles", {files});
           });
    action(file, "Encrypt", "encrypt", {}, [] {})->setEnabled(false);
    action(file, "Search Internet…", "searchInternet", QKeySequence(Qt::CTRL | Qt::Key_H),
           [this] { askDesktop("FinderCommand", {"search-internet"}); });
    action(file, "Show Original", "showOriginal", QKeySequence(Qt::CTRL | Qt::Key_R),
           [this]
           {
               const auto paths = selectedPaths();
               if (paths.size() != 1 || !QFileInfo(paths.first()).isSymLink())
                   return;
               const QFileInfo original(QFileInfo(paths.first()).symLinkTarget());
               if (!original.exists())
                   return;
               if (original.absolutePath() != QFileInfo(m_directory).absoluteFilePath())
               {
                   emit openFolder(original.absolutePath());
                   return;
               }
               const auto index = m_model->index(original.absoluteFilePath());
               for (auto *view : {static_cast<QAbstractItemView *>(m_icons), static_cast<QAbstractItemView *>(m_list)})
                   view->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
           });
    action(file, "Page Setup…", "pageSetup", {}, [this] { askDesktop("FinderCommand", {"page-setup"}); });
    // Print Window…: this folder as a Finder list (name, date modified, size, kind), as 9.2.2 prints one.
    action(file, "Print Window…", "printWindow", {},
           [this]
           {
               QJsonArray rows;
               const QMimeDatabase types;
               const auto entries = QDir(m_directory).entryInfoList(
                   QDir::AllEntries | QDir::NoDotAndDotDot | (m_model->filter() & QDir::Hidden), QDir::Name | QDir::IgnoreCase);
               for (const auto &entry : entries.mid(0, 10000))
                   rows.append(QJsonObject{
                       {"name", entry.fileName()},
                       {"modified", QLocale().toString(entry.lastModified(), QLocale::ShortFormat)},
                       {"size", entry.isDir() ? QString("--")
                                : entry.size() < 1024 ? QString("%1 bytes").arg(entry.size())
                                                      : QLocale().formattedDataSize(entry.size(), 1, QLocale::DataSizeTraditionalFormat)},
                       {"kind", entry.isSymLink() ? QString("Alias") : entry.isDir() ? QString("Folder") : types.mimeTypeForFile(entry).comment()}});
               const auto summary = QString("%1 %2").arg(entries.size()).arg(entries.size() == 1 ? "item" : "items");
               askDesktop("PrintListing", {windowTitle(), summary, QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Compact))});
           });
    action(edit, "Preferences…", "preferences", {}, [this] { askDesktop("FinderCommand", {"finder-preferences"}); });
    auto *arrange = view->addMenu("Arrange");
    arrange->setObjectName("arrangeSubmenu");
    arrange->menuAction()->setObjectName("arrangeMenu");
    const QList<std::pair<QString, QString>> orders{{"name", "by Name"}, {"modified", "by Date Modified"},
        {"created", "by Date Created"}, {"size", "by Size"}, {"kind", "by Kind"}, {"label", "by Label"}};
    for (const auto &[order, title] : orders)
        action(arrange, title, "arrange-" + order, {}, [this, order] { arrangeBy(order); });
    action(view, "Reset Column Positions", "resetColumns", {}, [] {})->setEnabled(false);
    action(view, "View Options…", "viewOptions", QKeySequence(Qt::CTRL | Qt::Key_J), [this] { showViewOptions(); });
    action(special, "Eject", "eject", QKeySequence(Qt::CTRL | Qt::Key_E), [] {})->setEnabled(false);
    action(special, "Burn CD…", "burnCd", {}, [] {})->setEnabled(false);
    action(special, "Erase Disk…", "eraseDisk", {}, [] {})->setEnabled(false);
    // 9.2.2's order for each menu, then Simple Finder's (Lily Hewitt's VM, 2026-12-31); laid out by layOutMenus().
    special->setObjectName("specialMenu");
    m_menuOrders = {
        {file, {"newFolder", "open", "print", "trash", "closeWindow", "-", "getInfoMenu", "label", "duplicate", "makeAlias",
                "addToFavorites", "restore", "encrypt", "-", "find", "searchInternet", "showOriginal", "-", "pageSetup",
                "printWindow", "-", "openWith", "rename", "addToLauncher", "newFile", "openTerminal"},
               {"newFolder", "open", "closeWindow", "-", "duplicate", "-", "find", "searchInternet"}},
        {edit, {"undo", "-", "cut", "copy", "paste", "clear", "selectAll", "showClipboard", "-", "preferences", "-", "copyPath"},
               {"cut", "copy", "paste", "-", "preferences"}},
        {view, QStringList{"icons", "buttons", "list"} +
                   (findChild<QAction *>("asWindow") ? QStringList{"-", "asWindow", "asPopUpWindow"} : QStringList()) +
                   QStringList{"-", "cleanUp", "arrangeMenu", "resetColumns", "-", "viewOptions", "-", "showHidden"},
               {"icons", "buttons", "list"}},
        {special, QStringList{"emptyTrash", "-", "eject", "burnCd", "eraseDisk"} +
                      (findChild<QAction *>("logOut") ? QStringList{"-", "sleep", "restart", "shutDown", "-", "logOut"} : QStringList()),
                  QStringList{"emptyTrash", "-", "eject"} +
                      (findChild<QAction *>("logOut") ? QStringList{"-", "shutDown", "-", "logOut"} : QStringList())},
        {help, {"helpCenter", "showBalloons", "-", "macHelp", "-", "about"},
               {"helpCenter", "showBalloons", "-", "macHelp", "-", "about"}}};
    // Every key from the shortcut table, the user's or 9.2.2's; the window's extra keys stay.
    m_shortcuts = new MenuShortcuts(m_profile, this);
    const QList<std::pair<const char *, const char *>> commands{
        {"newFolder", "file.new-folder"}, {"open", "file.open"}, {"print", "file.print"}, {"trash", "file.move-to-trash"},
        {"closeWindow", "file.close-window"}, {"getInfo", "file.get-info"}, {"duplicate", "file.duplicate"},
        {"makeAlias", "file.make-alias"}, {"addToFavorites", "file.add-to-favorites"}, {"restore", "file.put-away"},
        {"encrypt", "file.encrypt"}, {"find", "file.find"}, {"searchInternet", "file.search-internet"},
        {"showOriginal", "file.show-original"}, {"pageSetup", "file.page-setup"}, {"printWindow", "file.print-window"},
        {"openWith", "file.open-with"}, {"rename", "file.rename"}, {"addToLauncher", "file.add-to-launcher"},
        {"newFile", "file.new-text-file"}, {"openTerminal", "file.open-in-terminal"}, {"undo", "edit.undo"},
        {"cut", "edit.cut"}, {"copy", "edit.copy"}, {"paste", "edit.paste"}, {"clear", "edit.clear"},
        {"selectAll", "edit.select-all"}, {"showClipboard", "edit.show-clipboard"}, {"preferences", "edit.preferences"},
        {"copyPath", "edit.copy-path"}, {"icons", "view.as-icons"}, {"buttons", "view.as-buttons"}, {"list", "view.as-list"},
        {"cleanUp", "view.clean-up"}, {"viewOptions", "view.view-options"}, {"showHidden", "view.show-hidden"},
        {"goHome", "go.home"}, {"back", "go.back"}, {"forward", "go.forward"}, {"goDesktop", "go.desktop"},
        {"goToFolder", "go.to-folder"}, {"parent", "window.open-parent"}, {"openNewWindow", "window.open-new"},
        {"emptyTrash", "special.empty-trash"}, {"eject", "special.eject"}, {"eraseDisk", "special.erase-disk"},
        {"sleep", "special.sleep"}, {"restart", "special.restart"}, {"shutDown", "special.shut-down"},
        {"logOut", "special.log-out"}, {"helpCenter", "help.help-center"}, {"showBalloons", "help.show-balloons"},
        {"macHelp", "help.mac-help"}};
    const QHash<QString, QList<QKeySequence>> extras{
        {"open", {QKeySequence(Qt::Key_Return), QKeySequence(Qt::Key_Enter), QKeySequence(Qt::CTRL | Qt::Key_Down)}},
        {"trash", {QKeySequence(Qt::Key_Delete)}},
        {"back", {QKeySequence(Qt::ALT | Qt::Key_Left), QKeySequence(Qt::Key_Backspace)}},
        {"forward", {QKeySequence(Qt::ALT | Qt::Key_Right)}},
        {"parent", {QKeySequence(Qt::ALT | Qt::Key_Up)}}};
    for (const auto &[name, id] : commands)
        m_balloonIds.insert(name, id);
    for (auto *menu : menuBar()->findChildren<QMenu *>())
    {
        connect(menu, &QMenu::hovered, this, [this, menu](QAction *a)
        {
            if (!m_preferences->balloons() || !a || a->isSeparator())
                return BalloonTip::hideBalloon();
            const auto [title, text] = BalloonHelp::balloonText(m_balloonIds.value(a->objectName()), true);
            const auto row = menu->actionGeometry(a);
            BalloonTip::showAt(menu->mapToGlobal(QPoint(row.right(), row.center().y())), title, text, menu);
        });
        connect(menu, &QMenu::aboutToHide, this, [] { BalloonTip::hideBalloon(); });
    }
    for (auto *view : {static_cast<QAbstractItemView *>(m_icons), static_cast<QAbstractItemView *>(m_list)})
    {
        view->viewport()->setMouseTracking(true);
        view->viewport()->installEventFilter(this);
    }
    for (const auto &[name, id] : commands)
        if (auto *a = findChild<QAction *>(name))
        {
            a->setProperty("platinumExtraShortcuts", QVariant::fromValue(extras.value(name)));
            m_shortcuts->bind(a, id);
        }
    for (auto *view :
         {static_cast<QAbstractItemView *>(m_icons), static_cast<QAbstractItemView *>(m_list)})
    {
        view->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(view, &QWidget::customContextMenuRequested, this,
                [this, view](QPoint point) { showContextMenu(view, point); });
        connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, this,
                &FinderWindow::updateActions);
    }
    connect(file, &QMenu::aboutToShow, this, &FinderWindow::updateActions);
    connect(m_preferences, &FinderPreferences::changed, this, &FinderWindow::applyPreferences);
    applyPreferences();
    updateActions();
    QTimer::singleShot(100, this, &FinderWindow::restorePositions);
}
QStringList FinderWindow::selectedNames() const
{
    // In the order the window shows them: icons by position, list rows top to bottom.
    const bool icons = m_views->currentIndex() == 0;
    auto *view = icons ? static_cast<QAbstractItemView *>(m_icons) : static_cast<QAbstractItemView *>(m_list);
    QModelIndexList selected;
    QSet<QString> seen;
    for (const auto &index : view->selectionModel()->selectedIndexes())
    {
        const auto item = index.siblingAtColumn(0);
        if (!seen.contains(m_model->filePath(item)))
        {
            seen.insert(m_model->filePath(item));
            selected.push_back(item);
        }
    }
    std::stable_sort(selected.begin(), selected.end(), [view](const QModelIndex &a, const QModelIndex &b) {
        const auto first = view->visualRect(a), second = view->visualRect(b);
        return first.y() != second.y() ? first.y() < second.y() : first.x() < second.x();
    });
    QStringList names;
    for (const auto &index : selected)
        names.push_back(m_model->fileName(index));
    return names;
}
QStringList FinderWindow::selectedPaths() const
{
    QStringList paths;
    auto *selection =
        m_views->currentIndex() == 0 ? m_icons->selectionModel() : m_list->selectionModel();
    QSet<QString> seen;
    // An icon view exposes column 0 of a four-column QFileSystemModel. A
    // selected icon need not constitute a fully selected model row.
    for (const auto &i : selection->selectedIndexes())
    {
        const auto path = m_model->filePath(i.siblingAtColumn(0));
        if (!seen.contains(path))
        {
            paths.push_back(path);
            seen.insert(path);
        }
    }
    return paths;
}
void FinderWindow::updateActions()
{
    const auto paths = selectedPaths();
    const auto canonical = QFileInfo(m_directory).canonicalFilePath();
    const bool writable =
        !canonical.isEmpty() && (canonical == m_root || canonical.startsWith(m_root + '/'));
    const bool trash = m_directory == m_operations.trashBase() + "/files";
    const auto enable = [this](const char *name, bool enabled)
    {
        if (auto *action = findChild<QAction *>(name))
            action->setEnabled(enabled && !m_busy);
    };
    enable("newFolder", writable);
    enable("open", !paths.isEmpty());
    enable("openWith", paths.size() == 1 && m_operations.readableFile(paths.first()));
    enable("getInfo", paths.size() == 1);
    enable("copy", !paths.isEmpty());
    enable("cut", !paths.isEmpty() && m_directory != m_operations.trashBase() + "/files");
    const auto *clipboard = QGuiApplication::clipboard()->mimeData();
    enable("paste", clipboard && clipboard->hasUrls() && m_directory != m_operations.trashBase() + "/files");
    enable("rename", writable && paths.size() == 1);
    enable("duplicate", writable && paths.size() == 1);
    enable("makeAlias", writable && !paths.isEmpty());
    enable("newFile", writable);
    enable("openTerminal", !trash);
    enable("trash", writable && !paths.isEmpty());
    enable("restore", trash && paths.size() == 1);
    enable("cleanUp", m_views->currentIndex() == 0);
    enable("print", !paths.isEmpty() && std::all_of(paths.cbegin(), paths.cend(), [this](const QString &p) { return m_operations.readableFile(p); }));
    enable("showOriginal", paths.size() == 1 && QFileInfo(paths.first()).isSymLink() &&
                               QFileInfo(QFileInfo(paths.first()).symLinkTarget()).exists());
    enable("addToFavorites", true);
}
void FinderWindow::askDesktop(const QString &method, const QVariantList &arguments)
{
    auto message = QDBusMessage::createMethodCall("org.frankenstein.Desktop", "/Desktop", "org.frankenstein.Desktop", method);
    message.setArguments(arguments);
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message, 2000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]
    {
        const QDBusPendingReply<bool> reply = *watcher;
        watcher->deleteLater();
        if (reply.isError() || !reply.value())
            QMessageBox::information(this, "Finder", "The desktop couldn't do that just now.");
    });
}
void FinderWindow::showInfo(const QString &path)
{
    // Mac OS 9's Info window (Finishing School FS-G01): modeless, one per item, bound to that
    // item and read-only. It belongs to the Finder, not this folder window, so it stays open
    // when the folder closes.
    if (const auto open = m_infoWindows.value(path))
    {
        open->raise();
        open->activateWindow();
        return;
    }
    const QFileInfo item(path);
    const auto details = fileDetails(path);
    auto *window = new QWidget(nullptr, Qt::Window);
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->setObjectName("infoWindow");
    window->setWindowTitle(item.fileName() + " Info");
    auto *layout = new QVBoxLayout(window);
    auto *heading = new QHBoxLayout;
    auto *icon = new QLabel;
    icon->setPixmap(QFileIconProvider().icon(item).pixmap(32, 32));
    auto *name = new QLabel(item.fileName());
    name->setObjectName("infoName");
    name->setTextFormat(Qt::PlainText);
    auto bold = name->font();
    bold.setBold(true);
    name->setFont(bold);
    heading->addWidget(icon);
    heading->addWidget(name, 1);
    layout->addLayout(heading);
    auto *rule = new QFrame;
    rule->setFrameShape(QFrame::HLine);
    rule->setFrameShadow(QFrame::Sunken);
    layout->addWidget(rule);
    auto *facts = new QFormLayout;
    facts->setLabelAlignment(Qt::AlignRight);
    const bool alias = details.contains("original");
    const QList<std::pair<QString, QString>> rows{{"Kind", "kindLabel"},
                                                  {alias ? "Original" : "Size", alias ? "original" : "size"},
                                                  {"Where", "where"},
                                                  {"Created", "created"},
                                                  {"Modified", "modified"}};
    for (const auto &[label, key] : rows)
    {
        auto *value = new QLabel(details.value(key).toString());
        value->setObjectName("info" + label);
        value->setTextFormat(Qt::PlainText);
        value->setWordWrap(true);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        facts->addRow(label + ":", value);
    }
    const auto label = static_cast<LabelledFileModel *>(m_model)->labelOf(path);
    auto *labelValue = new QLabel(label ? m_preferences->labelNames().value(label - 1, FileLabels::name(label)) : QString("None"));
    labelValue->setObjectName("infoLabel");
    labelValue->setTextFormat(Qt::PlainText);
    if (label)
    {
        QPixmap swatch(12, 12);
        swatch.fill(QColor(FileLabels::color(label)));
        auto *row = new QHBoxLayout;
        auto *chip = new QLabel;
        chip->setPixmap(swatch);
        row->addWidget(chip);
        row->addWidget(labelValue, 1);
        facts->addRow("Label:", row);
    }
    else
        facts->addRow("Label:", labelValue);
    layout->addLayout(facts);
    // Escape or Close Window (Ctrl+W, the Finder's Command key) closes it; nothing is written.
    for (const auto &sequence : {QKeySequence(Qt::Key_Escape), QKeySequence(Qt::CTRL | Qt::Key_W)})
        connect(new QShortcut(sequence, window), &QShortcut::activated, window, &QWidget::close);
    window->setMinimumWidth(320);
    m_infoWindows.insert(path, window);
    window->show();
}
void FinderWindow::setLabel(int label)
{
    auto *model = static_cast<LabelledFileModel *>(m_model);
    QStringList failed;
    for (const auto &path : selectedPaths())
    {
        if (!FileLabels::setLabel(path, label, m_profile))
            failed << QFileInfo(path).fileName();
        model->forget(path);
    }
    if (!failed.isEmpty())
        QMessageBox::warning(this, "Label", "The label could not be changed for: " + failed.join(", ") + ".");
}
void FinderWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    // Places beside a small, Mac-sized window would leave too little room for the folder.
    if (m_places)
        m_places->setVisible(width() >= 480);
}
void FinderWindow::updateTitle()
{
    setWindowTitle(m_directory == m_operations.trashBase() + "/files" ? "Trash"
                   : m_directory == m_root                            ? FinderPlaces::diskName(m_profile)
                   : QFileInfo(m_directory).fileName().isEmpty()
                       ? (m_directory == "/" ? QString("Computer") : FinderPlaces::diskName(m_profile))
                       : QFileInfo(m_directory).fileName());
}
void FinderWindow::updateHeader()
{
    const int count = m_model->rowCount(m_icons->rootIndex());
    auto text = QString("%1 item%2").arg(count).arg(count == 1 ? "" : "s");
    const QStorageInfo volume(m_directory);
    if (volume.isValid() && volume.isReady())
        text += ", " + QLocale::system().formattedDataSize(volume.bytesAvailable(), 2,
                                                            QLocale::DataSizeTraditionalFormat) +
                " available";
    m_header->setText(text);
}
void FinderWindow::updatePlaces()
{
    if (!m_places)
        return;
    m_places->clear();
    const auto add = [this](const QString &label, const QString &path, QStyle::StandardPixmap icon)
    {
        if (path.isEmpty() || !m_operations.readableDirectory(path))
            return;
        auto *item = new QListWidgetItem(style()->standardIcon(icon), label, m_places);
        item->setData(Qt::UserRole, QDir::cleanPath(path));
        item->setToolTip(QDir::toNativeSeparators(path));
        if (QFileInfo(path).canonicalFilePath() == QFileInfo(m_directory).canonicalFilePath())
            m_places->setCurrentItem(item);
    };
    add(FinderPlaces::diskName(m_profile), m_root, QStyle::SP_DriveHDIcon);
    for (const auto &[label, location] : QList<std::pair<QString, QStandardPaths::StandardLocation>>{
             {"Desktop", QStandardPaths::DesktopLocation}, {"Documents", QStandardPaths::DocumentsLocation},
             {"Downloads", QStandardPaths::DownloadLocation}, {"Pictures", QStandardPaths::PicturesLocation},
             {"Music", QStandardPaths::MusicLocation}, {"Videos", QStandardPaths::MoviesLocation}})
    {
        const auto path = location == QStandardPaths::DesktopLocation ? m_root + "/Desktop"
                                                                      : QStandardPaths::writableLocation(location);
        if (QFileInfo(path).canonicalFilePath() != QFileInfo(m_root).canonicalFilePath())
            add(label, path, QStyle::SP_DirIcon);
    }
    for (const auto &volumes : FinderPlaces::volumes)
        for (const auto &drive : QDir(volumes).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
            add(drive.fileName(), drive.absoluteFilePath(), QStyle::SP_DriveFDIcon);
    if (FinderPlaces::wholeComputer)
        add("Computer", "/", QStyle::SP_ComputerIcon);
    add("Trash", m_operations.trashBase() + "/files", QStyle::SP_TrashIcon);
}
bool FinderWindow::navigate(const QString &requested, bool record)
{
    const auto path = QFileInfo(requested).canonicalFilePath();
    if (path.isEmpty() || !m_operations.readableDirectory(path) || m_busy)
        return false;
    if (path == m_directory)
        return true;
    saveState();
    m_settings->endGroup();
    if (record)
    {
        m_back.append(m_directory);
        m_forward.clear();
    }
    const auto from = m_directory;
    m_directory = path;
    m_stateKey = QString::fromLatin1(QCryptographicHash::hash(m_directory.toUtf8(), QCryptographicHash::Sha256).toHex());
    m_settings->beginGroup(m_stateKey);
    m_directoryReady = false;
    m_icons->clearSelection();
    m_list->clearSelection();
    m_model->setRootPath(m_directory);
    const auto rootIndex = m_model->index(m_directory);
    m_icons->setRootIndex(rootIndex);
    m_list->setRootIndex(rootIndex);
    if (m_settings->contains("view") || m_settings->contains("list"))
        setView(m_settings->value("view", m_settings->value("list").toBool() ? "list" : "icon").toString());
    else
        applyView();
    updateTitle();
    updateHeader();
    updatePlaces();
    m_path->setText(QDir::toNativeSeparators(m_directory));
    m_backButton->setEnabled(!m_back.isEmpty());
    m_forwardButton->setEnabled(!m_forward.isEmpty());
    m_upButton->setEnabled(m_directory != "/" && m_operations.readableDirectory(QFileInfo(m_directory).absolutePath()));
    // An already loaded folder sends no directoryLoaded again.
    QTimer::singleShot(0, this, [this, path] {
        if (m_directory == path && !m_model->canFetchMore(m_model->index(path)))
        {
            m_directoryReady = true;
            restorePositions();
            updateHeader();
        }
    });
    updateActions();
    emit navigated(from, m_directory);
    return true;
}
void FinderWindow::pasteInto(const QString &destination)
{
    const auto *mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasUrls() || !m_receiveFiles)
        return;
    QStringList paths;
    for (const auto &url : mime->urls())
        if (url.isLocalFile())
            paths << url.toLocalFile();
    const bool cut = mime->data("application/x-kde-cutselection") == "1" ||
                     mime->data("x-special/gnome-copied-files").startsWith("cut\n");
    m_receiveFiles(paths, destination, !cut);
    if (cut)
        QGuiApplication::clipboard()->clear(); // A moved item cannot be pasted again.
}
void FinderWindow::showContextMenu(QAbstractItemView *view, QPoint point)
{
    if (m_busy)
        return;
    const auto index = view->indexAt(point).siblingAtColumn(0);
    if (!index.isValid())
        view->clearSelection();
    else if (!view->selectionModel()->isSelected(index))
        view->selectionModel()->select(index, QItemSelectionModel::ClearAndSelect |
                                                  QItemSelectionModel::Rows);
    if (index.isValid())
        view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
    updateActions();
    auto *menu = new QMenu(this);
    menu->setObjectName("finderContextMenu");
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const auto add = [this, menu](const char *name)
    {
        if (auto *action = findChild<QAction *>(name))
            menu->addAction(action);
    };
    // Like Dolphin's: the file commands where people look for them, in Mac OS 9's order.
    if (index.isValid())
    {
        const auto clicked = m_model->filePath(index);
        const bool folder = m_model->isDir(index);
        add("open");
        add("openWith");
        menu->addSeparator();
        add("cut");
        add("copy");
        if (folder)
        {
            auto *into = menu->addAction("Paste Into Folder");
            into->setObjectName("pasteInto");
            into->setEnabled(findChild<QAction *>("paste")->isEnabled() && selectedPaths().size() == 1);
            connect(into, &QAction::triggered, this, [this, clicked] { pasteInto(clicked); });
        }
        add("copyPath");
        menu->addSeparator();
        // Get Info ▸, sharing the File menu's actions, as Label ▸ does.
        if (auto *info = findChild<QMenu *>("getInfoSubmenu"))
        {
            auto *contextInfo = menu->addMenu(info->title());
            contextInfo->setObjectName("finderContextInfo");
            contextInfo->addActions(info->actions());
        }
        if (auto *labels = findChild<QMenu *>("labelMenu"))
        {
            // Share real actions and checked-state updates, while keeping popup
            // presentation independent of the File menu's persistent submenu.
            auto *contextLabels=menu->addMenu(labels->title());
            contextLabels->setObjectName("finderContextLabels");
            contextLabels->addActions(labels->actions());
            connect(contextLabels,&QMenu::aboutToShow,labels,&QMenu::aboutToShow);
        }
        add("rename");
        add("duplicate");
        add("makeAlias");
        if (folder)
            add("openTerminal");
        menu->addSeparator();
        add(m_directory == m_operations.trashBase() + "/files" ? "restore" : "trash");
    }
    else
    {
        add("newFolder");
        add("newFile");
        menu->addSeparator();
        add("paste");
        menu->addSeparator();
        add("openTerminal");
        add("copyPath");
        menu->addSeparator();
        add("selectAll");
        add("cleanUp");
        auto *views = menu->addMenu("View");
        views->addAction(findChild<QAction *>("icons"));
        views->addAction(findChild<QAction *>("buttons"));
        views->addAction(findChild<QAction *>("list"));
        add("showHidden");
    }
    const auto prepareMenu=[](QMenu *target) {
        target->setProperty("platinumFinderContextMenu",true);
        auto font=target->font();font.setBold(true);target->setFont(font);
    };
    prepareMenu(menu);
    for(auto *action:menu->actions())if(action->menu())prepareMenu(action->menu());
    menu->popup(view->viewport()->mapToGlobal(point));
}
QString FinderWindow::dropDirectoryAt(QPoint windowPosition) const
{
    if (!isVisible() || m_busy || !m_directoryReady || QApplication::activeModalWidget())
        return {};
    auto *view = m_views->currentIndex() == 0 ? static_cast<QAbstractItemView *>(m_icons)
                                              : static_cast<QAbstractItemView *>(m_list);
    const auto local = view->viewport()->mapFrom(this, windowPosition);
    if (!view->viewport()->rect().contains(local))
        return {};
    const auto directory = dropDirectory(view, local);
    return m_operations.readableDirectory(directory) ? directory : QString();
}
QVariantMap FinderWindow::directoryState() const
{
    // Read-only geometry for live qualification. It reports actual viewport
    // rectangles; it does not expose an input-injection or file-command API.
    auto *view = m_views->currentIndex() == 0 ? static_cast<QAbstractItemView *>(m_icons)
                                              : static_cast<QAbstractItemView *>(m_list);
    QVariantList entries;
    for (int row = 0; row < m_model->rowCount(view->rootIndex()) && row < 4096; ++row)
    {
        const auto index = m_model->index(row, 0, view->rootIndex());
        const auto rect = view->visualRect(index);
        const auto point = view->viewport()->mapTo(this, rect.topLeft());
        if (!rect.isValid())
            continue;
        entries.push_back(QVariantMap{{"name", m_model->fileName(index)},
                                      {"x", point.x()},
                                      {"y", point.y()},
                                      {"width", rect.width()},
                                      {"height", rect.height()}});
    }
    const auto contextMenus = findChildren<QMenu *>("finderContextMenu");
    return {{"surfaceId", finderSurfaceId(windowHandle())},
            {"loaded", m_directoryReady},
            {"busy", m_busy},
            {"windowActive", QApplication::activeWindow() == this},
            {"selectedItems", selectedPaths().size()},
            {"listView", m_views->currentIndex() == 1},
            {"showHidden", bool(m_model->filter() & QDir::Hidden)},
            {"entries", entries},
            {"contextMenuVisible", std::any_of(contextMenus.cbegin(), contextMenus.cend(),
                                               [](auto *menu) { return menu->isVisible(); })},
            {"items", m_model->rowCount(m_icons->rootIndex())}};
}
void FinderWindow::setShowHidden(bool show)
{
    QSettings settings(m_profile + "/finder.ini", QSettings::IniFormat);
    settings.setValue("showHiddenFiles", show);
    settings.sync();
    for (auto *widget : QApplication::topLevelWidgets())
        if (auto *window = qobject_cast<FinderWindow *>(widget))
        {
            const QDir::Filters base = QDir::AllEntries | QDir::NoDotAndDotDot;
            window->m_model->setFilter(show ? base | QDir::Hidden : base);
            if (auto *item = window->findChild<QAction *>("showHidden"))
                item->setChecked(show);
        }
}
void FinderWindow::openIndex(const QModelIndex &index)
{
    const QString path = m_model->filePath(index);
    QFileInfo info(path);
    if (info.isDir())
    {
        // In this window, as Dolphin does; with Option held, in its own window, as on a Mac.
        if (!m_operations.readableDirectory(path))
            QMessageBox::warning(this, "Open Folder", "This folder is unavailable.");
        else if (QApplication::keyboardModifiers() & Qt::AltModifier)
            emit openFolder(path);
        else
            navigate(path);
        return;
    }
    if (!m_operations.readableFile(path))
    {
        QMessageBox::warning(this, "Open Document",
                             "This document is unavailable or outside the selected workspace.");
        return;
    }
    emit openDocument(path, false);
}
void FinderWindow::perform(QString label, std::function<FileResult()> job, std::shared_ptr<CopyProgress> bytes,
                           std::shared_ptr<std::atomic_bool> cancel)
{
    if (m_busy)
    {
        QApplication::beep();
        return;
    }
    m_busy = true;
    updateActions();
    auto *progress = new QProgressDialog(label, bytes ? "Stop" : QString(), 0, bytes ? 1000 : 0, this);
    progress->setObjectName("operationProgress");
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(150);
    progress->setAutoReset(false);
    progress->setAutoClose(false);
    if (bytes)
    {
        // Mac OS 9's copy dialog: what remains, and Stop.
        auto *timer = new QTimer(progress);
        connect(timer, &QTimer::timeout, progress, [progress, bytes, label]
        {
            const auto total = std::max<qint64>(1, bytes->total.load());
            const auto done = std::min(bytes->done.load(), total);
            progress->setValue(int(done * 1000 / total));
            progress->setLabelText(label + "\n" + QLocale().formattedDataSize(done) + " of " +
                                   QLocale().formattedDataSize(bytes->total.load()));
        });
        timer->start(150);
        connect(progress, &QProgressDialog::canceled, progress, [progress, cancel]
        {
            if (cancel)
                cancel->store(true);
            progress->setLabelText("Stopping…");
        });
    }
    auto *watcher = new QFutureWatcher<FileResult>(this);
    connect(
        watcher, &QFutureWatcher<FileResult>::finished, this,
        [this, progress, watcher]
        {
            auto result = watcher->result();
            m_busy = false;
            updateActions();
            progress->close();
            progress->deleteLater();
            watcher->deleteLater();
            if (!result.ok)
                QMessageBox::warning(this, "The operation could not be completed", result.error);
        });
    watcher->setFuture(QtConcurrent::run(std::move(job)));
}
void FinderWindow::setViewMode(bool list)
{
    setView(list ? "list" : "icon");
}
void FinderWindow::setView(const QString &kind)
{
    m_viewKind = kind == "button" || kind == "list" ? kind : QString("icon");
    m_views->setCurrentIndex(m_viewKind == "list" ? 1 : 0);
    applyView();
    updateActions();
}
QVariantMap FinderWindow::viewOptions(const QString &kind) const
{
    const auto own = m_settings->value("views/" + kind).toMap();
    if (!own.isEmpty())
        return FinderPreferences::checkedView(kind, own);
    return m_preferences ? m_preferences->standardView(kind) : FinderPreferences::checkedView(kind, {});
}
bool FinderWindow::customViews() const
{
    for (const auto *kind : {"icon", "button", "list"})
        if (m_settings->contains(QString("views/") + kind))
            return true;
    return false;
}
void FinderWindow::setViewOptions(const QString &kind, const QVariantMap &options)
{
    m_settings->setValue("views/" + kind, FinderPreferences::checkedView(kind, options));
    m_settings->sync();
    applyView();
}
void FinderWindow::setStandardViews()
{
    for (const auto *kind : {"icon", "button", "list"})
        m_settings->remove(QString("views/") + kind);
    m_settings->sync();
    applyView();
}
// The view as its options say: the icons' size, grid and arrangement, or the list's icons, columns and dates.
void FinderWindow::applyView()
{
    if (!m_preferences)
        return;
    auto *model = static_cast<LabelledFileModel *>(m_model);
    const auto options = viewOptions(m_viewKind);
    if (auto *arrange = findChild<QMenu *>("arrangeSubmenu"))
        arrange->setTitle(m_viewKind == "list" ? "Sort List" : "Arrange");
    if (m_viewKind == "list")
    {
        const auto size = options.value("iconSize").toString();
        const int pixels = size == "small" ? 12 : size == "large" ? 32 : 16;
        m_list->setIconSize({pixels, pixels});
        const auto columns = options.value("columns").toMap();
        const QList<std::pair<int, const char *>> shown{{1, "size"}, {2, "kind"}, {3, "modified"},
            {LabelledFileModel::createdColumn, "created"}, {LabelledFileModel::labelColumn, "label"},
            {LabelledFileModel::commentsColumn, "comments"}, {LabelledFileModel::versionColumn, "version"}};
        for (const auto &[column, key] : shown)
            m_list->setColumnHidden(column, !columns.value(key).toBool());
        model->setRelativeDates(options.value("relativeDate").toBool());
        model->setFolderSizes(options.value("folderSizes").toBool());
        m_list->sortByColumn(m_list->header()->sortIndicatorSection(), m_list->header()->sortIndicatorOrder());
        return;
    }
    const bool small = options.value("size").toString() == "small", buttons = m_viewKind == "button";
    m_icons->setProperty("platinumButtons", buttons);
    // Setting the mode resets the flow and movement, so they follow it. Small icons have their name beside them.
    m_icons->setViewMode(small ? QListView::ListMode : QListView::IconMode);
    m_icons->setFlow(QListView::LeftToRight);
    m_icons->setWrapping(true);
    m_icons->setIconSize(small ? QSize(16, 16) : QSize(32, 32));
    auto grid = m_preferences->iconGrid(small);
    if (buttons && !small)
        grid += QSize(8, 12);
    m_icons->setGridSize(grid);
    const auto arrangement = options.value("arrangement").toString();
    if (arrangement == "keep")
    {
        arrangeBy(options.value("keepBy").toString());
        m_icons->setMovement(QListView::Static);
    }
    else
        m_icons->setMovement(arrangement == "grid" ? QListView::Snap : QListView::Free);
    m_icons->viewport()->update();
}
void FinderWindow::arrangeBy(const QString &order)
{
    // The newest and the largest first, as the 9.2.2 Finder arranges; names and kinds A to Z.
    const QHash<QString, std::pair<int, Qt::SortOrder>> columns{
        {"name", {0, Qt::AscendingOrder}}, {"modified", {3, Qt::DescendingOrder}},
        {"created", {LabelledFileModel::createdColumn, Qt::DescendingOrder}}, {"size", {1, Qt::DescendingOrder}},
        {"kind", {2, Qt::AscendingOrder}}, {"label", {LabelledFileModel::labelColumn, Qt::AscendingOrder}}};
    if (!columns.contains(order))
        return;
    const auto [column, direction] = columns.value(order);
    if (m_viewKind == "list")
    {
        m_list->sortByColumn(column, direction);
        return;
    }
    m_model->sort(column, direction);
    const auto movement = m_icons->movement();
    m_icons->setMovement(QListView::Static);
    m_icons->doItemsLayout();
    m_icons->setMovement(movement);
    saveState();
}
bool FinderWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (m_preferences && m_preferences->balloons())
    {
        auto *view = watched == m_icons->viewport() ? static_cast<QAbstractItemView *>(m_icons)
                     : watched == m_list->viewport() ? static_cast<QAbstractItemView *>(m_list) : nullptr;
        if (view && event->type() == QEvent::MouseMove)
            itemBalloon(view, static_cast<QMouseEvent *>(event)->position().toPoint());
        else if (view && event->type() == QEvent::Leave)
            BalloonTip::hideBalloon();
    }
    return QMainWindow::eventFilter(watched, event);
}
// The balloon for the item under the pointer: a folder, document, application, alias or disk.
void FinderWindow::itemBalloon(QAbstractItemView *view, QPoint at)
{
    const auto index = view->indexAt(at).siblingAtColumn(0);
    if (!index.isValid())
        return BalloonTip::hideBalloon();
    const QFileInfo info(m_model->filePath(index));
    const auto kind = info.isSymLink() ? "alias"
                      : info.isDir() ? (QStorageInfo(info.absoluteFilePath()).rootPath() == info.absoluteFilePath() ? "disk" : "folder")
                      : info.isExecutable() || info.suffix() == "desktop" ? "application" : "document";
    const auto [title, text] = BalloonHelp::balloonText(kind, true);
    const auto rect = view->visualRect(index);
    BalloonTip::showAt(view->viewport()->mapToGlobal(QPoint(rect.center().x(), rect.top() + 4)), title, text, this);
}
void FinderWindow::showViewOptions()
{
    const auto kind = m_viewKind;
    ViewOptionsDialog dialog(QFileInfo(m_directory).fileName().isEmpty() ? m_directory : QFileInfo(m_directory).fileName(),
                             m_model->fileIcon(m_model->index(m_directory)), kind, viewOptions(kind),
                             !customViews(), m_preferences->standardView(kind), this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (dialog.standard())
        setStandardViews();
    else
        setViewOptions(kind, dialog.options());
}
// Preferences changed (here, on the desktop or in another Finder window).
void FinderWindow::applyPreferences()
{
    if (!m_preferences->balloons())
        BalloonTip::hideBalloon();
    if (auto *balloons = findChild<QAction *>("showBalloons"))
        balloons->setText(m_preferences->balloons() ? "Hide Balloons" : "Show Balloons");
    SpringLoading::enabled = m_preferences->springLoaded();
    SpringLoading::delay = m_preferences->springDelayMs();
    static_cast<LabelledFileModel *>(m_model)->setLabelNames(m_preferences->labelNames());
    for (int n = 1; n <= 7; ++n)
        if (auto *a = findChild<QAction *>("label" + QString::number(n)))
            a->setText(m_preferences->labelNames().value(n - 1));
    m_shortcuts->setSuspended(m_preferences->simpleFinder());
    layOutMenus();
    applyView();
}
// The menus in the 9.2.2 Finder's order and names (Lily Hewitt's 9.2.2 VM, 2026-12-31); this Finder's own commands
// follow after a line (Lily Hewitt: keep them). Simple Finder shows only 9.2.2's shorter menus.
void FinderWindow::layOutMenus()
{
    const bool simple = m_preferences && m_preferences->simpleFinder();
    for (const auto &[menu, full, shortened] : m_menuOrders)
    {
        if (!m_menuActions.contains(menu))
        {
            QList<QAction *> named;
            for (auto *a : menu->actions())
                if (!a->isSeparator())
                    named << a;
            m_menuActions.insert(menu, named);
        }
        auto all = m_menuActions.value(menu);
        for (auto *a : menu->actions())
        {
            menu->removeAction(a);
            if (a->isSeparator())
                a->deleteLater();
        }
        const auto &order = simple ? shortened : full;
        for (const auto &name : order)
        {
            if (name == "-")
            {
                if (!menu->actions().isEmpty() && !menu->actions().constLast()->isSeparator())
                    menu->addSeparator();
                continue;
            }
            for (auto *a : all)
                if (a->objectName() == name)
                {
                    menu->addAction(a);
                    all.removeOne(a);
                    break;
                }
        }
        if (!simple)
            for (auto *a : all) // anything not named keeps its place at the end
                menu->addAction(a);
        while (!menu->actions().isEmpty() && menu->actions().constLast()->isSeparator())
            menu->removeAction(menu->actions().constLast());
    }
    // setPowerAvailable() hides Sleep, Restart and Shut Down with the line before them.
    m_powerActions.clear();
    if (auto *sleep = findChild<QAction *>("sleep"))
        if (auto *special = findChild<QMenu *>("specialMenu"))
        {
            const auto actions = special->actions();
            const auto first = actions.indexOf(simple ? findChild<QAction *>("shutDown") : sleep);
            if (first > 0)
                m_powerActions << actions.mid(first, simple ? 1 : 3) << actions.value(first - 1);
            setPowerAvailable(m_powerAvailable);
        }
}
void FinderWindow::saveState()
{
    m_settings->setValue("geometry", saveGeometry());
    m_settings->setValue("list", m_views->currentIndex() == 1);
    m_settings->setValue("view", m_viewKind);
    if (m_views->currentIndex() == 0)
    {
        QVariantMap positions;
        for (int row = 0; row < m_model->rowCount(m_icons->rootIndex()); ++row)
        {
            auto index = m_model->index(row, 0, m_icons->rootIndex());
            positions.insert(m_model->fileName(index),
                             m_icons->visualRect(index).topLeft() +
                                 QPoint(m_icons->horizontalScrollBar()->value(),
                                        m_icons->verticalScrollBar()->value()));
        }
        m_settings->setValue("positions", positions);
    }
    m_settings->sync();
}
void FinderWindow::restorePositions()
{
    // Kept arranged: the order places them, not where they were.
    if (m_viewKind != "list" && viewOptions(m_viewKind).value("arrangement") == "keep")
        return;
    const auto positions = m_settings->value("positions").toMap();
    for (int row = 0; row < m_model->rowCount(m_icons->rootIndex()); ++row)
    {
        auto index = m_model->index(row, 0, m_icons->rootIndex());
        auto key = m_model->fileName(index);
        if (positions.contains(key))
            m_icons->restorePosition(index, positions.value(key).toPoint());
    }
}
void FinderWindow::closeEvent(QCloseEvent *e)
{
    if (m_busy)
    {
        QMessageBox::information(
            this, "File Operation",
            "Wait for the file operation to finish before closing this window.");
        e->ignore();
        return;
    }
    saveState();
    QMainWindow::closeEvent(e);
}

// Asks the desktop to make this window a pop-up (or not), or whether it is one; either reply
// sets the View menu's check. The desktop changes only this Finder's own windows.
void FinderWindow::askDesktopPopUp(const QString &method, bool popUp)
{
    const auto surface = finderSurfaceId(windowHandle());
    if (!surface)
        return;
    auto message = QDBusMessage::createMethodCall("org.frankenstein.Desktop", "/Desktop",
                                                  "org.frankenstein.Desktop", method);
    message << surface;
    if (method == "SetPopUpWindow")
        message << popUp;
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message, 2000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, method, popUp]
    {
        const QDBusPendingReply<bool> reply = *watcher;
        watcher->deleteLater();
        if (reply.isError())
            return;
        const bool isPopUp = method == "SetPopUpWindow" ? (reply.value() ? popUp : !popUp) : reply.value();
        if (auto *kind = findChild<QAction *>(isPopUp ? "asPopUpWindow" : "asWindow"))
            kind->setChecked(true);
    });
}
void FinderWindow::setPowerAvailable(bool available)
{
    m_powerAvailable = available;
    for (auto *item : m_powerActions)
        item->setVisible(available);
}
void FinderWindow::findItems(const QString &text)
{
    auto *window = new QWidget(nullptr, Qt::Window);
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->setObjectName("findWindow");
    window->setWindowTitle("Find: " + text);
    window->resize(560, 360);
    auto *layout = new QVBoxLayout(window);
    auto *status = new QLabel("Searching “" + QFileInfo(m_directory).fileName() + "”…");
    status->setObjectName("findStatus");
    auto *results = new QTreeWidget;
    results->setObjectName("findResults");
    results->setHeaderLabels({"Name", "Where"});
    results->setRootIsDecorated(false);
    results->setColumnWidth(0, 220);
    auto *enclosing = new QPushButton("Open Enclosing Folder");
    enclosing->setEnabled(false);
    layout->addWidget(status);
    layout->addWidget(results, 1);
    layout->addWidget(enclosing, 0, Qt::AlignRight);
    const auto ops = m_operations;
    const QPointer<FinderWindow> self(this);
    const auto open = [self, ops](const QString &path)
    {
        if (!self)
            return;
        if (QFileInfo(path).isDir() && ops.readableDirectory(path))
            emit self->openFolder(path);
        else if (ops.readableFile(path))
            emit self->openDocument(path, false);
    };
    connect(results, &QTreeWidget::itemDoubleClicked, window,
            [open](QTreeWidgetItem *item) { open(item->data(0, Qt::UserRole).toString()); });
    connect(results, &QTreeWidget::itemSelectionChanged, window,
            [results, enclosing] { enclosing->setEnabled(results->currentItem()); });
    connect(enclosing, &QPushButton::clicked, window,
            [self, results, ops]
            {
                if (self && results->currentItem())
                    if (const auto folder = QFileInfo(results->currentItem()->data(0, Qt::UserRole).toString()).absolutePath();
                        ops.readableDirectory(folder))
                        emit self->openFolder(folder);
            });
    window->show();
    // Names only, never contents; hidden folders and links are not entered; bounded work.
    const QPointer<QWidget> target(window);
    auto *worker = QThread::create(
        [target, status, results, text, root = m_directory, ops]
        {
            QStringList found;
            QDirIterator walk(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System, QDirIterator::Subdirectories);
            qsizetype visited = 0;
            bool complete = true;
            while (walk.hasNext())
            {
                if (++visited > 200000 || found.size() >= 1000 || !target)
                {
                    complete = false;
                    break;
                }
                const auto path = walk.next();
                if (walk.fileName().contains(text, Qt::CaseInsensitive) && ops.inside(QFileInfo(path).canonicalFilePath()))
                    found << path;
            }
            QMetaObject::invokeMethod(qApp, [target, status, results, found, complete, root]
            {
                if (!target)
                    return;
                const QFileIconProvider icons;
                for (const auto &path : found)
                {
                    auto *item = new QTreeWidgetItem(results, {QFileInfo(path).fileName(),
                                                               QDir(root).relativeFilePath(QFileInfo(path).absolutePath())});
                    item->setData(0, Qt::UserRole, path);
                    item->setIcon(0, icons.icon(QFileInfo(path)));
                }
                status->setText(QString("%1 item%2 found%3.").arg(found.size()).arg(found.size() == 1 ? "" : "s")
                                    .arg(complete ? "" : " (the search stopped early; look in a smaller folder)"));
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}
