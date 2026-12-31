"""nx2j run: starts the Linux executable with the project's files.

The graphics mode is NX2J_NVN: vulkan with --gfx. Without it the program stops where it asks for graphics (exit code 3),
or, with --seconds, goes on loading until the time is up. NX2J_NVN, NX2J_LOG and every other setting of the runtime may
be given in the environment, also by its older name FF_NVN and so on. What the program writes goes to host/user/.
"""
import os
import subprocess

from . import build, buttons, host, shaders
from . import romfs as romfs_tool
from .project import ProjectError

HELP = "run the Linux executable"


def arguments(parser):
    parser.add_argument("--gfx", action="store_true", help="with the renderer (nx2j host --gfx)")
    parser.add_argument("--seconds", type=float, metavar="S", help="stop after S seconds")
    parser.add_argument("options", nargs="*", metavar="-- options", help="passed on to the runtime")


def run(project, args):
    program = project.path("host") / ("nx_live_gfx" if args.gfx else "nx_live")
    if not program.is_file():
        raise ProjectError(f"{program} is missing (run: nx2j host{' --gfx' if args.gfx else ''})")
    user, romfs, index = project.path("host") / "user", project.path("romfs"), project.path("romfs_index")
    if not (project.path("images") / "main").is_file() or not index.is_file():
        raise ProjectError("the images or the RomFS index are missing (run: nx2j images)")
    build.images(project)
    if why := host.outdated(project, program):
        raise ProjectError(f"{why} (run: nx2j host{' --gfx' if args.gfx else ''})")
    user.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)

    def default(name, value):
        if f"FF_{name}" not in env and f"NX2J_{name}" not in env:
            env[f"FF_{name}"] = value
    if args.gfx or args.seconds:
        default("NVN", "vulkan" if args.gfx else "park")
    default("LOG", str(user / "run.log"))
    if pictures := buttons.ensure(project):
        default("BUTTONS", str(pictures))
    if args.gfx:
        for name, value in shaders.run_env(project).items():
            default(name.removeprefix("FF_"), value)
    command = [program, "--images", project.path("images"), "--exefs", project.path("exefs"), "--romfs", index.parent,
               "--save", user / "save"]
    if romfs:
        command += ["--romfs-root", romfs]
    if project.path("control"):
        command += ["--control", project.path("control")]
    if romfs_tool.add_ons(project.path("dlc"), user / "dlc"):
        command += ["--dlc", user / "dlc"]
    if args.seconds:
        command += ["--seconds", args.seconds]
    code = subprocess.run([str(c) for c in [*command, *args.options]], cwd=user, env=env).returncode
    if code == 3:
        print("the program reached its graphics, which this build has not (nx2j run --gfx has)")
    return code if code >= 0 else 128 - code         # a signal, as a shell reports it
