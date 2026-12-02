[CmdletBinding()]
param(
    [ValidateSet('preview', 'stock', 'bwr', 'bwry', 'spectra6')]
    [string]$Panel = 'preview',
    [string]$ScratchRoot = [System.IO.Path]::GetTempPath()
)

$ErrorActionPreference = 'Stop'
if (-not $env:IDF_PATH -or -not (Test-Path -LiteralPath (Join-Path $env:IDF_PATH 'tools/idf.py'))) {
    throw '请先进入已经导出环境变量的 ESP-IDF 5.5 PowerShell。'
}
$env:PYTHONUTF8 = '1'
$projectHash = [Convert]::ToHexString(
    [System.Security.Cryptography.SHA256]::HashData([System.Text.Encoding]::UTF8.GetBytes($PSScriptRoot))
).Substring(0, 10).ToLowerInvariant()
$stage = Join-Path $ScratchRoot "elnk-$projectHash"
if ($stage -match '[^\x20-\x7e]') {
    throw '请通过 -ScratchRoot 指定可写的纯 ASCII 临时目录。'
}

New-Item -ItemType Directory -Path (Join-Path $stage 'main/web') -Force | Out-Null
foreach ($file in @('CMakeLists.txt', 'partitions.csv', 'sdkconfig.defaults', 'dependencies.lock')) {
    $source = Join-Path $PSScriptRoot $file
    if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source -Destination $stage }
}
Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'main') -File | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $stage 'main')
}
Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot 'main/web') -File | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $stage 'main/web')
}
$defaults = @((Join-Path $stage 'sdkconfig.defaults'))
$local = Join-Path $PSScriptRoot 'sdkconfig.local'
if (Test-Path -LiteralPath $local) {
    Copy-Item -LiteralPath $local -Destination $stage
    $defaults += Join-Path $stage 'sdkconfig.local'
}
$selected = Join-Path $stage "panel-$Panel.defaults"
Set-Content -LiteralPath $selected -Value "CONFIG_ELNK_PANEL_$($Panel.ToUpperInvariant())=y" -Encoding ascii
$defaults += $selected

$configured = Join-Path $stage "sdkconfig.$Panel"
if (Test-Path -LiteralPath $configured) { Remove-Item -LiteralPath $configured }
$binaryDirectory = Join-Path $stage "build-$Panel"
$python = if ($env:IDF_PYTHON_ENV_PATH) {
    Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe'
} else {
    (Get-Command python -CommandType Application).Source
}
$buildArgs = @(
    (Join-Path $env:IDF_PATH 'tools/idf.py'), '-C', $stage, '-B', $binaryDirectory,
    '-D', "SDKCONFIG=$configured", '-D', "SDKCONFIG_DEFAULTS=$($defaults -join ';')", 'build'
)
& $python @buildArgs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$output = Join-Path $PSScriptRoot "build/$Panel"
New-Item -ItemType Directory -Path $output -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $binaryDirectory 'esp32elnk.bin') -Destination $output
Write-Output "Firmware: $(Join-Path $output 'esp32elnk.bin')"
