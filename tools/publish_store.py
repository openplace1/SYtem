#!/usr/bin/env python3
"""python3 tools/publish_store.py KEY [--push] [--repo URL] [--work FOLDER]

Publishes SYStore's repository (docs/STORE.TXT, README: SYStore) on GitHub, where SYtem's
/Store/REPOS.CFG (tools/store-repos.cfg) finds it: the folder pc/ of github.com/openplace1/SYStore,
served by raw.githubusercontent.com. The folder esp32/ is SYmbedded's, which publishes it itself;
this script never changes it. Only the built repository is published, never the apps' sources.

It clones the repository into FOLDER (build/store-publish, made anew each time, so no copy is
kept between publications), puts the app folders of build/store in its pc/ (make builds them),
writes INDEX.TXT with a new @serial and INDEX.SIG signed with KEY (tools/store_sign.py; the key
file stays out of every repository), checks the signature with the public key of
tools/store-repos.cfg and every file's SHA-256, and commits. --push pushes the commit (git's
own credentials, e.g. gh auth). Nothing is committed when no app changed."""
import hashlib
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import make_store  # noqa: E402
import store_sign  # noqa: E402

REPOSITORY = "https://github.com/openplace1/SYStore.git"
BRANCH = "main"
# The commits of the public repository are the account's, with GitHub's no-reply address: the
# author's own git identity (and e-mail) never goes into them
IDENTITY = ["-c", "user.name=openplace1", "-c", "user.email=271829009+openplace1@users.noreply.github.com"]

FOLDER = "pc"  # SYtem's folder; esp32/ is SYmbedded's (it publishes it with its own key)

# The repository's own page: both systems, each in its folder
README = """# SYStore

Repozytorium aplikacji sklepu **SYStore** rodziny systemów SYtem. Każda platforma ma swój folder,
swój klucz podpisu i swój skrypt publikacji; format jest wspólny (`@format 2`: `INDEX.TXT`,
podpis P-256 `INDEX.SIG`, sumy SHA-256, `APP.CFG`).

| Folder | System | Adres w konfiguracji sklepu |
| --- | --- | --- |
| [`pc/`](pc/) | SYtem (x86-64), programy `*.BIN` | `/Store/REPOS.CFG`: `https://raw.githubusercontent.com/openplace1/SYStore/main/pc/` |
| [`esp32/`](esp32/) | SYmbedded (ESP32, Cheap Yellow Display), programy `*.SY` | `/sytem/repos.cfg`: `https://raw.githubusercontent.com/openplace1/SYStore/main/esp32/` |

Foldery są generowane (SYtem: `tools/publish_store.py`, SYmbedded: `tools/publish_store.py --push`);
nie zmieniaj ich ręcznie, bo podpis przestanie pasować. Każda publikacja zmienia tylko swój folder.
Licencja: [LICENSE](LICENSE).

---

The app repository of SYStore, the app store of the SYtem family: `pc/` for SYtem, `esp32/` for
SYmbedded, each signed with its own key. Generated.
"""

FOLDER_README = """# SYStore dla SYtem (PC)

Aplikacje SYtemu (x86-64). SYStore pobiera je przez
`https://raw.githubusercontent.com/openplace1/SYStore/main/pc/` (wpis w `/Store/REPOS.CFG`).

- `INDEX.TXT` – lista aplikacji: `ID PROGRAM.BIN SHA256 PLIK:SHA256...`, `@format 2`, `@serial`
- `INDEX.SIG` – podpis ECDSA P-256 (SHA-256, DER) pliku `INDEX.TXT`
- `ID/` – dla każdej aplikacji: `APP.CFG` (opis, kategoria, uprawnienia), program `*.BIN`,
  `LOGO.BMP` i zrzuty ekranu `SHOT*.BMP`

SYStore sprawdza podpis kluczem publicznym z `/Store/REPOS.CFG`, nie przyjmuje indeksu ze
starszym `@serial` niż ostatnio widziany i instaluje tylko pliki o sumach SHA-256 z indeksu.

## Klucz publiczny

```
{key}
```
"""


LICENSE = """SYStore apps - Copyright (c) 2026 openplace1

The programs, descriptions, logos and screenshots in this repository may be
used by anyone, for free and for any purpose, and passed on (copied, mirrored,
included in a disk image of SYtem) as they are, unchanged and with this notice.
They may not be changed, taken apart for their code, or sold on their own.

They come WITHOUT ANY WARRANTY, to the extent permitted by law; the author is
not liable for any damage that comes from using them.

The programs of pc/ are built with the SYtem SDK and those of esp32/ with the
SYmbedded SDK; both SDKs are under the MIT license.
"""


def run(arguments, cwd=None, check=True):
    result = subprocess.run(arguments, cwd=cwd, text=True, capture_output=True)
    if check and result.returncode:
        raise SystemExit(f"publish_store: {' '.join(arguments)} failed:\n{result.stdout}{result.stderr}")
    return result


def public_key():
    """The key= of tools/store-repos.cfg, the one SYtem checks the index with"""
    for line in (ROOT / "tools" / "store-repos.cfg").read_text().splitlines():
        if line and not line.startswith("#") and " key=" in line:
            return line.split(" key=", 1)[1].strip()
    raise SystemExit("publish_store: tools/store-repos.cfg gives no key")


def app_lines(index):
    """The app lines of an index, without its @serial (what changed between publications)"""
    return [line for line in index.splitlines() if line and not line.startswith(("#", "@"))]


def check(work, key_hex):
    """The signature and every file's checksum, as SYStore checks them"""
    index = (work / "INDEX.TXT").read_bytes()
    if not store_sign.verify(store_sign.parse_public(key_hex), index, (work / "INDEX.SIG").read_bytes()):
        raise SystemExit("publish_store: INDEX.SIG is not signed by the key of tools/store-repos.cfg")
    for line in app_lines(index.decode()):
        app, program, digest, *files = line.split()
        if hashlib.sha256((work / app / program).read_bytes()).hexdigest() != digest:
            raise SystemExit(f"publish_store: {app}/{program} differs from INDEX.TXT")
        for item in files:
            name, sha = item.split(":", 1)
            if hashlib.sha256((work / app / name).read_bytes()).hexdigest() != sha:
                raise SystemExit(f"publish_store: {app}/{name} differs from INDEX.TXT")


def main(argv):
    arguments = list(argv)
    push = "--push" in arguments
    if push:
        arguments.remove("--push")
    repository, work = REPOSITORY, ROOT / "build" / "store-publish"
    for flag in ("--repo", "--work"):
        if flag in arguments:
            at = arguments.index(flag)
            value = arguments[at + 1]
            del arguments[at:at + 2]
            if flag == "--repo":
                repository = value
            else:
                work = pathlib.Path(value)
    if len(arguments) != 1:
        raise SystemExit(__doc__)
    key_file = arguments[0]
    key_hex = public_key()
    if store_sign.public_hex(store_sign.read_key(key_file)) != key_hex:
        raise SystemExit(f"publish_store: {key_file} is not the key of tools/store-repos.cfg")
    built = ROOT / "build" / "store"
    apps = sorted(path.name for path in built.iterdir() if (path / "APP.CFG").is_file()) if built.is_dir() else []
    if not apps:
        raise SystemExit("publish_store: build/store has no apps; run make first")

    if work.exists():
        shutil.rmtree(work)
    run(["git", "clone", "--quiet", repository, str(work)])
    if not run(["git", "rev-parse", "--verify", "HEAD"], cwd=work, check=False).returncode == 0:
        run(["git", "checkout", "--quiet", "-b", BRANCH], cwd=work)  # a new, empty repository
    # before the folders the apps were at the top: they go (esp32/ and the rest stay)
    for path in work.iterdir():
        if path.is_dir() and (path / "APP.CFG").is_file():
            shutil.rmtree(path)
    for name in ("INDEX.TXT", "INDEX.SIG"):
        (work / name).unlink(missing_ok=True)

    # pc/: the app folders of build/store, and no others
    target = work / FOLDER
    if target.exists():
        shutil.rmtree(target)
    target.mkdir()
    for app in apps:
        shutil.copytree(built / app, target / app)
    make_store.write_index(target, key_file)
    check(target, key_hex)
    (target / "README.md").write_text(FOLDER_README.replace("{key}", key_hex))
    (work / "README.md").write_text(README)
    (work / "LICENSE").write_text(LICENSE)
    # git must not change line ends (a checkout on Windows would break the checksums)
    (work / ".gitattributes").write_text("* -text\n")

    # nothing to publish when no app changed: the new @serial and its signature alone are not news
    index_paths = [f"{FOLDER}/INDEX.TXT", f"{FOLDER}/INDEX.SIG"]
    if run(["git", "cat-file", "-e", f"HEAD:{FOLDER}/INDEX.TXT"], cwd=work, check=False).returncode == 0:
        old_index = run(["git", "show", f"HEAD:{FOLDER}/INDEX.TXT"], cwd=work).stdout
        if app_lines(old_index) == app_lines((target / "INDEX.TXT").read_text()):
            run(["git", "checkout", "--quiet", "HEAD", "--"] + index_paths, cwd=work)
    if not run(["git", "status", "--porcelain"], cwd=work).stdout.strip():
        print(f"publish_store: the {len(apps)} apps did not change; nothing to publish")
        return 0
    serial = next(line.split()[1] for line in (target / "INDEX.TXT").read_text().splitlines()
                  if line.startswith("@serial "))
    run(["git", "add", "-A"], cwd=work)
    run(["git"] + IDENTITY + ["commit", "--quiet", "-m", f"Publish {len(apps)} apps (serial {serial})"], cwd=work)
    print(f"publish_store: committed {len(apps)} apps, serial {serial}, in {work}")
    if push:
        run(["git", "push", "--quiet", "origin", f"HEAD:{BRANCH}"], cwd=work)
        print(f"publish_store: pushed to {repository}")
    else:
        print("publish_store: not pushed (--push pushes)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
