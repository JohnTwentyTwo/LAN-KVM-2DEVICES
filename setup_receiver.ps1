# setup_receiver.ps1 - Tu dong tao chung chi, ky so va cai dat receiver.exe tren Laptop
# Chay script bang quyen Administrator tren Laptop

#Requires -RunAsAdministrator
$ErrorActionPreference = 'Stop'

$src = "$PSScriptRoot\receiver.exe"
$installDir = "$env:ProgramFiles\KMReceiver"
$dest = "$installDir\receiver.exe"
$certName = 'KM Receiver Code Signing'

if (-not (Test-Path $src)) {
    Write-Host "[!] Khong tim thay file receiver.exe trong thu muc hien tai." -ForegroundColor Red
    pause
    exit 1
}

Write-Host "[*] 1. Tao chung chi Code Signing..." -ForegroundColor Cyan
Import-Module PKI -ErrorAction SilentlyContinue

$myStore = New-Object System.Security.Cryptography.X509Certificates.X509Store('My', 'CurrentUser')
$myStore.Open('ReadOnly')
$cert = $myStore.Certificates | Where-Object { $_.Subject -eq "CN=$certName" -and $_.HasPrivateKey } | Select-Object -First 1
$myStore.Close()

if (-not $cert) {
    $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=$certName" `
        -CertStoreLocation Cert:\CurrentUser\My -NotAfter (Get-Date).AddYears(10)

    # Them vao Trusted Root & Trusted Publisher de Windows tin cay UIAccess
    $rootStore = New-Object System.Security.Cryptography.X509Certificates.X509Store('Root', 'LocalMachine')
    $rootStore.Open('ReadWrite')
    $rootStore.Add($cert)
    $rootStore.Close()

    $pubStore = New-Object System.Security.Cryptography.X509Certificates.X509Store('TrustedPublisher', 'LocalMachine')
    $pubStore.Open('ReadWrite')
    $pubStore.Add($cert)
    $pubStore.Close()
    Write-Host "[v] Da tao va tin cay chung chi." -ForegroundColor Green
} else {
    Write-Host "[v] Su dung chung chi da ton tai: $($cert.Thumbprint)" -ForegroundColor Green
}

Write-Host "[*] 2. Ky so cho receiver.exe bang Set-AuthenticodeSignature..." -ForegroundColor Cyan
Set-AuthenticodeSignature -FilePath $src -Certificate $cert | Out-Null
Write-Host "[v] Da ky so thanh cong." -ForegroundColor Green

Write-Host "[*] 3. Cai dat vao Program Files..." -ForegroundColor Cyan
Get-Process receiver -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 1

if (-not (Test-Path $installDir)) {
    New-Item -ItemType Directory -Path $installDir -Force | Out-Null
}
Copy-Item $src $dest -Force
Write-Host "[v] Da copy vao: $dest" -ForegroundColor Green

Write-Host "[*] 4. Tao loi tat khoi dong cung Windows..." -ForegroundColor Cyan
$startupDir = [Environment]::GetFolderPath('Startup')
$shortcutPath = Join-Path $startupDir 'KM Receiver.lnk'
$ws = New-Object -ComObject WScript.Shell
$sc = $ws.CreateShortcut($shortcutPath)
$sc.TargetPath = $dest
$sc.WorkingDirectory = $installDir
$sc.Description = 'Keyboard/Mouse receiver with UIAccess'
$sc.Save()
Write-Host "[v] Da tao shortcut Startup: $shortcutPath" -ForegroundColor Green

Write-Host "[*] 5. Khoi chay receiver..." -ForegroundColor Cyan
Start-Process explorer.exe $dest
Start-Sleep -Seconds 2

$proc = Get-Process receiver -ErrorAction SilentlyContinue
if ($proc) {
    Write-Host "`n[v] THANH CONG! Receiver dang chay ngam (PID: $($proc.Id))." -ForegroundColor Green
} else {
    Write-Host "`n[!] Chuong trinh chua khoi dong, hay khoi chay thu cong tai: $dest" -ForegroundColor Yellow
}
pause
