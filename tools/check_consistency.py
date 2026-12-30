#!/usr/bin/env python3
"""check_consistency.py [--self-test]: part of make check (README: Fuzzing i kontrole).

1. Warnings: every C compile command that make would run for the system, the tests, the host
   tools and the fuzz targets (make -n -B, nothing is built) has -Wall -Wextra -Werror; the
   kernel's also -mgeneral-regs-only and -mno-red-zone, the programs' -mno-red-zone.
2. Documentation: what README.md with docs/*.md, docs/SDK.TXT and the help texts say about things the code
   decides: the app API version, the BOOT.CFG settings, the commands, the make targets and the
   fuzz targets.

Prints each problem and exits 1 when there is one. --self-test first checks that the checks
find mistakes put into copies of the texts and commands on purpose."""
import os
import re
import shlex
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def compile_commands():
    """The C compiler commands of make all, check, smoke and fuzz, without running them"""
    targets = ["all", "check", "smoke", "fuzz", "fuzz-check"]
    # run from make check: its job server and options are not for this make
    environment = {name: value for name, value in os.environ.items() if name not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL")}
    result = subprocess.run(["make", "-n", "-B", *targets], cwd=ROOT, capture_output=True, text=True, env=environment)
    if result.returncode != 0:
        raise SystemExit(f"FAIL make -n -B {' '.join(targets)}: {result.stderr.strip()[-400:]}")
    commands = []
    for line in result.stdout.splitlines():
        try:
            words = shlex.split(line.strip())
        except ValueError:
            continue
        if words and Path(words[0]).name in ("gcc", "cc", "clang", "c99") and any(word.endswith(".c") for word in words):
            commands.append(words)
    return commands


def command_problems(words):
    output = words[words.index("-o") + 1] if "-o" in words and words.index("-o") + 1 < len(words) else "?"
    found = []
    missing = [flag for flag in ("-Wall", "-Wextra", "-Werror") if flag not in words]
    if missing:
        found.append(f"{output}: compiled without {' '.join(missing)}")
    if "/kernel/" in output:
        found += [f"{output}: kernel code without {flag}" for flag in ("-mgeneral-regs-only", "-mno-red-zone")
                  if flag not in words]
    elif "-ffreestanding" in words and "-mno-red-zone" not in words:
        found.append(f"{output}: program code without -mno-red-zone")
    return found


def document_problems(texts):
    """texts: README.md, docs/SDK.TXT, Makefile, apps/user_api.c, src/kernel.c, the two help
    texts and the names of tools/fuzz by their paths"""
    readme, sdk, makefile = texts["README.md"], texts["docs/SDK.TXT"], texts["Makefile"]
    found = []
    version = int(re.search(r"\.version = (\d+)", texts["apps/user_api.c"]).group(1))
    for name, text, pattern in (("README.md", readme, r"API w wersji (\d+)"),
                                ("docs/SDK.TXT", sdk, r"API version (\d+)")):
        mentioned = [int(number) for number in re.findall(pattern, text)]
        if not mentioned or max(mentioned) != version:
            found.append(f"{name} describes app API version {max(mentioned, default=0)}, the code has {version}")

    for key in sorted(set(re.findall(r'"([A-Z0-9]+)=', texts["src/kernel.c"]))):
        if f"{key}=" not in readme:
            found.append(f"README.md does not describe the BOOT.CFG setting {key}=")

    commands = re.search(r"^COMMANDS := (.*)$", makefile, re.M).group(1).split()
    for command in commands:
        for name in ("apps/shell/data/HELP.TXT", "lang/HELP_PL.TXT"):
            if not re.search(rf"^{re.escape(command)}\b", texts[name], re.M):
                found.append(f"{name} has no entry for the command {command}")
        if not re.search(rf"(`|^){re.escape(command)}\b", readme, re.M):  # in text or a code block
            found.append(f"README.md does not mention the command {command}")

    targets = set(re.findall(r"^([a-z][a-z0-9-]*):", makefile, re.M))
    for target in sorted(set(re.findall(r"`make ([a-z][a-z0-9-]*)", readme)) |
                         set(re.findall(r"^make ([a-z][a-z0-9-]*)", readme, re.M))):
        if target not in targets:
            found.append(f"README.md names make {target}, which the Makefile does not have")

    fuzz = re.search(r"^FUZZ_TARGETS := (.*)$", makefile, re.M).group(1).split()
    for target in fuzz:
        if f"fuzz_{target}.c" not in texts["tools/fuzz"]:
            found.append(f"the fuzz target {target} has no tools/fuzz/fuzz_{target}.c")
        if f"`fuzz_{target}`" not in readme:
            found.append(f"README.md does not describe the fuzz target fuzz_{target}")
    for folder in texts["tools/fuzz/regress"]:
        if folder not in fuzz:
            found.append(f"tools/fuzz/regress/{folder} belongs to no fuzz target")

    # one version of the system: VERSION_TEXT of gui.h, the same everywhere it is written out
    system = re.search(r'#define VERSION_TEXT "SYtem (\d+\.\d+)"', texts["sources"]["apps/gui/lib/gui.h"]).group(1)
    for name, text in sorted(texts["sources"].items()):
        for other in sorted(set(re.findall(r"SYtem (\d+\.\d+)", text)) - {system}):
            found.append(f"{name} calls the system SYtem {other}, VERSION_TEXT says {system}")
    if re.search(r'"\d+\.\d+"', texts["sources"]["apps/gui/apps/sysinfo.c"]):
        found.append("apps/gui/apps/sysinfo.c writes a version number of its own instead of VERSION_TEXT")
    return found


def read_texts():
    names = ["README.md", "docs/SDK.TXT", "Makefile", "apps/user_api.c", "src/kernel.c",
             "apps/shell/data/HELP.TXT", "lang/HELP_PL.TXT"]
    texts = {name: (ROOT / name).read_text(encoding="utf-8", errors="replace") for name in names}
    # the documentation: the short README.md and its chapters in docs/*.md, read as one text
    texts["README.md"] += "".join("\n" + path.read_text(encoding="utf-8", errors="replace")
                                  for path in sorted((ROOT / "docs").glob("*.md")))
    texts["tools/fuzz"] = sorted(path.name for path in (ROOT / "tools" / "fuzz").iterdir())
    texts["sources"] = {str(path.relative_to(ROOT)): path.read_text(encoding="utf-8", errors="replace")
                        for folder in ("apps", "src", "lang") for path in sorted((ROOT / folder).rglob("*"))
                        if path.suffix in (".c", ".h", ".TXT") and "web" not in path.parts}
    regress = ROOT / "tools" / "fuzz" / "regress"
    texts["tools/fuzz/regress"] = sorted(path.name for path in regress.iterdir()) if regress.exists() else []
    return texts


def self_test():
    """Each mistake must be found, and nothing in the texts as they are"""
    texts = read_texts()
    if document_problems(texts):
        return  # the real check reports these
    mistakes = [
        ("README.md", lambda t: t.replace("S3=", "S4=")),
        ("README.md", lambda t: re.sub(r"API w wersji (\d+)", "API w wersji 3", t)),
        ("docs/SDK.TXT", lambda t: t + "\nNew things (API version 99)\n"),
        ("README.md", lambda t: t + "\nUruchom `make nonexistent`.\n"),
        ("README.md", lambda t: t.replace("`fuzz_tls`", "fuzz tls")),
        ("lang/HELP_PL.TXT", lambda t: re.sub(r"^power\b", "zasilanie", t, flags=re.M)),
        ("tools/fuzz/regress", lambda t: t + ["gif"]),
        ("sources", lambda t: {**t, "apps/shell/main.c": t["apps/shell/main.c"] + '"SYtem 0.5"'}),
        ("sources", lambda t: {**t, "apps/gui/apps/sysinfo.c": t["apps/gui/apps/sysinfo.c"] + 'gfx_text(1, 2, "0.6", 0);'}),
    ]
    for name, change in mistakes:
        broken = dict(texts)
        broken[name] = change(texts[name])
        if not document_problems(broken):
            raise SystemExit(f"FAIL self-test: a mistake in {name} was not found")
    commands = [["gcc", "-O2", "-Wall", "-c", "a.c", "-o", "build/tools/a"],
                ["gcc", "-Wall", "-Wextra", "-Werror", "-mno-red-zone", "-c", "k.c", "-o", "build/kernel/k.o"],
                ["gcc", "-Wall", "-Wextra", "-Werror", "-ffreestanding", "-c", "p.c", "-o", "build/apps/p.o"]]
    for words in commands:
        if not command_problems(words):
            raise SystemExit(f"FAIL self-test: {' '.join(words)} was not refused")
    if command_problems(["gcc", "-Wall", "-Wextra", "-Werror", "-mgeneral-regs-only", "-mno-red-zone",
                         "-c", "k.c", "-o", "build/kernel/k.o"]):
        raise SystemExit("FAIL self-test: a right kernel command was refused")
    print(f"PASS consistency self-test: {len(mistakes)} mistakes in texts and {len(commands)} in commands found")


def main():
    if "--self-test" in sys.argv:
        self_test()
    problems = []
    commands = compile_commands()
    if not commands:
        problems.append("make -n found no C compile commands")
    for words in commands:
        problems += command_problems(words)
    kernel = sum(1 for words in commands if "/kernel/" in (words[words.index("-o") + 1] if "-o" in words else ""))
    if not problems:
        print(f"PASS -Werror: {len(commands)} compile commands ({kernel} of the kernel with -mgeneral-regs-only "
              f"and -mno-red-zone)")
    found = document_problems(read_texts())
    if not found:
        print("PASS documentation: the app API version, BOOT.CFG settings, commands, make targets, fuzz "
              "targets and the system's version agree with the code")
    for text in problems + found:
        print(f"FAIL {text}")
    sys.exit(1 if problems or found else 0)


if __name__ == "__main__":
    main()
