// MainWindow_Themes.cpp: View > Theme, and installing and removing themes
// (RFC #8394).

#include "MainWindow.h"

#include "CanonMessageBox.h"
#include "ScopedChildWidget.h"
#include "core/ThemeManager.h"

#include <QActionGroup>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMimeData>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QUrl>

#include <utility>

namespace AetherSDR {
namespace {

// The theme files in a drag. A drag with anything else in it is not for us.
QStringList droppedThemes(const QMimeData* mime)
{
    QStringList paths;
    const QList<QUrl> urls = mime->urls();
    for (const QUrl& url : urls) {
        if (!ThemeManager::isInstallableThemeFile(url)) {
            return {};
        }
        paths.append(url.toLocalFile());
    }
    return paths;
}

void showThemeNotice(QWidget* parent, const QString& title, const QString& text)
{
    ScopedChildWidget<CanonMessageBox> box(title, text, parent);
    box.get()->setDefaultButton(
        box.get()->addButton(MainWindow::tr("OK"), CanonMessageBox::Role::Accept));
    box.get()->exec();
}

} // namespace

void MainWindow::buildThemeMenu(QMenu* viewMenu)
{
    auto* menu = viewMenu->addMenu("Theme");
    auto* group = new QActionGroup(menu);
    m_rebuildThemeMenu = [this, menu, group] {
        menu->clear();
        qDeleteAll(menu->findChildren<QMenu*>(QString(), Qt::FindDirectChildrenOnly));
        const QList<QAction*> old = group->actions();
        for (QAction* action : old) {
            group->removeAction(action);
        }
        auto& themes = ThemeManager::instance();
        const QString active = themes.activeTheme();
        const auto label = [](QString name) {   // a downloaded name may hold an "&"
            return name.replace(QLatin1Char('&'), QLatin1String("&&"));
        };
        const auto addTheme = [&](QMenu* to, const QString& name) {
            QAction* action = to->addAction(label(name));
            action->setCheckable(true);
            action->setChecked(name == active);
            group->addAction(action);
            connect(action, &QAction::triggered, menu,
                    [name] { ThemeManager::instance().setActiveTheme(name); });
        };
        QStringList plasma;      // Plasma's own color schemes, on Linux
        QStringList removable;
        const QStringList names = themes.availableThemes();
        for (const QString& name : names) {
            if (!themes.isBuiltInTheme(name) && !themes.isRemovableTheme(name)) {
                plasma.append(name);
                continue;
            }
            addTheme(menu, name);
            if (themes.isRemovableTheme(name)) {
                removable.append(name);
            }
        }
        if (!plasma.isEmpty()) {
            auto* submenu = menu->addMenu(tr("Plasma Color Schemes"));
            for (const QString& name : std::as_const(plasma)) {
                addTheme(submenu, name);
            }
        }
        menu->addSeparator();
        // Queued, like the rebuild below: both may delete the action that runs them.
        connect(menu->addAction(tr("Install Theme…")), &QAction::triggered, this,
                &MainWindow::chooseThemeToInstall, Qt::QueuedConnection);
        auto* remove = menu->addMenu(tr("Remove Theme"));
        remove->setEnabled(!removable.isEmpty());
        for (const QString& name : std::as_const(removable)) {
            connect(remove->addAction(label(name) + QStringLiteral("…")), &QAction::triggered,
                    this, [this, name] { removeTheme(name); }, Qt::QueuedConnection);
        }
    };
    m_rebuildThemeMenu();
    setAcceptDrops(true);
    // Queued: the theme is usually changed from one of the actions this deletes.
    connect(&ThemeManager::instance(), &ThemeManager::themeChanged, menu,
            [this] { m_rebuildThemeMenu(); }, Qt::QueuedConnection);
}

void MainWindow::chooseThemeToInstall()
{
    const QPointer<MainWindow> self(this);
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Install theme"), QDir::homePath(),
        tr("Themes (*.colors *.tar.gz *.tgz *.tar.xz *.txz *.tar *.zip *.aethertheme *.json)"));
    if (self && !path.isEmpty()) {
        installThemes({path});
    }
}

void MainWindow::installThemes(const QStringList& paths)
{
    const QPointer<MainWindow> self(this);
    for (const QString& path : paths) {
        QString error;
        const QStringList names = ThemeManager::instance().installTheme(path, &error);
        if (names.isEmpty()) {
            showThemeNotice(this, tr("Theme not installed"),
                            tr("%1\n\n%2").arg(QFileInfo(path).fileName(), error));
        } else if (names.size() > 1) {
            showThemeNotice(this, tr("Themes installed"),
                            tr("This download holds %1 color schemes. \"%2\" is in use now. "
                               "The others are in View → Theme.")
                                .arg(names.size()).arg(names.first()));
        } else if (ThemeManager::instance().isArtworkTheme(names.first())) {
            showThemeNotice(this, tr("Theme installed"),
                            tr("AetherSDR uses the colors and controls of \"%1\". Its window "
                               "and panel backgrounds are not drawn yet.").arg(names.first()));
        }
        if (!self) {
            return;
        }
    }
    m_rebuildThemeMenu();
}

void MainWindow::removeTheme(const QString& name)
{
    ScopedChildWidget<CanonMessageBox> owner(
        tr("Remove theme"), tr("Remove \"%1\" from AetherSDR?").arg(name), this);
    CanonMessageBox& box = *owner.get();
    if (name == ThemeManager::instance().activeTheme()) {
        box.setInformativeText(tr("It is in use. AetherSDR will switch to %1.")
                                   .arg(ThemeManager::defaultThemeName()));
    }
    auto* cancel = box.addButton(tr("Cancel"), CanonMessageBox::Role::Reject);
    auto* remove = box.addButton(tr("Remove"), CanonMessageBox::Role::Destructive);
    box.setDefaultButton(cancel);
    box.exec();
    if (!owner || box.clickedButton() != remove) {
        return;
    }
    if (!ThemeManager::instance().deleteTheme(name)) {
        showThemeNotice(this, tr("Theme not removed"),
                        tr("The file of \"%1\" could not be deleted.").arg(name));
        return;
    }
    m_rebuildThemeMenu();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    if (droppedThemes(event->mimeData()).isEmpty()) {
        QMainWindow::dragEnterEvent(event);
        return;
    }
    event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event)
{
    const QStringList paths = droppedThemes(event->mimeData());
    if (paths.isEmpty()) {
        QMainWindow::dropEvent(event);
        return;
    }
    event->acceptProposedAction();
    // After the drop has finished: a message box here would freeze the file
    // manager the drag came from.
    QTimer::singleShot(0, this, [this, paths] { installThemes(paths); });
}

} // namespace AetherSDR
