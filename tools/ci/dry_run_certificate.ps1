# The Windows dry run's certificate (docs/development.md "Packaging"): CN=JAGE dry run with a code signing use, made for one packaging run and removed after it.
# make: removes what an earlier run left, then a key the machine store holds and nobody can export (an OpenSSH sign-in has no user key store:
# NTE_PERM), the certificate in CurrentUser\My for signtool, its public part in LocalMachine\Root because codesign::sign verifies through the
# system's roots and CurrentUser\Root, which also lists the machine's roots, refuses a change over OpenSSH; valid for one hour. remove: every
# CN=JAGE dry run certificate and its key.
param([Parameter(Mandatory = $true)][ValidateSet('make', 'remove')][string]$Action)
$ErrorActionPreference = 'Stop'
$subject = 'CN=JAGE dry run'
$stores = 'Cert:\CurrentUser\My', 'Cert:\CurrentUser\Root', 'Cert:\LocalMachine\My', 'Cert:\LocalMachine\Root'
$keys = Join-Path $env:ProgramData 'Microsoft\Crypto\Keys'
function Get-KeyName($c) {
    try { return [Security.Cryptography.X509Certificates.RSACertificateExtensions]::GetRSAPrivateKey($c).Key.UniqueName } catch { return $null }
}
function Remove-DryRun {
    $names = @()
    foreach ($c in @(Get-ChildItem $stores | Where-Object Subject -eq $subject)) {
        if ($c.HasPrivateKey) { $n = Get-KeyName $c; if ($n) { $names += $n } }
    }
    foreach ($c in @(Get-ChildItem Cert:\CurrentUser\My, Cert:\LocalMachine\My | Where-Object Subject -eq $subject)) { Remove-Item -LiteralPath $c.PSPath -DeleteKey }
    foreach ($c in @(Get-ChildItem Cert:\LocalMachine\Root | Where-Object Subject -eq $subject)) { Remove-Item -LiteralPath $c.PSPath }
    foreach ($n in $names) { Remove-Item -LiteralPath (Join-Path $keys $n) -Force -ErrorAction SilentlyContinue }
    $left = @(Get-ChildItem $stores | Where-Object Subject -eq $subject).Count
    $keysLeft = @($names | Where-Object { Test-Path -LiteralPath (Join-Path $keys $_) }).Count
    Write-Output "dry-run certificates left: $left, keys left: $keysLeft of $($names.Count)"
    if ($left -ne 0 -or $keysLeft -ne 0) { exit 1 }
}
if ($Action -eq 'remove') { Remove-DryRun; exit 0 }
Remove-DryRun | Out-Null
$c = New-SelfSignedCertificate -Type CodeSigningCert -Subject $subject -CertStoreLocation Cert:\LocalMachine\My -KeyExportPolicy NonExportable -NotAfter (Get-Date).AddHours(1)
$u = New-Object Security.Cryptography.X509Certificates.X509Store('My', 'CurrentUser'); $u.Open('ReadWrite'); $u.Add($c); $u.Close()
$r = New-Object Security.Cryptography.X509Certificates.X509Store('Root', 'LocalMachine'); $r.Open('ReadWrite'); $r.Add([Security.Cryptography.X509Certificates.X509Certificate2]::new($c.RawData)); $r.Close()
Remove-Item -LiteralPath ('Cert:\LocalMachine\My\' + $c.Thumbprint)
Write-Output "dry-run certificate $($c.Thumbprint), key not exportable, valid until $($c.NotAfter.ToUniversalTime().ToString('u'))"
