"""What is known about game engines: where a game's files hold its shaders, which of them it draws together, and where
its buttons are.

The toolkit works without one ([game] engine = "none"): shaders and pipelines are then learnt from play alone. An engine
is a package here that offers

  programs(project)                      every shader of the game's files, as Program
  main(project, arguments)               its own commands (nx2j shaders engine ...)
  buttons(project, table)                the files that show buttons with others, as nx2jaguar.buttons.Change, from what
                                         the game's buttons.toml says (may be missing), and BUTTONS, the files of the
                                         package that have a part in it
  drawn_with(project)                    not every engine: ({RomFS path: pipeline recipes its contents are drawn with},
                                         {pack key: code hash}), for games that have all their shaders from the start

and hands what it derives over in the forms the toolkit has anyway: miss records (shaders/keys.py) and pipeline recipes
(shaders/recipes.py). Keys are never made here: shaders/keys.py does.
"""
import importlib
from typing import NamedTuple


class Program(NamedTuple):
    code: bytes                         # its code hash (shaders/keys.py)
    shared: int                         # bytes of shared memory of a compute shader
    places: tuple                       # ((RomFS path, offset, bytes), ...): what is read to load it


def load(name):
    """The package of [game] engine; None for "none"."""
    return None if name == "none" else importlib.import_module("." + name, __name__)
