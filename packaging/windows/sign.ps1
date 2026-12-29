# SPDX-License-Identifier: GPL-3.0-only
param(
    [Parameter(Mandatory)][string]$Installer,
    [Parameter(Mandatory)][string]$SignTool,
    [Parameter(Mandatory)][string]$Dlib
)
$ErrorActionPreference = 'Stop'
foreach ($name in 'AZURE_TENANT_ID', 'AZURE_CLIENT_ID', 'AZURE_CLIENT_SECRET',
                   'TRUSTED_SIGNING_ENDPOINT', 'TRUSTED_SIGNING_ACCOUNT', 'TRUSTED_SIGNING_CERT_PROFILE') {
    if (![Environment]::GetEnvironmentVariable($name)) { throw "Missing signing environment variable: $name" }
}
$source = Get-Item -LiteralPath $Installer
if ($source.Name -notmatch '^Hotsplice-.+-windows-x86_64-unsigned\.exe$') {
    throw 'Supply the unsigned Hot/Splice Windows installer.'
}
$output = $source.FullName -replace '-unsigned\.exe$', '.exe'
if ((Test-Path -LiteralPath $output) -or (Test-Path -LiteralPath "$output.sha256")) {
    throw 'The signed output or checksum already exists.'
}
$work = Join-Path $source.DirectoryName ('.sign-' + [Guid]::NewGuid())
New-Item -ItemType Directory -Path $work | Out-Null
try {
    $metadata = Join-Path $work 'metadata.json'
    @{
        Endpoint = $env:TRUSTED_SIGNING_ENDPOINT
        CodeSigningAccountName = $env:TRUSTED_SIGNING_ACCOUNT
        CertificateProfileName = $env:TRUSTED_SIGNING_CERT_PROFILE
        ExcludeCredentials = @(
            'ManagedIdentityCredential', 'WorkloadIdentityCredential', 'SharedTokenCacheCredential',
            'VisualStudioCredential', 'VisualStudioCodeCredential', 'AzureCliCredential',
            'AzurePowerShellCredential', 'AzureDeveloperCliCredential', 'InteractiveBrowserCredential'
        )
    } | ConvertTo-Json | Set-Content -LiteralPath $metadata -Encoding ASCII
    $candidate = Join-Path $work 'installer.exe'
    Copy-Item -LiteralPath $source.FullName -Destination $candidate
    & $SignTool sign /fd SHA256 /tr http://timestamp.acs.microsoft.com /td SHA256 /dlib $Dlib /dmdf $metadata $candidate
    if ($LASTEXITCODE -ne 0) { throw "Artifact Signing failed with exit code $LASTEXITCODE." }
    $sig = Get-AuthenticodeSignature -LiteralPath $candidate
    if ($sig.Status -ne 'Valid' -or !$sig.TimeStamperCertificate -or
        $sig.SignerCertificate.Subject -cnotmatch '(?:^|,\s*)O=Bowdacious Media LLC(?:,|$)') {
        throw 'The installer requires a valid, timestamped Authenticode signature from Bowdacious Media LLC.'
    }
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $candidate).Hash.ToLowerInvariant()
    "$hash  $([IO.Path]::GetFileName($output))" | Set-Content -LiteralPath (Join-Path $work 'sha256') -Encoding ASCII
    [IO.File]::Move($candidate, $output)
    [IO.File]::Move((Join-Path $work 'sha256'), "$output.sha256")
    Write-Output "Signed by $($sig.SignerCertificate.Subject)"
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
