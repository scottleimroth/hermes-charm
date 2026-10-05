# Capture the charm's USB serial log for N seconds (optionally resetting it first into the app).
#   powershell -File charm-serial.ps1 -Port COM8 -Seconds 150 -Out boot-log-110.txt -Reset
param([string]$Port = "COM8", [int]$Seconds = 150, [string]$Out = "boot-log.txt", [switch]$Reset)
$sp = New-Object System.IO.Ports.SerialPort $Port, 115200, 'None', 8, 'One'
$sp.ReadTimeout = 200
$sp.DtrEnable = $false
$sp.RtsEnable = $false
$sp.Open()
if ($Reset) {   # USB-Serial/JTAG: RTS high + DTR low = chip reset; release RTS with DTR low = normal boot
  $sp.DtrEnable = $false; $sp.RtsEnable = $true; Start-Sleep -Milliseconds 120
  $sp.RtsEnable = $false
}
$sw = [System.IO.StreamWriter]::new($Out, $false, [System.Text.Encoding]::UTF8)
$end = (Get-Date).AddSeconds($Seconds)
$buf = New-Object byte[] 4096
while ((Get-Date) -lt $end) {
  try {
    $n = $sp.Read($buf, 0, $buf.Length)
    if ($n -gt 0) { $sw.Write([System.Text.Encoding]::UTF8.GetString($buf, 0, $n)); $sw.Flush() }
  } catch [System.TimeoutException] { }
  catch { Start-Sleep -Milliseconds 500; try { if (-not $sp.IsOpen) { $sp.Open() } } catch { } }
}
$sw.Close(); $sp.Close()
"captured to $Out"
