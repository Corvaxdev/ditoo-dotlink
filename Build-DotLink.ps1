[CmdletBinding()]
param(
 [string]$WorkRoot = $env:TEMP,
 [string]$DataRoot = $env:ARDUINO_DIRECTORIES_DATA,
 [string]$ArduinoCli = 'arduino-cli',
 [string]$Python = 'python',
 [string]$Config
)
# Build both applications without opening a device. Use paths without spaces.
if(!$DataRoot){$DataRoot=Join-Path $env:LOCALAPPDATA 'Arduino15'}
$cliOpts=@()
if($Config){$cliOpts=@('--config-file',$Config)}
$ErrorActionPreference='Stop'
$ws=$WorkRoot
$project=$PSScriptRoot
$scratch=Join-Path $ws ('ditoo-dotlink-'+(Get-Date -Format 'yyyyMMdd-HHmmssfff'))
if($scratch -match '\s' -or $DataRoot -match '\s' -or $project -match '\s'){throw 'Use paths without spaces for source, ESP32 data and WorkRoot'}
New-Item -ItemType Directory -Path $scratch -Force | Out-Null
$settings=@{}
try {
 foreach($k in 'TEMP','TMP','TMPDIR','ARDUINO_BUILD_CACHE_PATH','ARDUINO_DIRECTORIES_DATA','ARDUINO_DIRECTORIES_USER','ARDUINO_DIRECTORIES_DOWNLOADS','SCRATCH','LIBS','MBED','ESPTOOLS') {
   $settings[$k]=[Environment]::GetEnvironmentVariable($k,'Process')
 }
 $env:TEMP=$env:TMP=$env:TMPDIR=$scratch
 $env:ARDUINO_BUILD_CACHE_PATH="$scratch\cache"
 $env:ARDUINO_DIRECTORIES_DATA=$DataRoot
 $cli=$ArduinoCli
 $fqbn='esp32:esp32:esp32:FlashSize=4M,FlashMode=dio,FlashFreq=40,PartitionScheme=huge_app'
 $sketch="$scratch\DotLink"
 if(!(Test-Path -LiteralPath $sketch)){New-Item -ItemType Directory -Path $sketch|Out-Null}
 Get-ChildItem -LiteralPath "$project\DotLink" -File|Where-Object Extension -In '.cpp','.ino','.h'|ForEach-Object {Copy-Item -LiteralPath $_.FullName -Destination "$sketch\$($_.Name)" -Force }
 foreach($shared in 'bridge.h','speaker.cpp','audio.cpp','paired.h','paired.cpp'){Copy-Item -LiteralPath "$project\DitooBridge\$shared" -Destination "$sketch\$shared" -Force}
 $clientFile=Join-Path $project 'tools\public_client.h'
 $public=Get-Content -LiteralPath $clientFile -Encoding UTF8|Where-Object {$_ -cmatch '^constexpr const char\* AUTH_CLIENT="app_[A-Za-z0-9_-]+";$'}
 if(($public.Count -ne 1)-or($public.Length -gt 100)){throw 'Missing public OAuth client identifier'}
 $public|Set-Content -LiteralPath "$sketch\public_client.h" -Encoding ASCII
 $libs="$env:ARDUINO_DIRECTORIES_DATA\packages\esp32\tools\esp32-libs\3.3.12"
 $peer="$scratch\esp_peer"
 $mbrev='9d669eadb1955d348986b9280156710aaaadf79f'
 $dep=Join-Path $project 'tools\rtc'
 $spec=@{
  'esp_peer.zip'='9D53B38619311692D17AC215FDB6D7ABAC44A1D78734DB06522B860218D2609E'
  'mbedtls.zip'='AD5942D76FA077030FACBB0EFD1D5544A5099B88529FBD061B67F18986A364B7'
  'srtp.zip'='AD434C9E867CE653AF130BFB27BB9556DC451A2EC3C480A473364787B6FF5D3E'
 }
 foreach($name in $spec.Keys){
   if((Get-FileHash -LiteralPath "$dep\$name" -Algorithm SHA256).Hash -ne $spec[$name]){throw "Unexpected archive $name"}
   tar.exe -xf "$dep\$name" -C "$scratch"
   if($LASTEXITCODE){throw "Cannot unpack $name"}
 }
 $env:SCRATCH=$scratch
 $env:LIBS=$libs
 $env:MBED="$scratch\mbedtls-$mbrev"
 $env:ESPTOOLS=(Get-Item -LiteralPath "$env:ARDUINO_DIRECTORIES_DATA\packages\esp32\tools\esp-x32\2601\bin\xtensa-esp32-elf-gcc.exe").DirectoryName
 & $Python -B "$project\tools\build_dot_rtc.py"
 if($LASTEXITCODE){throw 'RTC build failed'}
 Copy-Item -LiteralPath "$peer\include" -Destination "$sketch\rtc" -Recurse
 Add-Content -LiteralPath "$sketch\session.h" -Value '#define DITOO_RTC 1' -Encoding ASCII
 $maps="-ffile-prefix-map=$scratch=work -ffile-prefix-map=$DataRoot=toolchain -ffile-prefix-map=$project=source"
 $extra=@('--build-property',"compiler.c.extra_flags=$maps",'--build-property',"compiler.cpp.extra_flags=$maps")
 & $cli @cliOpts compile @extra --fqbn $fqbn --build-path "$scratch\build" --jobs 8 --build-property "compiler.c.elf.libs=@$libs/flags/ld_libs $scratch/libdotrtc.a $peer/libs/esp32/libpeer_default.a -Wl,--wrap=esp_wifi_init,--wrap=rtp_rolling_buffer_create" $sketch
 if($LASTEXITCODE){throw 'DotLink build failed'}
 & $cli @cliOpts compile @extra --fqbn $fqbn --build-path "$scratch\bridge" --jobs 8 "$project\DitooBridge"
 if($LASTEXITCODE){throw 'Bridge build failed'}
 Write-Output "Firmware directory $scratch"
} finally {
 foreach($k in $settings.Keys){[Environment]::SetEnvironmentVariable($k,$settings[$k],'Process')}
}
