#!/usr/bin/env python3
"""
ebiketerm Firmware Flasher
==========================
Автоматичний скрипт для завантаження свіжих релізів з GitHub та прошивки плат
(Lower: ESP32-S3, Display: ESP32-C6) через esptool.

Підтримує:
  • Інтерактивний режим з детальним логом
  • Фоновий режим демона (--daemon) для комп'ютера біля велосипеда
  • Автоматичний пробінг підключених портів (/dev/ttyACM*, /dev/ttyUSB*, COM*)
  • Визначення типу чіпа (ESP32-S3 vs ESP32-C6) для захисту від помилкової прошивки
  • Кешування завантажених бінарників та перевірку контрольних сум SHA256
"""

import sys
import os
import glob
import time
import datetime
import signal
import hashlib
import base64
import argparse
import subprocess
import threading
import json
import collections
import queue
import re
import locale
from pathlib import Path

# Примусово ініціалізуємо UTF-8 локаль для ncurses, інакше в Docker кирилиця перетворюється на '_'
for loc in ('C.UTF-8', 'en_US.UTF-8', 'uk_UA.UTF-8', ''):
    try:
        locale.setlocale(locale.LC_ALL, loc)
        break
    except Exception:
        pass

if os.environ.get("LANG", "") in ("", "C", "POSIX"):
    os.environ["LANG"] = "C.UTF-8"
if os.environ.get("LC_ALL", "") in ("", "C", "POSIX"):
    os.environ["LC_ALL"] = "C.UTF-8"

if "NCURSES_NO_UTF8_ACS" not in os.environ:
    os.environ["NCURSES_NO_UTF8_ACS"] = "1"

try:
    import curses
    HAVE_CURSES = True
except ImportError:
    HAVE_CURSES = False

try:
    import requests
    HAVE_REQUESTS = True
except ImportError:
    HAVE_REQUESTS = False
    import urllib.request
    import urllib.error

try:
    import serial
    from serial.tools import list_ports
    HAVE_PYSERIAL = True
except ImportError:
    HAVE_PYSERIAL = False

try:
    from tools.screenshot import save_screenshot_image
except ImportError:
    try:
        from screenshot import save_screenshot_image
    except ImportError:
        save_screenshot_image = None

try:
    from tools.web_server import start_dev_web_server, get_latest_screenshot_file, g_context as g_web_context
except ImportError:
    try:
        from web_server import start_dev_web_server, get_latest_screenshot_file, g_context as g_web_context
    except ImportError:
        start_dev_web_server = None
        get_latest_screenshot_file = None
        g_web_context = None

REPO_OWNER = "alicepergatta"
REPO_NAME  = "ebiketerm_can"
SCRIPT_DIR = Path(__file__).resolve().parent
CACHE_DIR  = Path.home() / ".cache" / "ebiketerm_flasher"
LOG_FILE   = SCRIPT_DIR / "flash_bike.log"
PID_FILE   = SCRIPT_DIR / "flash_bike.pid"
BOARDS_CSV = SCRIPT_DIR / "flashed_boards.csv"
REPO_ROOT  = SCRIPT_DIR.parent

SCRIPT_COMMIT = "unknown"
SCRIPT_UPDATE_AVAILABLE = False
SCRIPT_REMOTE_COMMIT = ""
TARGET_MISMATCH_PORTS = False

def get_current_git_commit():
    """Повертає короткий хеш поточного комміта репозиторію."""
    try:
        res = subprocess.run(
            ["git", "-C", str(REPO_ROOT), "rev-parse", "--short", "HEAD"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=3
        )
        if res.returncode == 0 and res.stdout.strip():
            return res.stdout.strip()
    except Exception:
        pass
    return "unknown"

def check_remote_git_commit():
    """Перевіряє хеш останнього комміта на origin/main без зміни робочого дерева."""
    try:
        res = subprocess.run(
            ["git", "-C", str(REPO_ROOT), "ls-remote", "origin", "refs/heads/main"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5
        )
        if res.returncode == 0 and res.stdout.strip():
            parts = res.stdout.strip().split()
            if parts:
                return parts[0][:7]
    except Exception:
        pass
    return ""

def run_git_self_update():
    """
    Виконує git fetch та git reset --hard origin/main для надійного оновлення самого скрипта
    без помилок divergent branches або блокування на мерджах.
    Повертає (success: bool, msg: str, new_commit: str).
    """
    try:
        f_res = subprocess.run(
            ["git", "-C", str(REPO_ROOT), "fetch", "origin", "main"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=30
        )
        if f_res.returncode != 0:
            return False, f_res.stdout.strip(), get_current_git_commit()

        res = subprocess.run(
            ["git", "-C", str(REPO_ROOT), "reset", "--hard", "origin/main"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=15
        )
        new_c = get_current_git_commit()
        if res.returncode == 0:
            return True, (f_res.stdout.strip() + "\n" + res.stdout.strip()).strip(), new_c
        else:
            return False, res.stdout.strip(), new_c
    except Exception as e:
        return False, str(e), get_current_git_commit()

SCRIPT_COMMIT = get_current_git_commit()

TARGET_CHIPS = {
    "lower": "ESP32-S3",
    "display": "ESP32-C6"
}

DETECTED_HW_VERSIONS = {}
DETECTED_MACS = {}

CONFIG_FILE = CACHE_DIR / "flasher_config.json"
LAST_PORTS_FILE = CACHE_DIR / "last_ports.json"

def load_flasher_config():
    if CONFIG_FILE.exists():
        try:
            return json.loads(CONFIG_FILE.read_text(encoding="utf-8"))
        except Exception:
            pass
    return {"reset_on_connect": False}

def save_flasher_config(cfg):
    try:
        CACHE_DIR.mkdir(parents=True, exist_ok=True)
        CONFIG_FILE.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
    except Exception:
        pass

def get_cached_ports():
    if LAST_PORTS_FILE.exists():
        try:
            return json.loads(LAST_PORTS_FILE.read_text(encoding="utf-8"))
        except Exception:
            pass
    return {}

def save_cached_ports(mapping):
    try:
        CACHE_DIR.mkdir(parents=True, exist_ok=True)
        LAST_PORTS_FILE.write_text(json.dumps(mapping, indent=2), encoding="utf-8")
    except Exception:
        pass

LEVEL_COLORS = {
    "INFO":  "\033[1;32m",
    "WARN":  "\033[1;33m",
    "ERROR": "\033[1;31m",
    "EVENT": "\033[1;36m",
}
RESET_COLOR = "\033[0m"
CURSES_ACTIVE = False

def get_log_timestamp():
    """Повертає локальний час у форматі YYYY-MM-DD HH:MM:SS з урахуванням конфігу tz_offset_hours або системного часу."""
    cfg = load_flasher_config()
    tz_off = cfg.get("tz_offset_hours")
    if tz_off is not None:
        t = time.gmtime(time.time() + float(tz_off) * 3600)
        return time.strftime("%Y-%m-%d %H:%M:%S", t)
    # Якщо на системі UTC (наприклад, Linux/Raspberry Pi без налаштованого tzdata):
    if time.timezone == 0 and not getattr(time, 'daylight', 0):
        # Дефолтний часовий пояс проєкту: Київ (UTC+3 літо, UTC+2 зима)
        now_utc = datetime.datetime.now(datetime.timezone.utc)
        m = now_utc.month
        is_dst = (3 < m < 10) or (m == 3 and now_utc.day >= 25) or (m == 10 and now_utc.day < 25)
        offset = 3 if is_dst else 2
        t = time.gmtime(time.time() + offset * 3600)
        return time.strftime("%Y-%m-%d %H:%M:%S", t)
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())

def log(msg, level="INFO"):
    t = get_log_timestamp()
    plain_line = f"[{t}] [{level}] {msg}"
    if not CURSES_ACTIVE:
        color = LEVEL_COLORS.get(level, "")
        if sys.stdout.isatty() and color:
            print(f"[{t}] {color}[{level}]{RESET_COLOR} {msg}", flush=True)
        else:
            print(plain_line, flush=True)
    if LOG_FILE:
        try:
            with open(LOG_FILE, "a", encoding="utf-8") as f:
                f.write(plain_line + "\n")
        except Exception:
            pass

GLOBAL_FLASHING_LOCK = threading.Lock()

def find_serial_ports():
    """Знаходить усі доступні послідовні порти (Linux ttyACM/ttyUSB, Windows COM)."""
    ports = []
    if sys.platform.startswith("linux"):
        for dev in sorted(glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*")):
            if dev not in ports:
                ports.append(dev)
        return sorted(ports)

    if HAVE_PYSERIAL:
        for p in sorted(list_ports.comports(), key=lambda x: x.device):
            ports.append(p.device)
    elif sys.platform.startswith("win"):
        # Windows fallback: перевіряємо типові COM1..COM32
        import winreg
        try:
            key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DEVICEMAP\SERIALCOMM")
            for i in range(winreg.QueryInfoKey(key)[1]):
                val = winreg.EnumValue(key, i)
                ports.append(val[1])
            winreg.CloseKey(key)
        except Exception:
            for i in range(1, 33):
                ports.append(f"COM{i}")
    return sorted(list(dict.fromkeys(ports)))

def get_esptool_base_cmd():
    """Повертає команду запуску esptool, перевіряючи поточний Python та середовище ESP-IDF."""
    try:
        r = subprocess.run([sys.executable, "-m", "esptool", "version"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=2)
        if r.returncode == 0:
            return [sys.executable, "-m", "esptool"]
    except Exception:
        pass

    espressif_dir = Path.home() / ".espressif" / "python_env"
    if espressif_dir.exists():
        for py in espressif_dir.glob("*/Scripts/python.exe"):
            try:
                r = subprocess.run([str(py), "-m", "esptool", "version"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=2)
                if r.returncode == 0:
                    return [str(py), "-m", "esptool"]
            except Exception:
                pass

    return [sys.executable, "-m", "esptool"]

def probe_chip_type(port, baud=115200):
    """
    Визначає тип підключеного чіпа (ESP32-S3 чи ESP32-C6) за допомогою esptool chip_id.
    """
    if GLOBAL_FLASHING_LOCK.locked():
        return None
    cmd = get_esptool_base_cmd() + [
        "--port", port,
        "--baud", str(baud),
        "--connect-attempts", "2",
        "--after", "hard-reset",
        "chip_id"
    ]
    try:
        res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=5)
        out = res.stdout
        if "ESP32-S3" in out:
            return "ESP32-S3"
        elif "ESP32-C6" in out:
            return "ESP32-C6"
        elif "Chip is" in out:
            for line in out.splitlines():
                if "Chip is" in line:
                    return line.split("Chip is")[-1].strip()
    except Exception:
        pass
    return None

def read_device_mac(port, baud=115200):
    """
    Зчитує MAC-адресу підключеного чіпа через esptool read_mac.
    """
    if GLOBAL_FLASHING_LOCK.locked():
        return None
    cmd = get_esptool_base_cmd() + [
        "--port", port,
        "--baud", str(baud),
        "--connect-attempts", "2",
        "--after", "hard-reset",
        "read_mac"
    ]
    try:
        res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=6)
        m = re.search(r"(?:MAC:\s*|Base MAC:\s*)([0-9a-fA-F:]{17})", res.stdout)
        if m:
            return m.group(1).upper()
        m2 = re.search(r"([0-9a-fA-F]{2}(?::[0-9a-fA-F]{2}){5})", res.stdout)
        if m2:
            return m2.group(1).upper()
    except Exception:
        pass
    return "UNKNOWN"

def get_hw_version_for_target(target):
    """Повертає версію заліза (HW version) з детекції або з локального hw_version.txt."""
    if target in DETECTED_HW_VERSIONS:
        return DETECTED_HW_VERSIONS[target]
    f = SCRIPT_DIR.parent / target / "hw_version.txt"
    if f.exists():
        try:
            return f.read_text(encoding="utf-8").strip()
        except Exception:
            pass
    return "V0.5b" if target == "lower" else "V1.1"

def record_flash_event(target, chip, port, mac, hw_ver, fw_ver, status="SUCCESS"):
    """
    Записує подію прошивки та параметри плати в CSV таблицю tools/flashed_boards.csv.
    """
    try:
        file_exists = BOARDS_CSV.exists()
        import csv
        with open(BOARDS_CSV, "a", encoding="utf-8", newline="") as f:
            writer = csv.writer(f)
            if not file_exists or BOARDS_CSV.stat().st_size == 0:
                writer.writerow(["timestamp", "target", "chip", "port", "mac_address", "hw_version", "fw_version", "status"])
            t = get_log_timestamp()
            writer.writerow([t, target, chip, port, mac, hw_ver, fw_ver, status])
        log(f"📋 Записано в {BOARDS_CSV.name}: {target.upper()} ({chip}) MAC={mac} HW={hw_ver} FW={fw_ver} [{status}]", "INFO")
    except Exception as e:
        log(f"Помилка запису в {BOARDS_CSV.name}: {e}", "WARN")

def get_github_token():
    token = os.environ.get("GITHUB_TOKEN")
    if token:
        return token.strip()
    for p in [Path.home() / ".github_token", Path(".github_token"), Path(".env")]:
        if p.exists():
            try:
                for line in p.read_text(encoding="utf-8").splitlines():
                    line = line.strip()
                    if line.startswith("GITHUB_TOKEN="):
                        return line.split("=", 1)[1].strip().strip('"\'')
                    elif line and not line.startswith("#") and p.name == ".github_token":
                        return line
            except Exception:
                pass
    return None

def fetch_latest_release(tag="latest"):
    """
    Завантажує інформацію про реліз через SSH Deploy Key (гілка firmware-latest)
    або через GitHub REST API.
    """
    # 1. Основний безтокенний спосіб: через вже налаштований Read-Only SSH Deploy Key
    if tag == "latest":
        try:
            res = subprocess.run(
                ["git", "fetch", "origin", "firmware-latest"],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20
            )
            if res.returncode == 0:
                rev = subprocess.run(
                    ["git", "rev-parse", "origin/firmware-latest"],
                    stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=5
                )
                if rev.returncode == 0:
                    commit_sha = rev.stdout.strip()[:12]
                    log(f"Знайдено актуальну збірку через SSH Deploy Key (firmware-latest @ {commit_sha})")
                    return {
                        "source": "git_ssh",
                        "tag_name": f"git_{commit_sha}",
                        "published_at": commit_sha,
                    }
        except Exception:
            pass

    # 2. Резервний спосіб: через GitHub REST API
    if tag == "latest":
        urls = [
            f"https://api.github.com/repos/{REPO_OWNER}/{REPO_NAME}/releases/latest",
            f"https://api.github.com/repos/{REPO_OWNER}/{REPO_NAME}/releases/tags/latest",
        ]
    else:
        urls = [
            f"https://api.github.com/repos/{REPO_OWNER}/{REPO_NAME}/releases/tags/{tag}"
        ]

    headers = {
        "Accept": "application/vnd.github.v3+json",
        "User-Agent": "ebiketerm-flasher/1.0"
    }
    token = get_github_token()
    if token:
        headers["Authorization"] = f"Bearer {token}"

    log(f"Запит релізу '{tag}' з {REPO_OWNER}/{REPO_NAME}...")
    try:
        for url in urls:
            if HAVE_REQUESTS:
                r = requests.get(url, headers=headers, timeout=15)
                if r.status_code == 200:
                    return r.json()
                elif r.status_code not in (404,):
                    log(f"Помилка запиту GitHub API: {r.status_code} {r.text}", "ERROR")
                    return None
            else:
                try:
                    req = urllib.request.Request(url, headers=headers)
                    with urllib.request.urlopen(req, timeout=15) as resp:
                        if resp.status == 200:
                            return json.loads(resp.read().decode("utf-8"))
                except urllib.error.HTTPError as he:
                    if he.code != 404:
                        log(f"Помилка запиту GitHub API: {he.code}", "ERROR")
                        return None
        return None
    except Exception as e:
        log(f"Не вдалося з'єднатися з GitHub: {e}", "ERROR")
        return None

def download_file(url, dest_path, is_asset_api=False):
    """Завантажує файл за URL з відображенням прогресу."""
    dest_path.parent.mkdir(parents=True, exist_ok=True)
    temp_path = dest_path.with_suffix(".tmp")
    headers = {
        "User-Agent": "ebiketerm-flasher/1.0"
    }
    token = get_github_token()
    if token:
        headers["Authorization"] = f"Bearer {token}"
    if is_asset_api:
        headers["Accept"] = "application/octet-stream"

    if HAVE_REQUESTS:
        r = requests.get(url, headers=headers, stream=True, timeout=30)
        r.raise_for_status()
        total = int(r.headers.get("content-length", 0))
        downloaded = 0
        with open(temp_path, "wb") as f:
            for chunk in r.iter_content(chunk_size=32768):
                if chunk:
                    f.write(chunk)
                    downloaded += len(chunk)
                    if total > 0:
                        pct = (downloaded * 100) // total
                        print(f"\r  Завантаження: {pct}% ({downloaded}/{total} байт)...", end="", flush=True)
        print()
    else:
        req = urllib.request.Request(url, headers=headers)
        with urllib.request.urlopen(req, timeout=30) as resp:
            total = int(resp.headers.get("content-length", 0))
            downloaded = 0
            with open(temp_path, "wb") as f:
                while True:
                    chunk = resp.read(32768)
                    if not chunk:
                        break
                    f.write(chunk)
                    downloaded += len(chunk)
                    if total > 0:
                        pct = (downloaded * 100) // total
                        print(f"\r  Завантаження: {pct}% ({downloaded}/{total} байт)...", end="", flush=True)
            print()

    temp_path.replace(dest_path)
    return dest_path

def get_asset_binary(target, release_info, merged=False):
    """
    Знаходить потрібний бінарник серед ассетів релізу, завантажує і повертає локальний шлях.
    """
    expected_name = f"ebiketerm_{target}_merged.bin" if merged else f"ebiketerm_{target}.bin"
    tag = release_info.get("tag_name", "latest")
    dest = CACHE_DIR / tag / expected_name

    # Якщо отримано через SSH Deploy Key (гілка firmware-latest)
    if release_info.get("source") == "git_ssh":
        if dest.exists() and dest.stat().st_size > 10000:
            log(f"Використовуємо кешований файл: {dest.name} ({dest.stat().st_size} байт)")
            return dest
        dest.parent.mkdir(parents=True, exist_ok=True)
        temp_dest = dest.with_suffix(".tmp")
        log(f"Отримуємо {expected_name} через SSH Deploy Key...")
        with open(temp_dest, "wb") as f:
            res = subprocess.run(
                ["git", "show", f"origin/firmware-latest:{expected_name}"],
                stdout=f, stderr=subprocess.PIPE, timeout=20
            )
        if res.returncode == 0 and temp_dest.exists() and temp_dest.stat().st_size > 10000:
            temp_dest.replace(dest)
            log(f"Файл успішно завантажено: {dest.name} ({dest.stat().st_size} байт)")
            return dest
        else:
            if temp_dest.exists():
                temp_dest.unlink()
            log(f"Не вдалося витягти {expected_name} з гілка firmware-latest", "ERROR")
            return None

    assets = release_info.get("assets", [])
    asset = next((a for a in assets if a["name"] == expected_name), None)
    if not asset:
        log(f"Ассет '{expected_name}' не знайдено в релізі!", "ERROR")
        return None

    # Перевіряємо локальний кеш за розміром та часом
    if dest.exists() and dest.stat().st_size == asset["size"]:
        log(f"Використовуємо кешований файл: {dest.name}")
        return dest

    log(f"Завантажуємо {expected_name} ({asset['size']} байт)...")
    token = get_github_token()
    if token and "url" in asset:
        download_file(asset["url"], dest, is_asset_api=True)
    else:
        download_file(asset["browser_download_url"], dest)
    log(f"Файл успішно завантажено в {dest}")
    return dest

def flash_device(port, chip, bin_path, merged=False, baud=460800, timeout_sec=45):
    """
    Прошиває чіп через esptool з жорстким таймаутом і захистом від зависання.
    """
    offset = "0x0" if merged else "0x20000"
    log(f"Початок прошивки {chip} на порту {port} ({bin_path.name} @ {offset}, {baud} бод)...", "EVENT")

    cmd = get_esptool_base_cmd() + [
        "--chip", chip.lower().replace("-", ""),
        "--port", port,
        "--baud", str(baud),
        "--before", "default-reset",
        "--after", "hard-reset",
        "--connect-attempts", "3",
        "write-flash",
        "-z",
        offset, str(bin_path)
    ]

    captured_mac = [None]
    proc = None
    try:
        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            bufsize=1
        )
    except Exception as e:
        log(f"❌ Не вдалося запустити esptool: {e}", "ERROR")
        return False, "UNKNOWN"

    def _stream_output():
        try:
            for line in iter(proc.stdout.readline, ''):
                if not line:
                    break
                sys.stdout.write(line)
                sys.stdout.flush()
                m = re.search(r"(?:MAC:\s*|Base MAC:\s*)([0-9a-fA-F:]{17})", line)
                if m:
                    captured_mac[0] = m.group(1).upper()
                if LOG_FILE:
                    try:
                        clean_line = line.replace("\r", "\n").strip()
                        if clean_line:
                            with open(LOG_FILE, "a", encoding="utf-8") as f:
                                f.write(f"    [esptool] {clean_line}\n")
                    except Exception:
                        pass
        except Exception:
            pass

    t = threading.Thread(target=_stream_output, daemon=True)
    t.start()

    timed_out = False
    try:
        proc.wait(timeout=timeout_sec)
    except subprocess.TimeoutExpired:
        timed_out = True
        log(f"⏱️ ТАЙМАУТ esptool ({timeout_sec} с) на порту {port}! Прибиваємо процес...", "ERROR")
        try:
            proc.kill()
            proc.wait(timeout=2)
        except Exception:
            pass

    if proc.returncode == 0:
        log(f"✅ Успішно прошито {chip} на {port}!", "INFO")
        return True, captured_mac[0] or "UNKNOWN"

    if baud > 115200:
        reason = "Таймаут з'єднання" if timed_out else f"код помилки {proc.returncode}"
        log(f"⚠️ Збій esptool на {baud} бод ({reason}). Пауза 1.5 с і повтор на 115200 бод...", "WARN")
        time.sleep(1.5)
        return flash_device(port, chip, bin_path, merged=merged, baud=115200, timeout_sec=55)

    log(f"❌ Помилка під час прошивки {chip} на {port} (код {proc.returncode})", "ERROR")
    return False, captured_mac[0] or "UNKNOWN"

DETECTED_VERSIONS = {}

def extract_bin_app_desc(bin_path):
    """
    Зчитує структуру esp_app_desc_t із скомпільованого бінарника ESP-IDF.
    Працює як зі звичайним образом app (offset 0x20), так і з merged_bin (offset 0x20020).
    """
    try:
        with open(bin_path, "rb") as f:
            data = f.read(0x22000)
        magic = b"\x32\x54\xcd\xab"
        pos = data.find(magic)
        if pos != -1:
            desc = data[pos : pos + 160]
            ver = desc[16:48].split(b"\x00")[0].decode("utf-8", errors="ignore").strip()
            proj = desc[48:80].split(b"\x00")[0].decode("utf-8", errors="ignore").strip()
            time_str = desc[80:96].split(b"\x00")[0].decode("utf-8", errors="ignore").strip()
            date_str = desc[96:112].split(b"\x00")[0].decode("utf-8", errors="ignore").strip()
            return {"version": ver, "project": proj, "time": time_str, "date": date_str}
    except Exception:
        pass
    return None

def extract_bin_version(bin_path):
    """
    Витягує тег білда (напр. b45_20261017_0603) або максимальний номер з бінарника.
    """
    try:
        with open(bin_path, "rb") as f:
            data = f.read()
        tags = re.findall(rb"b(\d+)_(\d{8}_\d{4})", data)
        if tags:
            best = max(tags, key=lambda x: int(x[0]))
            return f"b{best[0].decode()}_{best[1].decode()}"
    except Exception:
        pass
    desc = extract_bin_app_desc(bin_path)
    if desc and desc.get("version"):
        return desc["version"]
    return None

def extract_build_number(ver_str):
    """Повертає ціле число номеру білда (b45 -> 45)."""
    if not ver_str:
        return None
    m = re.search(r"b(\d+)", ver_str)
    return int(m.group(1)) if m else None

def parse_version_from_line(line):
    """Шукає рядок версії у виводі серійного порту плати."""
    if "EBIKETERM_VERSION" in line:
        tgt_m = re.search(r"target=(\w+)", line)
        tag_m = re.search(r"build_tag=(\S+)", line)
        hw_m = re.search(r"hw=(\S+)", line)
        tgt = tgt_m.group(1).lower() if tgt_m else None
        tag = tag_m.group(1).strip('"\'') if tag_m else None
        if tgt and hw_m:
            DETECTED_HW_VERSIONS[tgt] = hw_m.group(1).strip('"\'')
        if tgt and tag:
            return tgt, tag

    m2 = re.search(r"display boot\s+(?P<ver>b\d+.*?)(?:\s|$)", line)
    if m2:
        return "display", m2.group("ver").strip()
    m3 = re.search(r"Build:\s+(?P<ver>b\d+.*?)(?:\s*\||$)", line)
    if m3:
        return "lower", m3.group("ver").strip()
    m4 = re.search(r"(?P<tag>b\d+_\d{8}_\d{4})", line)
    if m4:
        return None, m4.group("tag").strip()
    return None, None

def safe_open_serial(ser, reset_on_connect=False):
    """
    Відкриває серійний порт з максимальним апаратним захистом від скидання чіпів ESP32 (S3/C6 USB-JTAG).
    Запобігає небезпечному перехідному стану RTS=1, DTR=0, який в кремнії ESP32 викликає апаратний ребут.
    Також вимикає HUPCL (Hangup On Close), щоб ядро Linux не скидало плати при закритті/перезапуску скрипта.
    Встановлює захисний write_timeout, щоб завислі чи скинуті USB CDC порти ніколи не блокували потік.
    """
    if getattr(ser, "write_timeout", None) is None:
        ser.write_timeout = 0.6
    if getattr(ser, "timeout", None) is None:
        ser.timeout = 0.1

    if reset_on_connect:
        ser.dtr = True
        ser.rts = True
        ser.open()
        return

    # Захищений режим (no-reset):
    # Встановлюємо dtr=True, rts=True ДО виклику ser.open()
    # (Коли pyserial відкриває порт, він оновлює DTR потім RTS. При dtr=True, rts=True стан стає RTS=1, DTR=1,
    #  що для ESP32-S3/C6 USB-JTAG є безпечним 'No action / Normal operation', тобто БЕЗ ресету!).
    ser.dtr = True
    ser.rts = True
    ser.open()

    if sys.platform.startswith("linux"):
        try:
            import fcntl
            import struct
            import termios
            fd = ser.fileno()

            # 1. Вимикаємо HUPCL (Hangup on close)
            # За замовчуванням у Linux терміналах стоїть HUPCL: при виході зі скрипта або close(fd)
            # ядро скидає DTR/RTS в 0, що викликає перезавантаження ESP32!
            attrs = termios.tcgetattr(fd)
            attrs[2] &= ~termios.HUPCL
            termios.tcsetattr(fd, termios.TCSANOW, attrs)

            # 2. Атомарно в один системний виклик ioctl(TIOCMSET) перемикаємо обидва сигнали в 0
            # Стан RTS=0, DTR=0 для ESP32 — це 'Clear download mode flag' (звичайний стан, без ресету).
            status = struct.unpack('I', fcntl.ioctl(fd, termios.TIOCMGET, struct.pack('I', 0)))[0]
            status &= ~(termios.TIOCM_DTR | termios.TIOCM_RTS)
            fcntl.ioctl(fd, termios.TIOCMSET, struct.pack('I', status))
        except Exception:
            pass
    else:
        try:
            # На Windows / інших ОС встановлюємо RTS=False першим, потім DTR=False
            ser.setRTS(False)
            time.sleep(0.01)
            ser.setDTR(False)
        except Exception:
            pass

def soft_probe_target(port, baud=115200, timeout=0.8):
    """
    Неінвазивне визначення таргету (LOWER чи DISPLAY) без ребута.
    Використовує daemon thread з жорстким таймаутом, щоб підвислі порти ніколи не блокували процес.
    """
    if GLOBAL_FLASHING_LOCK.locked() or not HAVE_PYSERIAL:
        return None

    result = [None]
    def _probe_worker():
        ser = None
        try:
            ser = serial.Serial()
            ser.port = port
            ser.baudrate = baud
            ser.timeout = 0.06
            ser.write_timeout = 0.3
            safe_open_serial(ser, reset_on_connect=False)
            try:
                ser.reset_input_buffer()
            except Exception:
                pass
            time.sleep(0.03)
            try:
                ser.write(b"\r\nversion\r\nprobe\r\n")
            except Exception:
                pass
            start = time.time()
            buf = ""
            while time.time() - start < timeout:
                try:
                    data = ser.read(128)
                except Exception:
                    break
                if data:
                    buf += data.decode("utf-8", errors="replace")
                    for line in buf.splitlines():
                        tgt, ver = parse_version_from_line(line)
                        if tgt:
                            if ver:
                                DETECTED_VERSIONS[tgt] = ver
                            result[0] = tgt
                            try: ser.close()
                            except Exception: pass
                            return
                time.sleep(0.02)
        except Exception:
            pass
        finally:
            if ser:
                try: ser.close()
                except Exception: pass

    t = threading.Thread(target=_probe_worker, daemon=True)
    t.start()
    t.join(timeout=timeout + 0.3)
    return result[0]

def query_board_version(port, target=None, baud=115200, timeout=0.6, reset_on_connect=False):
    """Швидкий запит версії по послідовному порту з таймаутом через daemon thread."""
    if not HAVE_PYSERIAL:
        return None

    result = [None]
    def _query_worker():
        ser = None
        try:
            ser = serial.Serial()
            ser.port = port
            ser.baudrate = baud
            ser.timeout = 0.06
            ser.write_timeout = 0.3
            safe_open_serial(ser, reset_on_connect=reset_on_connect)
            try:
                ser.reset_input_buffer()
            except Exception:
                pass
            time.sleep(0.03)
            try:
                ser.write(b"\x03\r\nprobe\r\n")
            except Exception:
                pass
            start = time.time()
            buf = ""
            while time.time() - start < timeout:
                try:
                    data = ser.read(128)
                except Exception:
                    break
                if data:
                    buf += data.decode("utf-8", errors="replace")
                    for line in buf.splitlines():
                        tgt, ver = parse_version_from_line(line)
                        if ver:
                            if tgt:
                                DETECTED_VERSIONS[tgt] = ver
                            if not target or not tgt or tgt == target:
                                result[0] = ver
                                try: ser.close()
                                except Exception: pass
                                return
                time.sleep(0.02)
        except Exception:
            pass
        finally:
            if ser:
                try: ser.close()
                except Exception: pass

    t = threading.Thread(target=_query_worker, daemon=True)
    t.start()
    t.join(timeout=timeout + 0.3)
    return result[0]

ALL_DEVICES = []
GLOBAL_PORT_NAME_MAP = {}    # port -> persistent device name (напр. /dev/ttyACM1 -> "display", /dev/ttyACM2 -> "display_2")
GLOBAL_ACTIVE_MONITORS = {}  # глобальне посилання на активні монітори для викликів без контексту

def get_or_assign_device_name(port, target):
    """
    Повертає стабільне закріплене ім'я для порту (display, display_2, lower, lower_2).
    Гарантує, що фізичний порт ніколи не змінює своє ім'я між ітераціями.
    """
    if port in GLOBAL_PORT_NAME_MAP:
        existing = GLOBAL_PORT_NAME_MAP[port]
        base = "display" if "disp" in existing.lower() else "lower"
        if base == target:
            return existing

    used_names = set(GLOBAL_PORT_NAME_MAP.values())
    if target not in used_names:
        name = target
    else:
        idx = 2
        while f"{target}_{idx}" in used_names:
            idx += 1
        name = f"{target}_{idx}"
    GLOBAL_PORT_NAME_MAP[port] = name
    return name

def discover_all_devices(reset_on_connect=False, active_monitors=None, allow_chip_probe=False):
    """
    Сканує всі послідовні порти та повертає повний список пристроїв.
    Підтримує одночасне підключення декількох плат одного типу (наприклад, 2 display або 2 lower).
    """
    global ALL_DEVICES, GLOBAL_ACTIVE_MONITORS
    if GLOBAL_FLASHING_LOCK.locked():
        return list(ALL_DEVICES)

    if active_monitors is not None:
        GLOBAL_ACTIVE_MONITORS = active_monitors
    else:
        active_monitors = GLOBAL_ACTIVE_MONITORS

    ports = sorted(find_serial_ports())
    devices = []
    seen_ports = set()

    # 0. Якщо передано активні монітори, які вже стабільно працюють — використовуємо їх без конфліктного відкриття
    if active_monitors:
        for name, mon in list(active_monitors.items()):
            if mon and mon.running and mon.port in ports and mon.port not in seen_ports:
                seen_ports.add(mon.port)
                base_t = "display" if "disp" in name.lower() else "lower"
                chip = TARGET_CHIPS.get(base_t, "ESP32-S3")
                GLOBAL_PORT_NAME_MAP[mon.port] = name
                devices.append({
                    "name": name,
                    "target": base_t,
                    "port": mon.port,
                    "chip": chip,
                    "ver": DETECTED_VERSIONS.get(name) or DETECTED_VERSIONS.get(base_t)
                })

    # 1. М'яке опитування (soft probe) без апаратного скидання DTR для невідомих портів
    for p in ports:
        if p in seen_ports:
            continue
        tgt = soft_probe_target(p)
        if tgt and tgt in TARGET_CHIPS:
            seen_ports.add(p)
            chip = TARGET_CHIPS[tgt]
            name = get_or_assign_device_name(p, tgt)
            devices.append({
                "name": name,
                "target": tgt,
                "port": p,
                "chip": chip,
                "ver": DETECTED_VERSIONS.get(name) or DETECTED_VERSIONS.get(tgt)
            })

    # 2. Якщо залишилися нерозпізнані порти (наприклад, чіп у bootloader або без прошивки)
    unresolved = [p for p in ports if p not in seen_ports]
    if unresolved:
        for p in unresolved:
            chip = probe_chip_type(p)
            tgt = None
            if chip and "c6" in chip.lower():
                tgt = "display"
            elif chip and "s3" in chip.lower():
                tgt = "lower"

            if tgt:
                seen_ports.add(p)
                name = get_or_assign_device_name(p, tgt)
                devices.append({
                    "name": name,
                    "target": tgt,
                    "port": p,
                    "chip": TARGET_CHIPS[tgt],
                    "ver": "BOOTLOADER (НЕОБХІДНА ПРОШИВКА)"
                })

    devices.sort(key=lambda d: (d["target"], d["name"]))
    ALL_DEVICES = devices
    return devices

def discover_target_ports(reset_on_connect=False):
    """
    Сканує всі послідовні порти та повертає словник {target: port}.
    Підтримує як базові імена ('lower', 'display'), так і нумеровані ('display_1', 'display_2').
    """
    devs = discover_all_devices(reset_on_connect=reset_on_connect)
    mapping = {}
    for d in devs:
        if d["target"] not in mapping:
            mapping[d["target"]] = d["port"]
        mapping[d["name"]] = d["port"]
        if d["name"] == d["target"]:
            mapping[f"{d['target']}_1"] = d["port"]

    # Якщо нічого не знайдено, перевіряємо збережений кеш
    if not mapping:
        cached = get_cached_ports()
        ports = find_serial_ports()
        for t, p in cached.items():
            if p in ports:
                mapping[t] = p

    if mapping:
        save_cached_ports(mapping)

    return mapping


def flash_single_device(target, port, dev_name=None, merged=False, tag="latest", baud=460800, force=False):
    """Прошиває один конкретний пристрій на вказаному порту."""
    device_key = dev_name or target
    base_target = "display" if "disp" in target.lower() else "lower"
    expected_chip = TARGET_CHIPS.get(base_target)
    display_title = device_key.upper()

    rel = fetch_latest_release(tag)
    if not rel:
        log("Не вдалося отримати реліз прошивки з GitHub.", "ERROR")
        return False

    bin_file = get_asset_binary(base_target, rel, merged=merged)
    if not bin_file:
        return False

    repo_ver = extract_bin_version(bin_file)

    cur_ver = DETECTED_VERSIONS.get(device_key)
    if not cur_ver and port:
        log(f"Поточна версія {display_title} на порту {port}: невідома (або плата в Bootloader)")

    # Якщо плата в режимі Bootloader або без валідної прошивки — автоматично перемикаємось на merged.bin @ 0x0 для повного відновлення
    if not cur_ver or "BOOTLOADER" in str(cur_ver) or merged:
        merged = True
        log(f"⚡ Плата {display_title} у Bootloader або відновленні: використовуємо повний образ merged.bin @ 0x0 (з відновленням завантажувача та OTA-секторів)", "EVENT")
        bin_file = get_asset_binary(base_target, rel, merged=True)
        if not bin_file:
            return False
        repo_ver = extract_bin_version(bin_file)

    log(f"Версії для {display_title}: на платі = '{cur_ver or 'невідомо'}', у репозиторії = '{repo_ver or 'невідомо'}'")

    if cur_ver and repo_ver:
        cur_num = extract_build_number(cur_ver)
        repo_num = extract_build_number(repo_ver)
        is_same = (cur_ver == repo_ver) or (cur_num is not None and repo_num is not None and cur_num == repo_num)
        if is_same and not force:
            log(f"⚡ Плата {display_title} вже має актуальну версію ({cur_ver})!", "INFO")
            log(f"   Прошивку пропущено! Для примусової: !flash force", "WARN")
            hw_ver = get_hw_version_for_target(base_target)
            mac = DETECTED_MACS.get(device_key, "UNKNOWN")
            record_flash_event(base_target, expected_chip, port, mac, hw_ver, cur_ver, "SKIPPED_ALREADY_LATEST")
            return True
        elif is_same and force:
            log(f"Примусова повторна прошивка {display_title} (--force): {cur_ver} == {repo_ver}", "EVENT")

    # Прошиваємо чіп (MAC-адреса витягнеться автоматично з виводу write_flash)
    hw_ver = get_hw_version_for_target(base_target)
    log(f"Параметри {display_title}: порт={port}, chip={expected_chip}, HW={hw_ver}")

    fw_to_log = repo_ver or cur_ver or "unknown"
    ok, mac = flash_device(port, expected_chip, bin_file, merged=merged, baud=baud)
    if mac and mac != "UNKNOWN":
        DETECTED_MACS[device_key] = mac
    else:
        mac = DETECTED_MACS.get(device_key, "UNKNOWN")
    record_flash_event(base_target, expected_chip, port, mac, hw_ver, fw_to_log, "SUCCESS" if ok else "FAILED")
    if ok and repo_ver:
        DETECTED_VERSIONS[device_key] = repo_ver
        DETECTED_VERSIONS[base_target] = repo_ver
    return ok


def flash_target(target, port=None, merged=False, tag="latest", baud=460800, force=False):
    """
    Автоматичний пошук пристрою/пристроїв, завантаження та прошивка обраного таргету.
    Підтримує масову прошивку всіх підключених плат при target='all', 'display' або 'lower'.
    """
    target = target.lower()
    if target not in ("all", "lower", "display") and not target.startswith("display_") and not target.startswith("lower_"):
        log(f"Невідомий таргет: {target}. Допустимі: lower, display, all (або display_1, display_2)", "ERROR")
        return False

    devs = discover_all_devices(reset_on_connect=False, allow_chip_probe=True)

    if port and port != "auto":
        base_t = "display" if "disp" in target else "lower"
        return flash_single_device(base_t, port, dev_name=target, merged=merged, tag=tag, baud=baud, force=force)

    if target == "all":
        lowers = [d for d in devs if d["target"] == "lower"]
        displays = [d for d in devs if d["target"] == "display"]
        if not lowers and not displays:
            mapping = get_cached_ports()
            cur_ports = find_serial_ports()
            if "lower" in mapping and mapping["lower"] in cur_ports:
                lowers = [{"name": "lower", "target": "lower", "port": mapping["lower"]}]
            if "display" in mapping and mapping["display"] in cur_ports:
                displays = [{"name": "display", "target": "display", "port": mapping["display"]}]

        all_ok = True
        for d in lowers:
            log(f"=== Прошивка {d['name'].upper()} ({d['port']}) ===", "EVENT")
            if not flash_single_device(d["name"], d["port"], dev_name=d["name"], merged=merged, tag=tag, baud=baud, force=force):
                all_ok = False
        for d in displays:
            log(f"=== Прошивка {d['name'].upper()} ({d['port']}) ===", "EVENT")
            if not flash_single_device(d["name"], d["port"], dev_name=d["name"], merged=merged, tag=tag, baud=baud, force=force):
                all_ok = False
        return all_ok

    matching_devs = [d for d in devs if d["target"] == target or d["name"] == target]
    if not matching_devs:
        mapping = get_cached_ports()
        cur_ports = find_serial_ports()
        if target in mapping and mapping[target] in cur_ports:
            base_t = "display" if "disp" in target else "lower"
            matching_devs = [{"name": target, "target": base_t, "port": mapping[target]}]

    if not matching_devs:
        log(f"Не знайдено жодного пристрою для {target}!", "WARN")
        return False

    if len(matching_devs) > 1:
        log(f"⚡ Знайдено декілька плат {target.upper()} ({len(matching_devs)}): прошиваємо всі по черзі!", "EVENT")

    all_ok = True
    for d in matching_devs:
        log(f"=== Прошивка {d['name'].upper()} ({d['port']}) ===", "EVENT")
        if not flash_single_device(d["name"], d["port"], dev_name=d["name"], merged=merged, tag=tag, baud=baud, force=force):
            all_ok = False
    return all_ok


def launch_web_server_if_available(cfg, monitors_dict, send_cmd_fn, snap_fn, flash_fn, get_logs_fn=None):
    if not start_dev_web_server:
        return
    web_port = cfg.get("web_port", 8765)

    def get_web_status():
        if GLOBAL_FLASHING_LOCK.locked():
            return {
                "status": "flashing",
                "flashing": True,
                "devices": [
                    {
                        "name": d["name"],
                        "target": d["target"],
                        "port": d["port"],
                        "chip": d.get("chip", ""),
                        "online": False
                    } for d in ALL_DEVICES
                ]
            }
        devs = discover_all_devices(reset_on_connect=False, active_monitors=monitors_dict)
        return {
            "status": "ok",
            "flashing": False,
            "devices": [
                {
                    "name": d["name"],
                    "target": d["target"],
                    "port": d["port"],
                    "chip": d.get("chip", ""),
                    "online": (d["name"] in monitors_dict and monitors_dict[d["name"]].running) or (d["target"] in monitors_dict and monitors_dict[d["target"]].running)
                } for d in devs
            ]
        }

    try:
        start_dev_web_server(port=web_port, context_callbacks={
            "get_status_cb": get_web_status,
            "send_cmd_cb": send_cmd_fn,
            "snap_cb": snap_fn,
            "flash_cb": flash_fn,
            "get_logs_cb": get_logs_fn or (lambda t: []),
        })
        log(f"🌐 Dev Web Dashboard: http://0.0.0.0:{web_port}/ (на ноутбуці: http://192.168.50.185:{web_port}/)", "EVENT")
    except Exception as e:
        log(f"⚠️ Не вдалося запустити Web API на порту {web_port}: {e}", "WARN")

class SerialMonitor:
    """Потоковий монітор послідовного порту з паралельним записом у лог-файл."""
    def __init__(self, target, port, baud=115200, show_prefix=True, line_callback=None, reset_on_connect=False):
        self.target = target
        self.port = port
        self.baud = baud
        self.show_prefix = show_prefix
        self.line_callback = line_callback
        self.reset_on_connect = reset_on_connect
        self.ser = None
        self.running = False
        self.thread = None
        self.serial_log_path = SCRIPT_DIR / f"serial_{target}.log"

    def start(self):
        if not HAVE_PYSERIAL:
            log("pyserial не встановлено — моніторинг консолі недоступний.", "WARN")
            return False
        try:
            self.ser = serial.Serial()
            self.ser.port = self.port
            self.ser.baudrate = self.baud
            self.ser.timeout = 0.1
            self.ser.write_timeout = 0.5
            safe_open_serial(self.ser, reset_on_connect=self.reset_on_connect)
            self.running = True
            self.thread = threading.Thread(target=self._reader_loop, daemon=True)
            self.thread.start()
            time.sleep(0.20)
            self.send_line("probe")
            rst_note = " (без ребуту)" if not self.reset_on_connect else " (з ребутом)"
            conn_msg = f"Підключено {self.port} ({self.baud} бод){rst_note}"
            if self.line_callback:
                self.line_callback(self.target, get_log_timestamp(), conn_msg)
            log(f"Підключено серійну консоль [{self.target.upper()}] на {self.port} ({self.baud} бод){rst_note} -> лог: {self.serial_log_path.name}", "EVENT")
            return True
        except Exception as e:
            if self.line_callback:
                self.line_callback(self.target, get_log_timestamp(), f"⚠️ Помилка відкриття порту {self.port}: {e}")
            log(f"Не вдалося відкрити консоль {self.port} для {self.target}: {e}", "WARN")
            return False

    def stop(self):
        self.running = False
        if self.thread and self.thread.is_alive():
            self.thread.join(timeout=1.0)
        if self.ser:
            try:
                if sys.platform.startswith("linux") and self.ser.is_open:
                    import termios
                    attrs = termios.tcgetattr(self.ser.fileno())
                    attrs[2] &= ~termios.HUPCL
                    termios.tcsetattr(self.ser.fileno(), termios.TCSANOW, attrs)
            except Exception:
                pass
            try:
                self.ser.close()
            except Exception:
                pass
            self.ser = None

    def send_line(self, cmd_str):
        if self.ser and self.ser.is_open:
            try:
                self.ser.write((cmd_str + "\r\n").encode("utf-8"))
                self.ser.flush()
                t = get_log_timestamp()
                with open(self.serial_log_path, "a", encoding="utf-8") as f:
                    f.write(f"[{t}] [TX] {cmd_str}\n")
                return True
            except Exception as e:
                log(f"Помилка відправки команди на {self.port}: {e}", "ERROR")
        return False

    def _reader_loop(self):
        prefix = f"\033[1;34m[{self.target.upper()}]\033[0m " if (self.show_prefix and sys.stdout.isatty()) else (f"[{self.target.upper()}] " if self.show_prefix else "")
        buf = ""
        while self.running and self.ser:
            try:
                data = self.ser.read(256)
                if data:
                    if b"\x1b[5n" in data:
                        try:
                            self.ser.write(b"\x1b[0n")
                            self.ser.flush()
                        except Exception:
                            pass
                    if b"\x1b[6n" in data:
                        try:
                            self.ser.write(b"\x1b[24;80R")
                            self.ser.flush()
                        except Exception:
                            pass
                    text = data.decode("utf-8", errors="replace")
                    if "\x1b[5n" in text:
                        text = text.replace("\x1b[5n", "")
                    if "\x1b[6n" in text:
                        text = text.replace("\x1b[6n", "")
                    if "\x1b[0n" in text:
                        text = text.replace("\x1b[0n", "")
                    buf += text
                    while "\n" in buf:
                        line, buf = buf.split("\n", 1)
                        line_clean = line.rstrip("\r")
                        t = get_log_timestamp()
                        parsed_tgt, parsed_ver = parse_version_from_line(line_clean)
                        if parsed_tgt:
                            base_target = "display" if "disp" in self.target.lower() else ("lower" if "lower" in self.target.lower() else self.target)
                            if parsed_tgt != base_target:
                                global TARGET_MISMATCH_PORTS
                                TARGET_MISMATCH_PORTS = True
                        if parsed_ver:
                            DETECTED_VERSIONS[self.target] = parsed_ver
                            base_t = "display" if "disp" in self.target.lower() else ("lower" if "lower" in self.target.lower() else self.target)
                            DETECTED_VERSIONS[base_t] = parsed_ver

                        # Приглушуємо службовий рядок автопробінгу (probe, ebike> probe)
                        stripped = line_clean.strip()
                        if stripped in ("probe", "ebike> probe", "display> probe") or stripped.startswith("ebike> probe"):
                            continue

                        if self.line_callback:
                            try:
                                self.line_callback(self.target, t, line_clean)
                            except Exception:
                                pass
                        else:
                            sys.stdout.write(f"{prefix}{line_clean}\n")
                            sys.stdout.flush()
                        try:
                            with open(self.serial_log_path, "a", encoding="utf-8") as f:
                                f.write(f"[{t}] {line_clean}\n")
                            if LOG_FILE:
                                with open(LOG_FILE, "a", encoding="utf-8") as lf:
                                    lf.write(f"[{t}] [SERIAL:{self.target.upper()}] {line_clean}\n")
                        except Exception:
                            pass
            except Exception:
                if self.running:
                    log(f"Втрачено з'єднання з портом {self.port} ({self.target})", "WARN")
                self.running = False
                break

def interactive_loop(target, interval=20, merged=False, baud=460800, auto_flash=False, reset_on_connect=None):
    """
    Інтерактивний режим:
      - Живий вивід логів з плати (ESP32-S3 / ESP32-C6) у термінал та у файли tools/serial_<target>.log і tools/flash_bike.log
      - Відправка інтерактивних CLI-команд прямо з клавіатури (help, status, mode, light, vesc тощо)
      - За замовчуванням АВТОПРОШИВКА ВИМКНЕНА (безпечний режим).
      - За замовчуванням АВТОРЕСЕТ ПРИ ПІДКЛЮЧЕННІ ВИМКНЕНО (м'яке підключення без ребуту плат).
      - Якщо запущено з --auto-flash, фоново перевіряє нові білди.
      - Хоткей Ctrl+Z миттєво вимикає/перемикає автопрошивку (навіть під час зворотного відліку перед прошивкою).
    """
    running = True
    cfg = load_flasher_config()
    auto_mode = auto_flash if auto_flash else cfg.get("auto_flash", False)
    cancel_countdown = False
    in_countdown = False
    monitors = {}
    flashing_lock = GLOBAL_FLASHING_LOCK
    last_release_tag = None

    if reset_on_connect is None:
        reset_on_connect = cfg.get("reset_on_connect", False)

    def print_mode_banner():
        mode_str = (
            "\033[1;31m⚠️  УВІМКНЕНО (РИЗИКОВИЙ РЕЖИМ)\033[0m"
            if auto_mode else
            "\033[1;32m🛡️  ВИМКНЕНО (БЕЗПЕЧНИЙ РЕЖИМ — тільки лог і консоль)\033[0m"
        )
        rst_str = (
            "\033[1;31mУВІМКНЕНО ⚡ (перезавантаження при відкритті)\033[0m"
            if reset_on_connect else
            "\033[1;32mВИМКНЕНО 🛡️ (м'яке підключення без ребуту)\033[0m"
        )
        log("==================================================================", "EVENT")
        log(f" Інтерактивний режим ebiketerm | Таргет: {target} | Лог: {LOG_FILE.name}", "EVENT")
        log(f" Автопрошивка: {mode_str}", "EVENT")
        log(f" Авторесет при підключенні: {rst_str}", "EVENT")
        log(" Хоткей Ctrl+Z : МИТТЄВО зупинити / увімкнути авторежим", "EVENT")
        log(" Команди плати : help, status, mode 0..5, light low|high|off, vesc info, bind...", "EVENT")
        log(" Команди скрипта: !flash, !auto, !stop, !reset [on|off], !probe, !quit", "EVENT")
        log(" Для виходу натисніть Ctrl+C", "EVENT")
        log("==================================================================", "EVENT")

    # Хоткей Ctrl+Z (SIGTSTP на Linux/macOS) — миттєва зупинка/перемикання авторежиму без потреби тиснути Enter
    def hotkey_toggle_auto(sig, frame):
        nonlocal auto_mode, cancel_countdown
        print()
        if in_countdown or auto_mode:
            auto_mode = False
            cancel_countdown = True
            log("🛑 [ХОТКЕЙ Ctrl+Z] АВТОПРОШИВКУ МИТТЄВО ЗУПИНЕНО! Перехід у безпечний режим.", "WARN")
        else:
            auto_mode = True
            log("⚠️ [ХОТКЕЙ Ctrl+Z] АВТОПРОШИВКУ УВІМКНЕНО (перевірка кожні " + f"{interval} с). Натисніть Ctrl+Z щоб вимкнути.", "EVENT")

    if hasattr(signal, "SIGTSTP"):
        signal.signal(signal.SIGTSTP, hotkey_toggle_auto)

    print_mode_banner()

    # Ініціалізуємо поточний реліз, щоб відстежувати лише новіші білди
    rel = fetch_latest_release("latest")
    if rel:
        last_release_tag = f"{rel.get('tag_name', '')}_{rel.get('published_at', '')}"
        log(f"Поточний білд у репозиторії: {rel.get('tag_name', 'unknown')} ({rel.get('published_at', '')})")

    targets_list = ["lower", "display"] if target == "all" else [target]

    def connect_monitors():
        devs = discover_all_devices(reset_on_connect=reset_on_connect, active_monitors=monitors)
        if not devs:
            mapping = discover_target_ports(reset_on_connect=reset_on_connect)
            for t in targets_list:
                if t in mapping:
                    p = mapping[t]
                    if t not in monitors or not monitors[t].running or monitors[t].port != p:
                        if t in monitors:
                            monitors[t].stop()
                        mon = SerialMonitor(t, p, baud=115200, show_prefix=(len(targets_list) > 1), reset_on_connect=reset_on_connect)
                        if mon.start():
                            monitors[t] = mon
            return

        active_dev_names = {d["name"] for d in devs}
        for name in list(monitors.keys()):
            if name not in active_dev_names and not monitors[name].running:
                monitors[name].stop()
                del monitors[name]

        for d in devs:
            name = d["name"]
            p = d["port"]
            if "BOOTLOADER" in str(d.get("ver", "")):
                continue
            if name not in monitors or not monitors[name].running or monitors[name].port != p:
                if name in monitors:
                    monitors[name].stop()
                mon = SerialMonitor(name, p, baud=115200, show_prefix=(len(devs) > 1), reset_on_connect=reset_on_connect)
                if mon.start():
                    monitors[name] = mon

    def stop_all_monitors():
        for t, mon in list(monitors.items()):
            mon.stop()
        monitors.clear()

    def do_flash_all(tag_to_flash="latest", force=False):
        with flashing_lock:
            log("Зупинка серійного монітора для прошивки...", "EVENT")
            stop_all_monitors()
            time.sleep(0.3)
            ok = False
            for t in targets_list:
                log(f"=== Прошивка {t.upper()} ({TARGET_CHIPS[t]}) ===", "EVENT")
                if flash_target(t, merged=merged, tag=tag_to_flash, baud=baud, force=force):
                    ok = True
            time.sleep(0.5)
            connect_monitors()
            return ok

    connect_monitors()

    launch_web_server_if_available(
        cfg,
        monitors_dict=monitors,
        send_cmd_fn=lambda tgt, c: (monitors[tgt].send_line(c) if (tgt in monitors and monitors[tgt].running) else False),
        snap_fn=lambda tgt: None,
        flash_fn=lambda tgt: do_flash_all("latest"),
        get_logs_fn=lambda tgt: []
    )

    # Фоновий потік перевірки гарячого підключення USB та (опціонально) автопрошивки
    def background_watcher():
        nonlocal last_release_tag, running, auto_mode, cancel_countdown, in_countdown
        last_check = time.time()
        last_git_check = 0
        last_hotplug_check = 0
        last_known_ports = set(find_serial_ports())
        while running:
            time.sleep(0.5)
            if not running:
                break

            now = time.time()

            # 1. Швидкий USB hotplug check кожні 1.5 с
            if (now - last_hotplug_check >= 1.5) and not flashing_lock.locked():
                last_hotplug_check = now
                current_ports = find_serial_ports()
                ports_changed = (set(current_ports) != last_known_ports)
                global TARGET_MISMATCH_PORTS
                if ports_changed or TARGET_MISMATCH_PORTS:
                    TARGET_MISMATCH_PORTS = False
                    last_known_ports = set(current_ports)
                    with flashing_lock:
                        connect_monitors()

            # 2. Перевірка оновлень скрипта з origin/main кожні 25 с
            if (now - last_git_check >= 25) and not flashing_lock.locked():
                last_git_check = now
                try:
                    rem_c = check_remote_git_commit()
                    if rem_c:
                        global SCRIPT_REMOTE_COMMIT, SCRIPT_UPDATE_AVAILABLE
                        SCRIPT_REMOTE_COMMIT = rem_c
                        was_available = SCRIPT_UPDATE_AVAILABLE
                        SCRIPT_UPDATE_AVAILABLE = (SCRIPT_COMMIT != "unknown" and rem_c != SCRIPT_COMMIT)
                        if SCRIPT_UPDATE_AVAILABLE and not was_available:
                            log(f"🔔 Доступний новий комміт скрипта: {rem_c} (поточний: {SCRIPT_COMMIT})! Введіть !update для оновлення.", "EVENT")
                except Exception:
                    pass

            # 3. Перевіряємо нові білди ТІЛЬКИ якщо auto_mode увімкнено
            if auto_mode and (now - last_check >= interval) and not flashing_lock.locked():
                last_check = now
                try:
                    new_rel = fetch_latest_release("latest")
                    if new_rel and auto_mode:
                        tid = f"{new_rel.get('tag_name', '')}_{new_rel.get('published_at', '')}"
                        if tid != last_release_tag:
                            log(f"🚀 Виявлено новий білд у GitHub: {new_rel.get('tag_name')} ({new_rel.get('published_at')})!", "EVENT")
                            log("⚠️ Автопрошивка почнеться через 5 секунд! Натисніть Ctrl+Z або введіть !stop щоб СКАСУВАТИ!", "WARN")
                            cancel_countdown = False
                            in_countdown = True
                            for sec in range(5, 0, -1):
                                if not running or not auto_mode or cancel_countdown:
                                    break
                                time.sleep(1.0)
                            in_countdown = False

                            if not running or not auto_mode or cancel_countdown:
                                log("🛑 Автопрошивку скасовано користувачем.", "WARN")
                                last_release_tag = tid  # Запам'ятовуємо, щоб не спамити
                            else:
                                if do_flash_all("latest"):
                                    last_release_tag = tid
                except Exception as e:
                    log(f"Помилка перевірки оновлень: {e}", "WARN")

    watcher_thread = threading.Thread(target=background_watcher, daemon=True)
    watcher_thread.start()

    try:
        while running:
            try:
                line = input()
            except EOFError:
                while running:
                    time.sleep(1.0)
                break

            cmd = line.strip()
            if not cmd:
                if "lower" in monitors and monitors["lower"].running:
                    monitors["lower"].send_line("")
                continue

            if cmd in ("!quit", "!exit", "exit", "quit"):
                log("Завершення роботи за командою користувача...")
                running = False
                break
            elif cmd in ("!update", "!pull", "!selfupdate", "!upgrade"):
                log("🔄 Оновлення скрипта через git pull origin main...", "EVENT")
                with flashing_lock:
                    stop_all_monitors()
                    ok, output, new_c = run_git_self_update()
                    if output:
                        print(output)
                    if ok:
                        log(f"✅ Оновлення успішне! Новий комміт: {new_c}. Перезапуск...", "INFO")
                        time.sleep(1.0)
                        os.execv(sys.executable, [sys.executable] + sys.argv)
                    else:
                        log("❌ Помилка під час git pull", "ERROR")
                        connect_monitors()
            elif cmd in ("!help", "!?"):
                print("📖 --- ДОВІДКА КОМАНД EBIKETERM INTERACTIVE ---")
                print("  !auto          - Увімк/вимк автоматичну перевірку та прошивку нових релізів")
                print("  !flash         - Ручна прошивка плат останнім релізом")
                print("  !update        - Миттєве оновлення скрипта з origin/main")
                print("  !reset [on|off]- М'яке підключення або авторесет плат по DTR")
                print("  !probe         - Пересканувати USB COM-порти")
                print("  Ctrl+Z         - Миттєва пауза/старт автопрошивки")
                print("-------------------------------------------------")
            elif cmd == "!stop":
                auto_mode = False
                cancel_countdown = True
                log("🛑 Автопрошивку ВИМКНЕНО. Працюємо в безпечному режимі (тільки лог та консоль).", "WARN")
            elif cmd == "!auto":
                auto_mode = not auto_mode
                cancel_countdown = not auto_mode
                if auto_mode:
                    log(f"⚠️ Автопрошивку УВІМКНЕНО (перевірка кожні {interval} с). Натисніть Ctrl+Z або !stop для зупинки.", "EVENT")
                else:
                    log("🛑 Автопрошивку ВИМКНЕНО (безпечний режим).", "WARN")
            elif cmd.startswith("!flash"):
                force_it = ("force" in cmd)
                do_flash_all("latest", force=force_it)
            elif cmd.startswith("!reset") or cmd.startswith("!rst"):
                parts = cmd.split()
                if len(parts) > 1:
                    arg_val = parts[1].lower()
                    if arg_val in ("on", "1", "true", "yes", "вкл"):
                        reset_on_connect = True
                    elif arg_val in ("off", "0", "false", "no", "вимк"):
                        reset_on_connect = False
                else:
                    reset_on_connect = not reset_on_connect
                cfg["reset_on_connect"] = reset_on_connect
                save_flasher_config(cfg)
                log("⚡ Авторесет при підключенні: УВІМКНЕНО" if reset_on_connect else "🛡️ Авторесет при підключенні: ВИМКНЕНО (м'яке підключення без ребуту плат)", "INFO")
            elif cmd == "!probe":
                with flashing_lock:
                    stop_all_monitors()
                    ports = find_serial_ports()
                    log(f"Виявлені порти: {ports}")
                    for p in ports:
                        c = probe_chip_type(p)
                        log(f"  {p} -> {c if c else 'Невідомо'}")
                    connect_monitors()
            else:
                sent = False
                if "lower" in monitors and monitors["lower"].running:
                    sent = monitors["lower"].send_line(cmd)
                elif monitors:
                    first_mon = next(iter(monitors.values()))
                    if first_mon.running:
                        sent = first_mon.send_line(cmd)
                if not sent:
                    log("Немає активного з'єднання з платою. Перевірте USB або введіть !probe", "WARN")
    except KeyboardInterrupt:
        print()
        log("Отримано Ctrl+C. Закриття портів та збереження логу...", "EVENT")
    finally:
        running = False
        stop_all_monitors()
        log(f"Роботу завершено. Лог збережено у {LOG_FILE}", "INFO")

def curses_split_loop(target="all", interval=20, merged=False, baud=460800, auto_flash=False, reset_on_connect=None):
    """
    Розділений 2-віконний TUI інтерфейс (curses):
      - Верхнє вікно: LOWER (ESP32-S3)
      - Нижнє вікно: DISPLAY (ESP32-C6)
      - Рядок статусу: стан автопрошивки, активний таргет, авторесет, порти
      - Рядок вводу CLI: надсилання команд на обрану плату (Tab перемикає)
      - Хоткей Ctrl+Z: миттєва зупинка / увімкнення автопрошивки
      - Хоткей Ctrl+R: перемикання авторесета при підключенні (ВКЛ / ВИМК)
      - PgUp / PgDn / Up / Down: прокрутка логу обраного вікна
    """
    if not HAVE_CURSES:
        log("Модуль curses недоступний на цій платформі. Запуск звичайного інтерактивного режиму...", "WARN")
        return interactive_loop(target, interval=interval, merged=merged, baud=baud, auto_flash=auto_flash, reset_on_connect=reset_on_connect)

    log_deques = collections.defaultdict(lambda: collections.deque(maxlen=1500))
    scroll_offsets = collections.defaultdict(int)
    offline_tracker = collections.defaultdict(lambda: {"offline_since": None, "last_seen_time": time.time()})
    active_pane = "lower"
    last_active_lower = "lower"
    last_active_disp = "display"
    cfg = load_flasher_config()
    auto_mode = auto_flash if auto_flash else cfg.get("auto_flash", False)
    in_countdown = False
    cancel_countdown = False
    countdown_val = 0
    running = True
    input_buffer = ""
    monitors = {}
    flashing_lock = GLOBAL_FLASHING_LOCK
    last_release_tag = None
    pending_flash = None
    screenshot_ready_event = threading.Event()
    latest_saved_screenshot_path = None

    if reset_on_connect is None:
        reset_on_connect = cfg.get("reset_on_connect", False)
    auto_script = cfg.get("auto_update_script", False)

    targets_list = ["lower", "display"] if target == "all" else [target]

    screenshot_capture_state = {
        "active": False,
        "target": None,
        "width": 172,
        "height": 320,
        "bands": [],
        "cur_band_coords": None,
        "cur_band_b64": []
    }

    def line_cb(tgt, t, line_str):
        nonlocal latest_saved_screenshot_path
        if "---BEGIN SCREENSHOT" in line_str:
            screenshot_capture_state["active"] = True
            screenshot_capture_state["target"] = tgt
            screenshot_capture_state["bands"] = []
            screenshot_capture_state["cur_band_coords"] = None
            screenshot_capture_state["cur_band_b64"] = []
            for part in line_str.split():
                if part.startswith("W:"):
                    try: screenshot_capture_state["width"] = int(part.split(":")[1])
                    except Exception: pass
                elif part.startswith("H:"):
                    try: screenshot_capture_state["height"] = int(part.split(":")[1])
                    except Exception: pass
            log_deques[tgt].append((t, f"📸 Початок захоплення скріншота ({screenshot_capture_state['width']}x{screenshot_capture_state['height']})..."))
            return

        if screenshot_capture_state["active"] and screenshot_capture_state["target"] == tgt:
            if "---END SCREENSHOT---" in line_str:
                if screenshot_capture_state["cur_band_coords"] and screenshot_capture_state["cur_band_b64"]:
                    try:
                        raw = base64.b64decode("".join(screenshot_capture_state["cur_band_b64"]))
                        screenshot_capture_state["bands"].append((screenshot_capture_state["cur_band_coords"], raw))
                    except Exception:
                        pass
                screenshot_capture_state["active"] = False
                w = screenshot_capture_state["width"]
                h = screenshot_capture_state["height"]
                bands = screenshot_capture_state["bands"]
                if save_screenshot_image and bands:
                    saved = save_screenshot_image(w, h, bands, prefix=f"screenshot_{tgt}")
                    paths_str = ", ".join(p.name for p in saved)
                    log_deques[tgt].append((t, f"✅ Скріншот збережено: {paths_str} у screenshots/"))
                    if saved:
                        latest_saved_screenshot_path = saved[0]
                        if g_web_context:
                            g_web_context["latest_screenshot"] = str(saved[0])
                        screenshot_ready_event.set()
                else:
                    log_deques[tgt].append((t, "⚠️ Скріншот отримано, але зберегти не вдалося"))
                return
            elif line_str.startswith("BAND:"):
                if screenshot_capture_state["cur_band_coords"] and screenshot_capture_state["cur_band_b64"]:
                    try:
                        raw = base64.b64decode("".join(screenshot_capture_state["cur_band_b64"]))
                        screenshot_capture_state["bands"].append((screenshot_capture_state["cur_band_coords"], raw))
                    except Exception:
                        pass
                    screenshot_capture_state["cur_band_b64"].clear()
                try:
                    coords = [int(v) for v in line_str[5:].split(",")]
                    screenshot_capture_state["cur_band_coords"] = tuple(coords)
                except Exception:
                    pass
                return
            else:
                screenshot_capture_state["cur_band_b64"].append(line_str)
                return

        clean_str = re.sub(r'\x1b\[[0-9;]*[a-zA-Z]', '', line_str)
        log_deques[tgt].append((t, clean_str))
        info = offline_tracker[tgt]
        if info["offline_since"] is not None:
            dur = int(time.time() - info["offline_since"])
            if dur >= 60:
                start_str = time.strftime("%H:%M:%S", time.localtime(info["offline_since"]))
                now_str = time.strftime("%H:%M:%S", time.localtime())
                mins, secs = divmod(dur, 60)
                disc_record = f"⚠️ ТУТ БУЛО ВІДКЛЮЧЕННЯ (тривало {mins}хв {secs:02d}с, з {start_str} до {now_str})"
                log_deques[tgt].append((t, disc_record))
            info["offline_since"] = None
        info["last_seen_time"] = time.time()

    def connect_monitors():
        devs = discover_all_devices(reset_on_connect=reset_on_connect, active_monitors=monitors)
        if not devs:
            mapping = discover_target_ports(reset_on_connect=reset_on_connect)
            for t in targets_list:
                if t in mapping:
                    p = mapping[t]
                    if t not in monitors or not monitors[t].running or monitors[t].port != p:
                        if t in monitors:
                            monitors[t].stop()
                        mon = SerialMonitor(t, p, baud=115200, show_prefix=False, line_callback=line_cb, reset_on_connect=reset_on_connect)
                        if mon.start():
                            monitors[t] = mon
            return

        active_dev_names = {d["name"] for d in devs}
        for name in list(monitors.keys()):
            if name not in active_dev_names and not monitors[name].running:
                monitors[name].stop()
                del monitors[name]

        for d in devs:
            name = d["name"]
            p = d["port"]
            if "BOOTLOADER" in str(d.get("ver", "")):
                continue
            if name not in monitors or not monitors[name].running or monitors[name].port != p:
                if name in monitors:
                    monitors[name].stop()
                mon = SerialMonitor(name, p, baud=115200, show_prefix=False, line_callback=line_cb, reset_on_connect=reset_on_connect)
                if mon.start():
                    monitors[name] = mon

    def stop_all_monitors():
        for t, mon in list(monitors.items()):
            mon.stop()
        monitors.clear()

    def safe_addch(win, y, x, ch, attr=0):
        try:
            win.addch(y, x, ch, attr)
        except Exception:
            pass

    def safe_addstr(win, y, x, text, attr=0):
        try:
            win.addstr(y, x, text, attr)
        except Exception:
            pass

    global CURSES_ACTIVE
    CURSES_ACTIVE = True

    # Не блокуємо перший check: нехай перший прохід перевірить актуальність прошивок
    last_release_tag = None

    connect_monitors()

    # Запуск фонового веб-сервера для REST API та мобільного дашборду
    def web_send_cmd(target, cmd):
        nonlocal pending_flash, pending_update, auto_mode, cancel_countdown
        cmd_s = cmd.strip()
        # Перехоплюємо службові команди TUI/скрипта, надіслані через Web-інтерфейс
        if cmd_s.startswith("!flash"):
            if flashing_lock.locked():
                line_cb(target, get_log_timestamp(), "⚠️ Прошивка вже виконується! Зачекайте завершення.")
                return True
            force_it = ("force" in cmd_s)
            tgt_arg = None
            if "lower" in cmd_s: tgt_arg = "lower"
            elif "display" in cmd_s: tgt_arg = "display"
            pending_flash = ("latest", force_it, tgt_arg)
            line_cb(target, get_log_timestamp(), f"⚡ [Web API] Заплановано прошивку: {cmd_s}")
            return True
        elif cmd_s in ("!update", "!pull", "!selfupdate", "!upgrade"):
            pending_update = True
            line_cb(target, get_log_timestamp(), "🚀 [Web API] Запит на оновлення скрипта")
            return True
        elif cmd_s == "!auto":
            auto_mode = not auto_mode
            cancel_countdown = not auto_mode
            line_cb(target, get_log_timestamp(), f"🤖 [Web API] Автопрошивка: {'УВІМКНЕНО' if auto_mode else 'ВИМКНЕНО'}")
            return True
        elif cmd_s == "!stop":
            auto_mode = False
            cancel_countdown = True
            line_cb(target, get_log_timestamp(), "⏹️ [Web API] Автопрошивку зупинено")
            return True

        mon = monitors.get(target)
        if not mon or not mon.running:
            connect_monitors()
            mon = monitors.get(target)
        if not mon or not mon.running:
            for k, v in monitors.items():
                if target in k and v.running:
                    mon = v
                    target = k
                    break
        if mon and mon.running:
            mon.send_line(cmd)
            line_cb(target, get_log_timestamp(), f"[WEB-TX] {cmd}")
            return True
        return False

    def web_snap(target="display"):
        nonlocal latest_saved_screenshot_path
        screenshot_ready_event.clear()
        mon = monitors.get(target)
        if not mon or not mon.running:
            connect_monitors()
            mon = monitors.get(target)
        if not mon or not mon.running:
            for k, v in monitors.items():
                if target in k and v.running:
                    mon = v
                    target = k
                    break
        if not mon or not mon.running:
            return None
        line_cb(target, get_log_timestamp(), f"📸 [Web API] Запит на скріншот ({target})...")
        mon.send_line("screenshot")
        if screenshot_ready_event.wait(timeout=5.0):
            return latest_saved_screenshot_path
        return None

    def web_flash(target="all", force=False):
        nonlocal pending_flash
        if flashing_lock.locked():
            return False
        pending_flash = ("latest", force, target if target != "all" else None)
        return True

    def web_get_logs(target="display"):
        deq = log_deques.get(target)
        if not deq:
            for k in log_deques:
                if target in k:
                    deq = log_deques[k]
                    break
        if not deq:
            return []
        return [f"{t[-8:]} {txt}" for t, txt in list(deq)[-100:]]

    launch_web_server_if_available(
        cfg,
        monitors_dict=monitors,
        send_cmd_fn=web_send_cmd,
        snap_fn=web_snap,
        flash_fn=web_flash,
        get_logs_fn=web_get_logs
    )

    pending_update = False

    def perform_self_update_action():
        global CURSES_ACTIVE, SCRIPT_COMMIT
        with flashing_lock:
            stop_all_monitors()
            time.sleep(0.2)
            try:
                curses.def_prog_mode()
                curses.endwin()
            except Exception:
                pass
            CURSES_ACTIVE = False
            print("\n" + "=" * 60)
            print("  🔄 [EBIKETERM] ОНОВЛЕННЯ СКРИПТА ТА РЕПОЗИТОРІЮ")
            print("=" * 60)
            print(f"Поточний комміт: {SCRIPT_COMMIT}")
            print("Виконуємо оновлення з origin/main...")
            ok, output, new_c = run_git_self_update()
            if output:
                print(output)
            if ok:
                print(f"\n✅ Оновлення успішне! Новий комміт: {new_c}")
                print("🚀 Перезапуск скрипта...")
                time.sleep(1.0)
                os.execv(sys.executable, [sys.executable] + sys.argv)
            else:
                print("\n❌ Помилка під час оновлення!")
                print("Повернення до розділеного екрану через 3 секунди...")
                time.sleep(3.0)
                CURSES_ACTIVE = True
                connect_monitors()
                try:
                    curses.reset_prog_mode()
                except Exception:
                    pass

    def perform_flash_action(tag_to_flash="latest", force=False, tgt_choice=None):
        global CURSES_ACTIVE
        with flashing_lock:
            if tgt_choice and (tgt_choice in TARGET_CHIPS or tgt_choice.startswith("display") or tgt_choice.startswith("lower")):
                flash_list = [tgt_choice]
            else:
                active_targets = list(dict.fromkeys([d["target"] for d in ALL_DEVICES if d.get("target") in TARGET_CHIPS]))
                flash_list = active_targets if active_targets else targets_list
            stop_all_monitors()
            time.sleep(0.5)
            try:
                curses.def_prog_mode()
                curses.endwin()
            except Exception:
                pass
            CURSES_ACTIVE = False
            print("\n" + "=" * 60)
            print("  🚀 [EBIKETERM] ЗАПУСК ПРОШИВКИ ЧЕРЕЗ ESPTOOL")
            print("=" * 60)
            for t in flash_list:
                chip_name = TARGET_CHIPS.get(t) or TARGET_CHIPS.get("display" if "disp" in t else "lower", "ESP32")
                print(f"\n--- Прошивка {t.upper()} ({chip_name}) ---")
                flash_target(t, merged=merged, tag=tag_to_flash, baud=baud, force=force)
            time.sleep(0.8)
            print("\n✅ Завершено. Повернення до розділеного екрану...")
            time.sleep(1.2)
            CURSES_ACTIVE = True
            connect_monitors()
            try:
                curses.reset_prog_mode()
            except Exception:
                pass

    def background_watcher():
        nonlocal last_release_tag, running, auto_mode, cancel_countdown, in_countdown, countdown_val, pending_flash, pending_update
        last_check = 0  # Спрацьовує одразу при старті або увімкненні авторежиму
        last_git_check = 0
        last_hotplug_check = 0
        last_ver_poll = 0
        last_known_ports = set(find_serial_ports())
        while running:
            time.sleep(0.5)
            if not running:
                break

            now = time.time()

            # 1. Швидкий USB hotplug check кожні 1.5 с
            if (now - last_hotplug_check >= 1.5) and not flashing_lock.locked():
                last_hotplug_check = now
                current_ports = find_serial_ports()
                ports_changed = (set(current_ports) != last_known_ports)
                global TARGET_MISMATCH_PORTS
                if ports_changed or TARGET_MISMATCH_PORTS:
                    TARGET_MISMATCH_PORTS = False
                    last_known_ports = set(current_ports)
                    with flashing_lock:
                        connect_monitors()
                # Опитуємо версію рідко (кожні 8 с), якщо вона ще не визначена
                if (now - last_ver_poll >= 8.0):
                    last_ver_poll = now
                    for t, mon in list(monitors.items()):
                        if mon.running and t not in DETECTED_VERSIONS:
                            mon.send_line("version")

            # 2. Періодична перевірка оновлень самого скрипта (git) кожні 25 с
            if (now - last_git_check >= 25) and not flashing_lock.locked():
                last_git_check = now
                try:
                    rem_c = check_remote_git_commit()
                    if rem_c:
                        global SCRIPT_REMOTE_COMMIT, SCRIPT_UPDATE_AVAILABLE
                        SCRIPT_REMOTE_COMMIT = rem_c
                        was_available = SCRIPT_UPDATE_AVAILABLE
                        SCRIPT_UPDATE_AVAILABLE = (SCRIPT_COMMIT != "unknown" and rem_c != SCRIPT_COMMIT)
                        if SCRIPT_UPDATE_AVAILABLE and not was_available:
                            upd_msg = f"🔔 Вийшов новий комміт скрипта: {rem_c} (поточний: {SCRIPT_COMMIT})! Введіть !update або натисніть Ctrl+U."
                            line_cb("lower", get_log_timestamp(), upd_msg)
                            line_cb("display", get_log_timestamp(), upd_msg)
                        if auto_script and SCRIPT_UPDATE_AVAILABLE:
                            line_cb("lower", get_log_timestamp(), "🚀 Автооновлення скрипта активовано! Оновлюємо...")
                            pending_update = True
                except Exception:
                    pass

            # 3. Перевірка білдів прошивок (якщо увімкнено auto_mode)
            if auto_mode and (now - last_check >= interval) and not flashing_lock.locked():
                last_check = now
                try:
                    new_rel = fetch_latest_release("latest")
                    if new_rel and auto_mode:
                        tid = f"{new_rel.get('tag_name', '')}_{new_rel.get('published_at', '')}"
                        if tid != last_release_tag:
                            cancel_countdown = False
                            in_countdown = True
                            line_cb("lower", get_log_timestamp(), f"🔔 Виявлено нову прошивку: {tid}! Запуск автопрошивки через 5 с...")
                            line_cb("display", get_log_timestamp(), f"🔔 Виявлено нову прошивку: {tid}! Запуск автопрошивки через 5 с...")
                            for sec in range(5, 0, -1):
                                countdown_val = sec
                                if not running or not auto_mode or cancel_countdown:
                                    break
                                time.sleep(1.0)
                            in_countdown = False

                            if not running or not auto_mode or cancel_countdown:
                                last_release_tag = tid
                            else:
                                pending_flash = ("latest", False)
                                last_release_tag = tid
                except Exception:
                    pass

    watcher = threading.Thread(target=background_watcher, daemon=True)
    watcher.start()

    def curses_main(stdscr):
        nonlocal running, active_pane, auto_mode, cancel_countdown, input_buffer, pending_flash, reset_on_connect, pending_update, auto_script, last_release_tag, last_active_lower, last_active_disp
        curses.curs_set(1)
        stdscr.timeout(40)
        curses.cbreak()
        stdscr.keypad(True)

        if curses.has_colors():
            curses.start_color()
            curses.use_default_colors()
            try:
                curses.init_pair(1, curses.COLOR_CYAN, -1)
                curses.init_pair(2, curses.COLOR_GREEN, -1)
                curses.init_pair(3, curses.COLOR_YELLOW, -1)
                curses.init_pair(4, curses.COLOR_RED, -1)
                curses.init_pair(5, curses.COLOR_BLACK, curses.COLOR_CYAN)
                curses.init_pair(6, curses.COLOR_WHITE, curses.COLOR_RED)
                curses.init_pair(7, curses.COLOR_MAGENTA, -1)  # Рожевенький / Magenta
                curses.init_pair(8, curses.COLOR_BLUE, -1)     # Синіший відтінок для неактивного LOWER
            except Exception:
                pass

        def handle_cmd(cmd):
            nonlocal running, auto_mode, cancel_countdown, pending_update, reset_on_connect, pending_flash, auto_script, last_release_tag
            if not cmd or "[TX]" in cmd or "⚡ Підключено" in cmd or cmd.startswith("ebike> "):
                if not cmd and active_pane in monitors and monitors[active_pane].running:
                    monitors[active_pane].send_line("")
                return

            if cmd in ("!quit", "!exit", "exit", "quit"):
                running = False
            elif cmd in ("!update", "!pull", "!selfupdate", "!upgrade"):
                pending_update = True
            elif cmd == "!stop":
                auto_mode = False
                cancel_countdown = True
            elif cmd == "!auto":
                auto_mode = not auto_mode
                cancel_countdown = not auto_mode
                if auto_mode:
                    last_release_tag = None  # Скидаємо, щоб перевірити актуальність прошивок відразу ж
                cfg["auto_flash"] = auto_mode
                save_flasher_config(cfg)
                line_cb(active_pane, get_log_timestamp(), f"🤖 Автопрошивка плат: {'УВІМКНЕНО (перевірка кожні 15 с...)' if auto_mode else 'ВИМКНЕНО'}")
            elif cmd.startswith("!autoscript") or cmd.startswith("!autoupdate"):
                parts = cmd.split()
                if len(parts) > 1:
                    v = parts[1].lower() in ("on", "1", "true", "yes", "вкл")
                    auto_script = v
                else:
                    auto_script = not auto_script
                cfg["auto_update_script"] = auto_script
                save_flasher_config(cfg)
                line_cb(active_pane, get_log_timestamp(), f"🔄 Автооновлення скрипта (git pull): {'УВІМКНЕНО' if auto_script else 'ВИМКНЕНО'}")
                if auto_script and SCRIPT_UPDATE_AVAILABLE:
                    line_cb(active_pane, get_log_timestamp(), "🚀 Доступний новий комміт! Запуск оновлення скрипта...")
                    pending_update = True
            elif cmd.startswith("!reset") or cmd.startswith("!rst"):
                parts = cmd.split()
                if len(parts) > 1:
                    arg_val = parts[1].lower()
                    if arg_val in ("on", "1", "true", "yes", "вкл"):
                        reset_on_connect = True
                    elif arg_val in ("off", "0", "false", "no", "вимк"):
                        reset_on_connect = False
                else:
                    reset_on_connect = not reset_on_connect
                cfg["reset_on_connect"] = reset_on_connect
                save_flasher_config(cfg)
                msg = "⚡ Авторесет при підключенні: УВІМКНЕНО" if reset_on_connect else "🛡️ Авторесет при підключенні: ВИМКНЕНО (м'яке підключення без ребуту плат)"
                line_cb(active_pane, get_log_timestamp(), msg)
            elif cmd.startswith("!tz"):
                parts = cmd.split()
                if len(parts) > 1:
                    val_str = parts[1].lower()
                    if val_str in ("auto", "sys", "system"):
                        cfg.pop("tz_offset_hours", None)
                        msg = "🕒 Часовий пояс TUI: системний"
                    else:
                        try:
                            off_val = float(val_str.replace("+", ""))
                            cfg["tz_offset_hours"] = off_val
                            msg = f"🕒 Часовий пояс TUI встановлено: UTC{'+' if off_val >= 0 else ''}{off_val:g}"
                        except Exception:
                            msg = "❌ Формат: !tz +3 або !tz auto"
                    save_flasher_config(cfg)
                else:
                    cur_off = cfg.get("tz_offset_hours")
                    msg = f"🕒 Поточний часовий пояс TUI: {'системний/Київ' if cur_off is None else f'UTC{cur_off:+g}'}"
                line_cb(active_pane, get_log_timestamp(), msg)
            elif cmd.startswith("!flash"):
                if flashing_lock.locked():
                    line_cb(active_pane, get_log_timestamp(), "⚠️ Прошивка вже виконується! Зачекайте завершення.")
                    return
                force_it = ("force" in cmd)
                tgt_arg = None
                if "lower" in cmd:
                    tgt_arg = "lower"
                elif "display" in cmd:
                    tgt_arg = "display"
                pending_flash = ("latest", force_it, tgt_arg)
            elif cmd == "!clear":
                log_deques[active_pane].clear()
                scroll_offsets[active_pane] = 0
            elif cmd in ("!help", "!?"):
                h_lines = [
                    "📖 --- ДОВІДКА КОМАНД EBIKETERM TUI ---",
                    "  !auto          - Увімк/вимк автоматичну перевірку та прошивку нових релізів",
                    "  !autoscript    - Увімк/вимк автооновлення самого скрипта через git fetch/reset",
                    "  !flash [tgt]   - Ручна прошивка плат: !flash, !flash lower, !flash display",
                    "  !update        - Миттєве оновлення скрипта з origin/main",
                    "  !reset [on|off]- М'яке підключення або авторесет плат по DTR",
                    "  !tz [+3|auto]  - Налаштування відображення часового поясу в логах",
                    "  !clear         - Очистити історію логу активного вікна",
                    "  !snap          - Зняти скріншот екрана дисплея (зберігається в screenshots/)",
                    "  !probe         - Пересканувати USB COM-порти",
                    "  Tab            - Перемикання активного вікна введення (LOWER <-> DISPLAY)",
                    "  Ctrl+Z         - Миттєва пауза/старт автопрошивки",
                    "  Ctrl+U         - Оновити скрипт (git update)",
                    "  Команди LOWER: reverse on|off, stream on|off, light on|off, stats, version",
                    "  Команди DISP : mock on|off, mock sim 1, mock spd 35, mock bat 80, screenshot",
                    "------------------------------------------------"
                ]
                for hl in h_lines:
                    line_cb(active_pane, get_log_timestamp(), hl)
            elif cmd in ("!snap", "!screenshot", "snap", "screenshot") or cmd.startswith("!snap") or cmd.startswith("!screenshot"):
                tgt = "display" if ("display" in monitors and monitors["display"].running) else active_pane
                if tgt in monitors and monitors[tgt].running:
                    line_cb(tgt, get_log_timestamp(), "📸 Відправка команди 'screenshot' на дисплей...")
                    monitors[tgt].send_line("screenshot")
                else:
                    line_cb(active_pane, get_log_timestamp(), "❌ Дисплей не підключений до монітора")
            elif cmd == "!probe":
                with flashing_lock:
                    stop_all_monitors()
                    time.sleep(0.3)
                    connect_monitors()
            else:
                sent = False
                if active_pane in monitors and monitors[active_pane].running:
                    sent = monitors[active_pane].send_line(cmd)
                    line_cb(active_pane, get_log_timestamp(), f"[TX] {cmd}")
                if not sent:
                    line_cb(active_pane, get_log_timestamp(), f"❌ Помилка: плата {active_pane} не підключена")

        while running:
            # Якщо заплановано оновлення самого скрипта через git pull
            if pending_update:
                pending_update = False
                perform_self_update_action()
                try:
                    stdscr.clearok(True)
                    stdscr.clear()
                    stdscr.refresh()
                except Exception:
                    pass
                continue

            # Якщо заплановано прошивку, виконуємо її безпечно в головному потоці
            if pending_flash:
                flash_tag = pending_flash[0]
                flash_force = pending_flash[1]
                flash_tgt = pending_flash[2] if len(pending_flash) > 2 else None
                pending_flash = None
                perform_flash_action(flash_tag, force=flash_force, tgt_choice=flash_tgt)
                try:
                    stdscr.clearok(True)
                    stdscr.clear()
                    stdscr.refresh()
                except Exception:
                    pass
                continue

            max_y, max_x = stdscr.getmaxyx()
            if max_y < 10 or max_x < 30:
                stdscr.erase()
                safe_addstr(stdscr, 0, 0, "Збільшіть термінал!")
                try:
                    stdscr.refresh()
                except Exception:
                    pass
                time.sleep(0.1)
                continue

            status_y = max_y - 2
            input_y = max_y - 1
            h_usable = max_y - 2
            h_top = h_usable // 2
            h_bottom = h_usable - h_top
            w = max_x - 1

            stdscr.erase()

            # 1. Вікно 1 (Верхнє: LOWER або додатковий DISPLAY_2 якщо LOWER не підключено)
            has_lower = any(k.startswith("lower") and (m.running or k in monitors) for k, m in monitors.items())
            if not has_lower and "display_2" in monitors:
                active_top_key = "display_2"
                top_target = "display"
                top_chip = "ESP32-C6"
            else:
                active_top_key = active_pane if active_pane.startswith("lower") else last_active_lower
                top_target = "lower"
                top_chip = "ESP32-S3"

            is_top_active = (active_pane == active_top_key)
            top_mon = monitors.get(active_top_key)
            top_port = top_mon.port if (top_mon and top_mon.running) else "Не підключено"
            ver_top = DETECTED_VERSIONS.get(active_top_key, DETECTED_VERSIONS.get(top_target, "..."))
            hw_top = get_hw_version_for_target(top_target)
            mac_top = DETECTED_MACS.get(active_top_key, "")
            mac_str_l = f" | {mac_top}" if mac_top else ""
            top_title = f" [1] {active_top_key.upper()}: {top_chip} ({top_port}) [{ver_top} | HW:{hw_top}{mac_str_l}] "
            if is_top_active:
                top_title += " [АКТИВНИЙ | Tab: зміна] "

            BOX_H = "─"
            BOX_V = "│"
            BOX_TL = "┌"
            BOX_TR = "┐"
            BOX_BL = "└"
            BOX_BR = "┘"

            safe_addstr(stdscr, 0, 0, BOX_TL + (BOX_H * max(0, w - 2)) + BOX_TR)
            for y in range(1, h_top - 1):
                safe_addstr(stdscr, y, 0, BOX_V)
                safe_addstr(stdscr, y, w - 1, BOX_V)
            safe_addstr(stdscr, h_top - 1, 0, BOX_BL + (BOX_H * max(0, w - 2)) + BOX_BR)

            # TOP: вибраний -> рожевенький (pair 7, A_BOLD), невибраний -> ледь бірюзовий (pair 8, soft cyan)
            top_attr = (curses.color_pair(7) | curses.A_BOLD) if is_top_active else curses.color_pair(8)
            if len(top_title) < w - 2:
                safe_addstr(stdscr, 0, 2, top_title, top_attr)

            now_ts = time.time()
            for tgt in set(list(monitors.keys()) + ["lower", "display"]):
                is_running = (tgt in monitors and monitors[tgt].running)
                if not is_running:
                    if offline_tracker[tgt]["offline_since"] is None:
                        offline_tracker[tgt]["offline_since"] = now_ts

            is_top_offline = (offline_tracker[active_top_key]["offline_since"] is not None)
            top_offline_dur = int(now_ts - offline_tracker[active_top_key]["offline_since"]) if is_top_offline else 0
            show_top_disconnect = (is_top_offline and top_offline_dur >= 60)

            vis_top = max(1, (h_top - 3) if show_top_disconnect else (h_top - 2))
            l_items = list(log_deques[active_top_key])
            l_off = scroll_offsets[active_top_key]
            if l_off > 0 and len(l_items) > vis_top:
                l_slice = l_items[max(0, len(l_items) - vis_top - l_off) : len(l_items) - l_off]
            else:
                l_slice = l_items[-vis_top:]

            for idx, (t, txt) in enumerate(l_slice):
                row = 1 + idx
                line_str = f" {t[-8:]} {txt}"
                if len(line_str) > w - 2:
                    line_str = line_str[:w - 2]
                safe_addstr(stdscr, row, 1, line_str)

            if show_top_disconnect:
                start_t = time.strftime("%H:%M:%S", time.localtime(offline_tracker[active_top_key]["offline_since"]))
                mins, secs = divmod(top_offline_dur, 60)
                disc_line = f" {start_t} ⚠️ ТУТ БУЛО ВІДКЛЮЧЕННЯ (триває {mins}хв {secs:02d}с / початок {start_t})"
                if len(disc_line) > w - 2:
                    disc_line = disc_line[:w - 2]
                safe_addstr(stdscr, h_top - 2, 1, disc_line, curses.color_pair(4) | curses.A_BOLD)

            # 2. Вікно DISPLAY (Нижнє, підтримує display та display_2)
            active_disp_key = active_pane if (active_pane.startswith("display") and active_pane != active_top_key) else ("display" if "display" in monitors else last_active_disp)
            is_disp_active = (active_pane == active_disp_key)
            disp_mon = monitors.get(active_disp_key)
            disp_port = disp_mon.port if (disp_mon and disp_mon.running) else "Не підключено"
            ver_display = DETECTED_VERSIONS.get(active_disp_key, DETECTED_VERSIONS.get("display", "..."))
            hw_display = get_hw_version_for_target("display")
            mac_display = DETECTED_MACS.get(active_disp_key, "")
            mac_str_d = f" | {mac_display}" if mac_display else ""
            disp_title = f" [2] {active_disp_key.upper()}: ESP32-C6 ({disp_port}) [{ver_display} | HW:{hw_display}{mac_str_d}] "
            if is_disp_active:
                disp_title += " [АКТИВНИЙ | Tab: зміна] "

            safe_addstr(stdscr, h_top, 0, BOX_TL + (BOX_H * max(0, w - 2)) + BOX_TR)
            for y in range(h_top + 1, h_top + h_bottom - 1):
                safe_addstr(stdscr, y, 0, BOX_V)
                safe_addstr(stdscr, y, w - 1, BOX_V)
            safe_addstr(stdscr, h_top + h_bottom - 1, 0, BOX_BL + (BOX_H * max(0, w - 2)) + BOX_BR)

            disp_attr = curses.color_pair(2) | (curses.A_BOLD if is_disp_active else 0)
            if len(disp_title) < w - 2:
                safe_addstr(stdscr, h_top, 2, disp_title, disp_attr)

            is_disp_offline = (offline_tracker[active_disp_key]["offline_since"] is not None)
            disp_offline_dur = int(now_ts - offline_tracker[active_disp_key]["offline_since"]) if is_disp_offline else 0
            show_disp_disconnect = (is_disp_offline and disp_offline_dur >= 60)

            vis_disp = max(1, (h_bottom - 3) if show_disp_disconnect else (h_bottom - 2))
            d_items = list(log_deques[active_disp_key])
            d_off = scroll_offsets[active_disp_key]
            if d_off > 0 and len(d_items) > vis_disp:
                d_slice = d_items[max(0, len(d_items) - vis_disp - d_off) : len(d_items) - d_off]
            else:
                d_slice = d_items[-vis_disp:]

            for idx, (t, txt) in enumerate(d_slice):
                row = h_top + 1 + idx
                line_str = f" {t[-8:]} {txt}"
                if len(line_str) > w - 2:
                    line_str = line_str[:w - 2]
                safe_addstr(stdscr, row, 1, line_str)

            if show_disp_disconnect:
                start_t = time.strftime("%H:%M:%S", time.localtime(offline_tracker[active_disp_key]["offline_since"]))
                mins, secs = divmod(disp_offline_dur, 60)
                disc_line = f" {start_t} ⚠️ ТУТ БУЛО ВІДКЛЮЧЕННЯ (триває {mins}хв {secs:02d}с / початок {start_t})"
                if len(disc_line) > w - 2:
                    disc_line = disc_line[:w - 2]
                safe_addstr(stdscr, h_top + h_bottom - 2, 1, disc_line, curses.color_pair(4) | curses.A_BOLD)

            # 3. Рядок статусу
            if in_countdown:
                stat_str = f" [!] УВАГА: АВТОПРОШИВКА ЧЕРЕЗ {countdown_val} с! Натисніть Ctrl+Z або введіть !stop для СКАСУВАННЯ! "
                stat_attr = curses.color_pair(6) | curses.A_BOLD
            else:
                auto_str = "ON" if auto_mode else "OFF"
                auto_scr_str = "ON" if auto_script else "OFF"
                if SCRIPT_UPDATE_AVAILABLE:
                    script_info = f"Скрипт: {SCRIPT_COMMIT} (^ ОНОВИТИ:{SCRIPT_REMOTE_COMMIT} | !update)"
                    stat_attr = curses.color_pair(6) | curses.A_BOLD
                else:
                    script_info = f"Скрипт: {SCRIPT_COMMIT} (OK)"
                    stat_attr = curses.color_pair(5)

                stat_str = f" [{script_info}] Активна: {active_pane.upper()} | Авто-FW: {auto_str} | Авто-Скрипт: {auto_scr_str} | Tab: зміна | !auto | !autoscript | !flash "

            stat_line = stat_str.ljust(w)[:w]
            safe_addstr(stdscr, status_y, 0, stat_line, stat_attr)

            # 4. Рядок вводу команди
            prompt = f"[{active_pane.upper()}] > "
            safe_addstr(stdscr, input_y, 0, prompt, curses.A_BOLD)
            avail_space = w - len(prompt) - 2
            disp_input = input_buffer[-avail_space:] if len(input_buffer) > avail_space else input_buffer
            safe_addstr(stdscr, input_y, len(prompt), disp_input)
            try:
                stdscr.move(input_y, min(w - 1, len(prompt) + len(disp_input)))
            except Exception:
                pass

            try:
                stdscr.refresh()
            except Exception:
                pass

            try:
                ch = stdscr.get_wch()
            except curses.error:
                ch = None
            except Exception:
                ch = None

            if ch is None:
                continue

            if ch == curses.KEY_RESIZE:
                continue

            if isinstance(ch, str):
                if ch == '\t':  # Tab
                    active_panes_list = [k for k, m in monitors.items() if m.running]
                    if not active_panes_list:
                        active_panes_list = ["lower", "display"]
                    if active_pane in active_panes_list:
                        next_idx = (active_panes_list.index(active_pane) + 1) % len(active_panes_list)
                        active_pane = active_panes_list[next_idx]
                    else:
                        active_pane = active_panes_list[0]
                    if active_pane.startswith("lower"):
                        last_active_lower = active_pane
                    elif active_pane.startswith("display"):
                        last_active_disp = active_pane
                elif ch == '\x1a':  # Ctrl+Z
                    auto_mode = not auto_mode
                    cancel_countdown = not auto_mode
                elif ch == '\x15':  # Ctrl+U
                    pending_update = True
                elif ch == '\x12':  # Ctrl+R
                    reset_on_connect = not reset_on_connect
                    cfg["reset_on_connect"] = reset_on_connect
                    save_flasher_config(cfg)
                    msg = "⚡ Авторесет при підключенні: УВІМКНЕНО" if reset_on_connect else "🛡️ Авторесет при підключенні: ВИМКНЕНО (м'яке підключення без ребуту плат)"
                    line_cb(active_pane, get_log_timestamp(), msg)
                elif ch in ('\r', '\n'):  # Enter
                    cmd = input_buffer.strip()
                    input_buffer = ""
                    handle_cmd(cmd)
                elif ch in ('\b', '\x7f'):
                    if input_buffer:
                        input_buffer = input_buffer[:-1]
                elif ch == '\x03':  # Ctrl+C
                    running = False
                    break
                elif ch.isprintable():
                    input_buffer += ch
            elif isinstance(ch, int):
                if ch in (curses.KEY_UP, curses.KEY_PPAGE):
                    step = 5 if ch == curses.KEY_PPAGE else 1
                    scroll_offsets[active_pane] += step
                elif ch in (curses.KEY_DOWN, curses.KEY_NPAGE):
                    step = 5 if ch == curses.KEY_NPAGE else 1
                    scroll_offsets[active_pane] = max(0, scroll_offsets[active_pane] - step)
                elif ch == curses.KEY_END:
                    scroll_offsets[active_pane] = 0
                elif ch in (curses.KEY_BACKSPACE, 127, 8):
                    if input_buffer:
                        input_buffer = input_buffer[:-1]
                elif ch in (10, 13, curses.KEY_ENTER):
                    cmd = input_buffer.strip()
                    input_buffer = ""
                    handle_cmd(cmd)

    try:
        curses.wrapper(curses_main)
    except KeyboardInterrupt:
        pass
    finally:
        CURSES_ACTIVE = False
        running = False
        stop_all_monitors()
        log(f"Розділений екран закрито. Лог збережено у {LOG_FILE}", "INFO")

def daemon_loop(target, interval=60, merged=False, baud=460800):
    """Фоновий режим моніторингу релізів та автоматичної прошивки (без інтерактивної консолі)."""
    log(f"⚠️ Запуск демона АВТОПРОШИВКИ для '{target}' (перевірка кожні {interval} с, лог: {LOG_FILE})...", "EVENT")
    last_release_tag = None

    running = True
    def stop_signal(sig, frame):
        nonlocal running
        print()
        log("Отримано сигнал зупинки. Завершення роботи демона...", "EVENT")
        running = False

    signal.signal(signal.SIGINT, stop_signal)
    signal.signal(signal.SIGTERM, stop_signal)

    while running:
        try:
            rel = fetch_latest_release("latest")
            if rel:
                current_tag = rel.get("tag_name", "")
                pub_at = rel.get("published_at", "")
                tag_id = f"{current_tag}_{pub_at}"

                if tag_id != last_release_tag:
                    log(f"Виявлено новий білд релізу: {current_tag} ({pub_at})!", "EVENT")
                    success = False
                    if target == "all":
                        s1 = flash_target("lower", merged=merged, baud=baud)
                        s2 = flash_target("display", merged=merged, baud=baud)
                        success = s1 or s2
                    else:
                        success = flash_target(target, merged=merged, baud=baud)

                    if success:
                        last_release_tag = tag_id
                        log("Автопрошивку завершено. Очікування наступних білдів...", "EVENT")
        except Exception as e:
            log(f"Помилка у циклі демона: {e}", "ERROR")

        for _ in range(interval):
            if not running:
                break
            time.sleep(1)

def main():
    global LOG_FILE
    parser = argparse.ArgumentParser(description="ebiketerm GitHub Firmware Flasher & Interactive Console")
    parser.add_argument("-t", "--target", choices=["lower", "display", "all"], default="all",
                        help="Таргет: lower (S3), display (C6), all (за замовчуванням: all)")
    parser.add_argument("-p", "--port", default="auto",
                        help="Послідовний порт (/dev/ttyACM0, COM13 тощо) або 'auto' для автодетекту")
    parser.add_argument("-b", "--baud", type=int, default=460800,
                        help="Швидкість прошивки (дефолт: 460800)")
    parser.add_argument("--app-only", action="store_true", default=True,
                        help="Прошивати лише app-секцію за адресою 0x20000 (зберігає NVS та всі налаштування, увімкнено за замовчуванням)")
    parser.add_argument("--merged", action="store_true", default=False,
                        help="Прошивати повний образ з адреси 0x0 (УВАГА: перетирає NVS/налаштування)")
    parser.add_argument("--tag", default="latest",
                        help="Тег релізу для завантаження (дефолт: 'latest')")
    parser.add_argument("-s", "--split", action="store_true",
                        help="Розділений 2-віконний екран (TUI/curses) для одночасного моніторингу LOWER та DISPLAY")
    parser.add_argument("-i", "--interactive", action="store_true",
                        help="Інтерактивний режим: живий лог з плат + CLI консоль (БЕЗ автопрошивки за замовчуванням)")
    parser.add_argument("-f", "--flash", action="store_true",
                        help="Одноразово прошити обраний таргет і вийти (або прошити перед входом в -i)")
    parser.add_argument("--force", action="store_true",
                        help="Примусово прошити, навіть якщо версія на платі збігається з версією в репозиторії")
    parser.add_argument("--auto-flash", action="store_true",
                        help="⚠️ РИЗИКОВИЙ РЕЖИМ: автоматично прошивати плати при появі нового білду в GitHub (зупинка хоткеєм Ctrl+Z)")
    parser.add_argument("-d", "--daemon", action="store_true",
                        help="Запустити у фоновому режимі демона автопрошивки (без консолі)")
    parser.add_argument("--interval", type=int, default=20,
                        help="Інтервал перевірки релізів у режимі --auto-flash / --daemon (секунди, дефолт: 20)")
    parser.add_argument("--log-file", default=str(LOG_FILE),
                        help="Шлях до файлу логу (дефолт: tools/flash_bike.log)")
    parser.add_argument("--probe", action="store_true",
                        help="Лише просканувати порти та визначити підключені чіпи")
    parser.add_argument("--reset-on-connect", dest="reset_on_connect", action="store_true", default=None,
                        help="Скидати (перезавантажувати) плати при підключенні серійного монітора")
    parser.add_argument("--no-reset", dest="reset_on_connect", action="store_false",
                        help="НЕ перезавантажувати плати при відкритті серійного монітора (м'яке підключення)")

    args = parser.parse_args()
    LOG_FILE = Path(args.log_file).resolve() if args.log_file else None
    use_merged = args.merged

    if args.probe:
        ports = find_serial_ports()
        log(f"Виявлені порти в системі: {ports}")
        for p in ports:
            chip = probe_chip_type(p)
            log(f"  {p} -> {chip if chip else 'Не вдалося визначити чіп (або порт зайнятий)'}")
        return

    # Якщо попросили одноразову прошивку (--flash)
    if args.flash:
        if args.target == "all":
            log("=== Прошивка LOWER (ESP32-S3) ===")
            flash_target("lower", port=args.port, merged=use_merged, tag=args.tag, baud=args.baud, force=args.force)
            log("=== Прошивка DISPLAY (ESP32-C6) ===")
            flash_target("display", port=args.port, merged=use_merged, tag=args.tag, baud=args.baud, force=args.force)
        else:
            flash_target(args.target, port=args.port, merged=use_merged, tag=args.tag, baud=args.baud, force=args.force)
        if not args.interactive and not args.split and not args.auto_flash:
            return

    if args.daemon:
        daemon_loop(args.target, interval=args.interval, merged=use_merged, baud=args.baud)
    elif args.split:
        curses_split_loop(
            args.target,
            interval=args.interval,
            merged=use_merged,
            baud=args.baud,
            auto_flash=args.auto_flash,
            reset_on_connect=args.reset_on_connect
        )
    else:
        # За замовчуванням відкриваємо інтерактивний монітор
        interactive_loop(
            args.target,
            interval=args.interval,
            merged=use_merged,
            baud=args.baud,
            auto_flash=args.auto_flash,
            reset_on_connect=args.reset_on_connect
        )

if __name__ == "__main__":
    main()


