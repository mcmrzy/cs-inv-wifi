#requires -Version 7.0
param(
    [string]$Python = 'C:\Users\29538\.espressif\python_env\idf5.5_py3.13_env\Scripts\python.exe',
    [string]$PanelBuild,
    [string]$PanelRelease
)
$ErrorActionPreference = 'Stop'
$taskRoot = Split-Path -Parent $PSScriptRoot
$taskRepo = Split-Path -Parent $taskRoot
$taskVersion = '3.1.2'
$taskFirmwareVersion = '0.6.40-modbus-unified'
$taskPackage = "CSERGY_FactoryWeb_v$taskVersion"
$taskRelease = Join-Path $taskRoot 'release'
$taskDestination = Join-Path $taskRelease $taskPackage
$taskArchive = "$taskDestination.zip"
$taskEntry = Join-Path $PSScriptRoot 'factory_web.py'
$taskAssets = Join-Path $PSScriptRoot 'factory_web_ui'
$taskGuide = Join-Path $PSScriptRoot 'README_WEB.md'
$taskUiFiles = @('index.html', 'app.css', 'app.js', 'serial.js', 'catalog.js', 'browser-flash.mjs', 'esptool-0.7.1.mjs', 'esptool-LICENSE.txt')

if ($PanelBuild -and $PanelRelease) { throw 'Choose either -PanelBuild or -PanelRelease.' }
if (-not $PanelBuild -and -not $PanelRelease) {
    $PanelBuild = Join-Path $taskRepo 'esp32_modbus_panel/build_bms_gateway_release'
}
if (Test-Path -LiteralPath $taskDestination) { throw "Release already exists: $taskDestination" }
if (Test-Path -LiteralPath $taskArchive) { throw "Archive already exists: $taskArchive" }
foreach ($file in @($taskEntry, $taskGuide) + ($taskUiFiles | ForEach-Object { Join-Path $taskAssets $_ })) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Factory Web source file missing: $file" }
}

$taskStaging = Join-Path $taskRoot "tmp/factory_web_build/$([guid]::NewGuid().ToString('N'))"
$taskDist = Join-Path $taskStaging 'dist'
$taskWork = Join-Path $taskStaging 'work'
$taskSpec = Join-Path $taskStaging 'spec'
$taskBundle = Join-Path $taskDist $taskPackage
$taskFirmwareStage = Join-Path $taskStaging 'firmware'
New-Item -ItemType Directory -Path $taskFirmwareStage -Force | Out-Null

$taskFiles = [ordered]@{
    'bootloader.bin' = 'bootloader/bootloader.bin'
    'partition-table.bin' = 'partition_table/partition-table.bin'
    'ota_data_initial.bin' = 'ota_data_initial.bin'
    'app.bin' = 'cs_inv_modbus_full.bin'
}
$taskManifest = Join-Path $taskFirmwareStage 'flash_manifest.json'
if ($PanelRelease) {
    $taskSource = (Resolve-Path -LiteralPath $PanelRelease).Path
    foreach ($file in @($taskFiles.Keys) + @('flash_manifest.json')) {
        Copy-Item -LiteralPath (Join-Path $taskSource $file) -Destination $taskFirmwareStage
    }
} else {
    $taskSource = (Resolve-Path -LiteralPath $PanelBuild).Path
    $taskMeta = Get-Content -Raw -LiteralPath (Join-Path $taskSource 'project_description.json') | ConvertFrom-Json
    if ($taskMeta.project_name -ne 'cs_inv_modbus_full' -or $taskMeta.project_version -ne $taskFirmwareVersion) {
        throw "Expected a cs_inv_modbus_full $taskFirmwareVersion build: $taskSource"
    }
    $taskHashes = [ordered]@{}
    foreach ($file in $taskFiles.Keys) {
        $taskTarget = Join-Path $taskFirmwareStage $file
        Copy-Item -LiteralPath (Join-Path $taskSource $taskFiles[$file]) -Destination $taskTarget
        $taskHashes[$file] = (Get-FileHash -Algorithm SHA256 -LiteralPath $taskTarget).Hash.ToLowerInvariant()
    }
    $taskApp = [IO.File]::ReadAllBytes((Join-Path $taskFirmwareStage 'app.bin'))
    if ($taskApp.Length -lt 352) { throw 'Panel application image is truncated.' }
    $taskProfile = @{ 1='device'; 2='factory'; 3='production' }[[int]$taskApp[294]]
    if (-not $taskProfile) { throw 'Invalid panel firmware profile.' }
    [ordered]@{
        model = 'CS-MB-PANEL'; chip = 'esp32c3'; profile = $taskProfile; version = $taskFirmwareVersion
        factory_partition = @{ size = 32768; offset = 4161536 }; sha256 = $taskHashes
    } | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8NoBOM -LiteralPath $taskManifest
}

$taskValidate = @'
from pathlib import Path
import sys

sys.path.insert(0, sys.argv[1])
from panel_production import prepare_firmware

station = Path(sys.argv[2])
firmware = prepare_firmware({'release': str(station)}, True)
if firmware.version != sys.argv[3] or any(marker not in firmware.app for marker in
        (b'panel_usb_config_v1\0', b'panel_usb_sn_correction_v1\0')):
    raise SystemExit('Expected the selected CS-MB-PANEL release with the native USB configuration command')
print(f'Bundled firmware: {firmware.version}')
'@
& $Python -X utf8 -c $taskValidate $PSScriptRoot $taskFirmwareStage $taskFirmwareVersion
if ($LASTEXITCODE -ne 0) { throw 'Bundled panel firmware failed verification.' }

# In onedir mode the app starts in place and retains its dependent DLLs and UI assets.
& $Python -X utf8 -m PyInstaller --noconfirm --clean --onedir --console --name CSERGY_FactoryWeb `
    --paths $PSScriptRoot --paths (Join-Path $taskRepo 'tools') `
    --add-data "$taskAssets;factory_web_ui" `
    --collect-all esptool --collect-submodules serial --hidden-import sqlite3 --hidden-import _sqlite3 `
    --distpath $taskDist --workpath $taskWork --specpath $taskSpec $taskEntry
if ($LASTEXITCODE -ne 0) { throw 'Factory Web EXE build failed.' }

$taskBuilt = Join-Path $taskDist 'CSERGY_FactoryWeb'
$taskBundledAssets = Join-Path $taskBuilt '_internal/factory_web_ui'
foreach ($file in @( (Join-Path $taskBuilt 'CSERGY_FactoryWeb.exe') ) + ($taskUiFiles | ForEach-Object { Join-Path $taskBundledAssets $_ })) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Factory Web bundle file missing: $file" }
}
Move-Item -LiteralPath $taskBuilt -Destination $taskBundle
$taskFirmwareParent = Join-Path $taskBundle 'firmware'
New-Item -ItemType Directory -Path $taskFirmwareParent | Out-Null
Move-Item -LiteralPath $taskFirmwareStage -Destination (Join-Path $taskFirmwareParent 'modbus-panel')
Copy-Item -LiteralPath $taskGuide -Destination (Join-Path $taskBundle '使用说明.md')
@'
@echo off
setlocal
cd /d "%~dp0"
"%~dp0CSERGY_FactoryWeb.exe" %*
if errorlevel 1 (
    echo Factory Web stopped. See the messages above.
    pause
    exit /b 1
)
'@ | Set-Content -Encoding ascii -LiteralPath (Join-Path $taskBundle '启动工作台.cmd')
@'
@echo off
setlocal
cd /d "%~dp0"
"%~dp0CSERGY_FactoryWeb.exe" --local --port 0 --data-dir "%LOCALAPPDATA%\CSERGY\USB-Maintenance"
if errorlevel 1 pause
'@ | Set-Content -Encoding ascii -LiteralPath (Join-Path $taskBundle '本机USB维护.cmd')

$taskZip = Join-Path $taskStaging "$taskPackage.zip"
& $Python -X utf8 -m zipfile -c $taskZip $taskBundle
if ($LASTEXITCODE -ne 0) { throw 'Portable ZIP creation failed.' }
New-Item -ItemType Directory -Path $taskRelease -Force | Out-Null
Move-Item -LiteralPath $taskBundle -Destination $taskDestination
Move-Item -LiteralPath $taskZip -Destination $taskArchive
$taskHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $taskArchive).Hash.ToLowerInvariant()
"$taskHash  $taskPackage.zip" | Set-Content -Encoding ascii -LiteralPath "$taskArchive.sha256"
Write-Output "Factory Web ready: $taskArchive"
