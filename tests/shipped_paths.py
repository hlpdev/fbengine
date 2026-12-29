"""Builds a small game with --release as its maker does, and looks through every file it ships for the
folders it was made in: the game's, the packages', the build's, and the user's home, whose name is
often the maker's. Then that its pak is found when fb runs it, from any folder, and that a shipped
one takes only the pak beside it.

    shipped_paths.py --fb <fb> --game <game> --packages <packages> --work <folder> --strip <strip>
                     [--suffix .exe] [--folder <another to look for>]...
                     [--library <a package's native library, which the game needn't have>]...

fb up to 1.5.4 names a program's source files by their folders itself, so with one of those only
what else is in them counts, as the game's pak and its assets/ are."""

import argparse
import os
import pathlib
import re
import shutil
import subprocess
import sys

# The game's own test, of its files in its pak.
PAK_TEST = '''Import std.core
Import std.io
Import std.test
Import cooked_game.res As Res
Import fbengine

@Test
Function ItsFilesAreInItsPak() Throws IOError
    Try Res.Mount()
    Expect(Assets.Exists(Res.Level))
End Function
'''


def spellings(folder):
    """How a file may have `folder`: with either slash, or an escaped one, and as UTF-16."""
    slashed = str(folder).replace("\\", "/").rstrip("/").lower()
    texts = {slashed, slashed.replace("/", "\\"), slashed.replace("/", "\\\\")}
    return [text.encode(coding) for text in texts for coding in ("utf-8", "utf-16-le")]


def named_in(data, folders):
    """What `data` has that starts with one of `folders`, each once, as far as it can be read."""
    low = data.lower()
    found = set()
    for folder in folders:
        for spelling in spellings(folder):
            at = low.find(spelling)
            while at >= 0:
                wide = b"\0" in spelling
                rest = data[at:at + 1200:2] if wide else data[at:at + 600]
                found.add(re.match(rb"[^\x00-\x1f\x7f\"]*", rest).group().decode("utf-8", "replace"))
                at = low.find(spelling, at + len(spelling))
    return sorted(found)


def is_fbs_own(name, game):
    """Whether it's one of the source files, or their folders, that fb up to 1.5.4 names: any .fb file,
    or what's at a line of it, a project.toml, or a folder, but nothing in the build/ or assets/ of the game in `game`. Only what's
    after the game's folder says that, as the game may itself be in a folder named build."""
    slashed = re.sub(r"[\\/]+", "/", name)
    if re.search(r"\.fb(:\d|$)", slashed):
        return True
    folder = game.as_posix()
    if (slashed.lower() + "/").startswith(folder.lower() + "/") and \
            re.match(r"/(build|assets)(/|$)", slashed[len(folder):]):
        return False
    return slashed.endswith("/project.toml") or re.search(r"[^/]\.[a-z]+$", slashed) is None


def run(command, folder, environment=None, **more):
    kept = {name: value for name, value in os.environ.items()
            if name not in ("FUTUREBLITZ_RUN", "FUTUREBLITZ_PACKAGE")}
    ran = subprocess.run([str(part) for part in command], cwd=folder, env=kept | (environment or {}),
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False, **more)
    return ran.returncode, ran.stdout.decode("utf-8", "replace")


def main():
    parser = argparse.ArgumentParser()
    for name in ("--fb", "--game", "--packages", "--work", "--strip"):
        parser.add_argument(name, required=True)
    parser.add_argument("--suffix", default="")
    parser.add_argument("--folder", action="append", default=[])
    parser.add_argument("--library", action="append", default=[])
    given = parser.parse_args()
    failures = []

    def check(said, held, why=""):
        print(f"{'ok' if held else 'FAILED'}: {said}")
        if not held:
            failures.append(said)
            print(why)

    work = pathlib.Path(given.work).resolve()
    shutil.rmtree(work, ignore_errors=True)
    game, shipped, elsewhere = work / "maker" / "game", work / "shipped", work / "elsewhere"
    for folder in (game, shipped, elsewhere):
        folder.mkdir(parents=True)
    source = pathlib.Path(given.game)
    shutil.copy(source / "main.fb", game)
    shutil.copytree(source / "assets", game / "assets")
    packages = pathlib.Path(given.packages).resolve()
    project = (source / "project.toml").read_text(encoding="utf-8")
    (game / "project.toml").write_text(project.replace("../../packages", packages.as_posix()),
                                       encoding="utf-8", newline="\n")
    name = re.search(r'^name = "(.*)"', project, re.M).group(1)

    program = shipped / (name + given.suffix)
    code, said = run([given.fb, "--color", "never", "build", "--release", game, "-o", program], elsewhere)
    check("the release builds", code == 0, said)
    if code != 0:
        return 1
    # A Mac's debug info, for a debugger, which a maker keeps.
    shutil.rmtree(shipped / (name + ".dSYM"), ignore_errors=True)
    built = game / "build" / (name + ".pak")
    shutil.copy(built, shipped)

    # In a folder named build, as CI's are, what fb names is still told from what the game's build made.
    for inside, fbs in (("", True), ("project.toml", True), ("main.fb", True), ("main.fb:3:4<game.A>.class", True),
                        ("build/steps/release/out/res.fb", True), ("build", False),
                        (f"build/{name}.pak", False), ("assets", False), ("assets/level.txt", False)):
        path = pathlib.PurePosixPath("C:/maker/build/tests/game")
        for spelled in (str(path / inside), str(path / inside).replace("/", "\\")):
            check(f"{spelled} is {'' if fbs else 'not '}fb's own", is_fbs_own(spelled, path) == fbs)

    version = re.search(r"fb (\d+)\.(\d+)\.(\d+)", run([given.fb, "--version"], elsewhere)[1])
    names_sources = tuple(int(part) for part in version.groups()) <= (1, 5, 4)
    folders = [work, packages, pathlib.Path.home(), *given.folder]
    libraries = [pathlib.Path(library) for library in given.library
                 if not (shipped / pathlib.Path(library).name).exists()]
    for file in sorted(each for each in shipped.rglob("*") if each.is_file()) + libraries:
        looked_at = file
        if re.search(r"\.(dll|so|dylib)$", file.name):
            # A debug build's debug info names its sources, for a debugger; a release's has none.
            looked_at = work / (file.name + ".stripped")
            stripped = subprocess.run([given.strip, "-S", "-o", looked_at, file], check=False)
            check(f"{file.name} is stripped", stripped.returncode == 0)
        named = named_in(looked_at.read_bytes(), folders)
        if file == program and names_sources:
            named = [one for one in named if not is_fbs_own(one, game)]
        check(f"{file.name} names no folder it was made in", not named, "\n".join(named[:20]))

    # The first thing it reads of its files, whether or not there's a GPU to draw them with.
    read = "level one"
    release = [given.fb, "--color", "never", "run", "--release", game]
    code, said = run(release, elsewhere)
    check("fb run --release finds its pak from another folder", read in said, said)
    tests = game / "tests"
    tests.mkdir()
    (tests / "pak_test.fb").write_text(PAK_TEST, encoding="utf-8", newline="\n")
    code, said = run([given.fb, "--color", "never", "test", "--release", game], elsewhere)
    check("and so does fb test --release", code == 0 and "1 passed" in said, said)
    code, said = run([program], shipped)
    check("a shipped one reads the pak beside it", read in said, said)
    (shipped / built.name).unlink()
    fbs = {"FUTUREBLITZ_PACKAGE": str(game)}
    code, said = run([program], shipped, fbs)
    check("a shipped one with no pak beside it reads none, whatever says where one is",
          read not in said and "there's no" in said, said)
    check("and doesn't say where it was made", not named_in(said.encode(), [work / "maker"]), said)
    # With no user's cache to have kept anything in, as only fb after 1.5.4's word finds it.
    empty = {variable: str(elsewhere) for variable in ("LOCALAPPDATA", "XDG_CACHE_HOME", "HOME")}
    code, said = run([program], shipped, fbs | empty | {"FUTUREBLITZ_RUN": "1"})
    check("one fb runs, which says its package's folder, reads the pak built there", read in said, said)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
