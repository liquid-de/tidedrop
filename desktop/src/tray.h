// SPDX-License-Identifier: GPL-3.0-or-later
// tidedropd's own tray icon, for desktops without the Liquid Shell top bar (which has its own
// TideDrop icon and hides this one). Also holds the small dialogs it needs: setup and Add Device.
#pragma once

#include <QObject>
#include <QPointer>

class Daemon;
class KStatusNotifierItem;
class QDialog;
class QMenu;

class Tray : public QObject
{
    Q_OBJECT
public:
    explicit Tray(Daemon *daemon);
    void update();

    void showSetup();
    void showAddDevice();

private:
    void buildMenu();
    void sendFiles();

    Daemon *m_daemon;
    KStatusNotifierItem *m_sni = nullptr;
    QMenu *m_menu = nullptr;
    QPointer<QDialog> m_setup;
    QPointer<QDialog> m_addDevice;
};
