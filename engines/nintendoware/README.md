# NintendoWare and agl

Finds the shaders of games made with Nintendo's own libraries in the game's files, with the answers under which they
will be drawn, so that they are translated before anyone has played, and the pipelines its models and effects are drawn
with, so that those are compiled before anyone has seen them. Unlike an engine that compiles shaders per
material, these libraries bring every variation precompiled: what is in the files is all a game can draw with.

```
nx2j shaders engine index               reads the RomFS and the modules into <build>/shaders/nintendoware (a minute)
nx2j shaders engine report              what there is, what it needs of the renderer, what the pack has
nx2j shaders engine records             miss records of the shaders the cache lacks
nx2j shaders misses                     translates them
nx2j shaders pack
nx2j shaders pipelines                  what sessions recorded: the list of the start
nx2j shaders engine recipes             the pipelines of the models and effects: predicted.nxj
nx2j shaders ahead                      which files of the RomFS announce them
nx2j shaders driver-cache
```

`records --kind g3d` takes only the shaders of one kind of archive (the table below), `records --chosen` leaves out the
variations of a shading model that the options of none of its materials choose. `engine list FILE` writes every program
with its options and code hashes as a table. `engine validate` holds what was derived against the records of sessions:
it returns 1 when a recorded shader is not in the files or was drawn under other answers. Run it after the first session
with another game. What a Linux run harvests was loaded and not drawn, so those answers prove nothing; `validate` counts
them apart.

A record is two small files and a translation four, which is slow on a Windows drive seen from WSL: a game with 28000
shaders takes some minutes for `records`, about ten for `misses` and three for `pack`.

## What has to be known about a game

`nintendoware.toml` beside `game.toml`. Without it the shaders are found all the same, but of games with `.bfsha` files
not which of them the materials choose, and no pipelines:

```toml
skin_option = ""             # the option of the shading models that has the number of bones per vertex
effect_names = { objects = "", lists = "" }

[[passes]]                   # as often as the renderer has passes: which materials it draws, with what, to where
materials = "material"
when = { blend = "0" }
colours = [122, 37]
depth = 126

[[effects]]
paths = [0]
colours = [122]

[[handheld]]
colours = [122, 37]
more = [78]

[[changes]]
choose = { burnt = "1" }
```

`skin_option`: a material does not say it: it is a property of the shape. Without it `index` counts materials that have no program for
their options, and `--chosen` is wrong for models with bones. The option is in the last column of `engine list`: its
name speaks of skinning or weights, its values are numbers from 0 on.

`effect_names`: an effect is drawn by its name, and the game's own lists say which object has which. `objects` is the end
of the name of the BYML in an object's archive that names its lists, `lists` the folder of the RomFS with the BYMLs of
those names; the names of effect sets are among their strings. Without it no file announces an effect.

`[[passes]]`: the files do not say which passes the game's renderer has. A recorded pipeline shows its targets, its
blending and its program; `engine list` names the program's options, and a material with the same ones the pass. Per pass:

| Key | |
|---|---|
| `materials` | the shading model of the materials it draws |
| `when` | what they have to say: `{option or render information = value, or a list of them}` |
| `model` | the shading model of its programs, when it draws with another one (depth, masks) |
| `choose` | `{option of the program = choice}` where the material does not decide; a list makes a pipeline of each |
| `take` | `{option of the program = option of the material}` with the same choices under another name |
| `bound` | choices of the program for which the vertex buffers are bound, when a draw takes another one just then |
| `colours`, `depth` | `VkFormat` of the targets |
| `clamp` | 2, or 3 where depths outside the range are kept (shadows of the sun); a list makes a pipeline of each |
| `blend` | per target, or one for all: on, source, destination, operation, the same three for alpha, mask of the channels, all as Vulkan's numbers. Left out: everything is written |
| `guess` | `true`: few of these are ever drawn. They are compiled for the package, but no file announces them |

`[[effects]]` has the targets and `guess` as well, and `paths`, the numbers emitters have for the way they are drawn;
`blends`, by how an emitter blends (0 see-through, 1 light); `stage`, 1 and 2 for an emitter's further shaders (shadows).

`[[handheld]]`: a renderer may draw to more targets in handheld mode, for one that puts a picture together from two. For
passes and effects with the targets `colours` it adds those of `more`. The files then announce the pipelines of the mode
the player has set. Play once in each mode to see whether a game has this.

`[[changes]]`: a renderer may give a model that is on the screen another program from one picture to the next: it burns,
it rains, a cutscene draws to fewer targets. Until the new pipeline is there, the model is drawn with its former one or is
missing for a moment. So a change makes the pipelines of every model with it as well, alone and together with one other
change, and they are made once the usual one has been drawn (`nx2j shaders ahead`). `choose` is as in a pass.
`handheld = false`: what `[[handheld]]` adds is left out meanwhile. The file of a model announces those with one change
too, unless `file = false`. `scenes`: a list of paths of the RomFS (`*` stands for anything) for a change that belongs to a
scene, such as its weather: those files, and no other, announce it for the models they name.

`scenes = "folder/*.szs"`, above the tables: the archives of the game's scenes. Their BYMLs name the models in them, for
`[[changes]]`, and effects that no object has, such as those of a waterfall: the scene then announces them.

`engine recipes` holds what comes out against the recorded pipelines, program by program: "derived", "drawn in another
way" (the shaders are right, the pass is not) or "not derived". It returns the number of those of models and effects
that are not derived. `--against FILE` takes more recorded ones, such as a console's `pipeline-v1.history`.

## The files

| Kind | Files | How a program is chosen |
|---|---|---|
| `g3d` | BFSHA (`.bfsha`), and BNSH inside | by the options of a material (static) and of the draw (dynamic), packed into a key |
| `agl` | `.sharcb` of agl | by its place: every combination of the options, the last option counts fastest |
| `vfx` | `.ptcl`, VFXB version 0x16 | an emitter has the numbers of its variations |
| `gfx` | BNSH (`.bnsh`; also inside the program itself, as `nn::gfx` libraries link it) | by the program |
| `sead` | the primitive drawer's shader file | one program |

Older files (SDK 4: BFRES 4 and 5, BFSHA 3, VFXB 0x15) are only searched for the BNSH in them: all their shaders are
found, but not which materials and emitters choose them, so no pipelines are derived. A `.sharcb` of that time is read whole.

They are found in Yaz0 and SARC archives (`.szs` and others), at any depth, by their contents and not by their names.
Materials come from BFRES. `index` names every file it cannot read and every one with a control section that no reader
came to, whatever kind of file that is, and then returns 1; `passed.txt` beside the index has them all. What is
compressed in another way is only known when it is zstd. The layouts are described at the top of the Python files that
read them.

## What is derived, and from what

- **Texture types**: from the shader's instructions (`maxwell.py`). Each says what it reads, 2D, cube or array, and that
  is what the game has to bind. A texture that a shader only asks for its size has the type with which the other stages
  of its programs read it. Programs that share such a shader may differ in that; it then gets a record for each type.
- **Vertex attributes**: integers where the shader computes with integers at once; floats otherwise.
- **Colour outputs**: floats. None of these libraries is known to write integers.
- **Shared memory** of compute shaders: from the control section.
- **Image formats** of compute shaders that convert when they load or store: *not told by the files*. Such a shader
  gets a record for each of the formats that targets and volumes usually have (`answers.py`), and a session records it
  when a game uses another one, as it does without an engine.

A texture that is only asked for its size where no other stage reads it is not told either: no record is written,
`records` names it, and a session has to record the shader.

A shader that asks for nothing the files do not tell has the same key here and in a running game. That needs keys that
do not depend on what lies behind a short control section: `shaders/keys.py`, `control_section`.

- **Pipelines** of models and effects: the program a material's options and a shape's bones choose, or an emitter's
  number; the vertex buffers of the shape or of the particles' primitive, as far as the program reads them; the targets
  and the blending of `nintendoware.toml`. A file announces those of its own materials and of the effects its object has
  (`nx2j shaders ahead`), so they are made while the game loads it.

Not derived: pipelines of agl's programs, which filter whole pictures, and of 2D layouts. No file tells how those are
drawn. `engine recipes` takes the recorded ones and adds the other variations of the same programs, with the same states.
A compute pipeline is its shader and nothing else, so those of all compute shaders are there.

Not supported: big-endian files (Wii U), other versions of VFXB, geometry shaders (listed; the renderer has its own way
for some, `[gfx] geometry`), tessellation.

## Buttons

`pictures.py` puts the buttons of a PS4 controller where a game shows those of the Switch, for `nx2j buttons`. In a game
with these libraries nearly all of them are glyphs of one picture font, and the texts name them by the codes of the
Switch's own button font (U+E0A0 to U+E152). So `buttons.toml` beside `game.toml` is short:

```toml
[[font]]
files = "Layout/*/Font.szs"  # in the RomFS; also a list
name = "Buttons.bffnt"       # the file in the archive
```

A, B, X, Y, L, R, ZL, ZR, plus, minus, HOME, capture, the four directions, the pressed sticks and the controllers are
drawn anew, each as large as it was. A and B follow the console's setting for the button that confirms. The rest stays:
sticks look alike, and SL, SR and the signs for a Joy-Con held sideways are never shown to the Pro Controller that the
game sees. `[[picture]]`, `[[icon]]`, `[[signs]]`, `[[keys]]`, `[[words]]` and `[[text]]` change textures, animations and messages; the
top of `pictures.py` has their keys. With `inside` they look into the packed archives of an archive.

To find the font of a game, look for the `.bffnt` whose map has the code E0E0. Textures can be written as R8, RG8, RGBA8,
BC1, BC3, BC4, BC5, BC7 and ASTC 4x4 and 5x4; fonts are read and written as R8, RG8, RGBA8, BC4 and BC5. Any other format
is an error that names it.
