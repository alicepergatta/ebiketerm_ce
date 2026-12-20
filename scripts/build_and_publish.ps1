# scripts/build_and_publish.ps1
# Повний локальний пайплайн: інкрементний білд, мердж бінарників, пуш у firmware-latest та main
param(
    [switch]$NoBump,
    [string]$CommitMsg = "",
    [string]$IdfPath = $env:IDF_PATH
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Get-Item $PSScriptRoot).Parent.FullName

Write-Host "=== [1/5] Перевірка ESP-IDF середовища ===" -ForegroundColor Cyan
if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) {
    $Candidates = @(
        if ($IdfPath) { Join-Path $IdfPath "export.ps1" },
        (Join-Path $env:USERPROFILE "esp\v5.5.1\esp-idf\export.ps1"),
        (Join-Path $env:USERPROFILE "esp\esp-idf\export.ps1"),
        "C:\esp\v5.5.1\esp-idf\export.ps1"
    )
    $Found = $Candidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if ($Found) {
        Write-Host "Активую ESP-IDF: $Found" -ForegroundColor Yellow
        . $Found
    } else {
        Write-Error "ESP-IDF не знайдено! Встановіть змінну середовища IDF_PATH (або передайте -IdfPath) перед запуском."
    }
} else {
    Write-Host "ESP-IDF вже активовано в поточному середовищі." -ForegroundColor Green
}

Set-Location $RepoRoot

if (-not $NoBump) {
    Write-Host "=== [2/5] Оновлення версій білдів ===" -ForegroundColor Cyan
    python scripts/version_bump.py lower
    python scripts/version_bump.py display
}

Write-Host "=== [3/5] Швидка компіляція LOWER (ESP32-S3) ===" -ForegroundColor Cyan
idf.py -C lower build
Push-Location "$RepoRoot/lower/build"
python -m esptool --chip esp32s3 merge_bin --output ebiketerm_lower_merged.bin '@flash_args'
Pop-Location

Write-Host "=== [4/5] Швидка компіляція DISPLAY (ESP32-C6) ===" -ForegroundColor Cyan
idf.py -C display build
Push-Location "$RepoRoot/display/build"
python -m esptool --chip esp32c6 merge_bin --output ebiketerm_display_merged.bin '@flash_args'
Pop-Location

Write-Host "=== [5/5] Миттєва публікація у гілку firmware-latest ===" -ForegroundColor Cyan
python scripts/publish_firmware.py

if ($CommitMsg -ne "") {
    $CurBranch = (git rev-parse --abbrev-ref HEAD).Trim()
    Write-Host "=== Пуш сирцевого коду в $CurBranch ===" -ForegroundColor Cyan
    git add -A
    git commit -m $CommitMsg
    git push origin $CurBranch
}

Write-Host "`n Готово! Прошивка оновлена у firmware-latest за лічені секунди!" -ForegroundColor Green
