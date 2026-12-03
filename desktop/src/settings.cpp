// SPDX-License-Identifier: GPL-3.0-or-later
#include "settings.h"

#include <QDir>
#include <QStandardPaths>

using namespace Qt::Literals::StringLiterals;

#if TIDEDROP_KDE
ConfigPtr openConfig(const QString &name, bool simple)
{
    return KSharedConfig::openConfig(name, simple ? KConfig::SimpleConfig : KConfig::FullConfig);
}
#else
Config::Config(const QString &fileName)
    : m_settings(std::make_shared<QSettings>(fileName, QSettings::IniFormat))
{
}

ConfigPtr openConfig(const QString &name, bool)
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
#ifdef Q_OS_WIN
    dir += u"/TideDrop"_s; // %LOCALAPPDATA% itself holds only folders
#endif
    QDir().mkpath(dir);
    return std::make_shared<Config>(QDir(dir).filePath(name));
}
#endif
