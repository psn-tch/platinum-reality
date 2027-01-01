#pragma once
#include <QPointer>
#include <QString>
#include <QWidget>
#include <utility>

// Help ▸ Show Balloons, as 9.2.2's Balloon Help (Lily Hewitt's VM, 2026-12-31): with balloons on, pointing
// at a menu command, an icon or a part of a window shows a cartoon balloon saying what it is and does. The
// words are this desktop's own. balloonText() takes a menu command's id ("file.new-folder") or a thing
// ("trash", "folder", "document", "application", "alias", "disk", "startup-disk", "close-box", "zoom-box",
// "collapse-box", "title-bar", "inactive-window"); "" when it has none.
namespace BalloonHelp
{
// {title, text}: the title is the thing's name (empty for menu commands, which 9.2.2 doesn't name).
std::pair<QString, QString> balloonText(const QString &what, bool balloonsOn = true);
} // namespace BalloonHelp

// The balloon itself for QWidget windows (Finder windows): white, with a black outline, rounded corners and a
// tail pointing at the thing, placed above and to the right of it when there is room.
class BalloonTip final : public QWidget
{
  public:
    // Shows the balloon pointing at `target` (global coordinates), or moves the one already showing.
    static void showAt(QPoint target, const QString &title, const QString &text, QWidget *parent);
    static void hideBalloon();
    static bool showing();

  protected:
    void paintEvent(QPaintEvent *event) override;

  private:
    explicit BalloonTip(QWidget *parent);
    void place(QPoint target, const QString &title, const QString &text);
    QString m_title, m_text;
    bool m_tailRight = false, m_tailTop = false;
    static inline QPointer<BalloonTip> s_balloon;
};
