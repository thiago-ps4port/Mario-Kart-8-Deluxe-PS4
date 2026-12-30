"""The command line: nx2j <command> [--game DIR] ...

A command is a module of this package with HELP (one line), arguments(parser) and run(project, args) -> exit code.
NO_PROJECT = True marks one that works without a project.
"""
import argparse
import importlib
import subprocess
import sys

from . import __version__
from .project import Project, ProjectError

COMMANDS = ("doctor", "profile", "lift", "images", "host", "run", "library", "shaders", "order",
            "pack", "buttons", "package", "all")
MODULES = {"all": "everything", "run": "run_host"}


def module(name):
    return importlib.import_module("." + MODULES.get(name, name), __package__)


def game_first(argv):
    """--game may stand anywhere before a "--"; the parsers of the commands' own subcommands do not know it."""
    end = argv.index("--") if "--" in argv else len(argv)
    for i, word in enumerate(argv[:end]):
        n = 2 if word == "--game" else 1 if word.startswith("--game=") else 0
        if n and 1 < i <= end - n:
            return [argv[0], *argv[i:i + n], *argv[1:i], *argv[i + n:]]
    return argv


def main(argv=None):
    ap = argparse.ArgumentParser(prog="nx2j", description="Switch programs as native PS4 apps, translated ahead of time.")
    ap.add_argument("--version", action="version", version=f"NX2Jaguar {__version__}")
    sub = ap.add_subparsers(dest="command", metavar="command", required=True)
    for name in COMMANDS:
        try:
            m = module(name)
        except ModuleNotFoundError as e:
            if e.name and e.name.startswith(__package__):
                continue                     # not there yet
            raise
        p = sub.add_parser(name, help=m.HELP, description=m.HELP)
        if not getattr(m, "NO_PROJECT", False):
            p.add_argument("--game", default=".", metavar="DIR", help="the project's folder (default: this one)")
        m.arguments(p)
        p.set_defaults(module=m)
    args = ap.parse_args(game_first(sys.argv[1:] if argv is None else list(argv)))
    sys.stdout.reconfigure(line_buffering=True)      # in step with what the tools it calls print
    try:
        if getattr(args.module, "NO_PROJECT", False):
            return args.module.run(None, args) or 0
        project = Project.load(args.game)
        project.write_generated()
        return args.module.run(project, args) or 0
    except ProjectError as e:
        print(f"nx2j: {e}", file=sys.stderr)
        return 2
    except subprocess.CalledProcessError as e:
        print(f"nx2j: {args.command} failed (exit code {e.returncode})", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130
