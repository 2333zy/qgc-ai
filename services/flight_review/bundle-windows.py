"""Build a portable backend folder that can sit beside a distributed QGC exe."""

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, help="New FlightReview folder inside a QGC distribution")
    args = parser.parse_args()
    service = Path(__file__).resolve().parent
    repository = service.parents[1]
    upstream_app = repository/"flight_review"/"app"
    if not (upstream_app/"plot_app"/"main.py").is_file():
        raise SystemExit("Initialize the Flight Review submodule first")
    if args.output and args.output.resolve().exists():
        raise SystemExit("Output folder already exists; choose a new folder to preserve the previous package")
    command = [sys.executable, "-m", "PyInstaller", "--noconfirm", "--clean", "--onedir", "--console",
               "--name", "FlightReviewBackend", "--distpath", str(service/"dist"),
               "--workpath", str(service/"build"), "--specpath", str(service/"build"),
               "--paths", str(upstream_app), "--paths", str(upstream_app/"plot_app"),
               "--collect-data", "bokeh", "--collect-data", "xyzservices", "--collect-all", "pyfftw",
               "--collect-submodules", "pyulog", "--hidden-import", "matplotlib.backends.backend_agg"]
    # Bokeh executes main.py from the on-disk application directory. Its imports
    # must also be present in the frozen dependency graph.
    for path in (upstream_app/"plot_app").glob("*.py"):
        if path.stem not in ("__init__", "main"):
            command += ["--hidden-import", path.stem]
    command += ["--hidden-import", "tornado_handlers.download", "--hidden-import", "tornado_handlers.three_d",
                str(service/"backend.py")]
    subprocess.run(command, cwd=service, check=True)
    bundle = service/"dist"/"FlightReviewBackend"
    source = bundle/"flight_review"
    source.mkdir(exist_ok=True)
    shutil.copytree(upstream_app, source/"app", dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns(".git", ".venv", "__pycache__", "*.pyc", "config_user.ini",
                                                 "private_key.pem", "data", ".ipynb_checkpoints"))
    shutil.copy2(repository/"flight_review"/"LICENSE.md", source/"LICENSE.md")
    shutil.copy2(service/"requirements-windows.txt", bundle/"requirements-windows.txt")
    revision = subprocess.check_output(["git", "-C", str(repository/"flight_review"), "rev-parse", "HEAD"], text=True).strip()
    (bundle/"upstream-revision.txt").write_text(revision+"\n", encoding="utf-8")
    environment = dict(os.environ)
    environment["QGC_FLIGHT_REVIEW_TEST_BUNDLE"] = str(bundle)
    subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", str(service/"tests"),
                    "-p", "test_backend.py", "-v"], cwd=service, env=environment, check=True)
    if args.output:
        shutil.copytree(bundle, args.output.resolve())
        print(f"Portable Flight Review backend: {args.output.resolve()}")
    else:
        print(f"Portable Flight Review backend: {bundle}")


if __name__ == "__main__":
    main()
