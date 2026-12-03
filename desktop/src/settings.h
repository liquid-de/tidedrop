// SPDX-License-Identifier: GPL-3.0-or-later
// tidedropd's settings file (tidedroprc): KConfig in the KDE build, an INI file through QSettings
// without KDE. Both offer the small part of the KConfigGroup API that tidedropd uses.
#pragma once

#include <QString>

#if TIDEDROP_KDE
#include <KConfigGroup>
#include <KSharedConfig>

using ConfigPtr = KSharedConfig::Ptr;
using ConfigGroup = KConfigGroup;
#else
#include <QAnyStringView>
#include <QSettings>
#include <QVariant>

#include <memory>

class ConfigGroup
{
public:
    ConfigGroup(std::shared_ptr<QSettings> settings, const QString &name)
        : m_settings(std::move(settings))
        , m_name(name)
    {
    }

    template<typename T>
    T readEntry(QAnyStringView key, const T &fallback) const
    {
        const QVariant v = m_settings->value(path(key));
        return v.isValid() && v.canConvert<T>() ? v.value<T>() : fallback;
    }
    QString readEntry(QAnyStringView key) const
    {
        return readEntry(key, QString());
    }
    template<typename T>
    void writeEntry(QAnyStringView key, const T &value)
    {
        m_settings->setValue(path(key), QVariant::fromValue(value));
    }
    void deleteEntry(QAnyStringView key)
    {
        m_settings->remove(path(key));
    }
    void sync()
    {
        m_settings->sync();
    }

private:
    QString path(QAnyStringView key) const
    {
        return m_name + u'/' + key.toString();
    }

    std::shared_ptr<QSettings> m_settings;
    QString m_name;
};

class Config
{
public:
    explicit Config(const QString &fileName);
    ConfigGroup group(const QString &name) const
    {
        return ConfigGroup(m_settings, name);
    }
    void sync()
    {
        m_settings->sync();
    }

private:
    std::shared_ptr<QSettings> m_settings;
};

using ConfigPtr = std::shared_ptr<Config>;
#endif

// name is a file in the user's config folder (~/.config, or %LOCALAPPDATA%\TideDrop on Windows). In
// the KDE build a simple one skips the system-wide defaults and kdeglobals.
ConfigPtr openConfig(const QString &name, bool simple = false);
