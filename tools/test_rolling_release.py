"""Execute the real rolling-release shell step against a local GitHub CLI fake."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SHA = "a" * 40
OLD = "b" * 40
WORKFLOW = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / ".github/workflows/compilation.yml"
workflow = WORKFLOW.read_text(encoding="utf-8")
rolling = workflow.split("    - name: Update rolling pre-release\n", 1)[1].split("    # --- Stable release:", 1)[0]
update, publish = rolling.split("    - name: Publish rolling pre-release\n", 1)
update = update.split("\n    # The release is hidden", 1)[0]
# A cancelled or failed update must still bring the release back.
assert "if: always() && github.event_name == 'push' && github.ref == 'refs/heads/master'" in publish


def shell(step):
    body = step.split("      run: |\n", 1)[1]
    return "\n".join(line[8:] if line.startswith("        ") else line for line in body.splitlines())


script, publish_script = shell(update), shell(publish)
ASSETS = ("Simple-Media-System.elf", "Simple-Media-System-packed.elf",
          "Simple-Media-System-DIAG.elf", "Simple-Media-System.zip",
          "Simple-Media-System-languages.zip", "Simple-Media-System-kit.zip",
          "APP_SMS3.zip", "APP_SMS3.psu")
bash = os.environ.get("BASH_EXECUTABLE") or shutil.which("bash")
if os.name == "nt" and Path("C:/Program Files/Git/bin/bash.exe").is_file():
    bash = os.environ.get("BASH_EXECUTABLE", "C:/Program Files/Git/bin/bash.exe")
if not bash:
    raise SystemExit("Bash is required to test the GitHub Actions shell step")

FAKE = r'''
import json, os, sys
from pathlib import Path
p = Path(os.environ["SMS_RELEASE_STATE"])
s = json.loads(p.read_text())
a = sys.argv[1:]
s["calls"].append(a)
code, output = 0, ""
if a[0] == "api":
    endpoint = next(v for v in a if v.startswith("repos/"))
    if endpoint.endswith("/git/ref/heads/master"):
        code = 1 if s.get("master_error") else 0
        output = s["master"]
    elif endpoint.endswith("/git/refs/tags/rolling"):
        assert a[1:3] == ["--method", "PATCH"], a
        assert a[-4:] == ["-f", "sha=" + os.environ["GITHUB_SHA"], "-F", "force=false"], a
        code = 1 if s.get("patch_error") else 0
        if not code:
            s["tag"] = os.environ["GITHUB_SHA"]
    elif endpoint.endswith("/git/ref/tags/rolling"):
        code = 1 if s.get("verify_error") else 0
        output = "c" * 40 if s.get("verify_mismatch") else s["tag"]
    else:
        raise AssertionError(a)
elif a[:3] == ["release", "view", "rolling"]:
    code = 0 if s["exists"] else 1
    if "isDraft" in a:
        code = 1 if s.get("view_error") else 0
        output = "" if code else json.dumps(s["draft"])
elif a[:3] == ["release", "create", "rolling"]:
    s["exists"] = True
    s["tag"] = os.environ["GITHUB_SHA"]
elif a[:3] == ["release", "edit", "rolling"]:
    # GitHub ignores target_commitish when the tag already exists.
    if "--draft=true" in a:
        code = 1 if s.get("draft_error") else 0
        # A failed call may still have reached GitHub.
        s["draft"] = s.get("draft_error") != "unchanged"
    elif "--draft=false" in a:
        assert a[-1] == "--prerelease", a
        s["publish_attempts"] += 1
        code = 1 if s["publish_attempts"] <= s.get("publish_failures", 0) else 0
        if not code and s["draft"] and not s.get("stays_draft"):
            s["draft"] = False
            s["dated"] = True
elif a[:3] == ["release", "upload", "rolling"]:
    code = 1 if s.get("upload_error") else 0
else:
    raise AssertionError(a)
p.write_text(json.dumps(s))
print(output)
sys.exit(code)
'''


def run_case(name, expected, **overrides):
    with tempfile.TemporaryDirectory(prefix="sms-release-") as td:
        tmp = Path(td)
        state = {"master": SHA, "tag": OLD, "exists": True, "calls": [],
                 "draft": False, "dated": False, "publish_attempts": 0}
        state.update(overrides)
        state_file = tmp / "state.json"
        state_file.write_text(json.dumps(state))
        (tmp / "fake.py").write_text(FAKE)
        (tmp / "dist").mkdir()
        for asset in ASSETS:
            (tmp / "dist" / asset).write_bytes(b"fixture")
        (tmp / "dist" / "SHA256SUMS.txt").write_bytes(b"fixture")
        # Use fail-fast Bash behavior as on GitHub Actions.
        # A shell function also works with Python's Windows path under Git Bash.
        prefix = 'gh() { "$SMS_RELEASE_PYTHON" "$SMS_RELEASE_FAKE" "$@"; }\nsleep() { :; }\n'
        (tmp / "step.sh").write_bytes((prefix + script + "\n").encode("utf-8"))
        env = dict(os.environ, GITHUB_SHA=SHA, GITHUB_REPOSITORY="example/SMS",
                   SMS_RELEASE_STATE=state_file.as_posix(), SMS_RELEASE_FAKE=(tmp / "fake.py").as_posix(),
                   SMS_RELEASE_PYTHON=Path(sys.executable).as_posix())
        result = subprocess.run([bash, "--noprofile", "--norc", "-eo", "pipefail", "step.sh"],
                                cwd=tmp, env=env, text=True, capture_output=True)
        state = json.loads(state_file.read_text())
        calls = state["calls"]
        # Run the publish step as GitHub does: always, whatever happened to the update step.
        (tmp / "publish.sh").write_bytes((prefix + publish_script + "\n").encode("utf-8"))
        published = subprocess.run([bash, "--noprofile", "--norc", "-eo", "pipefail", "publish.sh"],
                                   cwd=tmp, env=env, text=True, capture_output=True)
        state = json.loads(state_file.read_text())
        job_passed = result.returncode == 0 and published.returncode == 0
        assert job_passed == expected, (name, result.stdout, result.stderr, published.stdout, published.stderr)
        if name == "superseded":
            assert len(calls) == 1 and state["tag"] == OLD, calls
        elif expected:
            assert state["tag"] == SHA, (name, state)
            assert sum(a[:3] == ["release", "create", "rolling"] for a in calls) == (not overrides.get("exists", True))
            uploads = [a for a in calls if a[:3] == ["release", "upload", "rolling"]]
            assert uploads and {"dist/" + n for n in ASSETS} <= set(uploads[0]), calls  # every package, the new ones too
            # The hashes Check for updates reads go up last, after the ELFs they describe.
            assert len(uploads) == 2 and "dist/SHA256SUMS.txt" in uploads[1], calls
            assert "dist/SHA256SUMS.txt" not in uploads[0], calls
            # The date is refreshed last, once the assets and tag are right, and never left a draft.
            assert "--draft=true" in calls[-1] and calls[-2][1].endswith("/git/ref/tags/rolling"), calls
            assert not state["draft"], (name, state)
            assert state["dated"] == (overrides.get("draft_error") != "unchanged"), (name, state)
            assert ("::warning::" in result.stdout) == bool(overrides.get("draft_error")), (name, result.stdout)
        elif name == "publish-failure":
            assert state["draft"] and state["publish_attempts"] == 6, (name, state)
            assert "Could not confirm" in published.stdout, (name, published.stdout)
        elif name == "stays-draft":
            assert "still a draft" in published.stdout, (name, published.stdout)
        elif name == "publish-unverified":
            assert not state["draft"] and "Could not confirm" in published.stdout, (name, state, published.stdout)
        else:
            assert not any("--draft=true" in a for a in calls), (name, calls)
        if overrides.get("master_error") or name in ("invalid-master-identity", "empty-master-identity"):
            assert len(calls) == 1, calls
        if name == "cancelled-while-draft":
            assert not state["draft"] and state["dated"], state
        if overrides.get("upload_error"):
            assert not any("PATCH" in a for a in calls), calls
        print("PASS", name)


run_case("existing-stale-tag", True)
run_case("first-release", True, exists=False)
run_case("already-current", True, tag=SHA)
run_case("superseded", True, master="d" * 40)
run_case("master-api-failure", False, master_error=True)
run_case("invalid-master-identity", False, master="null")
run_case("empty-master-identity", False, master="")
run_case("upload-failure", False, upload_error=True)
run_case("tag-update-failure", False, patch_error=True)
run_case("tag-read-failure", False, verify_error=True)
run_case("tag-mismatch", False, verify_mismatch=True)
run_case("draft-call-failed-unchanged", True, draft_error="unchanged")
run_case("draft-call-failed-applied", True, draft_error="applied")
run_case("transient-publish-failure", True, publish_failures=2)
run_case("publish-failure", False, publish_failures=6)
run_case("stays-draft", False, stays_draft=True)
run_case("publish-unverified", False, view_error=True)
# A run that stopped while the release was hidden: the next step still brings it back.
run_case("cancelled-while-draft", False, draft=True, master_error=True)
print("Rolling release workflow: 18 publication/failure controls passed")
