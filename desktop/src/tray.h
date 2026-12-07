// SPDX-License-Identifier: GPL-3.0-or-later
// tidedropd's own tray icon, for desktops without the Liquid Shell top bar (which has its own
// TideDrop icon and hides this one), and for Windows. Also holds the small dialogs it needs:
// setup, Add Device, and settings where Liquid Settings isn't there.
#pragma once

#include <QObject>
#include <QPointer>

class Daemon;
class KStatusNotifierItem;
class QDialog;
class QMenu;
class QWidget;
class QSystemTrayIcon;

class Tray : public QObject
{
    Q_OBJECT
public:
    explicit Tray(Daemon *daemon);
    ~Tray() override;
    void update();

    void showSetup();
    void showAddDevice();
    void showSettings();

#if !TIDEDROP_KDE
    // A notification from the tray icon. Clicking it shows path, if any, in its folder.
    void showMessage(const QString &title, const QString &text, const QString &path = {});
    // tidedropd was started again while running, from the Start menu say.
    void activate();
#endif

private:
    void buildMenu();
    void sendFiles();
    QWidget *buildPhoneJoinPage(QDialog *dlg);

    Daemon *m_daemon;
#if TIDEDROP_KDE
    KStatusNotifierItem *m_sni = nullptr;
#else
    QSystemTrayIcon *m_icon = nullptr;
    QString m_messagePath;
#endif
    QMenu *m_menu = nullptr;
    QPointer<QDialog> m_setup;
    QPointer<QDialog> m_addDevice;
    QPointer<QDialog> m_settings;
};
