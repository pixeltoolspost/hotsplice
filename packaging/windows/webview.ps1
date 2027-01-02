# SPDX-License-Identifier: GPL-3.0-only
# Gets Microsoft's own small WebView2 installer and runs it for this account, after checking who signed it.
param([Parameter(Mandatory)][string]$Path)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
Invoke-WebRequest -UseBasicParsing -Uri 'https://go.microsoft.com/fwlink/p/?LinkId=2124703' -OutFile $Path
$signature = Get-AuthenticodeSignature -LiteralPath $Path
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -cnotmatch '(?:^|,\s*)O=Microsoft Corporation(?:,|$)') {
    throw 'The download is not signed by Microsoft.'
}
$run = Start-Process -FilePath $Path -ArgumentList '/silent', '/install' -Wait -PassThru
exit $run.ExitCode
