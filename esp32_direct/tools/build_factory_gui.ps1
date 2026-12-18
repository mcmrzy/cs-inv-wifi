param(
 [string]$FirmwareRelease = 'release/esp32c3_v0.6.34_provisioning_dev_20261016',
 [string]$Python = 'C:\Users\29538\.espressif\python_env\idf5.5_py3.13_env\Scripts\python.exe',
 [string]$PanelBuild,
 [switch]$SkipExeBuild,
 [switch]$SkipFirmwareCopy
)
$ErrorActionPreference = 'Stop'
$taskPython = $Python
$taskRoot = Split-Path -Parent $PSScriptRoot
Push-Location $taskRoot
try {
 $taskVersionValue = & $taskPython -c "import sys;sys.path.insert(0,'tools');import factory_gui_backend;print(factory_gui_backend.VERSION)"
 if ($LASTEXITCODE -ne 0) { throw 'Version discovery failed' }
 $taskOut = Join-Path $taskRoot "release\CSERGY_FactoryTool_v$taskVersionValue"
 $taskVersion = Join-Path $PSScriptRoot 'factory_gui_version.txt'
 if (-not $SkipExeBuild) {
  & $taskPython -m PyInstaller --noconfirm --clean --onefile --windowed --name CSERGY_FactoryTool --icon NONE --version-file $taskVersion --paths tools --paths ../tools --collect-all customtkinter --collect-all esptool --collect-submodules serial --distpath $taskOut --workpath tmp/gui_build --specpath tmp tools/factory_gui.py
  if ($LASTEXITCODE -ne 0) { throw 'EXE build failed' }
 }
 if (-not (Test-Path (Join-Path $taskOut 'CSERGY_FactoryTool.exe'))) { throw 'EXE missing' }
 if ($PanelBuild) {
  $panelSource = (Resolve-Path -LiteralPath $PanelBuild).Path
  $buildInfo = Get-Content -Raw -LiteralPath (Join-Path $panelSource 'project_description.json') | ConvertFrom-Json
  if ($buildInfo.project_name -ne 'cs_inv_modbus_full') { throw 'Expected a Modbus panel build' }
  $panelInput = [ordered]@{
   'bootloader.bin' = 'bootloader/bootloader.bin'
   'partition-table.bin' = 'partition_table/partition-table.bin'
   'ota_data_initial.bin' = 'ota_data_initial.bin'
   'app.bin' = 'cs_inv_modbus_full.bin'
  }
  $panelDest = Join-Path $taskOut 'firmware/modbus-panel'
  New-Item -ItemType Directory -Force $panelDest | Out-Null
  $panelHashes = [ordered]@{}
  foreach ($file in $panelInput.Keys) {
   $source = Join-Path $panelSource $panelInput[$file]
   Copy-Item -LiteralPath $source -Destination (Join-Path $panelDest $file) -Force
   $panelHashes[$file] = (Get-FileHash -Algorithm SHA256 -LiteralPath $source).Hash.ToLowerInvariant()
  }
  $app = [IO.File]::ReadAllBytes((Join-Path $panelDest 'app.bin'))
  $profile = @{ 1='device'; 2='factory'; 3='production' }[[int]$app[294]]
  if (-not $profile) { throw 'Unsupported Modbus panel firmware profile' }
  $manifest = [ordered]@{
   model='CS-MB-PANEL'; chip='esp32c3'; profile=$profile; version=$buildInfo.project_version
   factory_partition=@{ size=32768;offset=4161536 }; sha256=$panelHashes
  }
  $manifest | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8NoBOM -LiteralPath (Join-Path $panelDest 'flash_manifest.json')
  & $taskPython -c "import sys;sys.path.insert(0,'tools');from panel_production import prepare_firmware; print(prepare_firmware({'release':sys.argv[1]},True).version)" $panelDest
  if ($LASTEXITCODE -ne 0) { throw 'Bundled Modbus panel firmware verification failed' }
 }
 if (-not $SkipFirmwareCopy) {
  $taskSource = [IO.Path]::GetFullPath((Join-Path $taskRoot $FirmwareRelease))
  foreach($taskProfile in @('device','factory','production')) {
   $taskProfileSource = Join-Path $taskSource $taskProfile
   if (-not (Test-Path (Join-Path $taskProfileSource 'flash_manifest.json'))) { throw "Firmware package not ready: $taskProfileSource" }
   $taskProfileDest = Join-Path $taskOut "firmware\$taskProfile"
   New-Item -ItemType Directory -Force $taskProfileDest | Out-Null
   Copy-Item -Path (Join-Path $taskProfileSource '*') -Destination $taskProfileDest -Recurse -Force
  }
 }
 Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'README_GUI.md') -Destination (Join-Path $taskOut '使用说明.md') -Force
 Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'factory_gui_profile.example.json') -Destination (Join-Path $taskOut '工单示例.json') -Force
 Copy-Item -LiteralPath (Join-Path $taskRoot 'docs/DEVICE_PROVISIONING_V0634.md') -Destination (Join-Path $taskOut '设备配置与INFO说明.md') -Force
 Write-Output "EXE ready: $taskOut\CSERGY_FactoryTool.exe"
} finally {Pop-Location}
