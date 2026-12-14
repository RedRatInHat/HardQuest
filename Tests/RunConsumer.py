# SPDX-License-Identifier: MIT
"""Exercise one unchanged external plugin across two prebuilt Editor projects."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("editor", "original", "candidate", "output"):
        parser.add_argument("--" + flag, type=lambda p: Path(p).resolve(), required=True)
    args = parser.parse_args()
    if args.original.samefile(args.candidate):
        parser.error("Supply separate original and candidate projects")
    source = Path(__file__).resolve().parent / "QuestCompatibility"
    for project in (args.original, args.candidate):
        installed = project.parent / "Plugins" / source.name
        for path in [source / "QuestCompatibility.uplugin", *(source / "Source").rglob("*")]:
            if path.is_file() and digest(path) != digest(installed / path.relative_to(source)):
                parser.error(f"Consumer source differs in {project}: {path.name}")

    args.output.mkdir(parents=True, exist_ok=False)
    expected = {"Compatibility.Quest.External", "Compatibility.Quest.Blueprint", "Compatibility.Quest.OfferOrder",
                "Compatibility.Quest.Format"}
    files = ("QuestConsumer/BP_Consumer.uasset", "QuestConsumer/BP_Forward.uasset",
             "QuestConsumer/BP_Reverse.uasset", "Compatibility.sav", "Filtered.sav")

    def run(phase, project, author=False):
        folder = args.output / phase
        folder.mkdir()
        cmd = [str(args.editor), str(project), "-ExecCmds=Automation RunTests Compatibility.Quest;Quit",
               f"-ReportExportPath={folder}", f"-Abslog={folder / 'editor.log'}",
               f"-UserDir={folder / 'profile'}", "-unattended", "-NullRHI", "-NoSound", "-NoP4",
               "-NoSplash", "-NoLiveCoding", "-ddc=NoZenLocalFallback", "-DisablePlugins=UE_MCP_Bridge"]
        target = folder / "profile" / "Saved"
        if author:
            cmd.append("-WriteQuestCompatibilityFixtures")
        else:
            for name in files:
                (target / name).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(args.output / "author" / "profile" / "Saved" / name, target / name)
        with (folder / "stdout.log").open("wb") as log:
            subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, timeout=600, check=True)
        result = json.loads((folder / "index.json").read_text(encoding="utf-8-sig"))
        rows = result["tests"]
        if (len(rows) != len(expected) or {r["fullTestPath"] for r in rows} != expected
                or any(r["state"] != "Success" for r in rows)):
            raise RuntimeError(f"Missing or unsuccessful tests in {folder}")
        hashes = {name: digest(target / name) for name in files}
        (folder / "sha256.json").write_text(json.dumps(hashes, indent=2))
        print(phase, hashes, flush=True)
        return hashes

    baseline = run("author", args.original, True)
    for name, project in [("original", args.original), ("candidate", args.candidate)]:
        if run(name, project) != baseline:
            raise RuntimeError(f"{name} modified a fixture")


if __name__ == "__main__":
    main()
