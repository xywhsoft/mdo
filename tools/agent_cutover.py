"""Prepare a separate packed mdo + Home pair offline. Never activate or overwrite it.

Use a private local parent on the same machine and OS account. Stop work first,
including external jobs, and retain the SHA-256 printed by stage independently.
Archives contain the entire private Home. Do not distribute them. Audit pending
operations in the old version before launching a restored pair.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
import json
import os
from pathlib import Path, PureWindowsPath
import re
import shutil
import stat
import tempfile
import zipfile


def require(condition, why):
    if not condition:
        raise ValueError(why)


def regular(path: Path):
    info = path.lstat()
    require(not stat.S_ISLNK(info.st_mode) and
            not (getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT),
            "refusing a link or reparse point")
    require(stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode) and info.st_nlink == 1,
            "refusing a special file or multiple hard links")
    return info


def checked(path: Path, *, new=False):
    require(".." not in path.parts, "parent traversal is not allowed")
    path = path.absolute()
    for parent in reversed(path.parents):
        require(stat.S_ISDIR(regular(parent).st_mode), "missing or invalid parent")
    if new:
        require(not os.path.lexists(path), "destination must not exist")
    else:
        regular(path)
    return path.resolve(strict=not new)


def segment(name: str):
    require(name and name.rstrip(". ") == name and not PureWindowsPath(name).is_reserved()
            and not re.search(r'[\x00-\x1f\\/:*?"<>|]', name), "unsafe archive path")


def separate(*paths):
    for i, a in enumerate(paths):
        for b in paths[:i]:
            require(not a.is_relative_to(b) and not b.is_relative_to(a), "directories must be disjoint")


@contextmanager
def offline(home):
    lock = home/".mdo.lock"
    require(regular(lock).st_size == 0, "expected an initialized Home with an empty lease file")
    with lock.open("r+b") as handle:
        if os.name == "nt":
            import msvcrt
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            # Match xrtFileLockRange(F_SETLK). flock is an independent lock.
            fcntl.lockf(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        identity = os.fstat(handle.fileno())
        require(os.path.samestat(identity, regular(lock)), "Home lease changed")
        yield identity  # Closing the handle releases the lease, including on failure.


def digest(file):
    with file.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(root):
    result = {}
    seen = set()

    def visit(folder):
        for child in sorted(folder.iterdir()):
            segment(child.name)
            name = child.relative_to(root).as_posix()
            require(name.casefold() not in seen, "ambiguous names on a case-insensitive filesystem")
            seen.add(name.casefold())
            info = regular(child)
            if name == ".mdo.lock":
                # Any close of this inode drops process-scoped POSIX locks.
                require(stat.S_ISREG(info.st_mode) and info.st_size == 0, "invalid lease file")
                result[name] = hashlib.sha256(b"").hexdigest()
            elif stat.S_ISDIR(info.st_mode):
                result[name+"/"] = None
                visit(child)
            else:
                result[name] = digest(child)
    visit(root)
    return result


def migrate(name):
    # No modules, executable extensions, sessions, implicit grants, queue
    # entries, pending sign-ins, schedules, caches or update transactions.
    return (name in {".mdo.lock", "config/", "config/settings.json", "config/models.json",
                     "config/permissions.json", "config/remote.json", "config/device-transfer.json",
                     "projects/", "data/", "data/account/", "data/account/session.bin",
                     "data/remote/", "data/remote/accounts/"} or
            name.startswith(("memory/", "config/secrets/")) or
            bool(re.fullmatch(r"projects/[a-zA-Z0-9_-][a-zA-Z0-9_.-]*\.json(?:\.bak)?|"
                              r"data/remote/accounts/[0-9]+\.bin|data/remote/password-[\da-f]{64}\.bin", name)))


def validate_remote(home, files):
    if "config/remote.json" not in files:
        return
    path = home/"config/remote.json"
    require(path.stat().st_size <= 2048, "invalid remote configuration")

    def unique(pairs):
        result = dict(pairs)
        require(len(pairs) == len(result), "duplicate remote fields")
        return result
    cfg = json.loads(path.read_bytes(), object_pairs_hook=unique)
    require(isinstance(cfg, dict), "invalid remote configuration")
    version, member = cfg.get("schema_version"), cfg.get("member_id")
    fields = {"schema_version", "name", "member_id", "allow_remote"}
    name = cfg.get("name")
    require(type(version) is int and version in (1, 2) and type(member) is int
            and 0 <= member < 2**64 and type(cfg.get("allow_remote")) is bool
            and isinstance(name, str) and 0 < len(name.encode()) <= 96
            and all(ord(c) >= 32 and ord(c) != 127 for c in name), "invalid remote configuration")
    if version == 2:
        fields |= {"password_ref", "password_owner"}
        ref, owner = cfg.get("password_ref"), cfg.get("password_owner")
        require(type(owner) is int and 0 < owner < 2**64 and isinstance(ref, str)
                and re.fullmatch("[0-9a-f]{64}", ref) and f"data/remote/password-{ref}.bin" in files,
                "unresolved remote password")
    require(set(cfg) == fields, "unexpected remote fields")
    if cfg["allow_remote"]:
        require(member and f"data/remote/accounts/{member}.bin" in files,
                "enabled remote control lacks its existing device identity")


def write_snapshot(root, home, binary, files):
    filename = root/"snapshot.zip"
    segment(binary.name)
    expected = {"program/"+binary.name: digest(binary)}
    expected.update({"home/"+name: value for name, value in files.items()})
    with zipfile.ZipFile(filename, "x", compression=zipfile.ZIP_STORED, strict_timestamps=False) as archive:
        archive.write(binary, "program/"+binary.name)
        for name in files:
            if name == ".mdo.lock":
                archive.writestr("home/"+name, b"")
            else:
                archive.write(home/name, "home/"+name)
    with filename.open("r+b") as handle:
        os.fsync(handle.fileno())
    with zipfile.ZipFile(filename) as archive:
        require(len(archive.infolist()) == len(expected), "incomplete snapshot")
        for info in archive.infolist():
            with archive.open(info) as handle:
                value = None if info.is_dir() else hashlib.file_digest(handle, "sha256").hexdigest()
            require(expected[info.filename] == value, "snapshot checksum mismatch")
    require(digest(binary) == expected["program/"+binary.name] and inventory(home) == files,
            "source changed during backup")
    filename.chmod(0o400)
    return digest(filename)


def unpack(snapshot, expected, target, *, replacement=None):
    require(regular(snapshot).st_mode & 0o222 == 0 and digest(snapshot) == expected,
            "snapshot is writable or checksum differs")
    home, program = target/"home", target/"program"
    home.mkdir(parents=True)
    program.mkdir()
    files = {}
    original = None
    known = set()
    with zipfile.ZipFile(snapshot) as archive:
        for info in archive.infolist():
            mode = info.external_attr >> 16
            require(info.orig_filename == info.filename and
                    (not stat.S_IFMT(mode) or
                     (stat.S_ISDIR(mode) if info.is_dir() else stat.S_ISREG(mode))),
                    "invalid archive member")
            parts = info.filename.removesuffix("/").split("/")
            for part in parts:
                segment(part)
            key = "/".join(parts).casefold()
            require(key not in known, "duplicate archive entry")
            known.add(key)
            require(len(parts) >= 2 and parts[0] in ("home", "program"), "unrecognized snapshot member")
            dest = target.joinpath(*parts)
            if parts[0] == "program":
                require(len(parts) == 2 and not info.is_dir() and original is None, "unexpected program")
                original = dest
                if replacement:
                    continue
            else:
                name = info.filename[5:]
                if replacement and not migrate(name):
                    continue
            if info.is_dir():
                dest.mkdir()
                files[name] = None
                continue
            with archive.open(info) as src, dest.open("xb") as out:
                hasher = hashlib.sha256()
                while chunk := src.read(1024*1024):
                    out.write(chunk)
                    hasher.update(chunk)
            value = hasher.hexdigest()
            require(digest(dest) == value, "restore checksum mismatch")
            if parts[0] == "home":
                if not replacement and os.name != "nt" and mode & stat.S_IXUSR:
                    dest.chmod(0o700)
                files[name] = value
    require(original and files.get(".mdo.lock") == hashlib.sha256(b"").hexdigest()
            and inventory(home) == files,
            "missing program or incomplete restored Home")
    if replacement:
        validate_remote(home, files)
        segment(replacement.name)
        executable = program/replacement.name
        value = digest(replacement)
        shutil.copyfile(replacement, executable)
        require(digest(executable) == value == digest(replacement), "replacement changed during copy")
    else:
        executable = original
    require(digest(snapshot) == expected, "snapshot changed during restore")
    executable.chmod(0o700)
    return len(files)


def prepare(home, binary, destination, *, replacement=None, previous=None, checksum=None):
    """Build a fresh pair or revert from a pinned archive, archiving the outgoing pair first."""
    require(bool(replacement) != bool(previous), "select stage or rollback")
    home, binary, destination = checked(home), checked(binary), checked(destination, new=True)
    require(home.is_dir() and binary.is_file(), "invalid Home or packed program")
    if replacement:
        replacement = checked(replacement)
        require(replacement.is_file(), "expected a packed replacement")
        separate(home, destination, binary, replacement)
    else:
        previous = checked(previous)
        separate(home, destination, binary, previous)
    with offline(home) as identity:
        files = inventory(home)
        with tempfile.TemporaryDirectory(dir=destination.parent, prefix=".agent-stage-") as raw:
            stage = Path(raw)/"prepared"
            stage.mkdir(mode=0o700)
            outgoing = write_snapshot(stage, home, binary, files)
            if replacement:
                count = unpack(stage/"snapshot.zip", outgoing, stage/"ready", replacement=replacement)
            else:
                count = unpack(previous, checksum, stage/"ready")
            summary = dict(mode="stage" if replacement else "rollback", snapshot_sha256=outgoing,
                           home_entries=len(files), prepared_entries=count, external_operations="manual_review",
                           sessions_archived=sum(name.startswith("sessions/") and name.endswith("/snapshot.json")
                                                 for name in files))
            (stage/"review.json").write_text(json.dumps(summary, indent=2)+"\n", encoding="utf8")
            require(inventory(home) == files and os.path.samestat(identity, regular(home/".mdo.lock"))
                    and not os.path.lexists(destination),
                    "source or destination changed during preparation")
            stage.rename(destination)
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="mode", required=True)
    for name in ("stage", "rollback"):
        sub = commands.add_parser(name)
        for arg in ("home", "binary", "destination", "replacement" if name == "stage" else "previous"):
            sub.add_argument("--"+arg, type=Path, required=True)
        if name == "rollback":
            sub.add_argument("--checksum", required=True, help="original snapshot SHA-256 printed at stage")
    args = vars(parser.parse_args())
    args.pop("mode")
    print(json.dumps(prepare(**args), indent=2))


if __name__ == "__main__":
    main()
