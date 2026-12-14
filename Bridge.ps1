# Windows / PowerShell 7. Serial setup only, no credentials in the binaries.
[CmdletBinding(DefaultParameterSetName='Command')]
param(
    [ValidatePattern('^COM[0-9]+$')] [Parameter(Mandatory)] [string] $Port,
    [Parameter(ParameterSetName='Setup', Mandatory)] [string] $WifiProfile,
    [Parameter(ParameterSetName='Private',Mandatory)] [string] $WifiSsid,
    [Parameter(ParameterSetName='Private',Mandatory)] [securestring] $WifiKey,
    [Parameter(ParameterSetName='Command')]
    [ValidateSet('STATUS','INFO','NETWORKS','ROAM','SYNC','READ','PAUSE','RESUME','CLOCK ON','CLOCK OFF','AUDIO','DUPLEX','PLAY','PAGE','STOP')]
    [string] $Command = 'STATUS',
    [ValidateRange(1,180)] [int] $WaitSeconds = 55
)
$ErrorActionPreference = 'Stop'
$uart = [System.IO.Ports.SerialPort]::new($Port,115200)
$uart.ReadTimeout=450
$uart.WriteTimeout=2000
$uart.DtrEnable=$false
$uart.RtsEnable=$false
$uart.NewLine = [string][char]10

function Get-BridgeRecord {
    try { $uart.ReadLine().Trim() } catch [TimeoutException] { return '' }
}
# Read only numeric DotLink diagnostics, never the commissioning code or
# arbitrary serial output. INFO is also valid without a Wi-Fi association.
function Read-DotLinkReport {
    $uart.WriteLine('INFO')
    $deadline=[DateTime]::UtcNow.AddSeconds($WaitSeconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        $record = Get-BridgeRecord
        if ($record -cmatch '^DL INIT wifi=[01] time=[01] starts=\d+ uptime_ms=\d+$') {
            Write-Output $record
        } elseif ($record -cmatch '^DL LAST kind=([123]) stage=[0-8] create=-?\d+ attach=-?\d+ stop=-?\d+ tx=\d+ rx=\d+ mic=\d+ rendered=\d+ signal=\d+ ms=\d+ ok=[01]$') {
            $source = switch ($Matches[1]) {
                '1' { 'Рычаг Ditoo' }
                '2' { 'Проверка соединения без микрофона' }
                '3' { 'Местная имитация без вызова Dot' }
            }
            Write-Output $source
            Write-Output $record
        } elseif ($record -cmatch '^DL (?:HTTPS primary=-?\d+ opens=\d+|PLAY kind=[123] gap_ms=\d+ starves=\d+ padded=\d+ trim=\d+ drop=\d+ peak=\d+|SCO lost=\d+ bad=\d+ none=\d+ discard=\d+|PREVFAIL stage=[0-8] end=\d+ primary=-?\d+ create=-?\d+ attach=-?\d+ stop=-?\d+)$') {
            Write-Output $record
        } elseif ($record -cmatch '^DL RADIO previous=[01] phase=[0-4] retry=[0-2]$') {
            Write-Output $record
        } elseif ($record -cmatch '^DL PATH kind=([123]) end=([0-9]|1[0-7]) input=(\d+) after=(\d+) late=\d+ max_ms=\d+$') {
            $reason = @(
                'Нет итоговой отметки','Отбой с Ditoo','Лимит 45 секунд','Отменено',
                'Потеря Wi-Fi','Обрыв WebRTC или неподходящий звук','Ошибка передачи',
                'Нет связи с гарнитурой','Нет подтверждения от Ditoo','Остановился звук гарнитуры',
                'Сбой при подключении','Технический вызов','Местный тест',
                'Недостаточно звука для проверки','Нет синхронизации времени',
                'Не подтверждено завершение прошлого вызова','Выбор DOT не подтверждён',
                'Нет входящего аудио в течение двух минут'
            )[[int]$Matches[2]]
            Write-Output $record
            Write-Output ("{0}. Выше порога отправлено {1} отсчётов, на выходе после первого из них {2}." -f $reason,$Matches[3],$Matches[4])
        } elseif ($record -cmatch '^DL STARTUP (?:warm=[01] )?net=\d+ dot=\d+ offer=\d+ create=\d+ rtc=\d+ attach=\d+ bt=\d+ hfp=\d+ acl=\d+ slc=\d+ vra=\d+ sco=\d+ ready=\d+$') {
            Write-Output $record
        } elseif ($record -cmatch '^DL CLEANUP pending=([01])$') {
            Write-Output $record
            if ($Matches[1] -eq '1') { Write-Output 'Остался незакрытый вызов. Перед новым вызовом ESP32 проверит его завершение.' }
        } elseif ($record -cmatch '^DL MENU view=\d+ linked=[01] ok=\d+ fail=\d+ age_ms=\d+ new=\d+ reused=\d+ new_ms=\d+ reuse_ms=\d+ free=\d+ floor=\d+$') {
            Write-Output $record
            return
        }
    }
    throw 'DotLink INFO timed out. Check that the device is in menu mode.'
}
try {
    $uart.Open()
    $until = [DateTime]::UtcNow.AddSeconds(24)
    $known = $false
    $retry = [DateTime]::MinValue
    while ([DateTime]::UtcNow -lt $until) {
        if ([DateTime]::UtcNow -ge $retry) {
            $uart.WriteLine('STATUS')
            $retry = [DateTime]::UtcNow.AddSeconds(2)
        }
        $line = Get-BridgeRecord
        if ($line -cin @('DL READY','DL OFFLINE')) {
            if ($PSCmdlet.ParameterSetName -ne 'Command' -or $Command -notin @('STATUS','INFO')) {
                throw 'DotLink detected. This command is for DitooBridge only. No settings sent.'
            }
            Write-Output $line
            Read-DotLinkReport
            return
        }
        if ($line -match '^STATUS v=\d+\.\d+\.\d+ configured=[01] wifi=[01] ntp=[01] radio=[01] auto=[01] ') {
            $known=$true
            Write-Output $line
            break
        }
    }
    if (!$known) { throw 'No idle DitooBridge or DotLink status on the selected port.' }
    if ($Command -eq 'INFO') { throw 'INFO requires DotLink. Use STATUS for DitooBridge.' }
    $setup=$PSCmdlet.ParameterSetName -in @('Setup','Private')
    if ($setup) {
        if ($line -notmatch ' profiles=\d+ slot=') { throw 'Multi-network firmware required. No settings sent.' }
        $bootstrap=$line -match ' configured=0 '
        # Only the specified local WLAN profile. No file export or command-line password.
        try {
            if ($PSCmdlet.ParameterSetName -eq 'Setup') {
                $profile = & netsh.exe wlan show profile "name=$WifiProfile" 'key=clear'
                if ($LASTEXITCODE -ne 0) { throw 'Cannot access this Wi-Fi profile.' }
                $field = $profile | Where-Object { $_ -match '^\s*(Key Content|Содержимое ключа)\s*:' } | Select-Object -First 1
                if (!$field) { throw 'Windows did not provide the Wi-Fi key.' }
                $key = $field -replace '^\s*(Key Content|Содержимое ключа)\s*: ?',''
                $WifiSsid=$WifiProfile
            } else {
                $key = [Net.NetworkCredential]::new('', $WifiKey).Password
            }
            $ssid = [Text.Encoding]::UTF8.GetBytes($WifiSsid)
            $secret = [Text.Encoding]::UTF8.GetBytes($key)
            if (!$ssid.Length -or $ssid.Length -gt 32 -or $secret.Length -lt 8 -or $secret.Length -gt 64) {
                throw 'Invalid SSID or key length.'
            }
            $uart.WriteLine('WIFI '+[Convert]::ToHexString($ssid)+' '+[Convert]::ToHexString($secret))
        } finally {
            if ($secret) { [Array]::Clear($secret,0,$secret.Length) }
            $profile=$field=$secret=$key=$null
        }
    } elseif ($Command -eq 'STATUS') { return }
    else { $uart.WriteLine($Command.ToUpperInvariant()) }

    $until = [DateTime]::UtcNow.AddSeconds($WaitSeconds)
    $acknowledged = $false
    while ([DateTime]::UtcNow -lt $until) {
        $line = Get-BridgeRecord
        if ($Command -eq 'PAGE' -and $line -like 'PAGE *') {
            Write-Output $line
            if ($line -eq 'PAGE OK') { return }
            if ($line -eq 'PAGE INCOMPLETE') { throw 'Display confirmation incomplete.' }
            continue
        }
        if ($Command -eq 'NETWORKS' -and $line -match '^PROFILES? ') {
            Write-Output $line
            if ($line -match '^PROFILES ') { return }
            continue
        }
        if ($line -notmatch '^(SAVED$|DITOO-BRIDGE |STATUS |WIFI (connected|lost|retry)|NTP |BLE |DITOO |CLOCK |SESSION |ERROR |PAUSED$|QUEUED$|WAIT USB |HFP |A2DP |STOPPED$|Guru Meditation|Backtrace:|assert failed|abort\(\)|E \(\d+\) BT_)') { continue }
        Write-Output $line
        if ($setup -and $line -eq 'SAVED' -and !$bootstrap) { return }
        if ($Command -eq 'ROAM' -and $line -match '^WIFI connected ') { return }
        if ($line -eq 'STOPPED') { return }
        if ($Command -eq 'PLAY' -and $line -match '^A2DP END ') { return }
        if ($Command -in @('AUDIO','DUPLEX') -and $line -match '^HFP END ') { return }
        if ($Command -in @('AUDIO','DUPLEX','PLAY') -and $line -notmatch '^ERROR |^HFP forced close|Guru Meditation|assert failed|abort\(') { continue }
        if ($line -match '^HFP forced close|Guru Meditation|assert failed|abort\(') { throw 'Bluetooth audio stopped unexpectedly.' }
        if ($line -match '^ERROR |^SESSION RETRY') { throw 'Bridge reported a problem.' }
        if ($line -match '^CLOCK .* ack=1$') { $acknowledged = $true }
        if ($line -eq 'SESSION OK') {
            if ($Command -eq 'ROAM' -or ($setup -and !$bootstrap)) { continue }
            if (($setup -or $Command -eq 'SYNC') -and !$acknowledged) { continue }
            return
        }
        if (!$setup -and ($line -eq 'PAUSED' -or ($Command -like 'CLOCK *' -and $line -like 'STATUS *'))) { return }
    }
    throw 'Timed out waiting for the bridge. Request STATUS to see current state.'
} finally {
    $uart.Dispose()
}
