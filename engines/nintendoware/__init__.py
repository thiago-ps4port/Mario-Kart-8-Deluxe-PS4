"""NintendoWare for the Switch (agl, G3d, Vfx, Ui2d, nn::gfx): reads the shader archives of a game's RomFS and derives
under which answers its shaders are drawn, so that they can be translated before anyone has played. README.md."""
from .. import Program


def programs(project):
    """Every shader of the game's archives and the files that hold it."""
    from .index import Game, Index
    ix = Index(Game.of(project))
    for h, s in ix.stages.items():
        if s.translated:
            files = sorted({p.file for p in ix.used[h] if p.file in ix.sizes})
            yield Program(h, s.shared, tuple((f, 0, ix.sizes[f]) for f in files))


BUTTONS = "pictures.py", "files.py", "yaz0.c"


def buttons(project, table):
    """The files of the RomFS that show buttons, changed as the game's buttons.toml says."""
    from .pictures import changes
    return changes(project, table)


def drawn_with(project):
    """The likely pipelines of the models and effects of each file, the code hash of each shader's key, and what may take a
    pipeline's place (draws.Draws.next)"""
    from .commands import Work
    w = Work(project)
    d = w.draws()
    return d.announced(), {k: h for h, keys in w.known.items() for k in keys}, d.next


def main(project, arguments):
    from .commands import main
    return main(project, arguments)
