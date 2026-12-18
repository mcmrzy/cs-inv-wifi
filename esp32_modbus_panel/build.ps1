param(
    [string]$IdfRoot = 'D:\.espressif\v5.5.4\esp-idf',
    [string]$IdfPython = 'C:\Users\29538\.espressif\python_env\idf5.5_py3.13_env\Scripts\python.exe',
    [switch]$Standard,
    [switch]$BmsDiagnostic,
    [switch]$BmsGateway,
    [switch]$FlowTrial,
    [switch]$BmsVoltageTest,
    [switch]$BmsGatewayTest
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path -LiteralPath $IdfPython)) { throw "ESP-IDF Python missing: $IdfPython" }
$idfTools = 'C:\Users\29538\.espressif\tools'
$env:IDF_PATH = $IdfRoot
$env:IDF_TOOLS_PATH = 'C:\Users\29538\.espressif'
$env:IDF_PYTHON_ENV_PATH = Split-Path -Parent (Split-Path -Parent $IdfPython)
$env:ESP_ROM_ELF_DIR = "$idfTools\esp-rom-elfs\20241011\"
$env:Path = "$idfTools\cmake\3.30.2\bin;$idfTools\ninja\1.12.1;$idfTools\riscv32-esp-elf\esp-14.2.0_20260121\riscv32-esp-elf\bin;$idfTools\idf-exe\1.0.3;$idfTools\ccache\4.11.2;$env:Path"
Push-Location $PSScriptRoot
try {
    if($BmsVoltageTest){
        if($Standard -or $BmsDiagnostic -or $FlowTrial -or $BmsGateway -or $BmsGatewayTest){throw 'Select only the voltage bench profile'}
        $BmsGatewayTest = $true
    }
    if($FlowTrial -and ($Standard -or $BmsGatewayTest -or $BmsDiagnostic)){throw 'FlowTrial requires the unified profile'}
    if(($BmsGateway -and $BmsGatewayTest) -or (($BmsGateway -or $BmsGatewayTest) -and $BmsDiagnostic)){
        throw 'Select a single gateway or diagnostic build'
    }
    if($Standard){
        if($BmsGateway -or $BmsGatewayTest -or $BmsDiagnostic){ throw 'Select a single build' }
        & $IdfPython (Join-Path $IdfRoot 'tools/idf.py') -B build_full -D SDKCONFIG=sdkconfig.full `
            -D PANEL_BMS_GATEWAY=OFF -D PANEL_BMS_GATEWAY_TEST=OFF -D PANEL_BMS_DIAGNOSTIC=OFF -D PANEL_BUZZER_DIAGNOSTIC=OFF build
    }elseif(-not $BmsDiagnostic){
        $directory = if($BmsGatewayTest){ 'build_bms_gateway' }else{ 'build_bms_gateway_release' }
        if($BmsVoltageTest){ $directory = 'build_bms_vsim' }
        $voltageProfile = if($BmsVoltageTest){ 'ON' }else{ 'OFF' }
        if($FlowTrial){ $directory = 'build_flow_trial' }
        $flowProfile = if($FlowTrial){ 'ON' }else{ 'OFF' }
        $gatewayBuild = Join-Path $PSScriptRoot $directory
        New-Item -ItemType Directory -Force -Path $gatewayBuild | Out-Null
        $gatewayConfig = Join-Path $gatewayBuild 'sdkconfig.gateway'
        $baseConfig = if(Test-Path -LiteralPath sdkconfig.full){ 'sdkconfig.full' }else{ 'full/sdkconfig.defaults' }
        $gatewaySettings = @(
            'CONFIG_ESP_CONSOLE_NONE=y', 'CONFIG_ESP_CONSOLE_SECONDARY_NONE=y',
            'CONFIG_I2S_ISR_IRAM_SAFE=y',
            'CONFIG_RMT_RX_ISR_CACHE_SAFE=y', 'CONFIG_RMT_TX_ISR_CACHE_SAFE=y'
        )
        # The regular unified board uses a 0905 16-ohm passive transducer.
        # Leave older trial, bench and standalone board configurations intact.
        if($BmsVoltageTest -or (-not $BmsGatewayTest -and -not $FlowTrial)){
            $gatewaySettings += 'CONFIG_PANEL_BUZZ_FREQUENCY_HZ=2700'
        }
        # Existing sdkconfig.full files can still contain the old 40 MHz clock.
        if(-not $BmsGatewayTest -and -not $FlowTrial){
            $gatewaySettings += Get-Content -LiteralPath full/sdkconfig.defaults |
                Where-Object { $_ -match '^CONFIG_(DIRECT_LCD_SPI_CLOCK_HZ|PANEL_LCD_SPI_HZ)=' }
        }
        $replaceSettings = @('CONFIG_ESP_CONSOLE_.*', 'CONFIG_GPTIMER_ISR_IRAM_SAFE', 'CONFIG_RMT_ISR_IRAM_SAFE')
        $replaceSettings += $gatewaySettings -replace '=.*$'
        $settingsPattern = '^(# )?(' + ($replaceSettings -join '|') + ')(=| is not set$)'
        $config = @(Get-Content -LiteralPath $baseConfig | Where-Object { $_ -notmatch $settingsPattern })
        $config += $gatewaySettings
        [System.IO.File]::WriteAllLines($gatewayConfig,$config,[System.Text.UTF8Encoding]::new($false))
        $releaseProfile = if($BmsGatewayTest){ 'OFF' }else{ 'ON' }
        $testProfile = if($BmsGatewayTest){ 'ON' }else{ 'OFF' }
        & $IdfPython (Join-Path $IdfRoot 'tools\idf.py') -B $gatewayBuild -D "SDKCONFIG=$gatewayConfig" `
            -D "PANEL_BMS_GATEWAY=$releaseProfile" -D "PANEL_BMS_GATEWAY_TEST=$testProfile" -D "PANEL_FLOW_TRIAL=$flowProfile" -D "PANEL_BMS_VOLTAGE_TEST=$voltageProfile" build
        if($LASTEXITCODE -eq 0){
            $project = Get-Content -LiteralPath (Join-Path $gatewayBuild 'project_description.json') -Raw | ConvertFrom-Json
            Copy-Item -LiteralPath (Join-Path $gatewayBuild 'cs_inv_modbus_full.bin') `
                -Destination (Join-Path $gatewayBuild "CS-MB-PANEL-$($project.project_version)-app.bin")
        }
    }else{
        if(-not (Test-Path -LiteralPath sdkconfig.bms_diag)){
            Copy-Item -LiteralPath sdkconfig.full -Destination sdkconfig.bms_diag
        }
        # Defaults do not override an existing sdkconfig. Apply the dedicated
        # diagnostic overlay on every build, leaving sdkconfig.full untouched.
        $diagConfig = Get-Content -LiteralPath sdkconfig.bms_diag
        foreach($line in Get-Content -LiteralPath full/sdkconfig.bms_diag.defaults){
            if($line -match '^(CONFIG_[A-Z0-9_]+)='){
                $setting = $Matches[1]
                $diagConfig = @($diagConfig | Where-Object {$_ -notmatch "^$setting=" -and $_ -ne "# $setting is not set"})
                $diagConfig += $line
            }
        }
        [System.IO.File]::WriteAllLines((Join-Path $PSScriptRoot 'sdkconfig.bms_diag'),$diagConfig,[System.Text.UTF8Encoding]::new($false))
        & $IdfPython (Join-Path $IdfRoot 'tools\idf.py') -B build_bms_diag -D SDKCONFIG=sdkconfig.bms_diag -D PANEL_BMS_DIAGNOSTIC=ON build
    }
    if ($LASTEXITCODE -ne 0) { throw "Build failed: $LASTEXITCODE" }
    if(-not $BmsDiagnostic){
        $reportBuild = if($Standard){ 'build_full' }else{ $gatewayBuild }
        $reserveKiB = if($BmsGatewayTest){56}else{120}
        & $IdfPython tools/flash_budget.py $reportBuild --min-free-kib $reserveKiB --check-display
        if($LASTEXITCODE){ throw 'Invalid OTA partition, image or insufficient OTA reserve' }
    }
} finally { Pop-Location }
