/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2025 Deskflow Developers
 * SPDX-FileCopyrightText: (C) 2024 - 2026 Chris Rizzitello <sithord48@gmail.com>
 * SPDX-FileCopyrightText: (C) 2012 - 2024 Synergy App Ltd
 * SPDX-FileCopyrightText: (C) 2008 Volker Lanz <vl@fidra.de>
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "MainWindow.h"
#include "gui/clipboard/ClipboardPopup.h"
#include "gui/clipboard/HistoryModel.h"
#include "gui/clipboard/HotkeyText.h"
#include "ui_MainWindow.h"

#include "Diagnostic.h"
#include "StyleUtils.h"

#include "dialogs/AboutDialog.h"
#include "dialogs/ClientConfigDialog.h"
#include "dialogs/FingerprintDialog.h"
#include "dialogs/HelpDialog.h"
#include "dialogs/ServerConfigDialog.h"
#include "dialogs/SettingsDialog.h"

#include "common/PlatformInfo.h"
#include "common/Settings.h"
#include "common/UrlConstants.h"
#include "common/VersionInfo.h"
#include "gui/Messages.h"
#include "gui/TrayIcon.h"
#include "gui/TlsUtility.h"
#include "gui/core/CoreProcess.h"
#include "gui/ipc/DaemonIpcClient.h"
#include "gui/widgets/LogDock.h"
#include "net/FingerprintDatabase.h"
#include "widgets/StatusBar.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPixmap>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkInterface>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScreen>
#include <QScrollBar>
#include <QStackedWidget>
#include <QStringList>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>

#include <memory>

#if defined(Q_OS_MACOS)
#include <ApplicationServices/ApplicationServices.h>
#endif

using namespace deskflow::gui;

MainWindow::MainWindow()
    : ui{std::make_unique<Ui::MainWindow>()},
      m_coreProcess(m_serverConfig),
      m_trayIcon{new TrayIcon(this)},
      m_guiDupeChecker{new QLocalServer(this)},
      m_daemonIpcClient{new ipc::DaemonIpcClient(this)},
      m_logDock{new LogDock(this)},
      m_statusBar{new StatusBar(this)},
      m_menuFile{new QMenu(this)},
      m_menuEdit{new QMenu(this)},
      m_menuView{new QMenu(this)},
      m_menuHelp{new QMenu(this)},
      m_actionAbout{new QAction(this)},
      m_actionMinimize{new QAction(this)},
      m_actionQuit{new QAction(this)},
      m_actionTrayQuit{new QAction(this)},
      m_actionRestore{new QAction(this)},
      m_actionSettings{new QAction(this)},
      m_actionStartCore{new QAction(this)},
      m_actionRestartCore{new QAction(this)},
      m_actionStopCore{new QAction(this)},
      m_actionShowHelp{new QAction(this)},
      m_networkMonitor{new NetworkMonitor(this)}
{
  ui->setupUi(this);

  setWindowIcon(QIcon::fromTheme(kRevFqdnName));

  addDockWidget(Qt::BottomDockWidgetArea, m_logDock);
  setupSections();

  // Setup Actions
  m_actionAbout->setMenuRole(QAction::AboutRole);
  m_actionAbout->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::HelpAbout));

  m_actionMinimize->setIcon(QIcon::fromTheme(QStringLiteral("window-minimize-pip")));
  m_actionRestore->setIcon(QIcon::fromTheme(QStringLiteral("window-restore-pip")));

  if (!deskflow::platform::isWindows()) {
    m_actionQuit->setShortcut(QKeySequence::Quit);
    m_actionTrayQuit->setShortcut(QKeySequence::Quit);
  }

  m_actionQuit->setIcon(QIcon::fromTheme("application-exit"));
  m_actionQuit->setMenuRole(QAction::QuitRole);

  m_actionTrayQuit->setIcon(QIcon::fromTheme("application-exit"));
  m_actionTrayQuit->setMenuRole(QAction::NoRole);

  m_actionSettings->setIcon(QIcon::fromTheme(QStringLiteral("configure")));
  m_actionSettings->setMenuRole(QAction::PreferencesRole);
  m_actionSettings->setShortcut(QKeySequence::Preferences);

  m_actionStartCore->setIcon(QIcon::fromTheme(QStringLiteral("system-run")));
  m_actionStartCore->setMenuRole(QAction::NoRole);

  m_actionRestartCore->setVisible(false);
  m_actionRestartCore->setIcon(QIcon::fromTheme(QStringLiteral("view-refresh")));
  m_actionRestartCore->setMenuRole(QAction::NoRole);

  m_actionStopCore->setIcon(QIcon::fromTheme(QIcon::ThemeIcon::ProcessStop));
  m_actionStopCore->setMenuRole(QAction::NoRole);

  m_actionShowHelp->setIcon(QIcon::fromTheme(QStringLiteral("question")));
  m_actionShowHelp->setMenuRole(QAction::NoRole);
  m_actionShowHelp->setShortcut(QKeySequence::HelpContents);

  // Setup the Instance Checking
  // In case of a previous crash remove first
  QLocalServer::removeServer(m_guiSocketName);
  m_guiDupeChecker->listen(m_guiSocketName);

  createMenuBar();
  setupControls();
  updateText();
  connectSlots();
  setupClipboardHistory();
  setupTrayIcon();
  updateComputerName();
  setHelpFilePath();

  qDebug().noquote() << "active settings path:" << Settings::settingsPath();

  // Force generation of a certificate on the host
  if (TlsUtility::isEnabled()) {
    if (Settings::value(Settings::Security::KeySize).toInt() < 2048) {
      QMessageBox::information(
          this, kAppName,
          tr("Your current TLS key is smaller than the minimum allowed size, A new key 2048-bit key will be generated.")
      );
      Settings::setValue(Settings::Security::KeySize, 2048);
    }
    if (!TlsUtility::isCertValid()) {
      generateCertificate();
    } else {
      m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
    }
  }

  applyConfig();
  m_statusBar->setSecurityIcon(TlsUtility::isEnabled());
  restoreWindow();

#ifdef Q_OS_MACOS
  // Route native quits (Cmd+Q / Apple menu Quit / Dock "Quit") to the usual close-to-tray decision instead.
  installQuitHandler([this] { return !maybeHideToTray(); });
#endif
}
MainWindow::~MainWindow()
{
  // Stop network monitoring
  if (m_networkMonitor) {
    m_networkMonitor->stopMonitoring();
  }

  m_guiDupeChecker->close();
  m_coreProcess.cleanup();
}

void MainWindow::restoreWindow()
{
  auto windowGeometry = Settings::value(Settings::Gui::WindowGeometry).toRect();
  const auto totalGeometry = QGuiApplication::primaryScreen()->availableGeometry();
  if (!windowGeometry.isValid()) {
    adjustSize();
    windowGeometry = geometry();
  } else {
    setGeometry(windowGeometry);
  }
  m_expandedSize = geometry().size();

  if (!totalGeometry.contains(windowGeometry)) {
    QRect screenGeometry = QGuiApplication::primaryScreen()->geometry();
    move(screenGeometry.center() - rect().center());
  }

  if (!Settings::value(Settings::Gui::LogExpanded).toBool())
    setFixedSize(size());
}

void MainWindow::setupControls()
{
  secureSocket(false);

  ui->btnConfigureServer->setIcon(QIcon::fromTheme(QStringLiteral("configure")));
  ui->btnConfigureClient->setIcon(QIcon::fromTheme(QStringLiteral("configure")));

  if (Settings::value(Settings::Core::LastVersion).toString() != kVersion) {
    Settings::setValue(Settings::Core::LastVersion, kVersion);
  }

  if (!Settings::value(Settings::Gui::LogExpanded).toBool()) {
    m_logDock->hide();
  }

  ui->serverOptions->setVisible(false);
  ui->clientOptions->setVisible(false);

  const auto coreMode = Settings::value(Settings::Core::CoreMode).value<Settings::CoreMode>();
  ui->rbModeClient->setChecked(coreMode == Settings::CoreMode::Client);
  ui->rbModeServer->setChecked(coreMode == Settings::CoreMode::Server);

  ui->lineEditName->setValidator(new QRegularExpressionValidator(m_nameRegEx, this));
  ui->lineEditName->setVisible(false);
  ui->lineEditName->installEventFilter(this);

  if (deskflow::platform::isMac()) {
    ui->rbModeServer->setAttribute(Qt::WA_MacShowFocusRect, false);
    ui->rbModeClient->setAttribute(Qt::WA_MacShowFocusRect, false);
    ui->btnSaveServerConfig->setFixedWidth(ui->btnSaveServerConfig->height());
  } else {
    ui->btnSaveServerConfig->setIconSize(QSize(22, 22));
  }
  setStatusBar(m_statusBar);
}

//////////////////////////////////////////////////////////////////////////////
// Begin slots
//////////////////////////////////////////////////////////////////////////////

// remember: using queued connection allows the render loop to run before
// executing the slot. the default is to instantly call the slot when the
// signal is emitted from the thread that owns the receiver's object.
void MainWindow::connectSlots()
{
  connect(Settings::instance(), &Settings::serverSettingsChanged, this, &MainWindow::serverConfigSaving);
  connect(Settings::instance(), &Settings::settingsChanged, this, &MainWindow::settingsChanged);

  connect(&m_coreProcess, &CoreProcess::error, this, &MainWindow::coreProcessError);
  connect(&m_coreProcess, &CoreProcess::logLine, this, &MainWindow::handleLogLine);
  connect(
      &m_coreProcess, &CoreProcess::processStateChanged, this, &MainWindow::coreProcessStateChanged,
      Qt::QueuedConnection
  );
  connect(&m_coreProcess, &CoreProcess::connectionStateChanged, this, &MainWindow::coreConnectionStateChanged);
  connect(&m_coreProcess, &CoreProcess::secureSocket, this, &MainWindow::secureSocket);
  connect(
      &m_coreProcess, &CoreProcess::daemonIpcClientConnectionFailed, this, &MainWindow::daemonIpcClientConnectionFailed
  );
  connect(&m_coreProcess, &CoreProcess::securityLevelChanged, m_statusBar, &StatusBar::setSecurityLevel);

  // fork: link latency samples are UI data, not log lines
  connect(&m_coreProcess, &CoreProcess::linkStatus, this, &MainWindow::handleLinkStatus);

  connect(m_actionAbout, &QAction::triggered, this, &MainWindow::openAboutDialog);
  connect(m_actionMinimize, &QAction::triggered, this, &MainWindow::hide);

  connect(m_actionQuit, &QAction::triggered, this, &MainWindow::close);
  connect(m_actionTrayQuit, &QAction::triggered, this, &MainWindow::close);
  connect(m_actionRestore, &QAction::triggered, this, [this] {
    showSection(0); // fork: "Open Deskflow" shows the status
    showAndActivate();
  });
  connect(m_actionSettings, &QAction::triggered, this, &MainWindow::openSettings);
  connect(m_actionStartCore, &QAction::triggered, this, &MainWindow::startCore);
  connect(m_actionRestartCore, &QAction::triggered, this, &MainWindow::resetCore);
  connect(m_actionStopCore, &QAction::triggered, this, &MainWindow::stopCore);
  connect(m_actionShowHelp, &QAction::triggered, this, &MainWindow::showHelpViewer);

  // Mac os tray will only show a menu
  if (!deskflow::platform::isMac())
    connect(m_trayIcon, &TrayIcon::activated, this, &MainWindow::trayIconActivated);

  connect(&m_coreProcess, &CoreProcess::connectedClientsChanged, this, &MainWindow::serverClientsChanged);
  connect(&m_coreProcess, &CoreProcess::unrecognisedClient, this, &MainWindow::handleUnrecognisedClient);
  connect(&m_coreProcess, &CoreProcess::connectionRefused, this, &MainWindow::handleConnectionRefused);
  connect(&m_coreProcess, &CoreProcess::retryIn, this, &MainWindow::updateTimeoutDelay);
  connect(&m_coreProcess, &CoreProcess::peerFingerprint, this, &MainWindow::handlePeerFingerprint);
  connect(&m_coreProcess, &CoreProcess::missingKeyboardLayouts, this, &MainWindow::handleMissingKeyboardLayouts);

  if (Settings::value(Settings::Gui::AutoStartCore).toBool()) {
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger, Qt::UniqueConnection);
  } else {
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger, Qt::UniqueConnection);
  }

  connect(ui->btnRestartCore, &QPushButton::clicked, this, &MainWindow::resetCore);

  connect(ui->lineHostname, &QLineEdit::returnPressed, ui->btnRestartCore, &QPushButton::click);
  connect(ui->lineHostname, &QLineEdit::textChanged, this, &MainWindow::remoteHostChanged);

  connect(ui->btnSaveServerConfig, &QPushButton::clicked, this, &MainWindow::saveServerConfig);
  connect(ui->btnConfigureServer, &QPushButton::clicked, this, [this] { showConfigureServer(""); });
  connect(ui->btnConfigureClient, &QPushButton::clicked, this, [this] { showConfigureClient(); });
  connect(ui->lblComputerName, &QLabel::linkActivated, this, &MainWindow::openSettings);

  connect(ui->rbModeServer, &QRadioButton::toggled, this, &MainWindow::coreModeToggled);
  connect(ui->rbModeClient, &QRadioButton::toggled, this, &MainWindow::coreModeToggled);

  connect(m_logDock->toggleViewAction(), &QAction::toggled, this, &MainWindow::toggleLogVisible);

  connect(m_statusBar, &StatusBar::requestShowMyFingerprints, this, &MainWindow::showMyFingerprint);
  connect(m_statusBar, &StatusBar::requestUpdateVersion, this, &MainWindow::openGetNewVersionUrl);
  connect(&m_versionChecker, &VersionChecker::updateFound, m_statusBar, &StatusBar::updateFound);

  connect(m_guiDupeChecker, &QLocalServer::newConnection, this, &MainWindow::handleGuiInstance);

  connect(ui->btnEditName, &QPushButton::clicked, this, &MainWindow::showHostNameEditor);

  connect(ui->lineEditName, &QLineEdit::editingFinished, this, &MainWindow::setHostName);

  connect(m_networkMonitor, &NetworkMonitor::ipAddressesChanged, this, &MainWindow::updateIpLabel);
}

void MainWindow::toggleLogVisible(bool visible)
{
  // When the main window is hidden e.g. close to tray / minimized), this also triggers the log visibility toggle,
  // but we don't want to hide the log in this case since we would need to un-hide it when the window is shown again.
  if (m_switchingSection || m_section != 0) {
    return; // fork: the settings sections hide the log without changing the setting
  }
  if (!isVisible() || isMinimized()) {
    qDebug() << "not toggling log, window not visible";
    return;
  }

  setFixedSize(16777215, 16777215);
  Settings::setValue(Settings::Gui::LogExpanded, visible);
  if (visible) {
    if (m_logDock->isFloating()) {
      adjustSize();
      setFixedSize(size());
    } else {
      QTimer::singleShot(15, this, [&] { resize(m_expandedSize); });
    }
  } else {
    if (!m_logDock->isFloating()) {
      m_expandedSize = geometry().size();
    }
    m_logDock->hide();
    if (!m_logDock->isFloating()) {
      adjustSize();
    }
    setFixedSize(size());
  }
  Settings::setValue(Settings::Gui::WindowGeometry, geometry());
}

void MainWindow::settingsChanged(const QString &key)
{
  if (key == Settings::Log::Level) {
    m_coreProcess.applyLogLevel();
    return;
  }

  if (key == Settings::Core::ComputerName)
    updateComputerName();

  if ((key == Settings::Security::Certificate) || (key == Settings::Security::KeySize) ||
      (key == Settings::Security::TlsEnabled) || (key == Settings::Security::CheckPeers)) {
    if (TlsUtility::isEnabled()) {
      if (!TlsUtility::isCertValid()) {
        qWarning() << tr("invalid certificate, generating a new one");
        TlsUtility::generateCertificate();
      }
      m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
      updateFingerprintButton();
    }
    updateSecurityIcon(m_statusBar->securityIconVisible());
    return;
  }
}

void MainWindow::serverConfigSaving()
{
  m_serverConfig.commit();
}

void MainWindow::trayIconActivated(QSystemTrayIcon::ActivationReason reason)
{
  if (reason != QSystemTrayIcon::Trigger && reason != QSystemTrayIcon::MiddleClick)
    return;
  isVisible() ? hide() : showAndActivate();
}

void MainWindow::coreProcessError(CoreProcess::Error error)
{
  if (error == CoreProcess::Error::AddressMissing) {
    QMessageBox::warning(
        this, tr("Address missing"), tr("Please enter the hostname or IP address of the other computer.")
    );
  } else if (error == CoreProcess::Error::StartFailed) {
    show();
    auto message = tr("The Core executable could not be started.\n"
                      "Please check if you have sufficient permissions to run %1.")
                       .arg(kCoreBinName);

    if (Settings::value(Settings::Core::CoreMode) == Settings::CoreMode::Server) {
      const auto mode =
          Settings::value(Settings::Server::ExternalConfigFile).toBool() ? tr("read") : tr("read and write");
      message.append(tr("\nAdditionally, check you are able to %1 the server config file: %2")
                         .arg(mode, Settings::serverConfigFile()));
    }
    QMessageBox::warning(this, kAppName, message);
  }
}

void MainWindow::startCore()
{
  // Save current IP state when server starts
  if (m_coreProcess.mode() == CoreMode::Server && Settings::value(Settings::Core::Interface).toString().isEmpty()) {
    m_serverStartIPs = NetworkMonitor::validAddresses();
    m_serverStartSuggestedIP = m_serverStartIPs.isEmpty() ? "" : m_serverStartIPs.first();
  }

  m_actionStartCore->setVisible(false);
  m_actionRestartCore->setVisible(true);
  m_coreProcess.start();
}

void MainWindow::stopCore()
{
  qDebug() << "stopping core process";
  m_coreProcess.stop();
  m_actionStartCore->setVisible(true);
  m_actionRestartCore->setVisible(false);
}

void MainWindow::clearSettings()
{
  qDebug() << "clearing settings";

  m_networkMonitor->stopMonitoring();

  disconnect(&m_coreProcess, nullptr, this, nullptr);
  disconnect(&m_versionChecker, nullptr, this, nullptr);
  disconnect(m_guiDupeChecker, nullptr, this, nullptr);
  disconnect(m_trayIcon, nullptr, this, nullptr);
  disconnect(m_logDock->toggleViewAction(), nullptr, this, nullptr);

  m_coreProcess.stop();
  m_coreProcess.clearSettings();

  m_linkStatusServerRunning = false;
  m_linkStatusByClient.clear();
  m_linkHistory.clear();
  m_linkResent.clear();
  refreshLinkStatusActions();

  m_saveOnExit = false;
  diagnostic::clearSettings(true);
}

bool MainWindow::saveServerConfig()
{
  QString fileName = QFileDialog::getSaveFileName(this, tr("Save server configuration as..."));

  if (!fileName.isEmpty() && !m_serverConfig.save(fileName)) {
    QMessageBox::warning(this, tr("Save failed"), tr("Could not save server configuration to file."));
    return true;
  }

  return false;
}

void MainWindow::openAboutDialog()
{
  AboutDialog about(this);
  about.exec();
}

void MainWindow::openGetNewVersionUrl() const
{
  QDesktopServices::openUrl(QUrl(kUrlDownload));
}

void MainWindow::openSettings()
{
  // fork: the settings are sections of this window (General first), never a second window
  if (!isVisible())
    restoreWindow(); // where the window was, before the settings page sizes it
  if (m_section == 0)
    showSection(1);
  m_settingsPage->reloadIfUnmodified();
  showAndActivate();
}

void MainWindow::setupSections()
{
  m_settingsPage = new SettingsDialog(this, m_serverConfig);
  m_settingsPage->embed();
  connect(m_settingsPage, &SettingsDialog::importMaccyRequested, this, [this](const QString &path) {
    const auto arg = QString::fromLatin1(
        path.toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)
    );
    if (!m_coreProcess.sendClipboardCommand(QStringLiteral("clipImportMaccy"), arg)) {
      QMessageBox::information(this, kAppName, tr("Start %1 first: the history is kept by its core.").arg(kAppName));
    }
  });
  connect(m_settingsPage, &SettingsDialog::requestRemoveAllSettings, this, &MainWindow::clearSettings);
  connect(m_settingsPage, &QDialog::accepted, this, [this] {
    Settings::save();
    applyConfig();
    if (m_coreProcess.isStarted()) {
      m_coreProcess.restart();
    }
  });

  m_sectionBar = new QTabBar(this);
  m_sectionBar->setDrawBase(false);
  m_sectionBar->setExpanding(false);
  m_sectionBar->addTab(QString());
  for (int i = 0; i < m_settingsPage->sectionCount(); ++i)
    m_sectionBar->addTab(QString());
  updateSectionTitles();

  m_sectionPages = new QStackedWidget(this);
  auto *status = takeCentralWidget();
  m_sectionPages->addWidget(status);
  m_sectionPages->addWidget(m_settingsPage);
  m_settingsPage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);

  auto *container = new QWidget(this);
  auto *layout = new QVBoxLayout(container);
  layout->setContentsMargins(0, 6, 0, 0);
  layout->setSpacing(6);
  layout->addWidget(m_sectionBar, 0, Qt::AlignHCenter);
  layout->addWidget(m_sectionPages);
  setCentralWidget(container);

  connect(m_sectionBar, &QTabBar::currentChanged, this, &MainWindow::showSection);
}

void MainWindow::updateSectionTitles()
{
  if (m_sectionBar == nullptr)
    return;
  m_sectionBar->setTabText(0, tr("&Status"));
  for (int i = 0; i < m_settingsPage->sectionCount(); ++i)
    m_sectionBar->setTabText(i + 1, m_settingsPage->sectionTitle(i));
}

void MainWindow::showSection(int index)
{
  if (index == m_section) {
    if (index > 0)
      m_settingsPage->showSection(index - 1);
    return;
  }
  m_switchingSection = true;
  auto *status = m_sectionPages->widget(0);
  const auto unlock = [this] {
    setMinimumSize(0, 0);
    setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
  };

  if (index == 0) {
    // back to the status: its own size, and the log as it was
    m_settingsPage->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    status->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    m_sectionPages->setCurrentIndex(0);
    unlock();
    const bool logExpanded = Settings::value(Settings::Gui::LogExpanded).toBool();
    if (logExpanded)
      m_logDock->show();
    resize(m_statusSize);
    if (!logExpanded)
      setFixedSize(m_statusSize);
  } else {
    if (m_section == 0) {
      m_statusSize = size();
      m_logDock->hide(); // the log belongs to the status; LogExpanded is left as it is
    }
    m_settingsPage->showSection(index - 1);
    status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    m_settingsPage->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    m_sectionPages->setCurrentIndex(1);
    m_settingsPage->reloadIfUnmodified();
    unlock();
    centralWidget()->layout()->activate();
    const auto hint = sizeHint();
    resize(qMax(m_statusSize.width(), hint.width()), hint.height());
  }

  m_section = index;
  {
    const QSignalBlocker block(m_sectionBar);
    m_sectionBar->setCurrentIndex(index);
  }
  m_switchingSection = false;
}

void MainWindow::resetCore()
{
  m_coreProcess.restart();
}

void MainWindow::showMyFingerprint()
{
  FingerprintDialog fingerprintDialog(this, m_fingerprint);
  fingerprintDialog.exec();
}

void MainWindow::coreModeToggled(bool checked)
{
  // this method is called when rbClient or rbServer toggles
  // with both being in the same group one must be turned on if the other is turned off
  // only react to toggle on to avoid calling everything twice when the user switches modes
  if (!checked)
    return;

  Settings::CoreMode mode = Settings::CoreMode::None;

  if (ui->rbModeServer->isChecked())
    mode = Settings::CoreMode::Server;
  if (ui->rbModeClient->isChecked())
    mode = Settings::CoreMode::Client;

  qDebug() << QStringLiteral("change mode to: %1").arg(QVariant::fromValue(mode).toString());

  if (m_coreProcess.isStarted() && m_coreProcess.mode() != mode)
    m_coreProcess.stop();
  m_coreProcess.setMode(mode);

  Settings::setValue(Settings::Core::CoreMode, mode);
  Settings::save();

  updateModeControls();
}

void MainWindow::updateModeControls()
{
  const auto mode = m_coreProcess.mode();
  const bool isServer = mode == Settings::CoreMode::Server;
  const bool isClient = mode == Settings::CoreMode::Client;

  ui->serverOptions->setVisible(isServer);
  ui->clientOptions->setVisible(isClient);
  ui->lblNoMode->setVisible(!isServer && !isClient);
  toggleCanRunCore(canRunCore());

  ui->lblIpAddresses->setVisible(
      (isClient && !Settings::value(Settings::Core::Interface).toString().isEmpty()) || isServer
  );

  if (ui->lblIpAddresses->isVisible())
    updateNetworkInfo();

  if (isServer) {
    m_networkMonitor->startMonitoring();
  } else {
    m_networkMonitor->stopMonitoring();
  }

  if (isServer || isClient)
    updateModeControlLabels();
}

void MainWindow::updateModeControlLabels()
{
  const bool isServer = m_coreProcess.mode() == CoreMode::Server;
  const bool isStarted = m_coreProcess.isStarted();

  QString startText;
  QString stopText;
  QIcon startIcon;
  QIcon stopIcon;

  if (isServer) {
    startText = tr("Start");
    stopText = tr("Stop");
    startIcon = QIcon::fromTheme(QStringLiteral("system-run"));
    stopIcon = QIcon::fromTheme(QIcon::ThemeIcon::ProcessStop);
  } else {
    startText = tr("Connect");
    stopText = tr("Disconnect");
    startIcon = QIcon::fromTheme(QStringLiteral("network-connect"));
    stopIcon = QIcon::fromTheme(QStringLiteral("network-disconnect"));
  }

  m_actionStartCore->setText(startText);
  m_actionStartCore->setIcon(startIcon);
  m_actionStopCore->setText(stopText);
  m_actionStopCore->setIcon(stopIcon);

  if (isStarted) {
    ui->btnToggleCore->setText(stopText);
    ui->btnToggleCore->setIcon(stopIcon);
  } else {
    ui->btnToggleCore->setText(startText);
    ui->btnToggleCore->setIcon(startIcon);
  }
}

void MainWindow::updateSecurityIcon(bool visible)
{
  m_statusBar->setSecurityIconVisible(visible);
  if (!visible)
    return;
  m_statusBar->setSecurityIcon(TlsUtility::isEnabled());
}

void MainWindow::updateNetworkInfo()
{
  const auto mode = m_coreProcess.mode();
  if (mode == CoreMode::None) {
    return;
  }

  if (mode == CoreMode::Server)
    updateIpLabel(NetworkMonitor::validAddresses());
  else
    updateIpLabel({Settings::value(Settings::Core::Interface).toString()});
}

void MainWindow::serverConnectionConfigureClient(const QString &clientName)
{
  m_serverConfigDialogVisible = true;
  ServerConfigDialog dialog(this, m_serverConfig);
  if (dialog.addClient(clientName) && dialog.exec() == QDialog::Accepted) {
    m_coreProcess.restart();
  }
  m_serverConfigDialogVisible = false;
}

//////////////////////////////////////////////////////////////////////////////
// End slots
//////////////////////////////////////////////////////////////////////////////

void MainWindow::open()
{
  if (!Settings::value(Settings::Gui::Autohide).toBool())
    showAndActivate();
  else if (deskflow::platform::isMac())
    // macOS to call hide after this function ends
    QTimer::singleShot(1, this, &MainWindow::hide);
  else
    hide();

  // if a critical error was shown just before the main window (i.e. on app
  // load), it will be hidden behind the main window. therefore we need to raise
  // it up in front of the main window.
  // HACK: because the `onShown` event happens just as the window is shown, the
  // message box has a chance of being raised under the main window. to solve
  // this we delay the error dialog raise by a split second. this seems a bit
  // hacky and fragile, so maybe there's a better approach.
  const auto kCriticalDialogDelay = 100;
  QTimer::singleShot(kCriticalDialogDelay, this, &messages::raiseCriticalDialog);

  if (!Settings::value(Settings::Gui::AutoUpdateCheck).isValid()) {
    Settings::setValue(Settings::Gui::AutoUpdateCheck, messages::showUpdateCheckOption(this));
  }

  if (Settings::value(Settings::Gui::AutoUpdateCheck).toBool()) {
    m_versionChecker.checkLatest();
  } else {
    qDebug() << "skipping check for new version, disabled";
  }

  if (Settings::value(Settings::Gui::AutoStartCore).toBool()) {
    if (ui->rbModeClient->isChecked() && ui->lineHostname->text().isEmpty())
      return;
    startCore();
  }
}

void MainWindow::createMenuBar()
{
  m_menuFile->addAction(m_actionStartCore);
  m_menuFile->addAction(m_actionRestartCore);
  m_menuFile->addAction(m_actionStopCore);
  m_menuFile->addSeparator();
  m_menuFile->addAction(m_actionQuit);

  m_menuEdit->addAction(m_actionSettings);

  m_menuView->addAction(m_logDock->toggleViewAction());

  m_menuHelp->addAction(m_actionAbout);
  m_menuHelp->addAction(m_actionShowHelp);

  auto menuBar = new QMenuBar(this);
  menuBar->addMenu(m_menuFile);
  menuBar->addMenu(m_menuEdit);
  menuBar->addMenu(m_menuView);
  menuBar->addMenu(m_menuHelp);

  setMenuBar(menuBar);
}

void MainWindow::setupTrayIcon()
{
  auto trayMenu = new QMenu(this);
  // fork: the macOS card replaces this item's view, so the title stays fixed (never translated or replaced)
  m_actionLinkLatency = trayMenu->addAction(QStringLiteral("Deskflow link latency"));
  m_actionLinkSeparator = trayMenu->addSeparator();
  // fork: the history has one look, the popup's (as Maccy's menu-bar icon opens its popup)
  trayMenu->addAction(m_actionClipboardHistory);
  connect(trayMenu, &QMenu::aboutToShow, this, &MainWindow::updateClipboardHistoryAction);
  trayMenu->addSeparator();
  trayMenu->addActions(
      {m_actionStartCore, m_actionRestartCore, m_actionStopCore, m_actionMinimize, m_actionRestore, m_actionTrayQuit}
  );
  trayMenu->insertSeparator(m_actionMinimize);
  trayMenu->insertSeparator(m_actionTrayQuit);
  m_trayIcon->setContextMenu(trayMenu);

  // fork: the chart moves on every second, also when no new numbers arrive
  m_linkChartTimer = new QTimer(this);
  m_linkChartTimer->setInterval(1000);
  connect(m_linkChartTimer, &QTimer::timeout, this, &MainWindow::refreshLinkStatusActions);
#ifdef Q_OS_MACOS
  // fork: the platform menu exists only after setContextMenu(); the card re-attaches on every menu sync
  m_linkCard = std::make_unique<deskflow::gui::LinkLatencyCard>(trayMenu, m_actionLinkLatency);
#else
  // Elsewhere the shell draws the card only while the menu is open (dbusmenu opened/closed events).
  connect(trayMenu, &QMenu::aboutToShow, m_linkChartTimer, [this] {
    refreshLinkStatusActions();
    m_linkChartTimer->start();
  });
  connect(trayMenu, &QMenu::aboutToHide, m_linkChartTimer, qOverload<>(&QTimer::stop));
#endif
  refreshLinkStatusActions();

  setTrayIcon();
  m_trayIcon->show();
}

void MainWindow::applyConfig()
{
  if (Settings::value(Settings::Gui::ShowVersionInTitle).toBool()) {
    setWindowTitle(QStringLiteral("%1 - %2").arg(kAppName, kDisplayVersion));
  } else {
    setWindowTitle(kAppName);
  }

  if (const auto host = Settings::value(Settings::Client::RemoteHost).toString(); !host.isEmpty())
    ui->lineHostname->setText(host);

  updateFingerprintButton();
  setTrayIcon();

  if (const auto ip = Settings::value(Settings::Core::Interface).toString(); !ip.isEmpty()) {
    m_serverStartIPs = {ip};
    m_serverStartSuggestedIP = ip;
  }

  coreModeToggled(true);
}

void MainWindow::saveSettings() const
{
  if (ui->rbModeClient->isChecked()) {
    Settings::setValue(Settings::Core::CoreMode, Settings::CoreMode::Client);
  } else if (ui->rbModeServer->isChecked()) {
    Settings::setValue(Settings::Core::CoreMode, Settings::CoreMode::Server);
  }
  if (!ui->lineHostname->text().isEmpty())
    Settings::setValue(Settings::Client::RemoteHost, ui->lineHostname->text());
  Settings::save();
}

void MainWindow::setTrayIcon()
{
  static const auto fallbackPath = QStringLiteral(":/icons/%1-%2/apps/64/%3");

  QString themeIcon = kRevFqdnName;
  if (!Settings::value(Settings::Gui::SymbolicTrayIcon).toBool()) {
    if (deskflow::platform::isMac())
      m_trayIcon->setIcon(QIcon::fromTheme(themeIcon));
    else
      m_trayIcon->setIcon(QIcon(fallbackPath.arg(kAppId, QStringLiteral("dark"), themeIcon)));
    return;
  }

  themeIcon.append(QStringLiteral("-symbolic"));

  if (deskflow::platform::isWindows()) {
    QSettings settings(
        QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
        QSettings::NativeFormat
    );
    const QString theme = settings.value(QStringLiteral("SystemUsesLightTheme"), 1).toBool() ? QStringLiteral("light")
                                                                                             : QStringLiteral("dark");
    m_trayIcon->setIcon(QIcon(fallbackPath.arg(kAppId, theme, themeIcon)));
    return;
  }

  auto icon = QIcon::fromTheme(themeIcon, QIcon(fallbackPath.arg(kAppId, iconMode(), themeIcon)));
  icon.setIsMask(true);
  m_trayIcon->setIcon(icon);
}

void MainWindow::handleLogLine(const QString &line)
{
  m_logDock->appendLine(line);
}

void MainWindow::handleLinkStatus(const ::deskflow::LinkStatusLine &status)
{
  // No throttle here: the core already writes at most one line per client every 500 ms.
  // fork: a client gets the server's numbers (kOptionLinkDelay ...); its card appears with the first.
  m_linkStatusServerRunning = true;
  const auto name = QString::fromStdString(status.clientName);
  m_linkStatusByClient.insert(name, status);
  // fork: feed the 2-minute chart; the history keeps one worst-per-second bin.
  const auto now = QDateTime::currentMSecsSinceEpoch();
  m_linkHistory.add(now, status.delayMs, status.level);
  m_linkResent[name].add(now, status.retransTotal);
  refreshLinkStatusActions();
}

void MainWindow::refreshLinkStatusActions()
{
  if (m_actionLinkLatency == nullptr) {
    return;
  }

  const bool show = m_linkStatusServerRunning;
  m_actionLinkLatency->setVisible(show);
  m_actionLinkSeparator->setVisible(show);
  if (!show) {
#ifdef Q_OS_MACOS
    if (m_linkChartTimer != nullptr) {
      m_linkChartTimer->stop();
    }
#endif
    return;
  }

  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  const auto timeText = [](qint64 ms) {
    return QDateTime::fromMSecsSinceEpoch(ms).toString(QStringLiteral("HH:mm:ss"));
  };

  // Multiple clients: show the one with the largest delay and name it.
  const ::deskflow::LinkStatusLine *worst = nullptr;
  for (const auto &candidate : std::as_const(m_linkStatusByClient)) {
    if (worst == nullptr || candidate.delayMs > worst->delayMs) {
      worst = &candidate;
    }
  }
  const bool down = m_linkHistory.isDisconnected();
  const bool hasValue = worst != nullptr && !down;
  const auto bins = m_linkHistory.bins(now);
  const bool hasData = std::any_of(bins.cbegin(), bins.cend(), [](const auto &bin) { return bin.delayMs >= 0; });

  // fork: the caption names the latest event in the window: a disconnection or a stall.
  QString secondLine;
  const auto gap = m_linkHistory.lastDisconnection(now);
  const qint64 stallAtMs = worst != nullptr ? worst->lastStallAtSec * 1000 : 0;
  if (down && gap.has_value()) {
    secondLine = tr("Disconnected since %1").arg(timeText(gap->startMs));
  } else if (gap.has_value() && gap->endMs > stallAtMs) {
    secondLine = tr("Disconnected %1 · %2 s")
                     .arg(timeText(gap->startMs), QString::number((gap->endMs - gap->startMs) / 1000.0, 'f', 0));
  } else if (worst != nullptr && worst->lastStallAtSec > 0) {
    secondLine = tr("Last stall %1 · %2 s")
                     .arg(timeText(stallAtMs), QString::number(worst->lastStallMs / 1000.0, 'f', 1));
  } else {
    secondLine = tr("No stalls");
  }
  const bool server = m_coreProcess.mode() == CoreMode::Server;
  const QString emptyText = server ? tr("No client connected") : tr("Not connected to the server");

  // fork: both the card and the plain menu line use these translated details.
  const auto summary = ::deskflow::summarizeLinkLatency(bins);
  QStringList tipLines;
  if (worst != nullptr) {
    tipLines << QString::fromStdString(worst->clientName);

    if (summary.seconds > 0) {
      tipLines << tr("Last 2 min: typical %1 ms, 95% under %2 ms, worst %3 ms")
                       .arg(summary.typicalMs)
                       .arg(summary.p95Ms)
                       .arg(summary.worstMs);
    }

    const auto stallSeconds = QString::number(worst->lastStallMs / 1000.0, 'f', 1);
    if (summary.stalls > 0) {
      tipLines << tr("Stalls in the last 2 min: %1 · last one %2, %3 s")
                       .arg(summary.stalls)
                       .arg(timeText(stallAtMs), stallSeconds);
    } else if (worst->lastStallAtSec > 0) {
      tipLines << tr("No stalls in the last 2 min · last one %1, %2 s").arg(timeText(stallAtMs), stallSeconds);
    } else {
      tipLines << (server ? tr("No stalls since the server started") : tr("No stalls"));
    }

    if (server) {
      tipLines << tr("Packets resent in the last 2 min: %1")
                       .arg(m_linkResent.value(QString::fromStdString(worst->clientName)).inWindow(now));
    }

    if (summary.disconnections > 0) {
      tipLines << (summary.disconnections == 1 ? tr("Disconnected in the last 2 min: %1 time, %2 s")
                                               : tr("Disconnected in the last 2 min: %1 times, %2 s"))
                       .arg(summary.disconnections)
                       .arg(summary.disconnectedSeconds);
    }

    if (server && worst->backlogMs > 0) {
      const auto bytesText = worst->unacked < 1024
                                 ? tr("%1 B").arg(worst->unacked)
                                 : tr("%1 KB").arg(QString::number(worst->unacked / 1024.0, 'f', 1));
      tipLines << tr("Waiting for a reply now: %1 for %2 ms").arg(bytesText).arg(worst->backlogMs);
    }
  } else {
    tipLines << emptyText;
  }
  const QString toolTip = tipLines.join(QLatin1Char('\n'));

#ifdef Q_OS_MACOS
  // fork: the whole first menu item is one custom view (see LinkLatencyCard.mm).
  deskflow::gui::LinkLatencyCard::State state;
  state.title = tr("Link latency");
  state.spanText = tr("2 min");
  state.hasValue = hasValue;
  if (hasValue) {
    state.delayMs = worst->delayMs;
    state.level = worst->level;
  }
  state.secondLine = secondLine;
  state.emptyText = hasData ? QString() : emptyText;
  state.toolTip = toolTip;
  state.bins = bins;
  m_linkCard->update(state);
#else
  // fork: the same card, drawn by the desktop shell. GNOME's tray menu (dbusmenu) only takes text,
  // so the card's data goes out as the vendor property x-deskflow-link-card and the homelab-keys
  // GNOME Shell extension draws it in place of this item (see DBusMenuExporter). Without that
  // extension the item stays one line of text. Disabled: the card is not a command.
  QJsonArray delays;
  QJsonArray levels;
  for (const auto &bin : bins) {
    delays.append(bin.disconnected ? -2 : static_cast<qint64>(bin.delayMs));
    levels.append(static_cast<int>(bin.level));
  }
  QJsonObject card;
  card.insert(QStringLiteral("v"), 1);
  card.insert(QStringLiteral("title"), tr("Link latency"));
  card.insert(QStringLiteral("value"), hasValue ? QString::number(worst->delayMs) : QString());
  card.insert(QStringLiteral("unit"), QStringLiteral("ms"));
  card.insert(QStringLiteral("level"), hasValue ? static_cast<int>(worst->level) : -1);
  card.insert(QStringLiteral("caption"), secondLine);
  card.insert(QStringLiteral("span"), tr("2 min"));
  card.insert(QStringLiteral("empty"), hasData ? QString() : emptyText);
  card.insert(QStringLiteral("guides"), QJsonArray{30, 100});
  card.insert(QStringLiteral("delay"), delays);
  card.insert(QStringLiteral("levels"), levels);
  m_actionLinkLatency->setProperty(
      "x-deskflow-link-card", QString::fromUtf8(QJsonDocument(card).toJson(QJsonDocument::Compact))
  );
  m_actionLinkLatency->setEnabled(false);
  m_actionLinkLatency->setIcon(QIcon());
  m_actionLinkLatency->setText(
      hasValue ? tr("Link latency %1 ms · %2").arg(worst->delayMs).arg(secondLine)
               : tr("Link latency: %1").arg(hasData ? secondLine : emptyText)
  );
  m_actionLinkLatency->setToolTip(toolTip);
#endif
}

void MainWindow::handleUnrecognisedClient(const QString &clientName)
{
  if (m_ignoredClients.contains(clientName)) {
    qDebug("ignoring %s:", qPrintable(clientName));
    return;
  }

  if (m_newClientPromptShowing || m_serverConfigDialogVisible)
    return;

  if (Settings::value(Settings::Server::ExternalConfig).toBool())
    return;

  if (m_serverConfig.isFull() || m_serverConfig.computerExists(clientName))
    return;

  m_newClientPromptShowing = true;

  showAndActivate();

  if (deskflow::gui::messages::showNewClientPrompt(this, clientName)) {
    serverConnectionConfigureClient(clientName);
  } else {
    m_ignoredClients.insert(clientName);
  }

  m_newClientPromptShowing = false;
}

void MainWindow::handleConnectionRefused(deskflow::core::ConnectionRefusal reason)
{
  if (reason != deskflow::core::ConnectionRefusal::AlreadyConnected)
    return;

  if (!isVisible() || m_clientErrorVisible)
    return;

  m_clientErrorVisible = true;
  showAndActivate();

  const auto address = Settings::value(Settings::Client::RemoteHost).toString();
  QMessageBox::warning(
      this, tr("%1 Connection Error").arg(kAppName),
      tr("<p>Failed to connect to the server '%1'.</p>"
         "<p>A Client with your name is already connected to the server.</p>"
         "Please ensure that you're using a unique name and that only a "
         "single instance of the client process is running.</p>")
          .arg(address)
  );

  m_clientErrorVisible = false;
}

void MainWindow::handleMissingKeyboardLayouts(const QString &layouts)
{
  if (Settings::value(Settings::Gui::IgnoreMissingKeyboardLayouts).toBool())
    return;

  QMessageBox msgBox(this);
  msgBox.setIcon(QMessageBox::Warning);
  msgBox.setWindowTitle(tr("Missing Keyboard Layouts"));
  msgBox.setText(tr("<p>Keyboard layout support requires matching layouts on all computers. "
                    "The following layouts from the other computer are not installed on this computer:</p>"
                    "<p><b>%1</b></p>"
                    "<p>Please install them to enable support for these layouts.</p>")
                     .arg(layouts));

  auto *checkBox = new QCheckBox(tr("Don't show this again"), &msgBox);
  msgBox.setCheckBox(checkBox);
  msgBox.exec();

  if (checkBox->isChecked()) {
    Settings::setValue(Settings::Gui::IgnoreMissingKeyboardLayouts, true);
  }
}

void MainWindow::handlePeerFingerprint(const QString &fingerprint)
{
  const auto sha256Text = QString(fingerprint).remove(':');
  const Fingerprint sha256 = {QCryptographicHash::Sha256, QByteArray::fromHex(sha256Text.toLatin1())};

  const bool isClient = m_coreProcess.mode() == CoreMode::Client;
  if ((isClient && m_checkedServers.contains(sha256Text)) || (!isClient && m_checkedClients.contains(sha256Text))) {
    qDebug("ignoring fingerprint, already handled");
    return;
  }

  FingerprintDatabase db;
  db.read(trustedFingerprintDatabase());

  if (db.isTrusted(sha256)) {
    qDebug("fingerprint is trusted");
    return;
  }

  if (isClient) {
    m_checkedServers.append(sha256Text);
    m_coreProcess.stop();
  } else {
    m_checkedClients.append(sha256Text);
  }

  auto mode = isClient ? FingerprintDialogMode::Client : FingerprintDialogMode::Server;
  FingerprintDialog fingerprintDialog(this, m_fingerprint, mode, sha256);

  if (fingerprintDialog.exec() == QDialog::Accepted) {
    db.addTrusted(sha256);
    if (!db.write(trustedFingerprintDatabase())) {
      qCritical().noquote() << "unable to write fingerprint to db:" << trustedFingerprintDatabase();
      m_coreProcess.stop();
      return;
    }
    if (isClient) {
      m_checkedServers.removeAll(sha256Text);
      m_coreProcess.start();
    } else {
      m_checkedClients.removeAll(sha256Text);
    }
  }
}

bool MainWindow::maybeHideToTray()
{
  if (!Settings::value(Settings::Gui::CloseToTray).toBool()) {
    return false;
  }

  if (Settings::value(Settings::Gui::CloseReminder).toBool()) {
    messages::showCloseReminder(this);
    Settings::setValue(Settings::Gui::CloseReminder, false);
  }
  showSection(0); // fork: save the status window's size, not a settings page's
  Settings::setValue(Settings::Gui::WindowGeometry, geometry());
  qDebug() << "hiding to tray";
  hide();
  return true;
}

void MainWindow::closeEvent(QCloseEvent *event)
{
  if (event->spontaneous() && maybeHideToTray()) {
    event->ignore();
    return;
  }

  if (m_saveOnExit) {
    showSection(0); // fork: save the status window's size, not a settings page's
    Settings::setValue(Settings::Gui::WindowGeometry, geometry());
    Settings::setValue(Settings::Gui::AutoStartCore, m_coreProcess.isStarted());
  }
  qDebug() << "quitting application";

  // any connected dock view acitons will be triggered
  // disconnect them before accepting the event
  disconnect(m_logDock->toggleViewAction(), &QAction::toggled, nullptr, nullptr);

  event->accept();
  QApplication::quit();
}

void MainWindow::showFirstConnectedMessage()
{
  if (Settings::value(Settings::Gui::ShownFirstConnectedMessage).toBool())
    return;
  Settings::setValue(Settings::Gui::ShownFirstConnectedMessage, true);
  messages::showFirstConnectedMessage(this);
}

void MainWindow::updateStatus()
{
  using enum ProcessState;
  const auto connection = m_coreProcess.connectionState();
  const auto process = m_coreProcess.processState();
  const bool isServer = (m_coreProcess.mode() == CoreMode::Server);
  if (process == Stopped || process == Started) {
    updateNetworkInfo();
    ui->btnEditName->setVisible(process == Stopped);
  }
  m_statusBar->setStatus(connection, process, isServer);
}

void MainWindow::coreProcessStateChanged(ProcessState state)
{
  using enum ProcessState;
  updateStatus();
  if (state == Started) {
    qDebug() << "recording that core has started";
    Settings::setValue(Settings::Gui::AutoStartCore, true);
    if (m_coreProcess.mode() == CoreMode::Server &&
        !Settings::value(Settings::Gui::ShownServerFirstStartMessage).toBool()) {
      qDebug() << "starting core server for first time";
      messages::showFirstServerStartMessage(this);
      Settings::setValue(Settings::Gui::ShownServerFirstStartMessage, true);
    }
  }

  // fork: the latency card exists only while the core runs: a server shows it at once,
  // a client with the first numbers from its server (older servers send none)
  if (state == Started && m_coreProcess.mode() == CoreMode::Client) {
    m_linkStatusServerRunning = false;
    m_linkStatusByClient.clear();
    m_linkHistory.clear();
    m_linkResent.clear();
    refreshLinkStatusActions();
  } else if (state == Started && m_coreProcess.mode() == CoreMode::Server) {
    m_linkStatusServerRunning = true;
    m_linkStatusByClient.clear();
    m_linkHistory.clear();
    m_linkResent.clear();
#ifdef Q_OS_MACOS
    if (m_linkChartTimer != nullptr) {
      m_linkChartTimer->start();
    }
#endif
    refreshLinkStatusActions();
  } else if (state != Started && state != Starting && state != RetryPending && m_linkStatusServerRunning) {
    m_linkStatusServerRunning = false;
    m_linkStatusByClient.clear();
    m_linkHistory.clear();
    m_linkResent.clear();
#ifdef Q_OS_MACOS
    if (m_linkChartTimer != nullptr) {
      m_linkChartTimer->stop();
    }
#endif
    refreshLinkStatusActions();
  }

  if (state == Started || state == Starting || state == RetryPending) {
    disconnect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger);
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger, Qt::UniqueConnection);

    ui->btnRestartCore->setEnabled(true);
    m_actionStartCore->setVisible(false);
    m_actionRestartCore->setVisible(true);
    m_actionStopCore->setEnabled(true);

    if (state == Starting) {
      saveSettings();
    }

  } else {
    disconnect(ui->btnToggleCore, &QPushButton::clicked, m_actionStopCore, &QAction::trigger);
    connect(ui->btnToggleCore, &QPushButton::clicked, m_actionStartCore, &QAction::trigger, Qt::UniqueConnection);

    ui->btnRestartCore->setEnabled(false);
    m_actionStartCore->setVisible(true);
    m_actionRestartCore->setVisible(false);
    m_actionStopCore->setEnabled(false);
  }
  updateModeControlLabels();
}

void MainWindow::coreConnectionStateChanged(ConnectionState state)
{
  qDebug() << "core connection state changed:" << static_cast<int>(state);

  updateStatus();

  // always assume connection is not secure when connection changes
  // to anything except connected. the only way the padlock shows is
  // when the correct TLS version string is detected.
  if (state != ConnectionState::Connected) {
    secureSocket(false);
  } else if (isVisible()) {
    showFirstConnectedMessage();
  }

  // fork: a client that lost its server marks the gap in the latency chart
  if (state != ConnectionState::Connected && m_coreProcess.mode() == CoreMode::Client && m_linkStatusServerRunning) {
    m_linkStatusByClient.clear();
    m_linkHistory.disconnect(QDateTime::currentMSecsSinceEpoch());
    refreshLinkStatusActions();
  }
}

void MainWindow::updateFingerprintButton()
{
  m_statusBar->setBtnFingerprintVisible(TlsUtility::isEnabled() && !m_fingerprint.data.isEmpty());
}

void MainWindow::hide()
{
  showSection(0); // fork: the window always comes back at the status
#ifdef Q_OS_MACOS
  // fork: order the window out first. Hiding only the app left it "visible",
  // so anything that activated Deskflow again (the clipboard history popup)
  // brought the main window back.
  QMainWindow::hide();
  macOSNativeHide();
#else
  QMainWindow::hide();
#endif
  m_actionRestore->setVisible(true);
  m_actionMinimize->setVisible(false);
}

void MainWindow::changeEvent(QEvent *e)
{
  QMainWindow::changeEvent(e);
  if (e->type() == QEvent::PaletteChange) {
    updateIconTheme();
    setWindowIcon(QIcon::fromTheme(kRevFqdnName));
    setTrayIcon();
  } else if (e->type() == QEvent::LanguageChange) {
    ui->retranslateUi(this);
    updateModeControlLabels();
    updateNetworkInfo();
    updateStatus();
    serverClientsChanged({});
    updateText();
    updateSectionTitles();
  }
}

bool MainWindow::eventFilter(QObject *obj, QEvent *event)
{
  if (obj != ui->lineEditName || event->type() != QEvent::KeyPress)
    return false;
  if (const auto keyEvent = static_cast<QKeyEvent *>(event); keyEvent->key() != Qt::Key_Escape)
    return false;
  ui->lineEditName->hide();
  ui->lblComputerName->show();
  ui->btnEditName->show();
  ui->lineEditName->setText(Settings::value(Settings::Core::ComputerName).toString());
  toggleCanRunCore(canRunCore());
  return true;
}

void MainWindow::updateText()
{
  m_menuFile->setTitle(tr("&File"));
  m_menuEdit->setTitle(tr("&Edit"));
  m_menuView->setTitle(tr("&View"));
  m_menuHelp->setTitle(tr("&Help"));

  m_actionMinimize->setText(tr("&Minimize to tray"));
  m_actionQuit->setText(tr("&Quit"));
  m_actionTrayQuit->setText(tr("&Quit"));
  //: %1 will be the replaced with the appname
  m_actionRestore->setText(tr("&Open %1").arg(kAppName));
  m_actionSettings->setText(tr("&Preferences"));
  m_actionStartCore->setText(tr("&Start"));
  m_actionRestartCore->setText(tr("Rest&art"));
  m_actionStopCore->setText(tr("S&top"));
  //: %1 will be the replaced with the appname
  m_actionAbout->setText(tr("About %1...").arg(kAppName));

  m_actionShowHelp->setText(tr("View &Help"));

  //: start / restart core shortcut
  m_actionStartCore->setShortcut(QKeySequence(tr("Ctrl+S")));
  m_actionRestartCore->setShortcut(QKeySequence(tr("Ctrl+S")));

  //: stop core shortcut
  m_actionStopCore->setShortcut(QKeySequence(tr("Ctrl+T")));

  if (deskflow::platform::isWindows()) {
    //: Quit shortcut
    m_actionQuit->setShortcut(QKeySequence(tr("Ctrl+Q")));
    m_actionTrayQuit->setShortcut(QKeySequence(tr("Ctrl+Q")));
  }
}

void MainWindow::showConfigureServer(const QString &message)
{
  ServerConfigDialog dialog(this, serverConfig());
  dialog.message(message);
  if ((dialog.exec() == QDialog::Accepted) && m_coreProcess.isStarted()) {
    m_coreProcess.restart();
  }
}

void MainWindow::showConfigureClient()
{
  ClientConfigDialog dialog(this);
  if ((dialog.exec() == QDialog::Accepted) && m_coreProcess.isStarted()) {
    m_coreProcess.restart();
  }
}

void MainWindow::secureSocket(bool secureSocket)
{
  m_secureSocket = secureSocket;
  updateSecurityIcon(m_statusBar->securityIconVisible());
}

void MainWindow::updateComputerName()
{
  const auto computerName = Settings::value(Settings::Core::ComputerName).toString();
  ui->lblComputerName->setText(computerName);
  ui->lineEditName->setText(computerName);
  m_serverConfig.updateServerName();
}

void MainWindow::showAndActivate()
{
  const auto wasVisible = isVisible();
#ifdef Q_OS_MACOS
  forceAppActive();
#endif
  showNormal();
  raise();
  activateWindow();
  m_actionRestore->setVisible(false);
  m_actionMinimize->setVisible(true);
  if (!wasVisible && m_section == 0) // fork: openSettings placed the window already
    restoreWindow();
}

void MainWindow::showHostNameEditor()
{
  ui->lineEditName->show();
  ui->lblComputerName->hide();
  ui->btnEditName->hide();
  toggleCanRunCore(false);
  ui->lineEditName->setFocus();
}

void MainWindow::setHostName()
{
  ui->lineEditName->hide();
  ui->lblComputerName->show();
  ui->btnEditName->show();
  toggleCanRunCore(canRunCore());

  QString text = ui->lineEditName->text();
  const auto computerName = Settings::value(Settings::Core::ComputerName).toString();

  if (text == computerName)
    return;

  const bool isServer = ui->rbModeServer->isChecked();
  bool existingComputer = false;
  if (isServer)
    existingComputer = serverConfig().computerExists(text);

  if (!ui->lineEditName->hasAcceptableInput() || text.isEmpty() || existingComputer) {
    blockSignals(true);
    ui->lineEditName->setText(computerName);
    blockSignals(false);

    const auto title = tr("Invalid Computer Name");
    QString body;
    if (existingComputer) {
      body = tr("Computer name already exists");
    } else {
      body =
          tr("The name you have chosen is invalid.\n\n"
             "Valid names:\n"
             "• Use letters and numbers\n"
             "• May also use _ or -\n"
             "• Are between 1 and 255 characters");
    }
    QMessageBox::information(this, title, body);
    return;
  }

  ui->lblComputerName->setText(ui->lineEditName->text());
  Settings::setValue(Settings::Core::ComputerName, ui->lineEditName->text());
  if (isServer)
    serverConfig().updateServerName();
  applyConfig();
}

QString MainWindow::trustedFingerprintDatabase() const
{
  const bool isClient = m_coreProcess.mode() == CoreMode::Client;
  return isClient ? Settings::tlsTrustedServersDb() : Settings::tlsTrustedClientsDb();
}

bool MainWindow::generateCertificate()
{
  const auto certificate = Settings::value(Settings::Security::Certificate).toString();
  if (!QFile::exists(certificate) && !TlsUtility::generateCertificate()) {
    return false;
  }

  m_fingerprint = {QCryptographicHash::Sha256, TlsUtility::certFingerprint()};
  updateFingerprintButton();
  return true;
}

void MainWindow::serverClientsChanged(const QStringList &clients)
{
  if (m_coreProcess.mode() != CoreMode::Server || !m_coreProcess.isStarted())
    return;
  m_statusBar->setServerClients(clients);

  // fork: drop samples for clients that are no longer connected
  if (m_linkStatusServerRunning) {
    QSet<QString> connected;
    for (const auto &client : clients) {
      connected.insert(client);
    }
    QStringList stale;
    for (auto it = m_linkStatusByClient.cbegin(); it != m_linkStatusByClient.cend(); ++it) {
      if (!connected.contains(it.key())) {
        stale.append(it.key());
      }
    }
    for (const auto &name : stale) {
      m_linkStatusByClient.remove(name);
    }
    if (!stale.isEmpty() && m_linkStatusByClient.isEmpty()) {
      m_linkHistory.disconnect(QDateTime::currentMSecsSinceEpoch()); // grey band until a client is back
    }
    refreshLinkStatusActions();
  }
}

void MainWindow::daemonIpcClientConnectionFailed()
{
  if (deskflow::gui::messages::showDaemonOffline(this)) {
    m_coreProcess.retryDaemon();
  }
}

void MainWindow::toggleCanRunCore(bool enableButtons)
{
  const bool isStarted = m_coreProcess.isStarted();
  ui->btnToggleCore->setEnabled(enableButtons);
  ui->btnRestartCore->setEnabled(enableButtons && isStarted);
  m_actionStartCore->setEnabled(enableButtons);
  m_actionStopCore->setEnabled(enableButtons && isStarted);
}

void MainWindow::remoteHostChanged(const QString &newRemoteHost)
{
  m_coreProcess.setAddress(newRemoteHost);
  toggleCanRunCore(!newRemoteHost.isEmpty() && ui->rbModeClient->isChecked());
  if (newRemoteHost.isEmpty()) {
    Settings::setValue(Settings::Client::RemoteHost);
  } else {
    Settings::setValue(Settings::Client::RemoteHost, newRemoteHost);
  }
}

void MainWindow::updateIpLabel(const QStringList &addresses)
{
  const auto mode = m_coreProcess.mode();
  if (mode == CoreMode::None) {
    return;
  }

  static const auto colorText = QStringLiteral(R"(<span style="color:%1;">%2</span>)");
  const bool serverStarted = m_coreProcess.isStarted();
  const bool fixedIP = !Settings::value(Settings::Core::Interface).toString().isEmpty();

  if (!fixedIP && addresses.isEmpty() && !serverStarted || (serverStarted && m_serverStartSuggestedIP.isEmpty())) {
    ui->lblIpAddresses->setText(colorText.arg(palette().linkVisited().color().name(), tr("No IP Detected")));
    ui->lblIpAddresses->setToolTip(tr("Unable to detect an IP address. Check your network connection is active."));
    return;
  }

  QString labelText = fixedIP ? tr("Using IP: ") : tr("Suggested IP: ");
  QString toolTipText = tr("<p>If connecting via the hostname fails, try %1</p>");

  const bool filterIpList = (serverStarted || fixedIP);
  const QRegularExpression ipListFilter(filterIpList ? QStringLiteral("(%1)").arg(m_serverStartIPs.join("|")) : "");
  const QStringList ipList = addresses.filter(ipListFilter);

  bool IPValid = true;
  if (filterIpList && (m_serverStartSuggestedIP != m_currentIpAddress) || !ipList.contains(m_serverStartSuggestedIP)) {
    IPValid = !ipList.isEmpty();
  }

  if (IPValid) {
    m_currentIpAddress = ipList.first();
    labelText.append(m_currentIpAddress);
  } else {
    labelText.append(colorText.arg(palette().linkVisited().color().name(), m_serverStartSuggestedIP));
    toolTipText.append(tr("\nA bound IP is now invalid, you may need to restart the server."));
  }

  if (ipList.count() < 2 || fixedIP) {
    toolTipText = toolTipText.arg(tr("the suggested IP."));
  } else {
    toolTipText = toolTipText.arg(tr("one of the following IPs:<br/>%1").arg(ipList.join("<br/>")));
  }

  ui->lblIpAddresses->setText(labelText);
  ui->lblIpAddresses->setToolTip(mode == CoreMode::Server ? toolTipText : QString());
}

void MainWindow::updateTimeoutDelay(int newDelay)
{
  m_statusBar->setConnectionInterval(newDelay);
}

void MainWindow::setHelpFilePath()
{
  const QString appPath = QCoreApplication::applicationDirPath();
  auto buildPath = QString("%1/../docs/HelpMain.md").arg(appPath);
  auto installPath = QString("%1/../share/doc/%2/HelpMain.md").arg(appPath, kAppId);
  if (deskflow::platform::isMac()) {
    installPath = QString("%1/../Resources/docs/HelpMain.md").arg(appPath);
    buildPath = QString("%1/../../../../docs/HelpMain.md").arg(appPath);
  } else if (deskflow::platform::isWindows()) {
    installPath = QString("%1/docs/HelpMain.md").arg(appPath);
  }

  buildPath = QDir::cleanPath(buildPath);
  installPath = QDir::cleanPath(installPath);

  if (QFile::exists(installPath))
    m_helpPath = QUrl::fromLocalFile(installPath);
  else if (QFile::exists(buildPath))
    m_helpPath = QUrl::fromLocalFile(buildPath);
  else
    m_helpPath = kUrlWiki;
}

void MainWindow::showHelpViewer() const
{
  if (m_helpPath.isLocalFile()) {
    HelpDialog dialogHelp(this->centralWidget(), m_helpPath);
    dialogHelp.exec();
  } else {
    QDesktopServices::openUrl(m_helpPath);
  }
}

bool MainWindow::canRunCore() const
{
  const auto mode = m_coreProcess.mode();
  const bool isServer = mode == Settings::CoreMode::Server;
  const bool isClient = mode == Settings::CoreMode::Client;
  return ((isServer || isClient) && (isClient && !ui->lineHostname->text().isEmpty()) || isServer);
}

// fork: clipboard history

void MainWindow::setupClipboardHistory()
{
  using namespace deskflow::gui::clipboard;
  m_clipHistory = new HistoryModel(this);
  m_clipPopup = new ClipboardPopup(m_clipHistory, nullptr);
  connect(this, &QObject::destroyed, m_clipPopup, &QObject::deleteLater);

  const auto send = [this](const QString &command, const QString &args) {
    m_coreProcess.sendClipboardCommand(command, args);
  };
  connect(m_clipPopup, &ClipboardPopup::choose, this, [send](const QString &id, int mode) {
    send(QStringLiteral("clipCopy"), QStringLiteral("%1:%2").arg(id).arg(mode));
  });
  connect(m_clipPopup, &ClipboardPopup::removeEntry, this, [send](const QString &id) {
    send(QStringLiteral("clipDelete"), id);
  });
  connect(m_clipPopup, &ClipboardPopup::pinEntry, this, [send](const QString &id, bool pin) {
    send(QStringLiteral("clipPin"), QStringLiteral("%1:%2").arg(id).arg(pin ? 1 : 0));
  });
  connect(m_clipPopup, &ClipboardPopup::clearHistory, this, [send](bool includePinned) {
    send(QStringLiteral("clipClear"), includePinned ? QStringLiteral("1") : QStringLiteral("0"));
  });
  connect(m_clipPopup, &ClipboardPopup::pasteKeyRequested, this, [send] { send(QStringLiteral("clipPasteKey"), {}); });
  connect(m_clipPopup, &ClipboardPopup::note, this, [send](const QString &text) {
    send(
        QStringLiteral("clipPopupNote"),
        QString::fromLatin1(text.toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals))
    );
  });
  connect(m_clipPopup, &ClipboardPopup::openSettings, this, &MainWindow::openSettings);
  connect(&m_coreProcess, &CoreProcess::clipboardMessage, this, &MainWindow::handleClipboardMessage);

  m_actionClipboardHistory = new QAction(this);
  m_actionClipboardHistory->setMenuRole(QAction::NoRole);
  connect(m_actionClipboardHistory, &QAction::triggered, this, [this] {
    // after the menu has closed; macOS: under the menu-bar icon, as Maccy does
    QTimer::singleShot(0, this, [this] {
#ifdef Q_OS_MACOS
      const QRect anchor = m_trayIcon != nullptr ? m_trayIcon->geometry() : QRect();
#else
      const QRect anchor;
#endif
      m_clipHistory->reloadIfStale();
      m_clipPopup->open(anchor);
    });
  });
  updateClipboardHistoryAction();
}

void MainWindow::updateClipboardHistoryAction()
{
#ifdef Q_OS_MACOS
  constexpr bool mac = true;
#else
  constexpr bool mac = false;
#endif
  // the hotkey after a tab: shown on the right, as menus show shortcuts
  const auto hotkey = clipboard::hotkeyText(Settings::value(Settings::Clipboard::HistoryHotkey).toString(), mac);
  const auto title = tr("Clipboard history");
  m_actionClipboardHistory->setText(hotkey.isEmpty() ? title : title + QLatin1Char('\t') + hotkey);
}

void MainWindow::showClipboardHistory(const QString &activationToken)
{
#ifdef Q_OS_LINUX
  // Qt's Wayland plugin activates with the token it finds here
  if (!activationToken.isEmpty())
    qputenv("XDG_ACTIVATION_TOKEN", activationToken.toUtf8());
#else
  Q_UNUSED(activationToken)
#endif
  m_clipPopup->open();
}

void MainWindow::handleClipboardMessage(const QString &command, const QString &args)
{
  if (command == QStringLiteral("clipHistoryChanged")) {
    m_clipHistory->markStale();
    if (m_clipPopup->isVisible())
      m_clipHistory->reload();
  } else if (command == QStringLiteral("clipHistoryShow")) {
    m_clipPopup->toggle();
  } else if (command == QStringLiteral("clipReady")) {
    const auto parts = args.split(':');
    m_clipPopup->onReady(parts.value(0), parts.value(1).toInt());
  } else if (command == QStringLiteral("clipFailed")) {
    m_clipPopup->onFailed(args);
  } else if (command == QStringLiteral("clipImported")) {
    m_trayIcon->showMessage(kAppName, tr("Imported %1 entries from Maccy").arg(args.toInt()));
  }
}

void MainWindow::handleGuiInstance()
{
  // another "deskflow" was started: it either just connects (show this
  // window) or sends one line ("clipboard-history [activation token]")
  while (auto *socket = m_guiDupeChecker->nextPendingConnection()) {
    auto handled = std::make_shared<bool>(false);
    auto readLine = [this, socket, handled] {
      if (*handled || !socket->canReadLine())
        return;
      *handled = true;
      const auto parts = QString::fromUtf8(socket->readLine()).trimmed().split(' ');
      if (parts.value(0) == QStringLiteral("clipboard-history"))
        showClipboardHistory(parts.value(1));
      else
        showAndActivate();
    };
    connect(socket, &QLocalSocket::readyRead, this, readLine);
    connect(socket, &QLocalSocket::disconnected, this, [this, socket, handled, readLine] {
      readLine();
      if (!*handled) {
        *handled = true;
        showAndActivate();
      }
      socket->deleteLater();
    });
    readLine();
  }
}
