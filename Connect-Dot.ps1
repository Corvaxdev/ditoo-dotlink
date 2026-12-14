[CmdletBinding()]
param(
 [Parameter(Mandatory=$true)][ValidateSet("ACCOUNT","NEGOTIATE")][string]$Mode,
 [Parameter(Mandatory)] [string]$Port
)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
$dev=Get-PnpDevice -Class Ports -PresentOnly | Where-Object { $_.FriendlyName -like "*($Port)" }
if ($dev.InstanceId -ne 'USB\VID_10C4&PID_EA60\0001' -or $dev.Status -ne 'OK'){throw 'Expected Ditoo ESP32 board not found'}
$uart=[System.IO.Ports.SerialPort]::new($Port,115200)
$uart.DtrEnable=$uart.RtsEnable=$false
$uart.ReadTimeout=175
$uart.WriteTimeout=1000
$win=[Windows.Forms.Form]::new()
$win.Text='Ditoo  •  ESP32  —  Вход через OpenAI'
$win.StartPosition='CenterScreen'
$win.FormBorderStyle='FixedDialog'
$win.AutoScaleMode='Dpi'
$win.ClientSize=[Drawing.Size]::new(552,318)
$win.MaximizeBox=$false
$win.MinimizeBox=$true
$win.TopMost=$true
$win.BackColor=[Drawing.Color]::FromArgb(249,250,252)
function Add-DotPromptText([string]$text,[int]$y,[int]$height,[int]$size,[string]$family='Segoe UI'){
 $label=[Windows.Forms.Label]::new()
 $label.Text=$text
 $label.AutoSize=$false
 $label.SetBounds(14,$y,524,$height)
 $label.TextAlign='MiddleCenter'
 $label.Font=[Drawing.Font]::new($family,$size)
 $label.ForeColor=[Drawing.Color]::FromArgb(20,37,48)
 $win.Controls.Add($label)
 return $label
}
$null=Add-DotPromptText 'Подключение ESP32 к твоему Dot' 10 38 16
$explain=if ($Mode -eq 'NEGOTIATE') {'Проверка доступа и один короткий вызов без микрофона.'}else {'Только проверка доступа к твоему Dot.'}
$null=Add-DotPromptText $explain 48 32 11
$link=[Windows.Forms.LinkLabel]::new()
$link.SetBounds(14,86,524,32); $link.TextAlign='MiddleCenter'
$link.Font=[Drawing.Font]::new('Segoe UI',13)
$link.Text='https://auth.openai.com/codex/device'
$link.Add_LinkClicked({Start-Process -FilePath 'https://auth.openai.com/codex/device';$win.TopMost=$false})
$win.Controls.Add($link)
$code=Add-DotPromptText '' 125 64 30 'Consolas'
$code.ForeColor=[Drawing.Color]::FromArgb(0,104,89)
$null=Add-DotPromptText 'Введи код только на странице OpenAI. При входе будет указан Codex. ESP32 сохранит этот вход до отзыва доступа. Не отправляй код в чат.' 190 66 10
$cancel=[Windows.Forms.Button]::new();$cancel.Text='Отменить'
$cancel.SetBounds(213,268,126,32);$cancel.Add_Click({$win.Close()});$win.Controls.Add($cancel)
$visible=$false;$sent=$false;$done=$false;$interrupted=$false
$expectedMode=if($Mode -eq 'ACCOUNT'){4}else{5}
$commissioning=$false
try {
 $uart.Open()
 $uart.DiscardInBuffer()
 $uart.WriteLine('STATUS')
 $start=[DateTime]::UtcNow
 $end=$start.AddSeconds(35)
 $poll=$start.AddSeconds(4)
 while([DateTime]::UtcNow -lt $end){
   [System.Windows.Forms.Application]::DoEvents()
   if ($visible -and $win.IsDisposed) {
      $uart.WriteLine('!');$visible=$false;$interrupted=$true
      'DL CANCEL requested';$end=[DateTime]::UtcNow.AddSeconds(40)
   }
   if(!$sent -and [DateTime]::UtcNow -gt $poll){
     $uart.WriteLine('STATUS');$poll=[DateTime]::UtcNow.AddSeconds(4)
   }
   try{$line=$uart.ReadLine().Trim()}catch [TimeoutException]{continue}
   if($line -eq 'DL READY' -and !$sent) {
     $sent=$true;$uart.WriteLine($Mode);$end=[DateTime]::UtcNow.AddSeconds(135)
     'DL START';continue
   }
   if($line -eq 'DL OFFLINE'){throw 'No WiFi or no time sync'}
   if($sent -and !$visible -and !$interrupted -and $line -cmatch '^USERCODE ([a-zA-Z0-9_-]{4,25})$'){
     $code.Text=$Matches[1];$Matches=$null;$line=$null
     $win.Show(); $win.Activate();$win.Refresh()
     $visible=$true;$end=[DateTime]::UtcNow.AddSeconds(980)
     'DL SHOWN';continue
   }
   if($line -match '^DL (APPROVAL|LOGIN|END) ' -and $visible) {
      $code.Text='';$win.Hide();$visible=$false;$end=[DateTime]::UtcNow.AddSeconds(105)
   }
   if($line -match '^DL (DEVICE|APPROVAL|LOGIN|PERSIST|RESUME|STORE|BOUND|PRIMARY|PERSONAL|CATALOG|CREATE|ANSWER|CHECK_APP|OFFER|STOP|END|BOOT)( [A-Za-z0-9=_ .-]{0,132})?$'){
     $line
     if ($line.StartsWith('DL END ')){$done=$true;break}
     if ($sent -and $line.StartsWith('DL BOOT ')){
       if(!$commissioning -and $line -match " mode=$expectedMode$"){ $commissioning=$true;continue }
       throw 'Device restarted before completion'
     }
   }
 }
 if(!$done){if($sent){$uart.WriteLine('!')};throw 'Device did not complete in time'}
} finally {
 if(!$win.IsDisposed){$code.Text='';$win.Close();$win.Dispose()}
 $uart.Dispose()
}
