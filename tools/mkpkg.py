#!/usr/bin/env python3
import argparse
import hashlib
import os
import re
import sys
import tarfile

NAME_RE = re.compile(r"^[a-z0-9][a-z0-9._+-]*$")
VERSION_RE = re.compile(r"^[0-9][0-9A-Za-z._+-]*$")
ALLOWED_DIRS = {"bin", "lib", "cfg", "share", "licenses"}
ALLOWED_FILES = {"version.txt", "package.txt"}


def fail(message):
    print("mkpkg: %s" % message, file=sys.stderr)
    raise SystemExit(1)


def read_key_values(path):
    values = {}
    with open(path, "r", encoding="utf-8") as handle:
        for raw in handle:
            line = raw.strip()
            if not line or line.startswith("#"):
                continue
            if "=" not in line:
                fail("invalid line in %s: %s" % (path, line))
            key, value = line.split("=", 1)
            values[key.strip()] = value.strip()
    return values


def collect(root):
    entries = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        for dirname in list(dirnames):
            path = os.path.join(dirpath, dirname)
            rel = os.path.relpath(path, root)
            if os.path.islink(path):
                fail("symlinks are not allowed in packages: %s" % rel)
            top = rel.split(os.sep)[0]
            if top not in ALLOWED_DIRS:
                fail("directory outside allowed package layout: %s" % rel)
            entries.append((rel.replace(os.sep, "/"), path, True))
        for filename in sorted(filenames):
            path = os.path.join(dirpath, filename)
            rel = os.path.relpath(path, root)
            if os.path.islink(path):
                fail("symlinks are not allowed in packages: %s" % rel)
            if not os.path.isfile(path):
                fail("only regular files are allowed in packages: %s" % rel)
            parts = rel.split(os.sep)
            if len(parts) == 1:
                if parts[0] not in ALLOWED_FILES:
                    fail("file outside allowed package layout: %s" % rel)
            elif parts[0] not in ALLOWED_DIRS:
                fail("file outside allowed package layout: %s" % rel)
            entries.append((rel.replace(os.sep, "/"), path, False))
    entries.sort(key=lambda item: item[0])
    return entries


def build(source_dir, output_dir):
    if not os.path.isdir(source_dir):
        fail("package directory not found: %s" % source_dir)
    metadata_path = os.path.join(source_dir, "package.txt")
    version_path = os.path.join(source_dir, "version.txt")
    if not os.path.isfile(metadata_path):
        fail("package.txt is required")
    if not os.path.isfile(version_path):
        fail("version.txt is required")
    metadata = read_key_values(metadata_path)
    name = metadata.get("name", "")
    version = metadata.get("version", "")
    description = metadata.get("description", "")
    depends = metadata.get("depends", "-") or "-"
    if not NAME_RE.match(name):
        fail("invalid package name: %r" % name)
    if not VERSION_RE.match(version):
        fail("invalid package version: %r" % version)
    if not description or "|" in description or "\n" in description:
        fail("package description is required and must not contain |")
    if depends != "-":
        for dep in depends.split(","):
            if not NAME_RE.match(dep.strip()):
                fail("invalid dependency: %r" % dep)
        depends = ",".join(dep.strip() for dep in depends.split(","))
    with open(version_path, "r", encoding="utf-8") as handle:
        version_text = handle.read().strip()
    if version_text != version:
        fail("version.txt (%s) does not match package.txt version (%s)" %
             (version_text, version))
    entries = collect(source_dir)
    licenses = [rel for rel, _, is_dir in entries
                if not is_dir and rel.startswith("licenses/") and rel.endswith(".txt")]
    if not licenses:
        fail("at least one licenses/*.txt file is required")
    os.makedirs(output_dir, exist_ok=True)
    file_name = "%s-%s.tar" % (name, version)
    output_path = os.path.join(output_dir, file_name)
    with tarfile.open(output_path, "w", format=tarfile.USTAR_FORMAT) as archive:
        for rel, path, is_dir in entries:
            info = tarfile.TarInfo(rel + "/" if is_dir else rel)
            info.mtime = 0
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            if is_dir:
                info.type = tarfile.DIRTYPE
                info.mode = 0o755
                info.size = 0
                archive.addfile(info)
            else:
                info.type = tarfile.REGTYPE
                info.mode = 0o755 if rel.startswith("bin/") else 0o644
                info.size = os.path.getsize(path)
                with open(path, "rb") as handle:
                    archive.addfile(info, handle)
    digest = hashlib.sha256()
    with open(output_path, "rb") as handle:
        for chunk in iter(lambda: handle.read(65536), b""):
            digest.update(chunk)
    size = os.path.getsize(output_path)
    line = "%s|%s|%s|%d|%s|%s|%s" % (
        name, version, file_name, size, digest.hexdigest(), depends, description)
    return output_path, line, name, version


def update_index(repo_dir, line, name, version):
    index_path = os.path.join(repo_dir, "index.txt")
    kept = []
    if os.path.isfile(index_path):
        with open(index_path, "r", encoding="utf-8") as handle:
            for raw in handle:
                text = raw.strip()
                if not text or text.startswith("#"):
                    continue
                fields = text.split("|")
                if len(fields) == 7 and fields[0] == name and fields[1] == version:
                    continue
                kept.append(text)
    kept.append(line)
    kept.sort(key=lambda text: (text.split("|")[0], text.split("|")[1]))
    with open(index_path, "w", encoding="utf-8") as handle:
        handle.write("# JapOS package index: name|version|file|size|sha256|depends|description\n")
        for text in kept:
            handle.write(text + "\n")
    return index_path


def main():
    parser = argparse.ArgumentParser(prog="mkpkg")
    parser.add_argument("source", help="package source directory")
    parser.add_argument("-o", "--output", default=".",
                        help="directory for the .tar file")
    parser.add_argument("--repo", help="repository directory; writes packages/ and index.txt")
    args = parser.parse_args()
    output_dir = os.path.join(args.repo, "packages") if args.repo else args.output
    output_path, line, name, version = build(args.source, output_dir)
    print(output_path)
    print(line)
    if args.repo:
        index_path = update_index(args.repo, line, name, version)
        print(index_path)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
