#!/usr/bin/env python3
"""
scripts/audit_secrets.py
Перевіряє репозиторій на наявність хардкодних ключів, токенів, паролів та приватних ключів.
"""
import os
import re
import subprocess
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

PATTERNS = {
    "GitHub Personal Access Token": r"(?:ghp_[a-zA-Z0-9]{36}|gho_[a-zA-Z0-9]{36}|github_pat_[a-zA-Z0-9_]{82})",
    "Private Key Block": r"-----BEGIN (?:RSA |EC |OPENSSH |DSA )?PRIVATE KEY-----",
    "Hardcoded Secret/Token/Password Assignment": r"(?i)(?:api_key|secret_key|private_key|auth_token|password|passwd)\s*[:=]\s*[\'\"][^\'\"]{8,}[\'\"]",
    "Bearer Token Hardcoded": r"(?i)bearer\s+[a-zA-Z0-9_\-\.]{20,}",
    "URL with embedded Basic Auth credentials": r"https?://[^:\/\s]+:[^@\/\s]+@[^\/\s]+",
    "AWS Access Key": r"(?:A3T[A-Z0-9]|AKIA|AGPA|AIDA|AROA|AIPA|ANPA|ANVA|ASIA)[A-Z0-9]{16}",
    "Slack Token": r"xox[baprs]-[0-9]{10,13}-[0-9]{10,13}[a-zA-Z0-9-]*",
}

# Винятки, де слова зустрічаються в коментарях або тестах
WHITELIST_SUBSTRINGS = [
    "example", "sample", "your_token", "<token>", "placeholder", "xxx"
]

def check_file(path: Path):
    findings = []
    try:
        content = path.read_text(encoding="utf-8", errors="ignore")
    except Exception:
        return findings

    lines = content.splitlines()
    for p_name, pattern in PATTERNS.items():
        for m in re.finditer(pattern, content):
            line_idx = content[:m.start()].count("\n")
            line_str = lines[line_idx].strip()
            
            # Перевірка на вайтліст
            if any(w in line_str.lower() for w in WHITELIST_SUBSTRINGS):
                continue
                
            findings.append((path, line_idx + 1, p_name, line_str))
    return findings

def audit_git_history():
    print("=== Сканування історії Git на наявність витоків секретів ===")
    history_findings = []
    for p_name, pattern in PATTERNS.items():
        cmd = ["git", "log", "-p", "-S", "token", "-G", pattern, "--all", "-n", "20"]
        try:
            res = subprocess.run(cmd, cwd=REPO_ROOT, capture_output=True, text=True, errors="ignore")
            if res.stdout:
                matches = re.findall(pattern, res.stdout)
                if matches:
                    history_findings.append((p_name, len(matches)))
        except Exception:
            pass
    return history_findings

def main():
    print(f"=== Сканування робочого дерева: {REPO_ROOT} ===")
    tracked_files = subprocess.check_output(["git", "ls-files"], cwd=REPO_ROOT).decode("utf-8").splitlines()
    
    total_findings = []
    for f in tracked_files:
        p = REPO_ROOT / f
        if p.is_file():
            res = check_file(p)
            total_findings.extend(res)

    print(f"\nПеревірено {len(tracked_files)} відстежуваних файлів.")
    if not total_findings:
        print("✅ ЖОДНИХ хардкодних ключів чи секретів у робочому дереві НЕ виявлено!")
    else:
        print(f"⚠️ Знайдено {len(total_findings)} потенційних збігів:")
        for path, line_no, p_name, line in total_findings:
            rel = path.relative_to(REPO_ROOT)
            print(f"  - [{p_name}] {rel}:{line_no} -> {line[:80]}")

    print()
    hist = audit_git_history()
    if not hist:
        print("✅ В історії Git підозрілих секретів не виявлено.")
    else:
        print(f"⚠️ Збіги в історії Git: {hist}")

if __name__ == "__main__":
    main()
