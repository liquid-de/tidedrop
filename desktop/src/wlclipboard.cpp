// SPDX-License-Identifier: GPL-3.0-or-later
#include "wlclipboard.h"

#include <QBuffer>
#include <QImage>
#include <QStandardPaths>
#include <QUrl>

using namespace Qt::Literals::StringLiterals;

namespace
{
const auto Paste = u"wl-paste"_s;
const auto Copy = u"wl-copy"_s;
const auto KdeHint = u"x-kde-passwordManagerHint"_s;
const auto OwnMime = u"application/x-tidedrop-id"_s;
constexpr int Timeout = 3000;

// Runs wl-paste with these arguments and returns what it printed; empty if it failed.
QByteArray paste(const QStringList &args)
{
    QProcess p;
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start(Paste, args, QIODevice::ReadOnly);
    if (!p.waitForFinished(Timeout)) {
        p.kill();
        p.waitForFinished(500);
        return {};
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0)
        return {};
    return p.readAllStandardOutput();
}

QByteArray pasteType(const QString &type)
{
    return paste({u"--no-newline"_s, u"--type"_s, type});
}

// The first of these the clipboard offers.
QString firstOf(const QStringList &offered, std::initializer_list<QString> wanted)
{
    for (const QString &w : wanted)
        if (offered.contains(w))
            return w;
    return {};
}
}

WlClipboard::WlClipboard(QObject *parent)
    : KSystemClipboard(parent)
{
    m_watch.setStandardErrorFile(QProcess::nullDevice());
    // One line each time the clipboard changes (or is cleared).
    connect(&m_watch, &QProcess::readyReadStandardOutput, this, [this] {
        m_watchOutput += m_watch.readAllStandardOutput();
        if (!m_watchOutput.contains('\n'))
            return;
        m_watchOutput.clear();
        refresh();
    });
    // wl-paste quits when the compositor goes away; try again a little later.
    m_restart.setSingleShot(true);
    m_restart.setInterval(5000);
    connect(&m_restart, &QTimer::timeout, this, &WlClipboard::startWatching);
    connect(&m_watch, &QProcess::finished, this, [this] {
        m_restart.start();
    });
    connect(&m_watch, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            m_restart.start();
    });
    startWatching();
}

WlClipboard::~WlClipboard()
{
    m_watch.disconnect(this);
    if (m_watch.state() != QProcess::NotRunning) {
        m_watch.terminate();
        if (!m_watch.waitForFinished(1000))
            m_watch.kill();
    }
}

bool WlClipboard::available()
{
    return !QStandardPaths::findExecutable(Paste).isEmpty() && !QStandardPaths::findExecutable(Copy).isEmpty();
}

void WlClipboard::startWatching()
{
    if (m_watch.state() != QProcess::NotRunning)
        return;
    // echo ignores the data wl-paste hands it; only the newline matters.
    m_watch.start(Paste, {u"--watch"_s, u"echo"_s}, QIODevice::ReadOnly);
}

void WlClipboard::refresh()
{
    auto mime = std::make_unique<QMimeData>();
    const QStringList offered = QString::fromUtf8(paste({u"--list-types"_s})).split(u'\n', Qt::SkipEmptyParts);

    for (const QString &mark : {KdeHint, OwnMime})
        if (offered.contains(mark))
            mime->setData(mark, pasteType(mark));

    if (offered.contains(u"image/png"_s)) {
        const QByteArray png = pasteType(u"image/png"_s);
        // Under Qt's own image type too, so hasImage() is true without decoding it.
        mime->setData(u"image/png"_s, png);
        mime->setData(u"application/x-qt-image"_s, png);
    }
    if (offered.contains(u"text/uri-list"_s))
        mime->setData(u"text/uri-list"_s, pasteType(u"text/uri-list"_s));
    const QString textType = firstOf(offered, {u"text/plain;charset=utf-8"_s, u"text/plain"_s, u"UTF8_STRING"_s, u"TEXT"_s, u"STRING"_s});
    if (!textType.isEmpty())
        mime->setText(QString::fromUtf8(pasteType(textType)));

    m_clipboard = std::move(mime);
    Q_EMIT changed(QClipboard::Clipboard);
}

void WlClipboard::setMimeData(QMimeData *mime, QClipboard::Mode mode)
{
    const std::unique_ptr<QMimeData> owned(mime);
    if (!mime)
        return clear(mode);

    // wl-copy offers one type: the image, else the files, else the text.
    QString type;
    QByteArray data;
    if (mime->hasFormat(u"image/png"_s)) {
        type = u"image/png"_s;
        data = mime->data(type);
    } else if (mime->hasImage()) {
        type = u"image/png"_s;
        QBuffer buf(&data);
        buf.open(QIODevice::WriteOnly);
        qvariant_cast<QImage>(mime->imageData()).save(&buf, "PNG");
    } else if (mime->hasUrls()) {
        type = u"text/uri-list"_s;
        for (const QUrl &u : mime->urls())
            data += u.toEncoded() + "\r\n";
    } else if (mime->hasText()) {
        type = u"text/plain;charset=utf-8"_s;
        data = mime->text().toUtf8();
    } else {
        return clear(mode);
    }

    QStringList args{u"--type"_s, type};
    if (mode == QClipboard::Selection)
        args << u"--primary"_s;
    // Clipboard managers (Klipper and others) don't keep what's marked sensitive.
    if (mime->data(KdeHint) == "secret")
        args << u"--sensitive"_s;

    // wl-copy reads the data, then forks to serve it until something else is copied.
    const auto copy = [&data](const QStringList &args) {
        QProcess p;
        p.setStandardOutputFile(QProcess::nullDevice());
        p.setStandardErrorFile(QProcess::nullDevice());
        p.start(Copy, args);
        if (!p.waitForStarted(Timeout))
            return true; // not there: nothing to retry
        p.write(data);
        p.closeWriteChannel();
        if (!p.waitForFinished(Timeout)) {
            p.kill();
            return true;
        }
        return p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
    };
    // wl-clipboard before 2.3 doesn't know --sensitive.
    if (!copy(args) && args.removeOne(u"--sensitive"_s))
        copy(args);
}

void WlClipboard::clear(QClipboard::Mode mode)
{
    QStringList args{u"--clear"_s};
    if (mode == QClipboard::Selection)
        args << u"--primary"_s;
    QProcess p;
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start(Copy, args, QIODevice::NotOpen);
    if (!p.waitForFinished(Timeout))
        p.kill();
}

const QMimeData *WlClipboard::mimeData(QClipboard::Mode mode) const
{
    // Only the clipboard is watched, not the primary selection.
    if (mode != QClipboard::Clipboard || !m_clipboard)
        return &m_empty;
    return m_clipboard.get();
}
