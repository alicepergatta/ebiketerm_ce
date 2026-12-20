#!/usr/bin/env python3
"""
scripts/generate_cyrillic_fonts.py
Генерує кириличні шрифти Montserrat (12, 14, 16, 20 px) для LVGL за допомогою lv_font_conv.
"""
import os
import subprocess
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
TTF_PATH = REPO_ROOT / "display" / "managed_components" / "lvgl__lvgl" / "scripts" / "built_in_font" / "Montserrat-Medium.ttf"
OUT_DIR = REPO_ROOT / "display" / "main"

# Діапазони:
# 0x20-0x7F: базовий ASCII
# 0x0400-0x045F: основна кирилиця + укр літери (Є, І, Ї тощо)
# 0x0490-0x0491: українська літера Ґ/ґ
# 0xB0: символ градуса (°C)
# 0x2010-0x2026: дефіси, тире, лапки, трикрапка
# 0x2022: маркер списку (bullet •)
UNICODE_RANGES = "0x20-0x7F,0x400-0x45F,0x490-0x491,0xB0,0x2010-0x2026,0x2022"

SIZES = [10, 12, 14, 16, 20]

def main():
    if not TTF_PATH.exists():
        print(f"Error: TTF font not found at {TTF_PATH}")
        return

    env = os.environ.copy()
    node_dir = r"C:\Program Files\nodejs"
    if os.path.isdir(node_dir):
        env["PATH"] = node_dir + os.pathsep + env.get("PATH", "")

    font_conv = Path.home() / "AppData" / "Roaming" / "npm" / "lv_font_conv.cmd"
    if not font_conv.exists():
        font_conv = "lv_font_conv"

    for size in SIZES:
        font_name = f"font_montserrat_cyr_{size}"
        out_file = OUT_DIR / f"{font_name}.c"
        print(f"Generating {out_file.name} (size: {size}px)...")

        cmd = [
            str(font_conv),
            "--font", str(TTF_PATH),
            "-r", UNICODE_RANGES,
            "--size", str(size),
            "--bpp", "4",
            "--format", "lvgl",
            "--no-compress",
            "--no-prefilter",
            "--force-fast-kern-format",
            "--lv-font-name", font_name,
            "-o", str(out_file)
        ]

        res = subprocess.run(cmd, env=env, capture_output=True, text=True)
        if res.returncode != 0:
            print(f"Error generating font {size}: {res.stderr}")
            continue

        # Виправляємо #include на чистий #include "lvgl.h"
        text = out_file.read_text(encoding="utf-8")
        text = text.replace('#include "lvgl/lvgl.h"', '#include "lvgl.h"')
        out_file.write_text(text, encoding="utf-8")
        print(f"✅ {out_file.name} successfully created ({out_file.stat().st_size // 1024} KB)")

if __name__ == "__main__":
    main()
