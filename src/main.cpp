// gitq: a Qt reimplementation of gitk.
#include "Settings.h"
#include "git/GitPtr.h"
#include "git/Repository.h"
#include "ui/MainWindow.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QDir>
#include <QIcon>
#include <QStatusBar>
#include <QTimer>

#include <cstdio>
#include <string>

int main(int argc, char **argv) {
    // --help / --version work without a display
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--") break;
        if (a == "--help" || a == "-h") {
            std::puts("usage: gitq [<git rev-list options>] [<revision range>] [--] [<path>...]\n\n"
                      "A git repository browser compatible with gitk's command line.\n"
                      "Examples: gitq --all, gitq master..topic, gitq -- src/");
            return 0;
        }
        if (a == "--version") {
            std::printf("gitq %s\n", GITQ_VERSION_TEXT);
            return 0;
        }
    }

    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("gitq"));
    QApplication::setApplicationName(QStringLiteral("gitq"));
    QApplication::setApplicationVersion(QStringLiteral(GITQ_VERSION_TEXT));
    QApplication::setDesktopFileName(QStringLiteral("gitq"));
    QApplication::setWindowIcon(QIcon::fromTheme(QStringLiteral("gitq")));
    gitq::LibGit2Init libgit2;
    gitq::Theme::repairApplicationPalette();   // before the settings derive colours from it
    gitq::Theme::installStyleFixes();

    QStringList args = QApplication::arguments().mid(1);

    QString start = QDir::currentPath();
    QString gitDir = qEnvironmentVariable("GIT_DIR");
    if (!gitDir.isEmpty()) start = gitDir;

    gitq::Settings::instance().load();
    gitq::MainWindow w;
    // The tabs of the previous run, plus the repository gitq was started in (made current).
    w.restoreSession();
    try {
        gitq::Repository repo = gitq::Repository::open(start);
        // Paths given on the command line are relative to the current directory.
        QString prefix;
        QString wd = repo.workdir();
        if (!wd.isEmpty()) {
            QString rel = QDir(wd).relativeFilePath(QDir::currentPath());
            if (!rel.startsWith(QLatin1String("..")) && rel != QLatin1String(".")) prefix = rel;
        }
        w.openRepository(start, args, prefix);
    } catch (const gitq::GitError &e) {
        // Not in a repository: just the previous tabs (or the welcome page).
        if (!args.isEmpty() || !gitDir.isEmpty())
            w.statusBar()->showMessage(QStringLiteral("Cannot find a git repository here: %1").arg(e.message()));
    }
    w.show();
    // Debug aid: GITQ_SCREENSHOT=file.png grabs the window after loading and quits.
    const QString shot = qEnvironmentVariable("GITQ_SCREENSHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(qEnvironmentVariableIntValue("GITQ_SCREENSHOT_DELAY") ?: 2000, &w, [&w, shot] {
            w.grab().save(shot);
            QApplication::quit();
        });
    }
    return app.exec();
}
