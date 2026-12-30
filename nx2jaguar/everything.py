"""nx2j all: every step from the ExeFS to the PS4 package. A part that [paths] names is taken from there."""
import argparse

from . import cli, shaders

HELP = "lift, images, host, library, package"


def arguments(parser):
    pass


def step(project, name, *words):
    print(f"== nx2j {' '.join((name, *words))}", flush=True)
    m = cli.module(name)
    parser = argparse.ArgumentParser(prog=f"nx2j {name}")
    m.arguments(parser)
    return m.run(project, parser.parse_args(words)) or 0


def run(project, args):
    gfx = project.cfg["gfx"]["enabled"]
    steps = []
    if not project.replaced("lifted"):
        steps.append(("lift",))
    if not project.replaced("images"):
        steps.append(("images",))
    steps.append(("host", "--gfx") if gfx else ("host",))
    if not project.replaced("library_ps4"):
        steps.append(("library", "ps4"))
    steps.append(("package", "--variant", "gfx" if gfx else "nogfx"))
    for s in steps:
        if gfx and s[0] == "package":
            shaders.ensure_pack(project)
        code = step(project, *s)
        if code:
            print(f"nx2j {' '.join(s)} failed")
            return code
    return 0
