/*  TestAsterion, tests for the Asterion solver and the ASTAP field of view.
    Fake asterion and astap programs record the command line StellarSolver gives them and print a canned result,
    so these tests need neither program. When the real Asterion and a catalog are installed, one test solves the
    demo image with it.

    This application is free software; you can redistribute it and/or
    modify it under the terms of the GNU General Public
    License as published by the Free Software Foundation; either
    version 2 of the License, or (at your option) any later version.
*/

#include <QtTest>
#include <QFile>
#include <QMutex>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <clocale>

#include "stellarsolver.h"
#include "ssolverutils/fileio.h"

using namespace SSolver;

namespace
{
// The fake Asterion: what FAKE_MODE says, as the real one does it
const char *fakeAsterion = R"(#!/bin/sh
printf '%s\n' "$@" > "$FAKE_ARGS"
case "$FAKE_MODE" in
    solved)
        printf '{"image":"x","solved":true,"stars":112,"ra":21.6421,"dec":69.2526,"scale":2.6812,"rotation":89.995,"flipped":true,"matchedStars":107,"rmsArcsec":1.27,"index":"fake"}\n'
        exit 0;;
    normal)
        printf '{"image":"x","solved":true,"stars":112,"ra":10.5,"dec":-20.25,"scale":1.5,"rotation":-45.5,"flipped":false}\n'
        exit 0;;
    unsolved)
        printf '{"image":"x","solved":false,"stars":12}\n'
        exit 1;;
    nocatalog)
        echo "No catalog is installed in /nowhere. Install one with: asterion --download-catalog tycho2" >&2
        exit 2;;
    garbage)
        echo "this is not JSON"
        exit 0;;
esac
exit 3
)";

// The fake ASTAP only records its command line and reports that it did not solve
const char *fakeAstap = R"(#!/bin/sh
printf '%s\n' "$@" > "$FAKE_ARGS"
out=""
while [ $# -gt 0 ]; do
    if [ "$1" = "-o" ]; then out="$2"; fi
    shift
done
printf 'PLTSOLVD=F\n' > "$out"
exit 1
)";
}

class TestAsterion : public QObject
{
        Q_OBJECT

    private slots:
        void initTestCase();

        void solvedResultIsRead();
        void normalParityIsPositive();
        void scaleRangeIsSentInArcsecPerPixel_data();
        void scaleRangeIsSentInArcsecPerPixel();
        void withoutScaleTheFieldWidthLimitsBoundTheSearch();
        void positionIsSentInDegrees();
        void parityIsSent_data();
        void parityIsSent();
        void unsolvedImageFails();
        void missingCatalogFailsWithAHint();
        void messagesGoToTheLogFile();
        void unreadableResultFails();
        void missingProgramFails();
        void catalogFolderIsSentWhenSet();
        void noCatalogFolderLeavesAsterionsDefault();
        void starExtractionIsAlwaysAsterions();
        void astapFieldOfViewIsTheImageHeight_data();
        void astapFieldOfViewIsTheImageHeight();
        void realAsterionSolvesTheDemoImage();

    private:
        bool solve(SolverType type, const QString &program, const QString &mode,
                   const std::function<void(StellarSolver &, Parameters &)> &setup = nullptr);
        QStringList recordedArgs() const;
        double valueAfter(const QString &option) const;
        QString writeScript(const QString &name, const char *content);

        QTemporaryDir m_Dir;
        QString m_FakeAsterion;
        QString m_FakeAstap;
        QString m_ArgsFile;
        QString m_CatalogPath;
        fileio m_Image;
        FITSImage::Solution m_Solution;
        QStringList m_Log;
        QMutex m_LogMutex;
};

QString TestAsterion::writeScript(const QString &name, const char *content)
{
    const QString path = m_Dir.filePath(name);
    QFile script(path);
    if (!script.open(QIODevice::WriteOnly))
        return QString();
    script.write(content);
    script.close();
    script.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return path;
}

void TestAsterion::initTestCase()
{
#ifdef Q_OS_WIN
    QSKIP("The fake solvers are shell scripts");
#endif
    QVERIFY(m_Dir.isValid());
    m_FakeAsterion = writeScript("asterion", fakeAsterion);
    m_FakeAstap = writeScript("astap", fakeAstap);
    QVERIFY(!m_FakeAsterion.isEmpty() && !m_FakeAstap.isEmpty());
    m_ArgsFile = m_Dir.filePath("args.txt");
    qputenv("FAKE_ARGS", m_ArgsFile.toLocal8Bit());
    QVERIFY2(m_Image.loadImage(DEMO_IMAGE), "Cannot load the demo image");
}

bool TestAsterion::solve(SolverType type, const QString &program, const QString &mode,
                         const std::function<void(StellarSolver &, Parameters &)> &setup)
{
    QFile::remove(m_ArgsFile);
    qputenv("FAKE_MODE", mode.toLocal8Bit());
    m_Log.clear();

    StellarSolver solver(m_Image.getStats(), m_Image.getImageBuffer());
    solver.setProperty("ProcessType", SOLVE);
    solver.setProperty("SolverType", type);
    solver.setProperty("ExtractorType", EXTRACTOR_BUILTIN);
    solver.setProperty("BasePath", m_Dir.path());
    solver.setProperty("UseScale", false);
    solver.setProperty("UsePosition", false);

    ExternalProgramPaths paths = StellarSolver::getDefaultExternalPaths();
    paths.asterionBinaryPath = program;
    paths.astapBinaryPath = program;
    paths.asterionCatalogPath = m_CatalogPath;
    solver.setExternalFilePaths(paths);

    Parameters params = StellarSolver::getBuiltInProfiles().first();
    params.solverTimeLimit = 30;
    if (setup)
        setup(solver, params);
    solver.setParameters(params);

    solver.setSSLogLevel(LOG_NORMAL);
    solver.setLogLevel(LOG_MSG);
    connect(&solver, &StellarSolver::logOutput, this, [this](const QString & text)
    {
        QMutexLocker lock(&m_LogMutex);
        m_Log << text;
    }, Qt::DirectConnection);

    const bool solved = solver.solve();
    if (solved)
        m_Solution = solver.getSolution();
    return solved;
}

QStringList TestAsterion::recordedArgs() const
{
    QFile file(m_ArgsFile);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return QStringList();
    return QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
}

double TestAsterion::valueAfter(const QString &option) const
{
    const QStringList args = recordedArgs();
    const int index = args.indexOf(option);
    if (index < 0 || index + 1 >= args.size())
        return qQNaN();
    return args.at(index + 1).toDouble();
}

void TestAsterion::solvedResultIsRead()
{
    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "solved"));

    QCOMPARE(m_Solution.ra, 21.6421);
    QCOMPARE(m_Solution.dec, 69.2526);
    QCOMPARE(m_Solution.pixscale, 2.6812);
    QCOMPARE(m_Solution.orientation, 89.995);
    // Asterion's flipped is StellarSolver's negative parity, as the det > 0 rule for ASTAP's CD matrix gives
    QCOMPARE(m_Solution.parity, FITSImage::NEGATIVE);
    QCOMPARE(m_Solution.fieldWidth, 1280 * 2.6812 / 60);
    QCOMPARE(m_Solution.fieldHeight, 1024 * 2.6812 / 60);

    const QStringList args = recordedArgs();
    QVERIFY(args.contains("--json"));
    QVERIFY(args.contains("--wcs"));
    // StellarSolver gives the hints itself: the header of the saved image must not add any
    QVERIFY(args.contains("--no-hints"));
    QCOMPARE(valueAfter("--timeout"), 30.0);
    QVERIFY2(args.last().endsWith(".fit"), qPrintable(args.join(' ')));
}

void TestAsterion::normalParityIsPositive()
{
    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "normal"));
    QCOMPARE(m_Solution.parity, FITSImage::POSITIVE);
    QCOMPARE(m_Solution.orientation, -45.5);
    QCOMPARE(m_Solution.dec, -20.25);
}

void TestAsterion::scaleRangeIsSentInArcsecPerPixel_data()
{
    QTest::addColumn<int>("units");
    QTest::addColumn<double>("low");
    QTest::addColumn<double>("high");
    QTest::addColumn<double>("expectedLow");
    QTest::addColumn<double>("expectedHigh");

    // The demo image is 1280 pixels wide
    QTest::newRow("arcsec per pixel") << int(ARCSEC_PER_PIX) << 2.5 << 2.9 << 2.5 << 2.9;
    QTest::newRow("degrees wide") << int(DEG_WIDTH) << 0.8 << 1.2 << 0.8 * 3600 / 1280 << 1.2 * 3600 / 1280;
    QTest::newRow("arcminutes wide") << int(ARCMIN_WIDTH) << 48.0 << 72.0 << 48.0 * 60 / 1280 << 72.0 * 60 / 1280;
    // A longer focal length is a smaller scale: the range is sent low to high
    const double wide = qRadiansToDegrees(2 * atan(36. / (2 * 1000.))) * 3600 / 1280;
    const double narrow = qRadiansToDegrees(2 * atan(36. / (2 * 2000.))) * 3600 / 1280;
    QTest::newRow("focal length") << int(FOCAL_MM) << 1000.0 << 2000.0 << narrow << wide;
}

void TestAsterion::scaleRangeIsSentInArcsecPerPixel()
{
    QFETCH(int, units);
    QFETCH(double, low);
    QFETCH(double, high);
    QFETCH(double, expectedLow);
    QFETCH(double, expectedHigh);

    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "solved", [&](StellarSolver & solver, Parameters &)
    {
        solver.setSearchScale(low, high, ScaleUnits(units));
    }));
    QVERIFY(qAbs(valueAfter("--scale-low") - expectedLow) < 1e-4);
    QVERIFY(qAbs(valueAfter("--scale-high") - expectedHigh) < 1e-4);
}

void TestAsterion::withoutScaleTheFieldWidthLimitsBoundTheSearch()
{
    // KStars Align limits a blind solve to 1/4x-4x of the expected field
    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "solved", [](StellarSolver &, Parameters & params)
    {
        params.minwidth = 0.25;
        params.maxwidth = 4.0;
    }));
    QVERIFY(qAbs(valueAfter("--scale-low") - 0.25 * 3600 / 1280) < 1e-4);
    QVERIFY(qAbs(valueAfter("--scale-high") - 4.0 * 3600 / 1280) < 1e-4);
    QVERIFY(!recordedArgs().contains("--ra"));
}

void TestAsterion::positionIsSentInDegrees()
{
    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "solved", [](StellarSolver & solver, Parameters & params)
    {
        params.search_radius = 5;
        solver.setSearchPositionInDegrees(324.63, 69.25);
    }));
    QCOMPARE(valueAfter("--ra"), 324.63);
    QCOMPARE(valueAfter("--dec"), 69.25);
    QCOMPARE(valueAfter("--radius"), 5.0);
}

void TestAsterion::parityIsSent_data()
{
    QTest::addColumn<int>("parity");
    QTest::addColumn<QString>("expected");
    QTest::newRow("negative") << int(FITSImage::NEGATIVE) << "FLIPPED";
    QTest::newRow("positive") << int(FITSImage::POSITIVE) << "NORMAL";
    QTest::newRow("both") << int(FITSImage::BOTH) << QString();
}

void TestAsterion::parityIsSent()
{
    QFETCH(int, parity);
    QFETCH(QString, expected);
    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "solved", [&](StellarSolver &, Parameters & params)
    {
        params.search_parity = parity;
    }));
    const QStringList args = recordedArgs();
    const int index = args.indexOf("--parity");
    if (expected.isEmpty())
        QCOMPARE(index, -1);
    else
    {
        QVERIFY(index >= 0);
        QCOMPARE(args.at(index + 1), expected);
    }
}

void TestAsterion::unsolvedImageFails()
{
    QVERIFY(!solve(SOLVER_ASTERION, m_FakeAsterion, "unsolved"));
    QVERIFY2(m_Log.join('\n').contains("could not solve the image (12 stars found)"), qPrintable(m_Log.join('\n')));
}

void TestAsterion::missingCatalogFailsWithAHint()
{
    QVERIFY(!solve(SOLVER_ASTERION, m_FakeAsterion, "nocatalog"));
    const QString log = m_Log.join('\n');
    QVERIFY2(log.contains("No catalog is installed"), qPrintable(log));
    QVERIFY2(log.contains("asterion --download-catalog tycho2"), qPrintable(log));

    m_CatalogPath = "/opt/asterion/catalogs";
    const bool solved = solve(SOLVER_ASTERION, m_FakeAsterion, "nocatalog");
    m_CatalogPath.clear();
    QVERIFY(!solved);
    const QString hint = m_Log.join('\n');
    QVERIFY2(hint.contains("asterion --catalog-dir \"/opt/asterion/catalogs\" --download-catalog tycho2"), qPrintable(hint));
}

void TestAsterion::messagesGoToTheLogFile()
{
    const QString logFile = m_Dir.filePath("solver.log");
    QFile::remove(logFile);
    QVERIFY(!solve(SOLVER_ASTERION, m_FakeAsterion, "nocatalog", [&](StellarSolver & solver, Parameters &)
    {
        solver.setProperty("LogToFile", true);
        solver.setProperty("LogFileName", logFile);
    }));
    QFile file(logFile);
    QVERIFY(file.open(QIODevice::ReadOnly | QIODevice::Text));
    QVERIFY(QString::fromUtf8(file.readAll()).contains("No catalog is installed"));
}

void TestAsterion::unreadableResultFails()
{
    QVERIFY(!solve(SOLVER_ASTERION, m_FakeAsterion, "garbage"));
    QVERIFY2(m_Log.join('\n').contains("could not be read"), qPrintable(m_Log.join('\n')));
}

void TestAsterion::missingProgramFails()
{
    QVERIFY(!solve(SOLVER_ASTERION, m_Dir.filePath("no-such-asterion"), "solved"));
    QVERIFY2(m_Log.join('\n').contains("There is no Asterion solver at"), qPrintable(m_Log.join('\n')));
    QVERIFY(!QFile::exists(m_ArgsFile));
}

void TestAsterion::catalogFolderIsSentWhenSet()
{
    m_CatalogPath = "/opt/asterion/catalogs";
    const bool solved = solve(SOLVER_ASTERION, m_FakeAsterion, "solved");
    m_CatalogPath.clear();
    QVERIFY(solved);
    const QStringList args = recordedArgs();
    const int index = args.indexOf("--catalog-dir");
    QVERIFY(index >= 0);
    QCOMPARE(args.at(index + 1), QString("/opt/asterion/catalogs"));
}

void TestAsterion::noCatalogFolderLeavesAsterionsDefault()
{
    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "solved"));
    QVERIFY(!recordedArgs().contains("--catalog-dir"));
}

void TestAsterion::starExtractionIsAlwaysAsterions()
{
    QVERIFY(solve(SOLVER_ASTERION, m_FakeAsterion, "solved", [](StellarSolver & solver, Parameters &)
    {
        solver.setProperty("ExtractorType", EXTRACTOR_INTERNAL);
    }));
    QVERIFY2(m_Log.join('\n').contains("Asterion always finds the stars itself"), qPrintable(m_Log.join('\n')));
}

void TestAsterion::astapFieldOfViewIsTheImageHeight_data()
{
    QTest::addColumn<int>("units");
    QTest::addColumn<double>("low");
    QTest::addColumn<double>("high");
    QTest::addColumn<double>("expectedHeight");

    // The demo image is 1280x1024: its height is 0.8 of its width. ASTAP gets the middle of the range.
    QTest::newRow("arcsec per pixel") << int(ARCSEC_PER_PIX) << 2.5 << 2.9 << 2.7 * 1024 / 3600;
    QTest::newRow("degrees wide") << int(DEG_WIDTH) << 0.9 << 1.1 << 1.0 * 0.8;
    QTest::newRow("arcminutes wide") << int(ARCMIN_WIDTH) << 54.0 << 66.0 << 1.0 * 0.8;
}

void TestAsterion::astapFieldOfViewIsTheImageHeight()
{
    QFETCH(int, units);
    QFETCH(double, low);
    QFETCH(double, high);
    QFETCH(double, expectedHeight);

    solve(SOLVER_ASTAP, m_FakeAstap, "", [&](StellarSolver & solver, Parameters &)
    {
        solver.setSearchScale(low, high, ScaleUnits(units));
    });
    QVERIFY2(qAbs(valueAfter("-fov") - expectedHeight) < 1e-4, qPrintable(recordedArgs().join(' ')));
}

void TestAsterion::realAsterionSolvesTheDemoImage()
{
    const QString asterion = QStandardPaths::findExecutable("asterion");
    if (asterion.isEmpty())
        QSKIP("Asterion is not on the PATH");

    m_Log.clear();
    StellarSolver solver(m_Image.getStats(), m_Image.getImageBuffer());
    solver.setProperty("ProcessType", SOLVE);
    solver.setProperty("SolverType", SOLVER_ASTERION);
    solver.setProperty("ExtractorType", EXTRACTOR_BUILTIN);
    solver.setProperty("BasePath", m_Dir.path());
    ExternalProgramPaths paths = StellarSolver::getDefaultExternalPaths();
    paths.asterionBinaryPath = asterion;
    solver.setExternalFilePaths(paths);
    Parameters params = StellarSolver::getBuiltInProfiles().first();
    params.solverTimeLimit = 60;
    solver.setParameters(params);
    solver.setSearchScale(2.4, 3.0, ARCSEC_PER_PIX);
    solver.setLogLevel(LOG_MSG);
    connect(&solver, &StellarSolver::logOutput, this, [this](const QString & text)
    {
        QMutexLocker lock(&m_LogMutex);
        m_Log << text;
    }, Qt::DirectConnection);

    if (!solver.solve())
    {
        if (m_Log.join('\n').contains("No catalog"))
            QSKIP("No Asterion catalog is installed");
        QFAIL(qPrintable(m_Log.join('\n')));
    }
    const FITSImage::Solution solution = solver.getSolution();
    // The demo image's center, as every solver in the benchmark finds it
    QVERIFY(qAbs(solution.ra - 21.6422) < 0.001);
    QVERIFY(qAbs(solution.dec - 69.2526) < 0.001);
    QVERIFY(qAbs(solution.pixscale - 2.6812) < 0.001);
    QVERIFY(qAbs(solution.orientation - 90.0) < 0.1);
    QCOMPARE(solution.parity, FITSImage::NEGATIVE);
    // The WCS Asterion writes is loaded
    QVERIFY(solver.hasWCSData());
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
#if defined(__linux__)
    setlocale(LC_NUMERIC, "C");
#endif
    TestAsterion test;
    return QTest::qExec(&test, argc, argv);
}

#include "testasterion.moc"
