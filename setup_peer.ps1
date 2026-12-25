# setup_peer.ps1 - Cai dat KM Peer (2 chieu, UIAccess, System Tray, Firewall, Auto-Start)
# Chay voi quyen Administrator (hoac qua cai_dat_peer.bat)

#Requires -RunAsAdministrator
param(
    [ValidateSet("auto", "pc", "laptop")]
    [string]$Role = "auto",
    [string]$PeerIP = "",
    [string]$PeerMac = "",
    [string]$PeerName = "",
    [string]$LocalName = "",
    [string]$Hotkey = "ALT+1",
    [string]$StartupDir = "",
    [switch]$NoPause
)

$ErrorActionPreference = 'Stop'

# Cau hinh mac dinh (KHONG hardcode IP/MAC ca nhan tren repo public)
# Truyen qua tham so -PeerIP / -PeerMac / -PeerName hoac luu trong peer.cfg local
$srcExe     = Join-Path $PSScriptRoot "km_peer.exe"
$localCfg   = Join-Path $PSScriptRoot "peer.cfg"
$installDir = Join-Path $env:ProgramFiles "KMPeer"
$destExe    = Join-Path $installDir "km_peer.exe"
$destCfg    = Join-Path $installDir "peer.cfg"
$certName   = "KM Peer Code Signing"

function Read-SimpleConfig {
    param([string]$Path)
    $map = @{}
    if (Test-Path $Path) {
        Get-Content -Path $Path -Encoding UTF8 | ForEach-Object {
            $line = $_.Trim()
            if ($line -and -not $line.StartsWith("#") -and -not $line.StartsWith(";") -and $line.Contains("=")) {
                $parts = $line -split "=", 2
                $map[$parts[0].Trim().ToUpperInvariant()] = $parts[1].Trim()
            }
        }
    }
    return $map
}

function Resolve-DeviceRole {
    param([string]$RequestedRole)

    if ($RequestedRole -ne "auto") {
        return $RequestedRole
    }

    $comp = $env:COMPUTERNAME.ToLowerInvariant()
    if ($comp -like "*laptop*" -or $comp -like "*notebook*") {
        return "laptop"
    }
    return "pc"
}

Write-Host "============================================================" -ForegroundColor Cyan
Write-Host "     KM PEER - CAI DAT CHIA SE PHIM/CHUOT/CLIPBOARD 2 CHIEU " -ForegroundColor Yellow
Write-Host "============================================================" -ForegroundColor Cyan

# 1. Xac dinh vai tro & doc cau hinh hien co (peer.cfg trong Program Files hoac thu muc repo)
$detectedRole = Resolve-DeviceRole -RequestedRole $Role
$existingCfg = Read-SimpleConfig -Path $destCfg
if ($existingCfg.Count -eq 0) {
    $existingCfg = Read-SimpleConfig -Path $localCfg
}

if ([string]::IsNullOrWhiteSpace($PeerIP) -and $existingCfg.ContainsKey("PEER_IP")) {
    $PeerIP = $existingCfg["PEER_IP"]
}
if ([string]::IsNullOrWhiteSpace($PeerMac) -and $existingCfg.ContainsKey("PEER_MAC")) {
    $PeerMac = $existingCfg["PEER_MAC"]
}
if ([string]::IsNullOrWhiteSpace($PeerName) -and $existingCfg.ContainsKey("PEER_NAME")) {
    $PeerName = $existingCfg["PEER_NAME"]
}
if ([string]::IsNullOrWhiteSpace($LocalName) -and $existingCfg.ContainsKey("LOCAL_NAME")) {
    $LocalName = $existingCfg["LOCAL_NAME"]
}
if ($Hotkey -eq "ALT+1" -and $existingCfg.ContainsKey("HOTKEY") -and $existingCfg["HOTKEY"]) {
    $Hotkey = $existingCfg["HOTKEY"]
}

if ([string]::IsNullOrWhiteSpace($PeerIP)) {
    if (-not $NoPause) {
        $PeerIP = (Read-Host "Nhap IP Tailscale/LAN cua may kia (vi du 100.x.x.x)").Trim()
    }
    if ([string]::IsNullOrWhiteSpace($PeerIP)) {
        Write-Host "[!] Thieu PEER_IP. Hay truyen -PeerIP <ip> hoac tao file peer.cfg truoc." -ForegroundColor Red
        if (-not $NoPause) { pause }
        exit 1
    }
}
if ([string]::IsNullOrWhiteSpace($PeerMac) -and -not $NoPause) {
    $inputMac = (Read-Host "Nhap dia chi MAC cua may kia de bat Wake-on-LAN (co the Enter bo qua)").Trim()
    if ($inputMac) { $PeerMac = $inputMac }
}
if ([string]::IsNullOrWhiteSpace($LocalName)) { $LocalName = $env:COMPUTERNAME }
if ([string]::IsNullOrWhiteSpace($PeerName))  { $PeerName  = $PeerIP }

Write-Host "[i] Vai tro phat hien : $($detectedRole.ToUpper()) ($LocalName)" -ForegroundColor White
Write-Host "[i] Peer ket noi      : $PeerName ($PeerIP)" -ForegroundColor White
Write-Host "[i] Peer MAC (WoL)    : $(if($PeerMac){$PeerMac}else{'Chua cau hinh'})" -ForegroundColor White
Write-Host "[i] Phim tat toggle   : $Hotkey" -ForegroundColor White

# 2. Kiem tra / Build km_peer.exe
if (-not (Test-Path $srcExe)) {
    Write-Host "[*] Chua thay km_peer.exe, dang thu bien dich tu ma nguon..." -ForegroundColor Cyan
    $buildBat = Join-Path $PSScriptRoot "build.bat"
    if (Test-Path $buildBat) {
        & cmd.exe /c "`"$buildBat`""
    }
    if (-not (Test-Path $srcExe)) {
        Write-Host "[!] Khong tim thay km_peer.exe va khong the tu build. Kiem tra lai repo hoac MinGW." -ForegroundColor Red
        if (-not $NoPause) { pause }
        exit 1
    }
}

# 3. Dung cac tien trinh cu & don shortcut Startup cu (tranh dung port 7777/7778)
Write-Host "`n[*] 1. Dung tien trinh cu & don auto-start cu..." -ForegroundColor Cyan
foreach ($procName in @("km_peer", "receiver", "sender", "audio_receiver", "audio_sender")) {
    Get-Process -Name $procName -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}
Start-Sleep -Milliseconds 800

$effectiveStartupDir = if (-not [string]::IsNullOrWhiteSpace($StartupDir)) {
    $StartupDir
} else {
    [Environment]::GetFolderPath('Startup')
}

foreach ($oldLnk in @("KM Receiver.lnk", "KM Sender.lnk", "KM Peer.lnk")) {
    $p = Join-Path $effectiveStartupDir $oldLnk
    if (Test-Path $p) {
        Remove-Item -Path $p -Force -ErrorAction SilentlyContinue
        Write-Host "    [-] Da xoa shortcut cu: $oldLnk" -ForegroundColor Gray
    }
}

# 4. Tao hoac tai su dung chung chi Code Signing (bat buoc cho UIAccess)
Write-Host "[*] 2. Cau hinh chung chi Code Signing (UIAccess)..." -ForegroundColor Cyan
Import-Module PKI -ErrorAction SilentlyContinue

$myStore = New-Object System.Security.Cryptography.X509Certificates.X509Store('My', 'CurrentUser')
$myStore.Open('ReadOnly')
$cert = $myStore.Certificates | Where-Object { $_.Subject -eq "CN=$certName" -and $_.HasPrivateKey } | Select-Object -First 1
$myStore.Close()

if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=$certName" `
        -CertStoreLocation Cert:\CurrentUser\My -NotAfter (Get-Date).AddYears(10)
    Write-Host "    [+] Da tao chung chi moi: $($cert.Thumbprint)" -ForegroundColor Green
} else {
    Write-Host "    [v] Su dung chung chi san co: $($cert.Thumbprint)" -ForegroundColor Green
}

foreach ($storeName in @('Root', 'TrustedPublisher')) {
    $store = New-Object System.Security.Cryptography.X509Certificates.X509Store($storeName, 'LocalMachine')
    $store.Open('ReadWrite')
    $exists = $store.Certificates | Where-Object { $_.Thumbprint -eq $cert.Thumbprint }
    if (-not $exists) {
        $store.Add($cert)
    }
    $store.Close()
}

# 5. Copy sang Program Files & ky so ban cai dat
Write-Host "[*] 3. Cai dat vao $installDir & ky so..." -ForegroundColor Cyan
if (-not (Test-Path $installDir)) {
    New-Item -ItemType Directory -Path $installDir -Force | Out-Null
}
Copy-Item -Path $srcExe -Destination $destExe -Force

$sig = Set-AuthenticodeSignature -FilePath $destExe -Certificate $cert
if ($sig.Status -ne 'Valid') {
    Write-Host "[!] Canh bao trang thai chu ky so: $($sig.Status) - $($sig.StatusMessage)" -ForegroundColor Yellow
} else {
    Write-Host "    [v] Da ky so hop le: $destExe" -ForegroundColor Green
}

# Ghi file cau hinh peer.cfg (UTF-8 khong BOM)
$cfgContent = @(
    "# KM Peer bidirectional configuration",
    "LOCAL_NAME=$LocalName",
    "PEER_NAME=$PeerName",
    "PEER_IP=$PeerIP",
    "PEER_MAC=$PeerMac",
    "HOTKEY=$Hotkey",
    "NOTIFY_ON_SWITCH=1",
    "PORT=7777",
    "CLIP_PORT=7778"
) -join "`r`n"
[System.IO.File]::WriteAllText($destCfg, $cfgContent + "`r`n", (New-Object System.Text.UTF8Encoding($false)))

# Cap quyen ghi peer.cfg cho Users de menu Tray co the luu tuy chon
& icacls.exe "$destCfg" /grant "Users:(M)" /Q | Out-Null
Write-Host "    [v] Da tao cau hinh: $destCfg" -ForegroundColor Green

# 6. Mo Windows Firewall cho UDP 7777 va TCP 7778
Write-Host "[*] 4. Cau hinh Windows Firewall (UDP 7777, TCP 7778)..." -ForegroundColor Cyan
$ruleNames = @(
    "KM Peer Inbound UDP 7777",
    "KM Peer Inbound TCP 7778",
    "KM Peer Outbound UDP 7777",
    "KM Peer Outbound TCP 7778"
)
foreach ($rn in $ruleNames) {
    Get-NetFirewallRule -DisplayName $rn -ErrorAction SilentlyContinue | Remove-NetFirewallRule -ErrorAction SilentlyContinue
}
New-NetFirewallRule -DisplayName "KM Peer Inbound UDP 7777"  -Direction Inbound  -Action Allow -Protocol UDP -LocalPort 7777  -Program $destExe -Profile Any | Out-Null
New-NetFirewallRule -DisplayName "KM Peer Inbound TCP 7778"  -Direction Inbound  -Action Allow -Protocol TCP -LocalPort 7778  -Program $destExe -Profile Any | Out-Null
New-NetFirewallRule -DisplayName "KM Peer Outbound UDP 7777" -Direction Outbound -Action Allow -Protocol UDP -RemotePort 7777 -Program $destExe -Profile Any | Out-Null
New-NetFirewallRule -DisplayName "KM Peer Outbound TCP 7778" -Direction Outbound -Action Allow -Protocol TCP -RemotePort 7778 -Program $destExe -Profile Any | Out-Null
Write-Host "    [v] Da mo cong Firewall cho km_peer.exe" -ForegroundColor Green

# 7. Dang ky tu dong khoi dong cung Windows (qua Startup folder de giu dung token UIAccess)
Write-Host "[*] 5. Dang ky tu khoi dong cung Windows..." -ForegroundColor Cyan
$shortcutPath = Join-Path $effectiveStartupDir "KM Peer.lnk"
$ws = New-Object -ComObject WScript.Shell
$sc = $ws.CreateShortcut($shortcutPath)
$sc.TargetPath = $destExe
$sc.WorkingDirectory = $installDir
$sc.Description = "KM Peer 2-way Keyboard/Mouse/Clipboard ($LocalName <-> $PeerName)"
$sc.Save()
Write-Host "    [v] Da tao Startup shortcut: $shortcutPath" -ForegroundColor Green

# 8. Khoi chay ngay thong qua explorer.exe (bao dam UIAccess + System Tray hien thi)
Write-Host "[*] 6. Khoi chay KM Peer..." -ForegroundColor Cyan
Start-Process explorer.exe -ArgumentList "`"$destExe`""
Start-Sleep -Seconds 2

$proc = Get-Process -Name km_peer -ErrorAction SilentlyContinue | Select-Object -First 1
if ($proc) {
    $udpOpen = Get-NetUDPEndpoint -LocalPort 7777 -ErrorAction SilentlyContinue | Where-Object { $_.OwningProcess -eq $proc.Id }
    $tcpOpen = Get-NetTCPConnection -LocalPort 7778 -State Listen -ErrorAction SilentlyContinue | Where-Object { $_.OwningProcess -eq $proc.Id }
    Write-Host "`n[v] THANH CONG! KM Peer dang chay ngam (PID: $($proc.Id))" -ForegroundColor Green
    Write-Host "    - UDP 7777 (Input/Heartbeat): $(if($udpOpen){'OPEN'}else{'CHECK'})" -ForegroundColor White
    Write-Host "    - TCP 7778 (Clipboard)      : $(if($tcpOpen){'LISTEN'}else{'CHECK'})" -ForegroundColor White
    Write-Host "    - Khay he thong (System Tray): Xam = cho may kia | Xanh la = san sang | Cam = dang dieu khien | Xanh duong = dang bi dieu khien" -ForegroundColor Cyan
} else {
    Write-Host "`n[!] Tien trinh km_peer chua thay chay. Hay thu mo thu cong: $destExe" -ForegroundColor Yellow
}

if (-not $NoPause) {
    Write-Host ""
    pause
}
