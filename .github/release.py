"""Choose the release tag from stable tags and unreleased Conventional Commits."""
import os
import re
import subprocess

STABLE = re.compile(r"v(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})")
HEADER = re.compile(r"([a-zA-Z]+)(?:\([^)\n]+\))?(!)?: +\S")


def git(*args):
    return subprocess.check_output(["git", *args]).decode("utf-8", "replace").strip()


def bump(message):
    header = HEADER.match(message)
    if not header:
        return 0
    if header[2] or re.search(r"(?m)^BREAKING[ -]CHANGE: +\S", message):
        return 3
    return {"feat": 2, "fix": 1, "perf": 1}.get(header[1].lower(), 0)


def release_tag():
    if os.environ["GITHUB_REF_TYPE"] == "tag":
        return os.environ["GITHUB_REF_NAME"]

    tags = git("tag", "--list", "v*", "--sort=-version:refname").splitlines()
    last = next((tag for tag in tags if STABLE.fullmatch(tag)), None)
    if not last:
        raise ValueError("Create the first stable version tag manually")
    if git("tag", "--contains", "HEAD", "--list", last):
        return None
    if not git("tag", "--merged", "HEAD", "--list", last):
        raise ValueError(f"{last} is outside main history. Check release ancestry.")

    messages = git("log", "--format=%B%x00", f"{last}..HEAD")
    level = max(bump(msg.strip()) for msg in messages.split("\0"))
    if not level:
        return None
    parts = list(map(int, last[1:].split(".")))
    index = len(parts) - level
    parts[index] += 1
    for i in range(index + 1, len(parts)):
        parts[i] = 0
    return "v" + ".".join(map(str, parts))


if __name__ == "__main__":
    tag = release_tag()
    if tag:
        match = STABLE.fullmatch(tag)
        if not match or max(map(int, match.groups())) > 65535:
            raise ValueError("Invalid Windows release version")
        with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
            print(f"tag={tag}", file=output)
    print(f"Release {tag}" if tag else "No unreleased changes requiring a release")
