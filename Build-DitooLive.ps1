[CmdletBinding()]
param(
 [Parameter(Mandatory)][string]$BuildRoot,
 [Parameter(Mandatory)][string]$IdfRoot,
 [Parameter(Mandatory)][string]$PythonRoot,
 [Parameter(Mandatory)][string]$ArduinoData,
 [switch]$Full
)
# Produce app only by default. -Full also builds the first-install files.
$ErrorActionPreference='Stop'
$BuildRoot=[IO.Path]::GetFullPath($BuildRoot)
$py="$PythonRoot\Scripts\python.exe"
foreach($tool in $py,"$IdfRoot\tools\idf.py","$ArduinoData\packages\esp32\tools\esp-x32\2512\bin\xtensa-esp-elf-gcc.exe"){
 if(!(Test-Path -LiteralPath $tool -PathType Leaf)){throw "Missing build tool: $tool"}
}
New-Item -ItemType Directory -Force -Path $BuildRoot | Out-Null
$settings=@{
  TEMP=$BuildRoot;TMP=$BuildRoot;TMPDIR=$BuildRoot
  PYTHONUTF8='1';PYTHONIOENCODING='utf-8';PYTHONDONTWRITEBYTECODE='1'
  IDF_PATH=$IdfRoot.Replace('\','/');IDF_TOOLS_PATH="$PythonRoot\tools";IDF_PYTHON_ENV_PATH=$PythonRoot
  IDF_COMPONENT_MANAGER='0';IDF_COMPONENT_CACHE_PATH="$BuildRoot\component-cache"
  IDF_CCACHE_ENABLE='0';IDF_TARGET='esp32s3'
  ESP_ROM_ELF_DIR="$PythonRoot\tools\tools\esp-rom-elfs\20260528"
  LIVE_PEER_DEPS_DIR="$BuildRoot\deps".Replace('\','/')
  LIVE_ESP32_SDK="$BuildRoot\sdk".Replace('\','/')
  PATH="$PythonRoot\Scripts;$PythonRoot\Lib\site-packages\cmake\data\bin;$ArduinoData\packages\esp32\tools\esp-x32\2512\bin;$env:PATH"
}
$saved=@{}
Push-Location -LiteralPath "$PSScriptRoot\DitooLive"
try {
  foreach($k in $settings.Keys){
    $saved[$k]=[Environment]::GetEnvironmentVariable($k,'Process')
    [Environment]::SetEnvironmentVariable($k,$settings[$k],'Process')
  }
  & $py -B "$PSScriptRoot\tools\prepare_live.py"
  if($LASTEXITCODE){throw 'SDK dependency preparation failed'}
  $target=if($Full){"build"}else{"app"}
  & $py "$IdfRoot\tools\idf.py" -B "$BuildRoot\native" -D "SDKCONFIG=$BuildRoot\sdkconfig" $target
  if($LASTEXITCODE){throw 'DitooLive build failed'}
  $bin=Get-Item -LiteralPath "$BuildRoot\native\DitooLive.bin"
  if($bin.Length -gt 0x600000){throw 'Image exceeds the S3 app slot'}
  Write-Output "S3 app: $($bin.FullName) ($($bin.Length) bytes)"
} finally {
  Pop-Location
  foreach($k in $saved.Keys){[Environment]::SetEnvironmentVariable($k,$saved[$k],'Process')}
}
