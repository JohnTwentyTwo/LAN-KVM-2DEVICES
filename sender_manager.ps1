# sender_manager.ps1 - Quan ly Profile IP va Cau hinh Tu khoi dong cho KM Sender
param(
    [string]$Action = "interactive",
    [string]$TargetIP = ""
)

$PSScriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Definition
$configFile = Join-Path $PSScriptRoot "sender_profiles.json"
$senderExe  = Join-Path $PSScriptRoot "sender.exe"
$startupDir = [Environment]::GetFolderPath('Startup')
$startupLnk = Join-Path $startupDir "KM Sender.lnk"

# Doc hoac khoi tao profile
function Get-Config {
    if (Test-Path $configFile) {
        try {
            $json = Get-Content -Raw -Path $configFile -Encoding UTF8 | ConvertFrom-Json
            return $json
        } catch {}
    }
    return [PSCustomObject]@{
        DefaultIP = ""
        Hotkey    = "ALT+1"
        Profiles  = @()
    }
}

function Save-Config($cfg) {
    $cfg | ConvertTo-Json -Depth 5 | Set-Content -Path $configFile -Encoding UTF8
    
    # Dong bo sang sender.cfg de tuong thich
    $cfgLines = @(
        "# Auto-generated configuration",
        "HOTKEY=$($cfg.Hotkey)",
        "DEFAULT_IP=$($cfg.DefaultIP)"
    )
    $cfgPath = Join-Path $PSScriptRoot "sender.cfg"
    $cfgLines | Set-Content -Path $cfgPath -Encoding UTF8
}

function Register-AutoStart($ip, $hotkey) {
    if (-not (Test-Path $senderExe)) {
        Write-Host "[!] Khong tim thay file sender.exe tai $senderExe" -ForegroundColor Red
        return
    }
    
    # Tao file VBS silent launcher de khong hien cua so console den khi khoi dong
    $vbsPath = Join-Path $PSScriptRoot "run_sender_silent.vbs"
    $vbsContent = "Set WshShell = CreateObject(""WScript.Shell"")" + [Environment]::NewLine + `
                  "WshShell.Run """" & ""$senderExe"" & """" & "" $ip --hotkey=$hotkey"", 0, False"
    Set-Content -Path $vbsPath -Value $vbsContent -Encoding ASCII

    $ws = New-Object -ComObject WScript.Shell
    $sc = $ws.CreateShortcut($startupLnk)
    $sc.TargetPath = "wscript.exe"
    $sc.Arguments = "`"$vbsPath`""
    $sc.WorkingDirectory = $PSScriptRoot
    $sc.Description = "KM Sender Auto-Start ($ip)"
    $sc.Save()
    
    Write-Host "[v] Da bat tu khoi dong cung Windows cho IP: $ip (Hotkey: $hotkey)" -ForegroundColor Green
    Write-Host "[i] Vi tri shortcut: $startupLnk" -ForegroundColor Gray
}

function Unregister-AutoStart {
    if (Test-Path $startupLnk) {
        Remove-Item -Path $startupLnk -Force
        Write-Host "[v] Da tat tu khoi dong cung Windows." -ForegroundColor Green
    } else {
        Write-Host "[i] Tinh nang tu khoi dong hien chua duoc bat." -ForegroundColor Yellow
    }
}

function Add-Or-Update-Profile($cfg, [string]$ip, [string]$name = "") {
    if ([string]::IsNullOrWhiteSpace($ip)) { return $cfg }
    
    $existing = $cfg.Profiles | Where-Object { $_.IP -eq $ip }
    if ($existing) {
        if (-not [string]::IsNullOrWhiteSpace($name)) {
            $existing.Name = $name
        }
    } else {
        if ([string]::IsNullOrWhiteSpace($name)) {
            $name = "Laptop ($ip)"
        }
        $newProfile = [PSCustomObject]@{
            Name = $name
            IP   = $ip
            LastConnected = (Get-Date).ToString("yyyy-MM-dd HH:mm:ss")
        }
        $cfg.Profiles += $newProfile
    }
    $cfg.DefaultIP = $ip
    Save-Config $cfg
    return $cfg
}

function Start-SenderApp($ip, $hotkey, [switch]$Silent) {
    if (-not (Test-Path $senderExe)) {
        Write-Host "[!] Khong tim thay file sender.exe!" -ForegroundColor Red
        pause
        return
    }
    
    $argsList = "$ip --hotkey=$hotkey"
    if ($Silent) {
        $vbsPath = Join-Path $PSScriptRoot "run_sender_silent.vbs"
        $vbsContent = "Set WshShell = CreateObject(""WScript.Shell"")" + [Environment]::NewLine + `
                      "WshShell.Run """" & ""$senderExe"" & """" & "" $argsList"", 0, False"
        Set-Content -Path $vbsPath -Value $vbsContent -Encoding ASCII
        Start-Process wscript.exe -ArgumentList "`"$vbsPath`""
        Write-Host "[v] KM Sender dang chay ngam voi IP: $ip (Hotkey: $hotkey)" -ForegroundColor Green
    } else {
        Write-Host "[*] Khoi chay KM Sender toi $ip (Hotkey: $hotkey)..." -ForegroundColor Cyan
        Start-Process $senderExe -ArgumentList $argsList -WorkingDirectory $PSScriptRoot
    }
}

# Xu ly truc tiep tu tham so dong lenh
if ($Action -eq "autostart-enable") {
    $cfg = Get-Config
    $ipToUse = if ($TargetIP) { $TargetIP } else { $cfg.DefaultIP }
    if (-not $ipToUse) {
        Write-Host "[!] Chua co IP mac dinh. Hay chay start_sender.bat de chon IP truoc." -ForegroundColor Red
        exit 1
    }
    Register-AutoStart $ipToUse $cfg.Hotkey
    exit 0
}

if ($Action -eq "autostart-disable") {
    Unregister-AutoStart
    exit 0
}

if ($Action -eq "run-default") {
    $cfg = Get-Config
    if (-not $cfg.DefaultIP) {
        Write-Host "[!] Chua co IP mac dinh." -ForegroundColor Red
        exit 1
    }
    Start-SenderApp $cfg.DefaultIP $cfg.Hotkey
    exit 0
}

# Menu Interactive
Clear-Host
$cfg = Get-Config
$autoStartStatus = if (Test-Path $startupLnk) { "[DANG BAT]" } else { "[TAT]" }

Write-Host "============================================================" -ForegroundColor Cyan
Write-Host "         KM SENDER - QUAN LY PROFILE IP & AUTO-START         " -ForegroundColor Yellow
Write-Host "============================================================" -ForegroundColor Cyan
Write-Host " [i] IP mac dinh hien tai : $(if($cfg.DefaultIP){$cfg.DefaultIP}else{'Chua co'})" -ForegroundColor White
Write-Host " [i] Phim tat chuyen doi  : $($cfg.Hotkey)" -ForegroundColor White
Write-Host " [i] Khoi dong cung Win   : $autoStartStatus" -ForegroundColor $(if(Test-Path $startupLnk){'Green'}else{'Gray'})
Write-Host "------------------------------------------------------------" -ForegroundColor DarkGray

if ($cfg.Profiles.Count -gt 0) {
    Write-Host "Danh sach Profile da luu:" -ForegroundColor Yellow
    for ($i = 0; $i -lt $cfg.Profiles.Count; $i++) {
        $p = $cfg.Profiles[$i]
        $isDef = if ($p.IP -eq $cfg.DefaultIP) { " (Mac dinh)" } else { "" }
        Write-Host "  [$($i+1)] $($p.Name) -> $($p.IP)$isDef" -ForegroundColor White
    }
    Write-Host "------------------------------------------------------------" -ForegroundColor DarkGray
}

Write-Host "Tuy chon:" -ForegroundColor Yellow
if ($cfg.DefaultIP) {
    Write-Host "  [Enter] Chay ngay voi IP mac dinh ($($cfg.DefaultIP))" -ForegroundColor Green
}
Write-Host "  [1-$($cfg.Profiles.Count)] Chon profile tu danh sach" -ForegroundColor White
Write-Host "  [N]     Nhap dia chi IP moi" -ForegroundColor White
Write-Host "  [A]     Bat/Tat tu khoi dong cung Windows (Auto-Start)" -ForegroundColor White
Write-Host "  [H]     Doi phim tat toggle (Hotkey)" -ForegroundColor White
Write-Host "  [Q]     Thoat" -ForegroundColor Gray
Write-Host "------------------------------------------------------------" -ForegroundColor DarkGray

$choice = Read-Host "Nhap lua chon cua Anh"
$choice = $choice.Trim()

if ([string]::IsNullOrWhiteSpace($choice)) {
    if ($cfg.DefaultIP) {
        Start-SenderApp $cfg.DefaultIP $cfg.Hotkey
    } else {
        Write-Host "[!] Chua co IP nao duoc luu. Vui long nhap IP moi." -ForegroundColor Yellow
        $newIp = Read-Host "Nhap IP Laptop/May nhan"
        if ($newIp) {
            $cfg = Add-Or-Update-Profile $cfg $newIp.Trim()
            Start-SenderApp $newIp.Trim() $cfg.Hotkey
        }
    }
    exit 0
}

if ($choice -match '^[0-9]+$') {
    $idx = [int]$choice - 1
    if ($idx -ge 0 -and $idx -lt $cfg.Profiles.Count) {
        $selectedIp = $cfg.Profiles[$idx].IP
        $cfg.DefaultIP = $selectedIp
        Save-Config $cfg
        Start-SenderApp $selectedIp $cfg.Hotkey
        exit 0
    }
}

if ($choice -eq 'N' -or $choice -eq 'n') {
    $newIp = Read-Host "Nhap IP Laptop/May nhan"
    if ($newIp) {
        $profileName = ReadHostOptional "Ten goi nho cho thiet bi nay (hoac bo trong)"
        $cfg = Add-Or-Update-Profile $cfg $newIp.Trim() $profileName
        Start-SenderApp $newIp.Trim() $cfg.Hotkey
    }
    exit 0
}

if ($choice -eq 'A' -or $choice -eq 'a') {
    if (Test-Path $startupLnk) {
        Unregister-AutoStart
    } else {
        $ipToUse = $cfg.DefaultIP
        if (-not $ipToUse) {
            $ipToUse = Read-Host "Nhap IP Laptop de dat tu khoi dong"
            if ($ipToUse) {
                $cfg = Add-Or-Update-Profile $cfg $ipToUse.Trim()
            }
        }
        if ($ipToUse) {
            Register-AutoStart $ipToUse $cfg.Hotkey
        }
    }
    pause
    exit 0
}

if ($choice -eq 'H' -or $choice -eq 'h') {
    Write-Host "Vi du: ALT+1, ALT+2, CTRL+SHIFT+K, F12, ALT+C" -ForegroundColor Gray
    $newHotkey = Read-Host "Nhap phim tat moi (Mac dinh: ALT+1)"
    if ($newHotkey) {
        $cfg.Hotkey = $newHotkey.Trim().ToUpper()
        Save-Config $cfg
        Write-Host "[v] Da cap nhat phim tat: $($cfg.Hotkey)" -ForegroundColor Green
        if (Test-Path $startupLnk) {
            Register-AutoStart $cfg.DefaultIP $cfg.Hotkey
        }
    }
    pause
    exit 0
}

function ReadHostOptional($prompt) {
    $val = Read-Host $prompt
    return $val.Trim()
}
