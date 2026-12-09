# StellarSolver Benchmark

`stellarsolver-benchmark` compares the plate solvers StellarSolver can run on the same images:

| Name | Solver | Stars extracted by |
| --- | --- | --- |
| `stellarsolver` | Internal astrometry.net | Internal SEP |
| `astap` | ASTAP | ASTAP |
| `watney` | Watney | Watney |
| `watney-sep` | Watney | Internal SEP, passed to Watney as a star list |
| `asterion` | Asterion | Asterion |
| `asterion-astap` | Asterion, in its ASTAP compatibility mode | Asterion |
| `astrometry` | Local astrometry.net `solve-field` | `solve-field` |

Each image is solved `--runs` times by every solver, in every hint mode. The tool prints each run, then a summary
per solver and mode: how many runs solved, the median, mean, minimum and maximum time of the solved runs, and the
largest distance of a solution from the median position of all solvers. Use the distance to spot a solver that
reports a wrong solution.

## Build

    mkdir build && cd build
    cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_BENCHMARK=ON .. && make -j4

## Usage

    stellarsolver-benchmark [options] image-file...

Compare the default solvers (`stellarsolver,astap,watney`) on a folder of FITS files, five timed runs each:

    stellarsolver-benchmark --runs 5 --index-files ~/.local/share/kstars/astrometry --csv results.csv lights/*.fits

ASTAP, Watney and Asterion are found at their default paths, at the path given with `--astap`, `--watney` or
`--asterion`, or by program name on the `PATH` (`--astap astap`). Asterion reads its catalogs from
the folder given with `--asterion-catalogs` (by default `/opt/asterion/catalogs` on Linux when it exists), or else
from `ASTERION_CATALOGS` or `~/.asterion/catalogs`; install one with `asterion --download-catalog tycho2`. To compare Asterion's ASTAP compatibility mode, `asterion-astap` needs a link
to Asterion named `astap` or `astap_cli`: `ln -s /path/to/asterion /some/dir/astap`, then
`--asterion-astap /some/dir/astap`. The tool lists where it found each external solver before it starts. A
solver that is not found fails every run.

### Hint modes

| Mode | Scale hint | Position hint |
| --- | --- | --- |
| `hinted` | yes | yes |
| `scale` | yes | no |
| `limited` | no, but the field width is limited to ¼×–4× of the known field, as KStars Align does | no |
| `blind` | no | no |

The hints come from `--ra`/`--dec` (degrees) and `--scale-low`/`--scale-high`/`--scale-units`, or else from the
FITS header (`RA`/`DEC` or `OBJCTRA`/`OBJCTDEC`, and `SCALE` or `FOCALLEN` with `PIXSIZE1`). `--no-header-hints` ignores the header.
By default the tool runs `hinted` and `blind`, or only `blind` when no hints are known; `--modes` picks others.

Watney cannot use a scale hint without a position hint, so its `scale` runs are blind.

### Options

| Option | Default | Meaning |
| --- | --- | --- |
| `--solvers` | `stellarsolver,astap,watney` | Solvers to compare |
| `--modes` | `hinted,blind` | Hint modes to run |
| `--runs` | 3 | Timed runs per image, solver and mode |
| `--warmup` | 0 | Untimed runs first, to fill disk caches |
| `--timeout` | 60 | Time limit per solve, in seconds |
| `--profile` | `1-Default` | Built-in parameters profile |
| `--radius` | profile | Search radius around the position hint, in degrees |
| `--index-files` | `/usr/share/astrometry` | Index folder for `stellarsolver` and `astrometry`; repeat for more |
| `--astap`, `--watney`, `--solve-field` | system default | Solver executables |
| `--csv` | | Write every run to a CSV file |
| `--verbose` | | Print the solver logs |

The first run of each solver also reads its star database from disk. Use `--warmup 1` to keep that out of
the timings, or leave it in to measure a cold start.
