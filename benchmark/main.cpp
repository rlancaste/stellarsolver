/*  StellarSolver Benchmark, compares the speed and reliability of the solvers StellarSolver can run.

    This application is free software; you can redistribute it and/or
    modify it under the terms of the GNU General Public
    License as published by the Free Software Foundation; either
    version 2 of the License, or (at your option) any later version.
*/

#include <QCoreApplication>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>

#include "stellarsolver.h"
#include "ssolverutils/fileio.h"

namespace
{

struct SolverChoice
{
    QString name;
    SSolver::SolverType type;
    SSolver::ExtractorType extractor;
};

// The solvers the benchmark knows. External solvers extract their own stars, as KStars runs them.
const QList<SolverChoice> &knownSolvers()
{
    static const QList<SolverChoice> solvers =
    {
        {"stellarsolver", SSolver::SOLVER_STELLARSOLVER, SSolver::EXTRACTOR_INTERNAL},
        {"astap", SSolver::SOLVER_ASTAP, SSolver::EXTRACTOR_BUILTIN},
        {"watney", SSolver::SOLVER_WATNEYASTROMETRY, SSolver::EXTRACTOR_BUILTIN},
        {"watney-sep", SSolver::SOLVER_WATNEYASTROMETRY, SSolver::EXTRACTOR_INTERNAL},
        {"astrometry", SSolver::SOLVER_LOCALASTROMETRY, SSolver::EXTRACTOR_BUILTIN},
        {"asterion", SSolver::SOLVER_ASTERION, SSolver::EXTRACTOR_BUILTIN},
        // Asterion runs as ASTAP when its executable is called astap or astap_cli
        {"asterion-astap", SSolver::SOLVER_ASTAP, SSolver::EXTRACTOR_BUILTIN},
    };
    return solvers;
}

enum class HintMode
{
    Hinted, // scale and position
    Scale,   // scale only
    Limited, // no hints, field width limited to 1/4x..4x of the known field, as KStars Align does
    Blind    // no hints
};

QString hintModeName(HintMode mode)
{
    switch (mode)
    {
        case HintMode::Hinted:
            return "hinted";
        case HintMode::Scale:
            return "scale";
        case HintMode::Limited:
            return "limited";
        case HintMode::Blind:
            return "blind";
    }
    return QString();
}

struct Hints
{
    std::optional<double> ra;  // degrees
    std::optional<double> dec; // degrees
    std::optional<double> scaleLow;
    std::optional<double> scaleHigh;
    SSolver::ScaleUnits units = SSolver::ARCSEC_PER_PIX;

    bool hasPosition() const
    {
        return ra && dec;
    }
    bool hasScale() const
    {
        return scaleLow && scaleHigh;
    }
};

struct Options
{
    QStringList images;
    QList<SolverChoice> solvers;
    QList<HintMode> modes;
    ExternalProgramPaths paths;
    QString asterionAstapPath;
    QStringList indexFolders;
    QString profile = "1-Default";
    int runs = 3;
    int warmup = 0;
    int timeout = 60;
    double searchRadius = -1;
    bool headerHints = true;
    Hints hints;
    QString csvPath;
    bool verbose = false;
};

struct RunResult
{
    QString image;
    QString solver;
    HintMode mode;
    int run = 0;
    bool solved = false;
    double seconds = 0;
    int stars = 0;
    FITSImage::Solution solution {};
};

// Angular distance between two positions in arcseconds
double separationArcsec(double ra1, double dec1, double ra2, double dec2)
{
    constexpr double d2r = M_PI / 180.0;
    const double s = std::sin(dec1 * d2r) * std::sin(dec2 * d2r) +
                     std::cos(dec1 * d2r) * std::cos(dec2 * d2r) * std::cos((ra1 - ra2) * d2r);
    return std::acos(std::clamp(s, -1.0, 1.0)) / d2r * 3600.0;
}

double median(QList<double> values)
{
    if (values.isEmpty())
        return 0;
    std::sort(values.begin(), values.end());
    const int n = values.size();
    return n % 2 ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) / 2.0;
}

std::optional<double> parseDouble(const QCommandLineParser &parser, const QString &name, QString &error)
{
    if (!parser.isSet(name))
        return std::nullopt;
    bool ok = false;
    const double value = parser.value(name).toDouble(&ok);
    if (!ok)
    {
        error = QString("--%1 is not a number: %2").arg(name, parser.value(name));
        return std::nullopt;
    }
    return value;
}

bool parseScaleUnits(const QString &value, SSolver::ScaleUnits &units)
{
    if (value == "app" || value == "arcsecperpix")
        units = SSolver::ARCSEC_PER_PIX;
    else if (value == "dw" || value == "degw" || value == "degwidth")
        units = SSolver::DEG_WIDTH;
    else if (value == "aw" || value == "amw" || value == "arcminwidth")
        units = SSolver::ARCMIN_WIDTH;
    else if (value == "focalmm")
        units = SSolver::FOCAL_MM;
    else
        return false;
    return true;
}

bool parseCommandLine(QCoreApplication &app, Options &options, QString &error)
{
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Compares the speed and reliability of the plate solvers StellarSolver can run:\n"
        "the internal StellarSolver, ASTAP, Watney and a local astrometry.net solve-field.\n"
        "Each image is solved --runs times per solver and hint mode.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument("image-file", "Images to solve (FITS, or any format StellarSolver loads)", "image-file...");

    const ExternalProgramPaths defaults = StellarSolver::getDefaultExternalPaths();

    parser.addOptions(
    {
        {"solvers", "Comma separated solvers to compare: stellarsolver, astap, watney, watney-sep (Watney with the "
            "stars StellarSolver extracts), asterion, asterion-astap (Asterion in its ASTAP compatibility mode), astrometry "
            "(default: stellarsolver,astap,watney)", "list"},
        {"modes", "Comma separated hint modes: hinted (scale and position), scale (scale only), limited (no hints, "
            "field width limited to 1/4x-4x of the known field as KStars Align does), blind "
            "(default: hinted,blind, or blind when no hints are known)", "list"},
        {"astap", "ASTAP executable, a path or a program name on the PATH (default: " + defaults.astapBinaryPath + ")", "path"},
        {"asterion", "Asterion executable, a path or a program name on the PATH (default: " + defaults.asterionBinaryPath + ")", "path"},
        {"asterion-catalogs", "Folder of the Asterion catalogs (default: " +
            (defaults.asterionCatalogPath.isEmpty() ? QString("ASTERION_CATALOGS or ~/.asterion/catalogs") : defaults.asterionCatalogPath) + ")", "path"},
        {"asterion-astap", "Asterion executable for the asterion-astap solver, as a link or copy named astap or astap_cli, "
            "so it runs in its ASTAP compatibility mode", "path"},
        {"watney", "Watney executable, a path or a program name on the PATH (default: " + defaults.watneyBinaryPath + ")", "path"},
        {"solve-field", "astrometry.net solve-field executable (default: " + defaults.solverPath + ")", "path"},
        {"index-files", "Folder of astrometry.net index files for stellarsolver and astrometry; repeat for more folders "
            "(default: /usr/share/astrometry)", "path"},
        {"profile", "Built-in parameters profile (default: 1-Default)", "name"},
        {"runs", "Timed runs per image, solver and mode (default: 3)", "n"},
        {"warmup", "Untimed runs before the timed ones, to fill disk caches (default: 0)", "n"},
        {"timeout", "Time limit per solve in seconds (default: 60)", "seconds"},
        {"radius", "Search radius around the position hint in degrees (default: the profile's)", "degrees"},
        {"ra", "RA hint in degrees", "degrees"},
        {"dec", "Dec hint in degrees", "degrees"},
        {"scale-low", "Lower bound of the scale hint", "scale"},
        {"scale-high", "Upper bound of the scale hint", "scale"},
        {"scale-units", "Units of the scale hint: app (arcsec per pixel, default), degwidth, arcminwidth, focalmm", "units"},
        {"no-header-hints", "Ignore the position and scale found in FITS headers"},
        {"csv", "Write every run to this CSV file", "path"},
        {"verbose", "Print the solver logs"},
    });

    parser.process(app);

    options.images = parser.positionalArguments();
    if (options.images.isEmpty())
    {
        error = "No image given.";
        return false;
    }

    const QStringList solverNames = parser.value("solvers").isEmpty()
                                    ? QStringList{"stellarsolver", "astap", "watney"}
                                    : parser.value("solvers").split(',', Qt::SkipEmptyParts);
    for (const QString &name : solverNames)
    {
        auto it = std::find_if(knownSolvers().begin(), knownSolvers().end(), [&](const SolverChoice & s)
        {
            return s.name == name.trimmed().toLower();
        });
        if (it == knownSolvers().end())
        {
            error = "Unknown solver: " + name;
            return false;
        }
        options.solvers << *it;
    }

    options.paths = defaults;
    if (parser.isSet("astap"))
        options.paths.astapBinaryPath = parser.value("astap");
    if (parser.isSet("asterion"))
        options.paths.asterionBinaryPath = parser.value("asterion");
    if (parser.isSet("asterion-catalogs"))
        options.paths.asterionCatalogPath = parser.value("asterion-catalogs");
    options.asterionAstapPath = parser.value("asterion-astap");
    if (parser.isSet("watney"))
        options.paths.watneyBinaryPath = parser.value("watney");
    if (parser.isSet("solve-field"))
        options.paths.solverPath = parser.value("solve-field");

    for (const SolverChoice &solver : options.solvers)
    {
        if (solver.name != "asterion-astap")
            continue;
        const QString name = QFileInfo(options.asterionAstapPath).completeBaseName();
        if (options.asterionAstapPath.isEmpty() || (name != "astap" && name != "astap_cli"))
        {
            error = "The asterion-astap solver needs --asterion-astap with a link to Asterion named astap or astap_cli.";
            return false;
        }
    }

    options.indexFolders = parser.values("index-files");
    if (options.indexFolders.isEmpty())
        options.indexFolders << "/usr/share/astrometry";

    if (parser.isSet("profile"))
        options.profile = parser.value("profile");

    auto parseInt = [&](const QString & name, int &target, int minimum)
    {
        if (!parser.isSet(name))
            return true;
        bool ok = false;
        target = parser.value(name).toInt(&ok);
        if (!ok || target < minimum)
        {
            error = QString("--%1 must be a whole number of at least %2").arg(name).arg(minimum);
            return false;
        }
        return true;
    };
    if (!parseInt("runs", options.runs, 1) || !parseInt("warmup", options.warmup, 0)
            || !parseInt("timeout", options.timeout, 1))
        return false;

    if (auto radius = parseDouble(parser, "radius", error))
        options.searchRadius = *radius;
    options.hints.ra = parseDouble(parser, "ra", error);
    options.hints.dec = parseDouble(parser, "dec", error);
    options.hints.scaleLow = parseDouble(parser, "scale-low", error);
    options.hints.scaleHigh = parseDouble(parser, "scale-high", error);
    if (!error.isEmpty())
        return false;
    if (parser.isSet("scale-units") && !parseScaleUnits(parser.value("scale-units"), options.hints.units))
    {
        error = "Unknown scale units: " + parser.value("scale-units");
        return false;
    }
    if (options.hints.ra.has_value() != options.hints.dec.has_value())
    {
        error = "Give both --ra and --dec.";
        return false;
    }
    if (options.hints.scaleLow.has_value() != options.hints.scaleHigh.has_value())
    {
        error = "Give both --scale-low and --scale-high.";
        return false;
    }

    options.headerHints = !parser.isSet("no-header-hints");
    options.csvPath = parser.value("csv");
    options.verbose = parser.isSet("verbose");

    if (parser.isSet("modes"))
    {
        for (const QString &mode : parser.value("modes").split(',', Qt::SkipEmptyParts))
        {
            const QString m = mode.trimmed().toLower();
            if (m == "hinted")
                options.modes << HintMode::Hinted;
            else if (m == "scale")
                options.modes << HintMode::Scale;
            else if (m == "limited")
                options.modes << HintMode::Limited;
            else if (m == "blind")
                options.modes << HintMode::Blind;
            else
            {
                error = "Unknown hint mode: " + mode;
                return false;
            }
        }
    }

    return true;
}

// Hints for one image: the command line wins over the FITS header
Hints hintsForImage(const Options &options, const fileio &loader)
{
    Hints hints = options.hints;
    if (!options.headerHints)
        return hints;
    if (!hints.hasPosition() && loader.position_given)
    {
        // fileio gives RA in hours
        hints.ra = loader.ra * 15.0;
        hints.dec = loader.dec;
    }
    if (!hints.hasScale() && loader.scale_given)
    {
        hints.scaleLow = loader.scale_low;
        hints.scaleHigh = loader.scale_high;
        hints.units = loader.scale_units;
    }
    return hints;
}

// Width of the image in degrees at the middle of the scale hint
double fieldWidthDegrees(const Hints &hints, const FITSImage::Statistic &stats)
{
    const double scale = (*hints.scaleLow + *hints.scaleHigh) / 2.0;
    switch (hints.units)
    {
        case SSolver::ARCSEC_PER_PIX:
            return scale * stats.width / 3600.0;
        case SSolver::ARCMIN_WIDTH:
            return scale / 60.0;
        case SSolver::FOCAL_MM:
            return scale > 0 ? 2.0 * std::atan(36.0 / (2.0 * scale)) * 180.0 / M_PI : 0;
        case SSolver::DEG_WIDTH:
        default:
            return scale;
    }
}

// The external program paths for one solver: in its ASTAP compatibility mode, Asterion takes the place of ASTAP
ExternalProgramPaths pathsFor(const Options &options, const SolverChoice &solver)
{
    ExternalProgramPaths paths = options.paths;
    if (solver.name == "asterion-astap")
        paths.astapBinaryPath = options.asterionAstapPath;
    return paths;
}

RunResult solveOnce(const Options &options, const SolverChoice &solver, HintMode mode, const Hints &hints,
                    const FITSImage::Statistic &stats, const uint8_t *buffer)
{
    RunResult result;
    result.solver = solver.name;
    result.mode = mode;

    StellarSolver stellarSolver(stats, buffer);
    stellarSolver.setProperty("ProcessType", SSolver::SOLVE);
    stellarSolver.setProperty("SolverType", solver.type);
    stellarSolver.setProperty("ExtractorType", solver.extractor);
    stellarSolver.setProperty("AutoGenerateAstroConfig", true);
    stellarSolver.setExternalFilePaths(pathsFor(options, solver));
    stellarSolver.setIndexFolderPaths(options.indexFolders);

    const QList<SSolver::Parameters> profiles = StellarSolver::getBuiltInProfiles();
    SSolver::Parameters params = profiles.isEmpty() ? SSolver::Parameters() : profiles.first();
    for (const SSolver::Parameters &profile : profiles)
    {
        if (profile.listName == options.profile)
            params = profile;
    }
    params.solverTimeLimit = options.timeout;
    if (options.searchRadius > 0)
        params.search_radius = options.searchRadius;
    stellarSolver.setParameters(params);

    if (mode == HintMode::Limited && hints.hasScale())
    {
        // The same limits KStars Align sets with SolverUtils::setExpectedFieldWidth()
        const double width = fieldWidthDegrees(hints, stats);
        if (width > 0)
        {
            params.minwidth = std::max(0.1, width / 4.0);
            params.maxwidth = std::min(180.0, width * 4.0);
            stellarSolver.setParameters(params);
        }
    }

    if ((mode == HintMode::Hinted || mode == HintMode::Scale) && hints.hasScale())
        stellarSolver.setSearchScale(*hints.scaleLow, *hints.scaleHigh, hints.units);
    else
        stellarSolver.setProperty("UseScale", false);

    if (mode == HintMode::Hinted && hints.hasPosition())
        stellarSolver.setSearchPositionInDegrees(*hints.ra, *hints.dec);
    else
        stellarSolver.setProperty("UsePosition", false);

    if (options.verbose)
    {
        stellarSolver.setSSLogLevel(SSolver::LOG_NORMAL);
        stellarSolver.setLogLevel(SSolver::LOG_MSG);
        QObject::connect(&stellarSolver, &StellarSolver::logOutput, [](const QString & text)
        {
            fprintf(stderr, "    %s\n", text.toUtf8().constData());
        });
    }

    QElapsedTimer timer;
    timer.start();
    result.solved = stellarSolver.solve();
    result.seconds = timer.nsecsElapsed() / 1e9;
    result.stars = stellarSolver.getNumStarsFound();
    if (result.solved)
        result.solution = stellarSolver.getSolution();
    return result;
}

void writeCsv(const QString &path, const QList<RunResult> &results)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        fprintf(stderr, "Cannot write %s: %s\n", path.toUtf8().constData(), file.errorString().toUtf8().constData());
        return;
    }
    QTextStream out(&file);
    out << "image,solver,mode,run,solved,seconds,stars,ra_deg,dec_deg,pixscale_arcsec,field_width_arcmin,orientation_deg\n";
    for (const RunResult &r : results)
    {
        out << '"' << QString(r.image).replace('"', "\"\"") << "\"," << r.solver << ',' << hintModeName(r.mode) << ','
            << r.run << ',' << (r.solved ? 1 : 0) << ',' << QString::number(r.seconds, 'f', 3) << ',' << r.stars;
        if (r.solved)
            out << ',' << QString::number(r.solution.ra, 'f', 7) << ',' << QString::number(r.solution.dec, 'f', 7) << ','
                << QString::number(r.solution.pixscale, 'f', 6) << ',' << QString::number(r.solution.fieldWidth, 'f', 5) << ','
                << QString::number(r.solution.orientation, 'f', 4);
        else
            out << ",,,,,";
        out << '\n';
    }
}

// Per solver and mode: solve rate, times of the solved runs, and how far its solutions lie from
// the median solution of all solvers for the same image.
void printSummary(const Options &options, const QList<RunResult> &results)
{
    // Reference position per image: the median of every solved run, so no single solver is the reference
    QMap<QString, QPair<double, double>> reference;
    for (const QString &image : options.images)
    {
        QList<double> ras, decs;
        for (const RunResult &r : results)
        {
            if (r.image == image && r.solved)
            {
                ras << r.solution.ra;
                decs << r.solution.dec;
            }
        }
        if (!ras.isEmpty())
            reference[image] = {median(ras), median(decs)};
    }

    printf("\n%-14s %-7s %9s %9s %9s %9s %9s %14s\n", "Solver", "Mode", "Solved", "Median s", "Mean s", "Min s",
           "Max s", "Max offset \"");
    printf("%s\n", QString(14 + 1 + 7 + 6 * 10 + 15, '-').toUtf8().constData());

    for (const SolverChoice &solver : options.solvers)
    {
        for (HintMode mode : options.modes)
        {
            int total = 0, solved = 0;
            QList<double> times;
            double maxOffset = 0;
            for (const RunResult &r : results)
            {
                if (r.solver != solver.name || r.mode != mode)
                    continue;
                total++;
                if (!r.solved)
                    continue;
                solved++;
                times << r.seconds;
                if (reference.contains(r.image))
                {
                    const auto ref = reference[r.image];
                    maxOffset = std::max(maxOffset, separationArcsec(r.solution.ra, r.solution.dec, ref.first, ref.second));
                }
            }
            if (total == 0)
                continue;

            const QString solvedText = QString("%1/%2").arg(solved).arg(total);
            if (times.isEmpty())
            {
                printf("%-14s %-7s %9s %9s %9s %9s %9s %14s\n", solver.name.toUtf8().constData(),
                       hintModeName(mode).toUtf8().constData(), solvedText.toUtf8().constData(), "-", "-", "-", "-", "-");
                continue;
            }
            double sum = 0;
            for (double t : times)
                sum += t;
            printf("%-14s %-7s %9s %9.2f %9.2f %9.2f %9.2f %14.1f\n", solver.name.toUtf8().constData(),
                   hintModeName(mode).toUtf8().constData(), solvedText.toUtf8().constData(), median(times),
                   sum / times.size(), *std::min_element(times.begin(), times.end()),
                   *std::max_element(times.begin(), times.end()), maxOffset);
        }
    }

    // Fastest solver per mode by median time over the solved runs, among the solvers that solved every run
    printf("\n");
    for (HintMode mode : options.modes)
    {
        QString best;
        double bestTime = 0;
        for (const SolverChoice &solver : options.solvers)
        {
            int total = 0;
            QList<double> times;
            for (const RunResult &r : results)
            {
                if (r.solver != solver.name || r.mode != mode)
                    continue;
                total++;
                if (r.solved)
                    times << r.seconds;
            }
            if (total == 0 || times.size() != total)
                continue;
            const double m = median(times);
            if (best.isEmpty() || m < bestTime)
            {
                best = solver.name;
                bestTime = m;
            }
        }
        if (best.isEmpty())
            printf("Fastest %s: none solved every run\n", hintModeName(mode).toUtf8().constData());
        else
            printf("Fastest %s: %s (median %.2f s)\n", hintModeName(mode).toUtf8().constData(),
                   best.toUtf8().constData(), bestTime);
    }
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("StellarSolver Benchmark");
    QCoreApplication::setApplicationVersion(StellarSolver::getVersion());

    Options options;
    QString error;
    if (!parseCommandLine(app, options, error))
    {
        fprintf(stderr, "%s\nRun with --help for the options.\n", error.toUtf8().constData());
        return 1;
    }

    // Report where each external solver was found, or that it is missing, before spending time on runs
    for (const SolverChoice &solver : options.solvers)
    {
        QString path;
        if (solver.type == SSolver::SOLVER_ASTAP)
            path = pathsFor(options, solver).astapBinaryPath;
        else if (solver.type == SSolver::SOLVER_WATNEYASTROMETRY)
            path = options.paths.watneyBinaryPath;
        else if (solver.type == SSolver::SOLVER_ASTERION)
            path = options.paths.asterionBinaryPath;
        else if (solver.type == SSolver::SOLVER_LOCALASTROMETRY)
            path = options.paths.solverPath;
        else
            continue;
        const QString resolved = StellarSolver::resolveExecutable(path);
        if (QFileInfo(resolved).isFile())
            printf("%-12s %s\n", solver.name.toUtf8().constData(), resolved.toUtf8().constData());
        else
            printf("%-12s not found at %s, its runs will fail\n", solver.name.toUtf8().constData(),
                   path.toUtf8().constData());
    }

    QList<RunResult> results;
    QList<HintMode> modesUsed;

    for (const QString &image : options.images)
    {
        fileio loader;
        loader.logToSignal = false;
        if (!loader.loadImage(image))
        {
            fprintf(stderr, "Cannot load %s, skipping it\n", image.toUtf8().constData());
            continue;
        }
        const FITSImage::Statistic stats = loader.getStats();
        const uint8_t *buffer = loader.getImageBuffer();
        const Hints hints = hintsForImage(options, loader);

        QList<HintMode> modes = options.modes;
        if (modes.isEmpty())
        {
            if (hints.hasScale() || hints.hasPosition())
                modes << HintMode::Hinted;
            modes << HintMode::Blind;
        }

        printf("\n%s: %dx%d", image.toUtf8().constData(), stats.width, stats.height);
        if (hints.hasPosition())
            printf(", position %.4f %.4f", *hints.ra, *hints.dec);
        if (hints.hasScale())
            printf(", scale %.3f-%.3f", *hints.scaleLow, *hints.scaleHigh);
        printf("\n");

        for (HintMode mode : modes)
        {
            if (!modesUsed.contains(mode))
                modesUsed << mode;
            if (mode == HintMode::Hinted && !hints.hasPosition() && !hints.hasScale())
                printf("  no hints known, hinted runs are blind\n");

            for (const SolverChoice &solver : options.solvers)
            {
                for (int i = 0; i < options.warmup; ++i)
                    solveOnce(options, solver, mode, hints, stats, buffer);

                for (int run = 1; run <= options.runs; ++run)
                {
                    RunResult r = solveOnce(options, solver, mode, hints, stats, buffer);
                    r.image = image;
                    r.run = run;
                    if (r.solved)
                        printf("  %-14s %-7s run %d: %7.2f s  RA %.5f Dec %.5f  %.3f\"/px\n", solver.name.toUtf8().constData(),
                               hintModeName(mode).toUtf8().constData(), run, r.seconds, r.solution.ra, r.solution.dec,
                               r.solution.pixscale);
                    else
                        printf("  %-14s %-7s run %d: %7.2f s  failed\n", solver.name.toUtf8().constData(),
                               hintModeName(mode).toUtf8().constData(), run, r.seconds);
                    fflush(stdout);
                    results << r;
                }
            }
        }
    }

    if (results.isEmpty())
    {
        fprintf(stderr, "No image could be solved.\n");
        return 1;
    }

    // The summary lists the modes in the order they ran
    options.modes = modesUsed;
    printSummary(options, results);

    if (!options.csvPath.isEmpty())
        writeCsv(options.csvPath, results);

    return 0;
}
