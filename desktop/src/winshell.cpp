// SPDX-License-Identifier: GPL-3.0-or-later
#include "winshell.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>

using namespace Qt::Literals::StringLiterals;

namespace
{
const auto RunKey = u"HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run"_s;
const auto Name = u"TideDrop"_s;

QStringList shortcutPaths()
{
    // Send to passes the chosen files as arguments, which tidedropd sends.
    const QString appData = qEnvironmentVariable("APPDATA");
    return {
        QDir(QStandardPaths::writableLocation(QStandardPaths::ApplicationsLocation)).filePath(Name + u".lnk"_s),
        QDir::fromNativeSeparators(appData) + u"/Microsoft/Windows/SendTo/"_s + Name + u".lnk"_s,
    };
}
}

void WinShell::addShortcuts()
{
    const QString exe = QCoreApplication::applicationFilePath();
    for (const QString &link : shortcutPaths()) {
        const QFileInfo fi(link);
        if (fi.exists() && QFileInfo(fi.symLinkTarget()) == QFileInfo(exe))
            continue;
        QFile::remove(link); // one for a moved or older copy
        QDir().mkpath(fi.absolutePath());
        if (!QFile::link(exe, link)) // a .lnk shortcut on Windows
            qWarning() << "tidedropd: can't create" << link;
    }
}

void WinShell::setStartAtLogin(bool on)
{
    QSettings run(RunKey, QSettings::NativeFormat);
    if (on)
        run.setValue(Name, u"\"%1\""_s.arg(QDir::toNativeSeparators(QCoreApplication::applicationFilePath())));
    else
        run.remove(Name);
}

void WinShell::removeAll()
{
    setStartAtLogin(false);
    for (const QString &link : shortcutPaths())
        QFile::remove(link);
}

void WinShell::showInFolder(const QString &path)
{
    // Opens the folder with the file selected. explorer.exe wants exactly /select,"path".
    QProcess explorer;
    explorer.setProgram(u"explorer.exe"_s);
    explorer.setNativeArguments(u"/select,\"%1\""_s.arg(QDir::toNativeSeparators(path)));
    explorer.startDetached();
}
