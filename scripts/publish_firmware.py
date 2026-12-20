#!/usr/bin/env python3
"""
scripts/publish_firmware.py
Публікує зібрані бінарники з lower/build та display/build безпосередньо у гілку
firmware-latest за допомогою git plumbing (без перемикання гілок та ризику очищення build/).
"""
import sys
import subprocess
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

def sh(cmd, input_bytes=None):
    r = subprocess.run(cmd, cwd=REPO_ROOT, input=input_bytes, capture_output=True, check=True)
    return r.stdout.decode("utf-8").strip()

def main():
    lower_bin = REPO_ROOT / "lower" / "build" / "ebiketerm_lower.bin"
    lower_merged = REPO_ROOT / "lower" / "build" / "ebiketerm_lower_merged.bin"
    disp_bin = REPO_ROOT / "display" / "build" / "ebiketerm_display.bin"
    disp_merged = REPO_ROOT / "display" / "build" / "ebiketerm_display_merged.bin"

    for p in [lower_bin, lower_merged, disp_bin, disp_merged]:
        if not p.exists():
            print(f"Error: missing required binary: {p}")
            sys.exit(1)

    print("Hashing binary objects...")
    h_lower = sh(["git", "hash-object", "-w", str(lower_bin)])
    h_lower_m = sh(["git", "hash-object", "-w", str(lower_merged)])
    h_disp = sh(["git", "hash-object", "-w", str(disp_bin)])
    h_disp_m = sh(["git", "hash-object", "-w", str(disp_merged)])

    lines = [
        f"100644 blob {h_disp}\tebiketerm_display.bin",
        f"100644 blob {h_disp_m}\tebiketerm_display_merged.bin",
        f"100644 blob {h_lower}\tebiketerm_lower.bin",
        f"100644 blob {h_lower_m}\tebiketerm_lower_merged.bin",
    ]
    apk_path = REPO_ROOT / "android" / "app" / "build" / "outputs" / "apk" / "debug" / "app-debug.apk"
    if apk_path.exists():
        h_apk = sh(["git", "hash-object", "-w", str(apk_path)])
        lines.insert(0, f"100644 blob {h_apk}\tebiketerm_companion.apk")
        print(f"Including Android APK ({apk_path.stat().st_size} B) -> ebiketerm_companion.apk")
    # Обов'язково LF без CR, щоб у дереві не з'явився символ \r у назві файлу
    tree_input_bytes = ("\n".join(lines) + "\n").encode("ascii")

    print("Building git tree...")
    tree_sha = sh(["git", "mktree"], input_bytes=tree_input_bytes)
    parent = sh(["git", "rev-parse", "origin/firmware-latest"])
    
    # Визначаємо версію білда
    lower_ver = (REPO_ROOT / "lower" / "version.txt").read_text(encoding="utf-8").strip()
    disp_ver = (REPO_ROOT / "display" / "version.txt").read_text(encoding="utf-8").strip()
    msg = f"Firmware build: lower {lower_ver}, display {disp_ver}"

    print(f"Creating commit: '{msg}'...")
    commit_sha = sh(["git", "commit-tree", tree_sha, "-p", parent, "-m", msg])
    sh(["git", "update-ref", "refs/heads/firmware-latest", commit_sha])
    print(f"Pushing to origin/firmware-latest ({commit_sha[:10]})...")
    sh(["git", "push", "origin", "refs/heads/firmware-latest:refs/heads/firmware-latest"])
    print("✅ firmware-latest branch successfully updated and pushed!")

if __name__ == "__main__":
    main()
