# Asks a Chromatic with BlueTunes which board it has and which FPGA file is running.
# It only reads: nothing on the Chromatic is changed. The BlueTunes installer runs it at the end.
#   powershell -NoProfile -ExecutionPolicy Bypass -File check-chromatic.ps1 [-Port COM4]
# Exit code: 0 = everything matches, 2 = another FPGA version answered, 3 = no answer.
param([string]$Port = '', [string]$Fpga = '18.53', [int]$Seconds = 120, [switch]$FunctionsOnly)

# The FPGA's version message in the output of the console command "fpgarxtrace":
# 8f 06 02, then 16 bits: bit 13 newer board (18.51+), bits 6-11 minor version, bits 0-5 major version.
function Read-VersionMessage([string]$Text) {
    foreach ($line in [regex]::Matches($Text, 'FPGA_RX_TRACE[^\r\n]*data=([0-9a-f]+)[\r\n]')) {
        $m = [regex]::Match($line.Groups[1].Value, '^(?:[0-9a-f]{2})*?8f0602([0-9a-f]{4})')
        if (-not $m.Success) { continue }
        $value = [Convert]::ToInt32($m.Groups[1].Value, 16)
        $major = $value -band 63
        $minor = ($value -shr 6) -band 63
        $board = 'unknown'
        if ($major -gt 18 -or ($major -eq 18 -and $minor -ge 51)) {
            if ($value -band 0x2000) { $board = 'newer' } else { $board = 'older' }
        }
        New-Object PSObject -Property @{ Version = "$major.$minor"; Board = $board }
    }
}

function Find-ChromaticPort {
    $p = @(Get-CimInstance Win32_PnPEntity -Filter "DeviceID LIKE '%VID_374E&PID_0101%'" -ErrorAction SilentlyContinue |
        ForEach-Object { if ($_.Name -match '\((COM\d+)\)') { $Matches[1] } })
    if ($p.Count -ge 1) { $p[0] }
}

if ($FunctionsOnly) { return }

$serial = $null
$last = $null
$found = $null
$end = (Get-Date).AddSeconds($Seconds)
while (-not $found -and (Get-Date) -lt $end) {
    try {
        if ($serial -eq $null) {
            $name = $Port
            if ($name -notmatch '^COM\d+$') { $name = Find-ChromaticPort }
            if (-not $name) { Start-Sleep -Milliseconds 700; continue }
            $serial = New-Object System.IO.Ports.SerialPort $name, 115200
            # Both lines off: they are wired to the ESP32's reset and boot pins.
            $serial.DtrEnable = $false
            $serial.RtsEnable = $false
            $serial.WriteTimeout = 1000
            $serial.Open()
            $serial.Write("`r")
            Start-Sleep -Milliseconds 200
            $text = ''
        }
        $serial.Write("fpgarxtrace`r")
        Start-Sleep -Milliseconds 230
        $text += $serial.ReadExisting()
        foreach ($answer in @(Read-VersionMessage $text)) {
            $last = $answer
            if ($answer.Version -eq $Fpga) { $found = $answer }
        }
        if ($text.Length -gt 4000) { $text = $text.Substring($text.Length - 1000) }
    } catch {
        # Switched off, unplugged or still starting: try again.
        if ($serial -ne $null) { try { $serial.Dispose() } catch { } }
        $serial = $null
        Start-Sleep -Milliseconds 700
    }
}
if ($serial -ne $null) { try { $serial.Dispose() } catch { } }

if ($found) {
    Write-Host "  FPGA file: $($found.Version) - correct"
    if ($found.Board -eq 'newer') {
        Write-Host '  Board:     newer (switched cartridge slot power, battery temperature sensor)'
    } elseif ($found.Board -eq 'older') {
        Write-Host '  Board:     older (the original design)'
    } else {
        Write-Host '  Board:     not reported'
    }
    exit 0
}
if ($last) {
    Write-Host "  FPGA file: $($last.Version), but this BlueTunes needs $Fpga."
    exit 2
}
Write-Host '  No answer from the Chromatic.'
exit 3
