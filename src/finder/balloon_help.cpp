#include "balloon_help.hpp"
#include <QGuiApplication>
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QTextDocument>

namespace
{
// This desktop's own words for each menu command and thing.
const QHash<QString, QString> &commandTexts()
{
    static const QHash<QString, QString> texts{
        {"file.new-folder", "Makes a new, empty folder in the window in front, or on the desktop."},
        {"file.open", "Opens the selected item."},
        {"file.print", "Prints the selected document on your printer."},
        {"file.move-to-trash", "Moves the selected items to the Trash. They stay there until you empty the Trash."},
        {"file.close-window", "Closes the window in front."},
        {"file.get-info", "Shows a window about the selected item: what kind it is, how big, where it is and when it "
                          "was changed."},
        {"file.duplicate", "Makes a copy of the selected item, in the same folder."},
        {"file.make-alias", "Makes an alias of the selected item: a small file that opens the item from wherever you "
                            "keep the alias."},
        {"file.add-to-favorites", "Adds the selected item to Favorites in the Apple menu."},
        {"file.put-away", "Ejects the selected disk, or puts an item from the Trash back where it came from."},
        {"file.encrypt", "Not available yet."},
        {"file.find", "Opens Sherlock, to find files on this computer by name."},
        {"file.search-internet", "Opens Sherlock, to search the Internet."},
        {"file.show-original", "Shows the item the selected alias opens."},
        {"file.page-setup", "Chooses the paper, its orientation and the scale for printing."},
        {"file.print-window", "Prints a list of the items in the window in front, or on the desktop."},
        {"file.open-with", "Opens the selected document with an application you choose."},
        {"file.rename", "Lets you type a new name for the selected item."},
        {"file.add-to-launcher", "Puts the selected item in the Launcher."},
        {"file.new-text-file", "Makes a new, empty text document in the window in front."},
        {"file.open-in-terminal", "Opens a Terminal window in this folder."},
        {"edit.undo", "Takes back your last change, when it can be taken back."},
        {"edit.cut", "Removes what is selected and puts it on the Clipboard."},
        {"edit.copy", "Puts a copy of what is selected on the Clipboard."},
        {"edit.paste", "Puts what is on the Clipboard where you are working."},
        {"edit.clear", "Removes what is selected, without putting it on the Clipboard."},
        {"edit.select-all", "Selects every item in the window in front, or on the desktop."},
        {"edit.show-clipboard", "Shows what is on the Clipboard now."},
        {"edit.preferences", "Changes how the Finder works: Simple Finder, spring-loaded folders, the grid, the "
                             "standard views and the labels' names."},
        {"edit.copy-path", "Puts where the selected items are kept (their paths) on the Clipboard as text."},
        {"view.as-icons", "Shows the items in the window in front as icons."},
        {"view.as-buttons", "Shows the items as buttons. One click on a button opens it."},
        {"view.as-list", "Shows the items in a list, with their dates, sizes and kinds."},
        {"view.clean-up", "Lines the icons up neatly."},
        {"view.view-options", "Chooses how the items in the window in front are arranged and how big they are."},
        {"view.show-hidden", "Shows or hides the files whose names start with a period."},
        {"go.home", "Opens your home disk."},
        {"go.back", "Goes back to the folder this window showed before."},
        {"go.forward", "Goes forward again, after Back."},
        {"go.desktop", "Shows the Desktop folder in this window."},
        {"go.to-folder", "Opens a folder whose path you type."},
        {"window.open-parent", "Shows the folder that holds this one."},
        {"window.open-new", "Opens the selected folder in a window of its own."},
        {"special.empty-trash", "Removes the items in the Trash for good, after asking you."},
        {"special.eject", "Ejects the selected disk, so you can take it out."},
        {"special.erase-disk", "Erases the selected disk completely, after asking you and for an administrator's "
                               "password."},
        {"special.sleep", "Puts the computer to sleep. Press a key or the power button to wake it."},
        {"special.restart", "Quits every application and starts the computer again."},
        {"special.shut-down", "Quits every application and turns the computer off."},
        {"special.log-out", "Quits every application and goes back to the login window, for you or someone else."},
        {"special.lock-screen", "Locks the screen while you are away. Your password unlocks it."},
        {"game-mode", "Shows your games full screen, to play with a game controller."},
        {"about", "Tells you about Platinum Reality and this computer."},
        {"help.help-center", "Opens Help Center, to read about using Platinum Dreams."},
        {"help.mac-help", "Opens the help for the application in front."},
    };
    return texts;
}
const QHash<QString, std::pair<QString, QString>> &thingTexts()
{
    static const QHash<QString, std::pair<QString, QString>> texts{
        {"trash", {"Trash", "To throw an item away, drag it here; drag a disk here to eject it. Items stay in the "
                            "Trash until you choose Empty Trash from the Special menu. It bulges while it holds "
                            "something."}},
        {"folder", {"Folder", "A folder holds files and other folders. Double-click it to open it."}},
        {"document", {"Document", "A document holds your work. Double-click it to open it with its application."}},
        {"application", {"Application", "An application is a program. Double-click it to start it."}},
        {"alias", {"Alias", "An alias opens another item, wherever that is kept. Its name is in italics."}},
        {"disk", {"Disk", "A disk holds files and folders. Double-click it to see what is on it; drag it to the "
                          "Trash to eject it."}},
        {"startup-disk", {"Startup disk", "Your files and Platinum Dreams are kept on this disk. Double-click it to "
                                          "open it."}},
        {"close-box", {"Close box", "Click here to close this window."}},
        {"zoom-box", {"Zoom box", "Click here to make this window as big as it needs to be, and again to put it "
                                  "back."}},
        {"collapse-box", {"Collapse box", "Click here to roll this window up into its title bar, and again to roll "
                                          "it down."}},
        {"title-bar", {"Title bar", "Drag the title bar to move the window."}},
        {"inactive-window", {"", "This window is behind another. Click in it to bring it to the front."}},
    };
    return texts;
}
constexpr int tail = 14, radius = 8, pad = 8, textWidth = 190;
} // namespace

std::pair<QString, QString> BalloonHelp::balloonText(const QString &what, bool balloonsOn)
{
    if (what == "help.show-balloons")
        return {{}, balloonsOn ? QString("Turns Balloon Help off.")
                               : QString("Turns Balloon Help on: point at something to see what it is.")};
    if (const auto found = commandTexts().constFind(what); found != commandTexts().cend())
        return {{}, found.value()};
    return thingTexts().value(what);
}

BalloonTip::BalloonTip(QWidget *parent) : QWidget(parent, Qt::ToolTip | Qt::FramelessWindowHint)
{
    setObjectName("balloonTip");
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_ShowWithoutActivating);
    auto small = font();
    small.setPixelSize(10);
    setFont(small);
}

void BalloonTip::showAt(QPoint target, const QString &title, const QString &text, QWidget *parent)
{
    if (text.isEmpty())
    {
        hideBalloon();
        return;
    }
    if (!s_balloon || s_balloon->parentWidget() != parent)
    {
        if (s_balloon)
            s_balloon->deleteLater();
        s_balloon = new BalloonTip(parent);
    }
    s_balloon->place(target, title, text);
    s_balloon->show();
    s_balloon->raise();
    s_balloon->update();
}

void BalloonTip::hideBalloon()
{
    if (s_balloon)
        s_balloon->hide();
}

bool BalloonTip::showing()
{
    return s_balloon && s_balloon->isVisible();
}

void BalloonTip::place(QPoint target, const QString &title, const QString &text)
{
    m_title = title;
    m_text = text;
    QTextDocument document;
    document.setDefaultFont(font());
    document.setTextWidth(textWidth);
    document.setPlainText(title.isEmpty() ? text : title + "\n\n" + text);
    const QSize body(textWidth + 2 * pad, int(document.size().height()) + 2 * pad);
    resize(body.width(), body.height() + tail);
    // Above and to the right of the thing, as 9.2.2 prefers; flipped where the screen ends.
    const auto *screen = QGuiApplication::screenAt(target);
    const auto area = screen ? screen->availableGeometry() : QRect(0, 0, 1920, 1080);
    m_tailRight = target.x() + width() > area.right();
    m_tailTop = target.y() - height() < area.top();
    const int x = m_tailRight ? target.x() - width() + 18 : target.x() - 18;
    const int y = m_tailTop ? target.y() : target.y() - height();
    move(x, y);
}

void BalloonTip::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF body = m_tailTop ? QRectF(0.5, tail + 0.5, width() - 1, height() - tail - 1)
                                  : QRectF(0.5, 0.5, width() - 1, height() - tail - 1);
    QPainterPath shape;
    shape.addRoundedRect(body, radius, radius);
    // The tail: from the balloon's edge near a corner to the point it names.
    QPainterPath point;
    const qreal baseY = m_tailTop ? body.top() + 1 : body.bottom() - 1;
    const qreal tipY = m_tailTop ? 0.5 : height() - 0.5;
    const qreal tipX = m_tailRight ? width() - 18 : 18;
    const qreal near = m_tailRight ? width() - 30 : 30, far = m_tailRight ? width() - 44 : 44;
    point.moveTo(near, baseY);
    point.lineTo(tipX, tipY);
    point.lineTo(far, baseY);
    point.closeSubpath();
    shape = shape.united(point);
    painter.setPen(QPen(Qt::black, 1));
    painter.setBrush(Qt::white);
    painter.drawPath(shape);
    painter.setPen(Qt::black);
    QTextDocument document;
    document.setDefaultFont(font());
    document.setTextWidth(textWidth);
    document.setPlainText(m_title.isEmpty() ? m_text : m_title + "\n\n" + m_text);
    painter.translate(body.left() + pad, body.top() + pad);
    document.drawContents(&painter);
}
