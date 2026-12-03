// SPDX-License-Identifier: GPL-3.0-or-later
#include "tray.h"

#include "daemon.h"

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QStandardPaths>
#include <QTabWidget>
#include <QVBoxLayout>

#include <KConfigGroup>
#include <KLocalizedString>
#include <KStatusNotifierItem>

#include <Prison/Barcode>

using namespace Qt::Literals::StringLiterals;

Tray::Tray(Daemon *daemon)
    : QObject(daemon)
    , m_daemon(daemon)
{
}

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
    }
    m_menu->addAction(i18n("Hide Icon"), this, [this] {
        m_daemon->setOption(u"ShowTrayIcon"_s, false);
    });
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
    auto *joinPage = new QWidget;
    auto *joinForm = new QFormLayout(joinPage);
    auto *link = new QLineEdit;
    link->setPlaceholderText(u"https://…/#pair=…"_s);
    joinForm->addRow(new QLabel(i18n("On a device that's already set up, choose Add Device and paste its link here.")));
    joinForm->addRow(i18n("Link:"), link);
    tabs->addTab(joinPage, i18n("Join Your Devices"));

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
    connect(buttons, &QDialogButtonBox::accepted, dlg, [=, this] {
        buttons->setEnabled(false);
        auto done = [=](const QString &err) {
            buttons->setEnabled(true);
            if (err.isEmpty())
                return dlg->accept();
            error->setText(err);
            error->show();
        };
        if (tabs->currentIndex() == 0)
            m_daemon->join(link->text(), done);
        else
            m_daemon->create(server->text(), token->text(), done);
    });
    dlg->show();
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
    auto qr = Prison::Barcode::create(Prison::QRCode);
    if (qr) {
        qr->setData(link);
        auto *img = new QLabel;
        img->setPixmap(QPixmap::fromImage(qr->toImage(QSizeF(280, 280))));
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
        mime->setData(u"x-kde-passwordManagerHint"_s, "secret");
        QApplication::clipboard()->setMimeData(mime);
    });
    connect(buttons, &QDialogButtonBox::rejected, dlg, &QDialog::reject);
    layout->addWidget(buttons);
    dlg->show();
}
