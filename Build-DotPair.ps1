[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildRoot,
    [Parameter(Mandatory)][string]$ArduinoData,
    [string]$ArduinoCli='arduino-cli'
)
# ESP32-WROOM-32, Arduino-ESP32 4.0.0. No automatic upload or fixed peer.
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath($BuildRoot)
$sketch=Join-Path $root 'DotPair'
$build=Join-Path $root 'build'
if (Test-Path -LiteralPath $sketch) {throw 'Use a new build folder to avoid stale Arduino sources'}
if (!(Test-Path -LiteralPath "$ArduinoData\packages\esp32\hardware\esp32\4.0.0")) {throw 'Install esp32:esp32@4.0.0 first'}
New-Item -ItemType Directory -Path $sketch | Out-Null
$settings=@{
    TEMP=$root;TMP=$root;TMPDIR=$root
    ARDUINO_DIRECTORIES_DATA=[IO.Path]::GetFullPath($ArduinoData)
    ARDUINO_DIRECTORIES_USER="$root\user"
    ARDUINO_DIRECTORIES_DOWNLOADS="$root\downloads"
    ARDUINO_BUILD_CACHE_PATH="$root\cache"
}
$saved=@{}
try {
    foreach ($k in $settings.Keys) {
        $saved[$k]=[Environment]::GetEnvironmentVariable($k,'Process')
        [Environment]::SetEnvironmentVariable($k,$settings[$k],'Process')
    }
    foreach ($file in 'DotPair\DotPair.ino','DotPair\Pair.cpp','DotPair\Pair.h','DotPair\WireLink.h',
             'DotPair\Wroom.cpp','DotPair\PairVoice.h','DotPair\PairVoice.cpp',
             'DotLink\classic.cpp','DotLink\classic.h','DotLink\VoicePcm.h',
             'DitooBridge\bridge.h','DitooBridge\audio.cpp','DitooBridge\paired.cpp','DitooBridge\paired.h') {
        Copy-Item -LiteralPath "$PSScriptRoot\$file" -Destination $sketch
    }
    $fqbn='esp32:esp32:esp32:FlashSize=4M,FlashMode=dio,FlashFreq=40,PartitionScheme=huge_app'
    $prefix='"-fmacro-prefix-map='+$env:ARDUINO_DIRECTORIES_DATA+'=arduino"'
    & $ArduinoCli compile --fqbn $fqbn --build-path $build --jobs 6 --build-property "compiler.c.extra_flags=$prefix" --build-property "compiler.cpp.extra_flags=$prefix -DDITOO_PAIR=1 -DDITOO_LIVE=1" $sketch
    if ($LASTEXITCODE) {throw 'WROOM compilation failed'}
    $bin=Get-Item -LiteralPath "$build\DotPair.ino.bin"
    if ($bin.Length -gt 0x300000) {throw 'Image exceeds the WROOM app slot'}
    Write-Output "WROOM app: $($bin.FullName) ($($bin.Length) bytes)"
} finally {
    foreach ($k in $saved.Keys) {[Environment]::SetEnvironmentVariable($k,$saved[$k],'Process')}
}
