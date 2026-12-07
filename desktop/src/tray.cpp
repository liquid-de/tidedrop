// SPDX-License-Identifier: GPL-3.0-or-later
#include "tray.h"

#include "clipboard.h"
#include "daemon.h"
#include "l10n.h"
#include "qr.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTabWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <memory>

#if TIDEDROP_KDE
#include <KStatusNotifierItem>
#else
#include "icons.h"

#include <QDesktopServices>
#include <QFileInfo>
#include <QSystemTrayIcon>
#include <QUrl>
#endif

#ifdef Q_OS_WIN
#include "winshell.h"
#endif

using namespace Qt::Literals::StringLiterals;

Tray::Tray(Daemon *daemon)
    : QObject(daemon)
    , m_daemon(daemon)
{
}

#if TIDEDROP_KDE
Tray::~Tray() = default; // the item owns the menu

void Tray::update()
{
    const bool wanted = m_daemon->config()->group(u"General"_s).readEntry("ShowTrayIcon", true) && !m_daemon->barPresent()
        && m_daemon->state() != Daemon::State::Loading;
    if (!wanted) {
        delete m_sni;
        m_sni = nullptr;
        m_menu = nullptr; // owned by the item
        return;
    }
    if (!m_sni) {
        m_sni = new KStatusNotifierItem(u"tidedrop"_s, this);
        m_sni->setCategory(KStatusNotifierItem::ApplicationStatus);
        m_sni->setTitle(i18n("TideDrop"));
        m_sni->setStandardActionsEnabled(false);
        m_menu = new QMenu;
        connect(m_menu, &QMenu::aboutToShow, this, &Tray::buildMenu);
        m_sni->setContextMenu(m_menu);
        connect(m_sni, &KStatusNotifierItem::activateRequested, this, [this] {
            if (!m_daemon->configured())
                showSetup();
            else
                m_menu->popup(QCursor::pos());
        });
    }
    const bool active = m_daemon->state() == Daemon::State::Online && !m_daemon->paused();
    m_sni->setIconByName(active ? u"tidedrop-symbolic"_s : u"tidedrop-off-symbolic"_s);
    m_sni->setStatus(m_daemon->configured() ? KStatusNotifierItem::Active : KStatusNotifierItem::Passive);
    m_sni->setToolTip(u"tidedrop"_s, i18n("TideDrop"), m_daemon->statusText());
}
#else
Tray::~Tray()
{
    delete m_menu;
}

void Tray::update()
{
    // Always there once started: on Windows it's the only way to reach TideDrop.
    if (m_daemon->state() == Daemon::State::Loading && !m_icon)
        return;
    if (!m_icon) {
        m_icon = new QSystemTrayIcon(this);
        m_menu = new QMenu;
        connect(m_menu, &QMenu::aboutToShow, this, &Tray::buildMenu);
        m_icon->setContextMenu(m_menu);
        connect(m_icon, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason != QSystemTrayIcon::Trigger)
                return;
            if (!m_daemon->configured())
                showSetup();
            else
                m_menu->popup(QCursor::pos());
        });
        connect(m_icon, &QSystemTrayIcon::messageClicked, this, [this] {
            if (m_messagePath.isEmpty())
                return;
#ifdef Q_OS_WIN
            WinShell::showInFolder(m_messagePath);
#else
            QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(m_messagePath).absolutePath()));
#endif
        });
    }
    const bool active = m_daemon->state() == Daemon::State::Online && !m_daemon->paused();
    m_icon->setIcon(Icons::app(active));
    m_icon->setToolTip(i18n("TideDrop — %1", m_daemon->statusText()));
    m_icon->show();
}

void Tray::showMessage(const QString &title, const QString &text, const QString &path)
{
    if (!m_icon)
        update();
    if (!m_icon || !QSystemTrayIcon::supportsMessages()) {
        qInfo().noquote() << "tidedropd:" << title << "—" << text;
        return;
    }
    m_messagePath = path;
    m_icon->showMessage(title, path.isEmpty() ? text : i18n("%1\nClick to show it in its folder.", text), Icons::app(), 8000);
}

void Tray::activate()
{
    if (!m_daemon->configured())
        return showSetup();
    showMessage(i18n("TideDrop is running"), i18n("Find it in the notification area of the taskbar. Its menu has Send Files, your devices and Add Device."));
}
#endif

void Tray::buildMenu()
{
    m_menu->clear();
    m_menu->addSection(i18n("TideDrop — %1", m_daemon->statusText()));
    if (!m_daemon->configured()) {
        m_menu->addAction(i18n("Set Up…"), this, &Tray::showSetup);
    } else {
        auto *pause = m_menu->addAction(i18n("Sync Clipboard"));
        pause->setCheckable(true);
        pause->setChecked(!m_daemon->paused());
        connect(pause, &QAction::toggled, this, [this](bool on) {
            m_daemon->setPaused(!on);
        });
        m_menu->addAction(QIcon::fromTheme(u"document-send"_s), i18n("Send Files…"), this, &Tray::sendFiles);

        if (!m_daemon->recent().isEmpty()) {
            m_menu->addSection(i18n("Recent"));
            int n = 0;
            for (const auto &r : m_daemon->recent()) {
                if (++n > 8)
                    break;
                QString label = r.type == u"text"_s ? r.text.simplified().left(48) : r.type == u"image"_s ? i18n("Image") : r.name.section(u'/', -1);
                if (!r.from.isEmpty())
                    label = i18nc("item, from device", "%1 — %2", label, r.from);
                m_menu->addAction(label, this, [this, id = r.id] {
                    m_daemon->copyRecent(id);
                });
            }
        }

        m_menu->addSection(i18n("Devices"));
        for (const auto &d : m_daemon->devices()) {
            const bool self = d.id == m_daemon->deviceId();
            auto *sub = m_menu->addMenu(QIcon::fromTheme(self ? u"computer"_s : (d.online ? u"network-connect"_s : u"network-disconnect"_s)),
                                        self ? i18n("%1 (this device)", d.name) : d.name);
            if (self) {
                sub->addAction(i18n("Leave…"), this, [this] {
                    if (QMessageBox::question(nullptr, i18n("Leave TideDrop"),
                                              i18n("This device stops sharing a clipboard with your other devices and forgets the key. Leave?"))
                        != QMessageBox::Yes)
                        return;
                    m_daemon->leave([](const QString &error) {
                        if (!error.isEmpty())
                            QMessageBox::warning(nullptr, i18n("TideDrop"), error);
                    });
                });
            } else {
                sub->addAction(i18n("Remove…"), this, [this, id = d.id, name = d.name] {
                    if (QMessageBox::question(nullptr, i18n("Remove Device"),
                                              i18n("Remove “%1”? Your devices switch to a new key, so it can't read anything sent from now on.", name))
                        != QMessageBox::Yes)
                        return;
                    m_daemon->removeDevice(id, [](const QString &error) {
                        if (!error.isEmpty())
                            QMessageBox::warning(nullptr, i18n("TideDrop"), error);
                    });
                });
            }
        }
        m_menu->addAction(QIcon::fromTheme(u"list-add"_s), i18n("Add Device…"), this, &Tray::showAddDevice);
    }
    m_menu->addSeparator();
    if (!QStandardPaths::findExecutable(u"liquid-settings"_s).isEmpty()) {
        m_menu->addAction(QIcon::fromTheme(u"configure"_s), i18n("TideDrop Settings…"), this, [] {
            QProcess::startDetached(u"liquid-settings"_s, {u"tidedrop"_s});
        });
    } else {
        m_menu->addAction(QIcon::fromTheme(u"configure"_s), i18n("Settings…"), this, &Tray::showSettings);
    }
#if TIDEDROP_KDE
    m_menu->addAction(i18n("Hide Icon"), this, [this] {
        m_daemon->setOption(u"ShowTrayIcon"_s, false);
    });
#else
    m_menu->addAction(i18n("Quit TideDrop"), qApp, &QCoreApplication::quit);
#endif
}

void Tray::sendFiles()
{
    const QStringList files = QFileDialog::getOpenFileNames(nullptr, i18n("Send Files with TideDrop"));
    if (!files.isEmpty())
        m_daemon->sendFiles(files);
}

void Tray::showSetup()
{
    if (m_setup) {
        m_setup->raise();
        m_setup->activateWindow();
        return;
    }
    auto *dlg = new QDialog;
    m_setup = dlg;
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(i18n("Set Up TideDrop"));
    auto *layout = new QVBoxLayout(dlg);
    auto *intro = new QLabel(i18n("TideDrop shares your clipboard and sends files between your devices, end-to-end encrypted, through your own server."));
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto *tabs = new QTabWidget;
    QWidget *phonePage = buildPhoneJoinPage(dlg);
    tabs->addTab(phonePage, i18n("Pair with Phone"));

    auto *joinPage = new QWidget;
    auto *joinForm = new QFormLayout(joinPage);
    auto *link = new QLineEdit;
    link->setPlaceholderText(u"https://…/#pair=…"_s);
    auto *joinHelp = new QLabel(i18n("On a computer that's already set up, choose Add Device and paste its link here."));
    joinHelp->setWordWrap(true);
    joinForm->addRow(joinHelp);
    joinForm->addRow(i18n("Link:"), link);
    tabs->addTab(joinPage, i18n("Paste a Link"));

    auto *createPage = new QWidget;
    auto *createForm = new QFormLayout(createPage);
    auto *server = new QLineEdit;
    server->setPlaceholderText(u"tidedrop.example.com"_s);
    auto *token = new QLineEdit;
    token->setEchoMode(QLineEdit::Password);
    createForm->addRow(new QLabel(i18n("For your first device: the server's address and its registration token.")));
    createForm->addRow(i18n("Server:"), server);
    createForm->addRow(i18n("Registration token:"), token);
    tabs->addTab(createPage, i18n("First Device"));
    layout->addWidget(tabs);

    auto *error = new QLabel;
    error->setWordWrap(true);
    error->setStyleSheet(u"color: palette(highlight)"_s);
    error->hide();
    layout->addWidget(error);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(i18n("Set Up"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    // The phone page has buttons of its own.
    const auto updateOk = [=] {
        buttons->button(QDialogButtonBox::Ok)->setVisible(tabs->currentWidget() != phonePage);
    };
    connect(tabs, &QTabWidget::currentChanged, dlg, updateOk);
    updateOk();
    connect(dlg, &QDialog::finished, this, [this] {
        m_daemon->cancelPhoneJoin();
    });
    connect(buttons, &QDialogButtonBox::accepted, dlg, [=, this] {
        if (tabs->currentWidget() == phonePage)
            return;
        buttons->setEnabled(false);
        auto done = [=](const QString &err) {
            buttons->setEnabled(true);
            if (err.isEmpty())
                return dlg->accept();
            error->setText(err);
            error->show();
        };
        if (tabs->currentWidget() == joinPage)
            m_daemon->join(link->text(), done);
        else
            m_daemon->create(server->text(), token->text(), done);
    });
    dlg->show();
}

// Setup's Pair with Phone page: shows a code at once for a phone that's already set up to scan.
// When the phone answers, it shows the PIN the phone shows too, and pairs once the user has
// checked they're the same.
QWidget *Tray::buildPhoneJoinPage(QDialog *dlg)
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *help = new QLabel(i18n("On your phone, open TideDrop, tap Add a Computer and scan this code."));
    help->setWordWrap(true);
    help->setAlignment(Qt::AlignCenter);
    layout->addWidget(help);

    auto *qr = new QLabel;
    qr->setAlignment(Qt::AlignCenter);
    qr->setStyleSheet(u"background: white; padding: 12px"_s);
    qr->hide();
    layout->addWidget(qr, 0, Qt::AlignHCenter);

    // Once the phone has answered.
    auto *pinPanel = new QWidget;
    auto *pinLayout = new QVBoxLayout(pinPanel);
    auto *pinHelp = new QLabel(i18n("Your phone now shows a PIN. Pair only if it's this one:"));
    pinHelp->setWordWrap(true);
    pinHelp->setAlignment(Qt::AlignCenter);
    auto *pin = new QLabel;
    pin->setAlignment(Qt::AlignCenter);
    pin->setTextInteractionFlags(Qt::NoTextInteraction);
    QFont big = pin->font();
    big.setPointSizeF(big.pointSizeF() * 2.6);
    big.setBold(true);
    big.setLetterSpacing(QFont::PercentageSpacing, 115);
    pin->setFont(big);
    auto *pinButtons = new QHBoxLayout;
    auto *pair = new QPushButton(QIcon::fromTheme(u"dialog-ok"_s), i18n("Pair"));
    auto *different = new QPushButton(i18n("It's Different"));
    pinButtons->addStretch();
    pinButtons->addWidget(different);
    pinButtons->addWidget(pair);
    pinButtons->addStretch();
    pinLayout->addWidget(pinHelp);
    pinLayout->addWidget(pin);
    pinLayout->addLayout(pinButtons);
    pinPanel->hide();
    layout->addWidget(pinPanel);

    auto *status = new QLabel;
    status->setWordWrap(true);
    status->setAlignment(Qt::AlignCenter);
    layout->addWidget(status);
    layout->addStretch();

    // Which server: shown small, changed only when needed.
    auto *serverLine = new QLabel;
    serverLine->setAlignment(Qt::AlignCenter);
    serverLine->setTextFormat(Qt::RichText);
    auto *serverEdit = new QWidget;
    auto *serverRow = new QHBoxLayout(serverEdit);
    serverRow->setContentsMargins(0, 0, 0, 0);
    auto *server = new QLineEdit(m_daemon->lastServer());
    server->setPlaceholderText(u"tidedrop.example.com"_s);
    auto *show = new QPushButton(i18n("Show Code"));
    serverRow->addWidget(new QLabel(i18n("Server:")));
    serverRow->addWidget(server, 1);
    serverRow->addWidget(show);
    serverEdit->hide();
    layout->addWidget(serverLine);
    layout->addWidget(serverEdit);

    auto *error = new QLabel;
    error->setWordWrap(true);
    error->setStyleSheet(u"color: palette(highlight)"_s);
    error->hide();
    layout->addWidget(error);
    const auto showError = [error](const QString &text) {
        error->setText(text);
        error->setVisible(!text.isEmpty());
    };

    auto shownLink = std::make_shared<QString>();
    const auto refresh = [=, this] {
        const auto state = m_daemon->phoneJoinState();
        const bool waiting = state == Daemon::PhoneJoin::Waiting;
        const bool needPin = state == Daemon::PhoneJoin::NeedPin;
        const QString link = m_daemon->phoneJoinLink();
        if (waiting && link != *shownLink) {
            *shownLink = link;
            qr->setPixmap(QPixmap::fromImage(qrCode(link, 280)));
        }
        qr->setVisible(waiting);
        help->setVisible(waiting);
        pinPanel->setVisible(needPin);
        if (needPin) {
            const QString p = m_daemon->phoneJoinPin();
            pin->setText(p.size() == 6 ? p.left(3) + u' ' + p.mid(3) : p);
            pair->setFocus();
        }
        status->setText(waiting ? i18n("Waiting for your phone…") : QString());
        if (state == Daemon::PhoneJoin::Failed)
            showError(m_daemon->phoneJoinError());
        const QString host = QUrl(m_daemon->lastServer()).host();
        serverLine->setText(host.isEmpty() ? QString() : i18n("Server: %1 · <a href=\"change\">Change…</a>", host.toHtmlEscaped()));
        serverLine->setVisible(!host.isEmpty() && !serverEdit->isVisible() && !needPin);
    };
    connect(m_daemon, &Daemon::Changed, page, [refresh](const QString &what) {
        if (what == u"phonejoin"_s)
            refresh();
    });

    const auto start = [=, this](const QString &serverText) {
        showError({});
        QString err;
        m_daemon->startPhoneJoin(serverText, &err);
        if (!err.isEmpty()) {
            serverEdit->show();
            showError(err);
        } else {
            serverEdit->hide();
        }
        refresh();
        dlg->adjustSize();
    };
    connect(serverLine, &QLabel::linkActivated, page, [=] {
        serverLine->hide();
        serverEdit->show();
        server->setFocus();
        server->selectAll();
    });
    connect(show, &QPushButton::clicked, page, [=] {
        start(server->text());
    });
    connect(server, &QLineEdit::returnPressed, show, &QPushButton::click);

    connect(pair, &QPushButton::clicked, page, [=, this] {
        pair->setEnabled(false);
        different->setEnabled(false);
        showError({});
        m_daemon->acceptPhoneJoin([=](const QString &err) {
            pair->setEnabled(true);
            different->setEnabled(true);
            if (err.isEmpty())
                return dlg->accept();
            start(QString());
            showError(i18n("%1 Scan the new code to try again.", err));
        });
    });
    connect(different, &QPushButton::clicked, page, [=] {
        // Someone else may have answered the code first. Throw their key away.
        start(QString());
        showError(i18n("Nothing was set up. Scan the new code with your phone."));
    });

    // Straight away, so opening setup and scanning is all it takes.
    if (m_daemon->lastServer().isEmpty()) {
        serverEdit->show();
        refresh();
    } else {
        start(QString());
    }
    return page;
}

void Tray::showAddDevice()
{
    if (m_addDevice) {
        m_addDevice->raise();
        m_addDevice->activateWindow();
        return;
    }
    const QString link = m_daemon->pairingLink();
    if (link.isEmpty())
        return;
    auto *dlg = new QDialog;
    m_addDevice = dlg;
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(i18n("Add Device"));
    auto *layout = new QVBoxLayout(dlg);
    auto *text = new QLabel(i18n("On an iPhone, scan this code with the Camera. On a computer, paste the link into TideDrop's setup.\n"
                                 "Anyone with this link can read what your devices share, so only use it on your own devices."));
    text->setWordWrap(true);
    layout->addWidget(text);
    const QImage qr = qrCode(link, 280);
    if (!qr.isNull()) {
        auto *img = new QLabel;
        img->setPixmap(QPixmap::fromImage(qr));
        img->setAlignment(Qt::AlignCenter);
        img->setStyleSheet(u"background: white; padding: 12px"_s);
        layout->addWidget(img);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *copy = buttons->addButton(i18n("Copy Link"), QDialogButtonBox::ActionRole);
    connect(copy, &QPushButton::clicked, dlg, [link] {
        // Straight to the system clipboard; it's marked so tidedropd never syncs it.
        auto *mime = new QMimeData;
        mime->setText(link);
        Clipboard::markSecret(mime);
        QApplication::clipboard()->setMimeData(mime);
    });
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    layout->addWidget(buttons);
    dlg->show();
}

void Tray::showSettings()
{
    if (m_settings) {
        m_settings->raise();
        m_settings->activateWindow();
        return;
    }
    const ConfigGroup g = m_daemon->config()->group(u"General"_s);
    auto *dlg = new QDialog;
    m_settings = dlg;
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setWindowTitle(i18n("TideDrop Settings"));
    auto *form = new QFormLayout(dlg);

    auto *name = new QLineEdit(m_daemon->deviceName());
    form->addRow(i18n("This device's name:"), name);

    auto *folder = new QLineEdit(QDir::toNativeSeparators(
        g.readEntry("DownloadDir", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation))));
    auto *browse = new QPushButton(i18n("Browse…"));
    connect(browse, &QPushButton::clicked, dlg, [dlg, folder] {
        const QString dir = QFileDialog::getExistingDirectory(dlg, i18n("Save Received Files In"), QDir::fromNativeSeparators(folder->text()));
        if (!dir.isEmpty())
            folder->setText(QDir::toNativeSeparators(dir));
    });
    auto *folderRow = new QHBoxLayout;
    folderRow->addWidget(folder);
    folderRow->addWidget(browse);
    form->addRow(i18n("Save received files in:"), folderRow);

    auto *syncText = new QCheckBox(i18n("Share copied text"));
    syncText->setChecked(g.readEntry("SyncText", true));
    auto *syncImages = new QCheckBox(i18n("Share copied images"));
    syncImages->setChecked(g.readEntry("SyncImages", true));
    form->addRow(i18n("Clipboard:"), syncText);
    form->addRow(QString(), syncImages);
#ifdef Q_OS_WIN
    auto *startAtLogin = new QCheckBox(i18n("Start TideDrop when I sign in"));
    startAtLogin->setChecked(g.readEntry("StartAtLogin", true));
    form->addRow(QString(), startAtLogin);
#endif

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dlg, [=, this] {
        const ConfigGroup now = m_daemon->config()->group(u"General"_s);
        const auto set = [this, &now](const QString &key, const QVariant &value, const QVariant &current) {
            if (value != current)
                m_daemon->setOption(key, value);
        };
        if (!name->text().trimmed().isEmpty())
            set(u"DeviceName"_s, name->text().trimmed(), m_daemon->deviceName());
        const QString dir = QDir::fromNativeSeparators(folder->text().trimmed());
        if (!dir.isEmpty())
            set(u"DownloadDir"_s, dir, now.readEntry("DownloadDir", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)));
        set(u"SyncText"_s, syncText->isChecked(), now.readEntry("SyncText", true));
        set(u"SyncImages"_s, syncImages->isChecked(), now.readEntry("SyncImages", true));
#ifdef Q_OS_WIN
        set(u"StartAtLogin"_s, startAtLogin->isChecked(), now.readEntry("StartAtLogin", true));
#endif
        dlg->accept();
    });
    dlg->show();
}
