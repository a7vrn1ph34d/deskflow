/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

// fork: the settings are sections of the main window (one window, a tab per section).
// Builds the real MainWindow off screen, with HOME, TMPDIR and the XDG folders in a temporary
// directory, so it never touches a running Deskflow (its settings, its single-instance socket,
// the clipboard history). DESKFLOW_TEST_SHOTS=<dir> saves a picture of every section.

#include "gui/MainWindow.h"
#include "common/Settings.h"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

namespace {
QTemporaryDir *s_home = nullptr;

QString plain(QString text)
{
  return text.remove(QLatin1Char('&'));
}
} // namespace

class MainWindowSectionsTests : public QObject
{
  Q_OBJECT

private Q_SLOTS:
  void initTestCase()
  {
#ifdef Q_OS_MACOS
    QSKIP("opening the settings activates the app, which would take the focus from the person at this Mac");
#endif
    // any modal dialog would hang the test: close it and fail
    auto *watchdog = new QTimer(this);
    connect(watchdog, &QTimer::timeout, this, [this] {
      if (auto *modal = QApplication::activeModalWidget(); modal != nullptr) {
        m_modalSeen = modal->windowTitle();
        modal->close();
      }
    });
    watchdog->start(100);

    m_window = new MainWindow();
    m_window->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_window));
    m_bar = m_window->findChild<QTabBar *>();
    QVERIFY(m_bar != nullptr);
    m_statusSize = m_window->size();
  }

  void sectionsInOneWindow()
  {
    QStringList titles;
    for (int i = 0; i < m_bar->count(); ++i)
      titles << plain(m_bar->tabText(i));
    QCOMPARE(
        titles, QStringList({QStringLiteral("Status"), QStringLiteral("General"), QStringLiteral("Window"),
                             QStringLiteral("Logs"), QStringLiteral("Network"), QStringLiteral("Advanced"),
                             QStringLiteral("Clipboard")})
    );
    QCOMPARE(m_bar->currentIndex(), 0);
  }

  void preferencesOpensGeneralHere()
  {
    QAction *preferences = nullptr;
    for (auto *action : m_window->findChildren<QAction *>())
      if (action->menuRole() == QAction::PreferencesRole)
        preferences = action;
    QVERIFY(preferences != nullptr);
    preferences->trigger();
    QApplication::processEvents();

    QCOMPARE(m_bar->currentIndex(), 1);
    QVERIFY(m_window->isVisible());
    // no second window: the only visible top-level window is the main window
    for (auto *widget : QApplication::topLevelWidgets())
      if (widget != m_window && widget->isVisible())
        QFAIL(qPrintable(QStringLiteral("another window is open: %1").arg(widget->metaObject()->className())));
    QVERIFY(m_window->height() > m_statusSize.height());
    QVERIFY(m_modalSeen.isEmpty());
  }

  void picturesOfEverySection()
  {
    const auto dir = qEnvironmentVariable("DESKFLOW_TEST_SHOTS");
    for (int i = 0; i < m_bar->count(); ++i) {
      m_bar->setCurrentIndex(i);
      QApplication::processEvents();
      QCOMPARE(m_bar->currentIndex(), i);
      if (!dir.isEmpty())
        QVERIFY(m_window->grab().save(QStringLiteral("%1/section-%2.png").arg(dir).arg(i)));
    }
  }

  void cancelRevertsAndStays()
  {
    m_bar->setCurrentIndex(5); // Network
    auto *port = m_window->findChild<QSpinBox *>(QStringLiteral("sbPort"));
    QVERIFY(port != nullptr);
    const auto stored = Settings::value(Settings::Core::Port).toInt();
    port->setValue(stored + 1);
    auto *settings = m_window->findChild<QDialog *>();
    QVERIFY(settings != nullptr);
    QMetaObject::invokeMethod(settings, "reject");
    QCOMPARE(port->value(), stored);
    QVERIFY(settings->isVisible());
    QCOMPARE(m_bar->currentIndex(), 5);
  }

  void saveStoresAndStays()
  {
    auto *port = m_window->findChild<QSpinBox *>(QStringLiteral("sbPort"));
    auto *settings = m_window->findChild<QDialog *>();
    const auto stored = Settings::value(Settings::Core::Port).toInt();
    port->setValue(stored + 2);
    QMetaObject::invokeMethod(settings, "accept");
    QCOMPARE(Settings::value(Settings::Core::Port).toInt(), stored + 2);
    QVERIFY(settings->isVisible());
    QVERIFY(m_window->isVisible());
  }

  void statusKeepsItsSizeAndLog()
  {
    const auto logExpanded = Settings::value(Settings::Gui::LogExpanded);
    m_bar->setCurrentIndex(0);
    QApplication::processEvents();
    QCOMPARE(m_window->size(), m_statusSize);
    QCOMPARE(Settings::value(Settings::Gui::LogExpanded), logExpanded);
  }

  void hiddenWindowComesBackAtStatus()
  {
    m_bar->setCurrentIndex(2);
    m_window->hide();
    QCOMPARE(m_bar->currentIndex(), 0);
    QCOMPARE(m_window->size(), m_statusSize); // what close-to-tray saves as the window's size
    QVERIFY(m_modalSeen.isEmpty());
  }

  void cleanupTestCase()
  {
    delete m_window;
  }

private:
  MainWindow *m_window = nullptr;
  QTabBar *m_bar = nullptr;
  QSize m_statusSize;
  QString m_modalSeen;
};

int main(int argc, char *argv[])
{
  // keep away from a running Deskflow: its settings, state, socket and clipboard history
  s_home = new QTemporaryDir();
  const auto home = s_home->path();
  for (const auto *sub : {"config/Deskflow", "state", "data", "tmp"})
    QDir(home).mkpath(QString::fromLatin1(sub));
  qputenv("HOME", home.toUtf8());
  qputenv("TMPDIR", (home + QStringLiteral("/tmp")).toUtf8());
  qputenv("XDG_CONFIG_HOME", (home + QStringLiteral("/config")).toUtf8());
  qputenv("XDG_STATE_HOME", (home + QStringLiteral("/state")).toUtf8());
  qputenv("XDG_DATA_HOME", (home + QStringLiteral("/data")).toUtf8());
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QFile conf(home + QStringLiteral("/config/Deskflow/Deskflow.conf"));
  if (conf.open(QIODevice::WriteOnly)) {
    conf.write("[core]\ncomputerName=homelab-test\ncoreMode=2\n"
               "[gui]\nstartCoreWithGui=false\nenableUpdateCheck=false\nautoHide=false\ncloseReminder=false\n"
               "logExpanded=false\ncloseToTray=true\n"
               "[security]\ntlsEnabled=false\n");
    conf.close();
  }
  QStandardPaths::setTestModeEnabled(true);

  QApplication app(argc, argv);
  MainWindowSectionsTests tests;
  const int result = QTest::qExec(&tests, argc, argv);
  delete s_home;
  return result;
}

#include "MainWindowSectionsTests.moc"
