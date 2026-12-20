[CmdletBinding(DefaultParameterSetName = 'Record')]
param(
    [Parameter(ParameterSetName = 'Record', Position = 0)]
    [ValidatePattern('^COM[0-9]+$')]
    [string]$Port,

    [Parameter(ParameterSetName = 'Upload', Mandatory)]
    [ValidatePattern('^lcd-[0-9]{8}-[0-9]{6}-[0-9]{3}-COM[0-9]+\.log$')]
    [string]$Upload
)

$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot

function Invoke-Git {
    $result = & git @args
    if ($LASTEXITCODE -ne 0) { throw "Git failed: git $args" }
    $result
}

if ($Upload) {
    $path = Join-Path 'logs' $Upload
    $file = Get-Item -LiteralPath $path
    if ($file.Length -eq 0 -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'Select a non-empty regular capture file.'
    }
    if ((Invoke-Git branch --show-current) -ne 'main') { throw 'Switch to main first.' }
    Invoke-Git fetch origin main
    if ((Invoke-Git rev-parse HEAD) -ne (Invoke-Git rev-parse FETCH_HEAD)) {
        throw 'Local and remote main differ. Sync them before uploading.'
    }
    if (Invoke-Git diff --cached --name-only) { throw 'Commit or unstage existing staged files first.' }
    Write-Host "Review $path ($($file.Length) bytes) for sensitive data before sharing."
    Write-Host 'Destination: origin/main'
    if ((Read-Host 'Type PUSH to commit and upload only this log') -cne 'PUSH') {
        Write-Host 'Cancelled. No log staged or sent.'
        return
    }
    Invoke-Git add -f -- $path
    Invoke-Git commit --only -m "Record LCD serial diagnostics: $Upload" -- $path
    Invoke-Git push origin HEAD:main
    return
}

if (!$Port) {
    $ports = [IO.Ports.SerialPort]::GetPortNames()
    if (!$ports.Count) { throw 'No COM ports found. Connect the board or specify -Port COM26 to wait.' }
    Write-Host "Available: $($ports -join ', ')"
    Get-CimInstance Win32_PnPEntity -Filter "Name LIKE '%(COM%)'" |
        Select-Object -ExpandProperty Name | Out-Host
    $selection = Read-Host 'Enter ESP32 port (e.g. COM26)'
    if ($selection -notin $ports) { throw "Unknown port: $selection" }
    $Port = $selection
}
$Port = $Port.ToUpperInvariant()
$name = "lcd-$(Get-Date -Format 'yyyyMMdd-HHmmss-fff')-$Port.log"
$folder = [IO.Directory]::CreateDirectory((Join-Path $PSScriptRoot 'logs'))
$path = Join-Path $folder.FullName $name
$utf8 = [Text.UTF8Encoding]::new($false)
$serial = [IO.Ports.SerialPort]::new($Port, 115200)
$serial.Encoding = $utf8
$serial.DtrEnable = $false
$serial.RtsEnable = $false
$writer = [IO.StreamWriter]::new($path, $false, $utf8)
$writer.AutoFlush = $true

function Write-Record([string]$Text) {
    $line = "$(Get-Date -Format 'yyyy-MM-dd HH:mm:ss.fff zzz') $Text"
    $writer.WriteLine($line)
    Write-Host $line
}

function Write-DeviceLine([string]$Text) {
    $Text = $Text -replace '\x1b\[[0-9;]*m', ''
    # Earlier firmware printed the settings password in its ready banner.
    if ($Text -match '\u8f93\u5165\u5bc6\u7801\s+\S+') { $Text = '[ready banner omitted]' }
    Write-Record "RX $Text"
}

$pending = ''
$connected = $false
$portCheck = [Diagnostics.Stopwatch]::StartNew()
try {
    Write-Host "Saving: $path"
    Write-Record "START $Port 115200 8N1 | N=normal S=snow B=black R=reset Q=quit"
    while ($true) {
        if ([Console]::KeyAvailable) {
            $key = [Console]::ReadKey($true).Key
            if ($key -eq 'Q') { break }
            switch ($key) {
                'N' { Write-Record 'MARK NORMAL' }
                'S' { Write-Record 'MARK SNOW' }
                'B' { Write-Record 'MARK BLACK' }
                'R' { Write-Record 'MARK RESET' }
            }
        }
        $wasConnected = $connected
        try {
            if (!$connected) {
                if ($Port -notin [IO.Ports.SerialPort]::GetPortNames()) {
                    Start-Sleep -Milliseconds 250
                    continue
                }
                $serial.Open()
                $connected = $true
                $portCheck.Restart()
            } elseif ($portCheck.ElapsedMilliseconds -ge 500) {
                $portCheck.Restart()
                if ($Port -notin [IO.Ports.SerialPort]::GetPortNames()) {
                    throw [IO.IOException]::new('Port removed')
                }
            }
            $chunk = $serial.ReadExisting()
        } catch [UnauthorizedAccessException] {
            throw "Cannot open $Port. Close IDF Monitor and other serial tools first."
        } catch [IO.IOException], [InvalidOperationException] {
            if ($pending) { Write-DeviceLine $pending; $pending = '' }
            Write-Record "DISCONNECTED $Port : $($_.Exception.Message) Retrying..."
            $serial.Close()
            $connected = $false
            Start-Sleep -Milliseconds 500
            continue
        }
        if (!$wasConnected) {
            Write-Record "CONNECTED $Port"
        }
        if ($chunk.Length) {
            $lines = ($pending + $chunk) -split '\r?\n'
            $pending = $lines[-1]
            for ($i = 0; $i -lt $lines.Count - 1; $i++) { Write-DeviceLine $lines[$i] }
        } else {
            Start-Sleep -Milliseconds 30
        }
    }
} finally {
    try {
        if ($pending) { Write-DeviceLine $pending }
        Write-Record 'STOP'
    } finally {
        $writer.Dispose()
        $serial.Dispose()
    }
    Write-Host "After review: powershell.exe -NoProfile -File .\serial.ps1 -Upload $name"
}
