[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Port,
  [Parameter(Mandatory)][string]$Path
)
# USB provisioning is separate from build, flash, UART and network startup.
# No key argument, terminal echo, file copies, or telemetry of input values.
$ErrorActionPreference='Stop'
function Wait-DitooLiveReply([string]$Expected) {
  $end=[DateTime]::UtcNow.AddSeconds(3)
  while([DateTime]::UtcNow -lt $end){
    try {
      $reply=$device.ReadLine().TrimEnd()
      if($reply -cmatch $Expected){return}
      if($reply -cmatch '^PAIR KEY (FAILED|TIMEOUT)$'){break}
    } catch [System.TimeoutException] {continue}
  }
  throw 'Missing expected response from the idle DitooLive S3. No retry.'
}
$device=[System.IO.Ports.SerialPort]::new($Port,115200)
$device.DtrEnable=$false
$device.RtsEnable=$false
$device.ReadTimeout=250
$device.WriteTimeout=1000
try {
  $device.Open()
  Start-Sleep -Milliseconds 80
  $device.DiscardInBuffer()
  $device.WriteLine('INFO')
  Wait-DitooLiveReply '^PAIR INFO role=S3 rxpin=6 txpin=11 baud=921600 .* test=0 '
  Wait-DitooLiveReply '^PAIR LIVE v=1 key=[01] sdk=[01] busy=0 active=0 '
  $secret=[IO.File]::ReadAllText((Get-Item -LiteralPath $Path).FullName).Trim()
  if($secret -cnotmatch '\Ask-proj-[A-Za-z0-9_-]{32,247}\z'){throw 'Expected one project API key in the selected file.'}
  $device.WriteLine('LIVEKEY')
  Wait-DitooLiveReply '^PAIR KEY WAIT$'
  $device.WriteLine($secret)
  Wait-DitooLiveReply '^PAIR KEY SAVED$'
  Write-Output 'DitooLive S3 verified NVS readback and initialized the SDK. No API session requested.'
} finally {
  $secret=$null
  $device.Dispose()
}
