#!/usr/bin/env python3
import sys
import os
import shutil

def main():
    if len(sys.argv) < 3:
        print("Usage: copy_named_bin.py <target_name> <build_dir>")
        sys.exit(1)

    target = sys.argv[1]
    build_dir = os.path.abspath(sys.argv[2])
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    target_dir = os.path.join(repo_root, target)

    version_file = os.path.join(target_dir, "version.txt")
    tag = "unknown"
    if os.path.exists(version_file):
        with open(version_file, "r", encoding="utf-8") as f:
            tag = f.read().strip()

    src_bin = os.path.join(build_dir, f"ebiketerm_{target}.bin")
    if os.path.exists(src_bin):
        dst_bin = os.path.join(build_dir, f"ebiketerm_{target}_{tag}.bin")
        shutil.copy2(src_bin, dst_bin)
        print(f"[{target.upper()}] Artifact saved: {dst_bin}")
    else:
        print(f"[{target.upper()}] Warning: Source binary '{src_bin}' not found.")

if __name__ == "__main__":
    main()
