"""Builds the shader translator: build/xlate/publish/totk_xlate(.exe), Switch Maxwell code to SPIR-V for Vulkan.

Its shader compiler is Ryujinx's, which this repository does not contain: the vendored source, the project file and the
patches come from a checkout of TotK Recomp (tools/vendor/ryujinx, tools/xlate), found at --totk, $NX2J_TOTK or
references/totk. That tree stays untouched: the source is copied to build/xlate/ryujinx and patched there, with this
folder's own patches after TotK Recomp's. Program.cs is this toolkit's.

Needs the .NET 10 SDK. In WSL without one the Windows SDK is used and makes a Windows program, which the runtime and
these tools run through interop; the toolkit must then lie on a Windows drive. The PS4 never gets the translator, only
what it produced.

The translator's identity is the hash of everything it is made from and part of every shader key, so another translator
never finds shaders of this one. A project can hold on to an identity it has shipped with ([shaders] identity).
"""
import hashlib
import os
import shutil
import subprocess
import time
from pathlib import Path

from . import ShaderError
from .misses import windows_path

TOOLKIT = Path(__file__).resolve().parent.parent
HERE = TOOLKIT / "shaders" / "xlate"
BUILD = TOOLKIT / "build" / "xlate"
# These tune one game's own shadows, and no job flag turns them off. The others are translation fixes, or are off unless
# a job asks for them.
SKIP = {"0010-pcss-for-cascade-compares.patch", "0011-shadow-filter-spread.patch", "0017-pcss-per-cascade.patch"}


def built():
    """The translator that was built here, or None."""
    return next((p for p in (BUILD / "publish" / n for n in ("totk_xlate", "totk_xlate.exe")) if p.is_file()), None)


def sources(totk):
    """(vendored source, project file, patches in their order)"""
    totk = Path(totk or os.environ.get("NX2J_TOTK") or TOOLKIT / "references" / "totk") / "tools"
    vendor, project = totk / "vendor" / "ryujinx", totk / "xlate" / "totk_xlate.csproj"
    if not project.is_file() or not (vendor / "src").is_dir():
        raise ShaderError(f"no TotK Recomp checkout at {totk.parent} (it has the translator's shader compiler): clone "
                          "it there, or name yours with --totk or NX2J_TOTK (shaders/README.md)")
    patches = [p for p in sorted((totk / "xlate" / "patches").glob("*.patch")) if p.name not in SKIP]
    return vendor, project, patches + sorted((HERE / "patches").glob("*.patch"))


def identity(vendor, project, patches):
    """sha256 over the translator's inputs, whatever line endings the checkouts have."""
    h = hashlib.sha256()
    files = [(p.name, p) for p in (HERE / "Program.cs", project, *patches)]
    # (by the names' parts: paths themselves sort without regard to case on Windows)
    inside = sorted((p.relative_to(vendor) for p in vendor.rglob("*") if p.is_file()), key=lambda r: r.parts)
    files += [("vendor/" + r.as_posix(), vendor / r) for r in inside if not {"obj", "bin"} & set(r.parts)]
    for name, p in files:
        data = p.read_bytes().replace(b"\r\n", b"\n")
        h.update(f"{name}\0{hashlib.sha256(data).hexdigest()}\n".encode())
    return h.hexdigest()


def build(totk=None, aot=False):
    """Returns the translator's path."""
    started = time.time()
    dotnet = next((d for d in (shutil.which("dotnet"), r"C:\Program Files\dotnet\dotnet.exe",
                               "/mnt/c/Program Files/dotnet/dotnet.exe") if d and os.path.exists(d)), None)
    if not dotnet:
        raise ShaderError("no dotnet: install the .NET 10 SDK")
    windows = dotnet.lower().endswith(".exe")
    path = windows_path if windows else str
    vendor, project, patches = sources(totk)
    ident = identity(vendor, project, patches)
    src, work, out = BUILD / "ryujinx", BUILD / "xlate", BUILD / "publish"
    for d in (src, work, out):
        shutil.rmtree(d, ignore_errors=True)
    shutil.copytree(vendor, src, ignore=shutil.ignore_patterns("obj", "bin"))
    work.mkdir(parents=True)
    # (inside a git checkout git apply would leave out every file it takes for another folder's)
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(BUILD.parent), DOTNET_CLI_TELEMETRY_OPTOUT="1",
               DOTNET_NOLOGO="1")
    for patch in patches:
        r = subprocess.run(["git", "apply", "--whitespace=nowarn", "--directory", "ryujinx", str(patch)], cwd=BUILD,
                           env=env, capture_output=True, text=True)
        if r.returncode:
            raise ShaderError(f"the patch {patch.name} does not apply: {r.stderr.strip()}")
    print(f"{len(patches)} patches; left out: {', '.join(sorted(SKIP))}", flush=True)
    shutil.copy2(HERE / "Program.cs", work)
    shutil.copy2(project, work)
    cmd = [dotnet, "publish", path(work / project.name), "-c", "Release", "-r", "win-x64" if windows else "linux-x64",
           "-p:InvariantGlobalization=true", f"-p:RyuSrc={path(src)}", "-o", path(out), "-nologo"]
    # NativeAOT starts faster but needs a C++ linker (on Windows MSVC's)
    cmd += ["-p:PublishAot=true"] if aot else ["--self-contained", "false", "-p:PublishReadyToRun=true"]
    if subprocess.run(cmd, env=env).returncode or not built():
        raise ShaderError("dotnet publish failed")
    (out / "totk_xlate.id").write_text(ident + "\n", encoding="ascii")
    print(f"{built()}: identity {ident[:16]}, built in {time.time() - started:.0f} s")
    return built()
