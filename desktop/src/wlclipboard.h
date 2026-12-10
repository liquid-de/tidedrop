// SPDX-License-Identifier: GPL-3.0-or-later
// The clipboard through wl-clipboard (wl-paste and wl-copy), for Wayland compositors without
// the data-control protocol KSystemClipboard needs to see the clipboard from the background.
// It offers one type of data per copy (an image, files or text), so it doesn't keep the marks
// TideDrop puts on what it copies; the daemon's own hash of the last item stops echoes instead.
#pragma once

#include <KSystemClipboard>

#include <QByteArray>
#include <QMimeData>
#include <QProcess>
#include <QTimer>

#include <memory>

class WlClipboard : public KSystemClipboard
{
    Q_OBJECT
public:
    explicit WlClipboard(QObject *parent = nullptr);
    ~WlClipboard() override;

    // wl-paste and wl-copy are installed.
    static bool available();

    void setMimeData(QMimeData *mime, QClipboard::Mode mode) override;
    void clear(QClipboard::Mode mode) override;
    const QMimeData *mimeData(QClipboard::Mode mode) const override;

private:
    void startWatching();
    void refresh();

    QProcess m_watch;
    QByteArray m_watchOutput;
    QTimer m_restart;
    std::unique_ptr<QMimeData> m_clipboard;
    QMimeData m_empty;
};
