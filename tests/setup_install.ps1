# SPDX-License-Identifier: GPL-3.0-only
# Exercise setup with real ZIPs and renames in scratch. Mock platform services and
# the command launch so the same failure cases also run under PowerShell on macOS.
param([string]$Source = (Join-Path $PSScriptRoot '../setup.ps1'), [string[]]$Cases)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$workspace = Join-Path ([IO.Path]::GetTempPath()) ('hotsplice-setup-test-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $workspace
$sourceText = Get-Content -LiteralPath $Source -Raw
$mediaExpr = "[Environment]::GetFolderPath('MyVideos')"
foreach ($anchor in $mediaExpr, 'function Set-HotsplicePath(', 'function Get-HotspliceVersionOutput(', '[IO.Directory]::Move(') {
    if (!$sourceText.Contains($anchor)) { throw "Missing setup test anchor '$anchor'." }
}
$fixture = Join-Path $workspace 'setup-under-test.ps1'
$sourceText.Replace($mediaExpr, "(Join-Path `$env:USERPROFILE 'Videos')").
    Replace('function Set-HotsplicePath(', 'function Uncalled-TestRegistryPath(').
    Replace('function Get-HotspliceVersionOutput(', 'function Uncalled-TestVersionOutput(').
    Replace('[IO.Directory]::Move(', 'Move-TestDirectory (').
    Replace('[IO.File]::Delete(', 'Remove-TestFile (').
    Replace('[IO.File]::Move(', 'Move-TestFile (').
    Replace('Get-Command claude', 'Get-TestClient claude').
    Replace('Get-Command codex', 'Get-TestClient codex') |
    Set-Content -LiteralPath $fixture -Encoding UTF8
$personal = [byte[]](0, 111, 119, 110, 101, 100, 255)
$packageName = 'hotsplice-0.11.0-windows-x64.zip'

function Invoke-WebRequest([switch]$UseBasicParsing, [string]$Uri, [string]$OutFile) {
    Copy-Item -LiteralPath (Join-Path $downloads ($Uri.Split('/')[-1])) -Destination $OutFile
}
function Get-TestClient {}
function Get-AuthenticodeSignature([string]$Path) {
    [pscustomobject]@{ Status = 'Valid'; SignerCertificate = [pscustomobject]@{ Subject = 'Bowdacious Media' } }
}
function Get-HotspliceVersionOutput($Path) {
    Get-Content -LiteralPath $Path
}
function Set-HotsplicePath([bool]$Add, [switch]$CheckOnly) {
    if (!$CheckOnly -and $Add -and $scenario -eq 'late-rollback' -and $phase -eq 'new') {
        if ((Get-Content -LiteralPath (Join-Path $installed 'hotsplice.exe'))[1] -ne 'new') {
            throw 'The failure must run after the replacement is live.'
        }
        throw 'simulated PATH publication failure'
    }
}
function Move-TestDirectory([object[]]$Paths) {
    $from, $to = $Paths
    if ($from -eq $installed -and $phase -eq 'new') {
        if (($to -eq $recovery -and $scenario -in 'late-update', 'late-remove') -or
            ($to -ne $recovery -and $scenario -eq 'late-rollback')) {
            [IO.File]::WriteAllBytes((Join-Path $from 'my-notes'), $personal)
        }
    }
    [IO.Directory]::Move($from, $to)
}
function Move-TestFile([object[]]$Paths) {
    $from, $to = $Paths
    if ($scenario -eq 'late-known' -and $from -eq (Join-Path $recovery 'hotsplice.exe')) {
        [IO.File]::WriteAllBytes($from, $personal)
    }
    [IO.File]::Move($from, $to)
}
function Remove-TestFile([string]$Path) {
    if ($scenario -eq 'late-cleanup' -and (Split-Path -Parent (Split-Path -Parent $Path)) -eq $recovery) {
        $note = Join-Path $recovery 'my-notes'
        if (!(Test-Path -LiteralPath $note)) { [IO.File]::WriteAllBytes($note, $personal) }
    }
    [IO.File]::Delete($Path)
}
function New-Download([string]$Marker) {
    $package = Join-Path $downloads $packageName
    if (Test-Path -LiteralPath $package) { Remove-Item -LiteralPath $package }
    $inner = Join-Path (Join-Path $root $Marker) 'hotsplice-0.11.0-windows-x64'
    $null = New-Item -ItemType Directory -Path (Join-Path $inner 'empty') -Force
    Set-Content -LiteralPath (Join-Path $inner 'hotsplice.exe') -Value @('Hot/Splice 0.11.0', $Marker)
    Set-Content -LiteralPath (Join-Path $inner 'hotsplice-agent.cmd') -Value 'fixture'
    [IO.Compression.ZipFile]::CreateFromDirectory((Split-Path $inner -Parent), $package)
    $hash = (Get-FileHash -LiteralPath $package).Hash
    Set-Content -LiteralPath (Join-Path $downloads 'SHA256SUMS') -Value "$hash  $packageName"
}
function Invoke-Setup([switch]$Remove, [string]$Expected = '') {
    $failure = ''
    $output = [Collections.Generic.List[string]]::new()
    try { & $fixture -Remove:$Remove *>&1 | ForEach-Object { $output.Add([string]$_) } }
    catch { $failure = $_.Exception.Message }
    if ($Expected) {
        if (!$failure.Contains($Expected)) { throw "Expected '$Expected', saw '$failure'." }
    } elseif ($failure) { throw $failure }
    ($output -join "`n") + "`n" + $failure
}
function Assert-Notes([string]$Output, [string]$Name = 'my-notes') {
    $notes = @(Get-ChildItem -LiteralPath $env:LOCALAPPDATA -Filter $Name -File -Recurse -Force |
        Where-Object { [Convert]::ToBase64String([IO.File]::ReadAllBytes($_.FullName)) -ceq [Convert]::ToBase64String($personal) })
    if ($notes.Count -ne 1) {
        throw "Personal bytes were lost in $scenario."
    }
    if (!$Output.Contains($notes[0].DirectoryName) -and !$Output.Contains($notes[0].Directory.Parent.FullName)) {
        throw "Setup did not name the recovery location in $scenario."
    }
}

$variables = 'LOCALAPPDATA', 'APPDATA', 'USERPROFILE', 'Path', 'TEMP', 'TMP', 'TMPDIR', 'HOTSPLICE_VERSION'
$environment = @{}
foreach ($name in $variables) { $environment[$name] = [Environment]::GetEnvironmentVariable($name) }
try {
    foreach ($scenario in 'early', 'legacy', 'update', 'late-update', 'late-rollback', 'late-cleanup', 'late-known', 'remove', 'late-remove') {
        if ($Cases -and $scenario -notin $Cases) { continue }
        $root = Join-Path $workspace $scenario
        $downloads = Join-Path $root 'downloads'
        $tmp = Join-Path $root 'temp'
        $env:LOCALAPPDATA = Join-Path $root 'LocalAppData'
        $env:APPDATA = Join-Path $root 'AppData'
        $env:USERPROFILE = Join-Path $root 'Profile'
        $env:Path = $tmp
        $env:TEMP = $env:TMP = $env:TMPDIR = $tmp
        $env:HOTSPLICE_VERSION = '0.11.0'
        $installed = Join-Path $env:LOCALAPPDATA 'Programs/Hotsplice'
        $recovery = "$installed.old"
        $command = Join-Path $installed 'hotsplice.exe'
        $receipt = Join-Path $installed '.hotsplice-install.json'
        $null = New-Item -ItemType Directory -Force -Path $downloads, $tmp, $env:APPDATA
        $phase = 'old'
        New-Download old
        $null = Invoke-Setup
        $before = Get-Content -LiteralPath $receipt -Raw
        $phase = 'new'
        New-Download new
        switch ($scenario) {
            'early' {
                [IO.File]::WriteAllBytes((Join-Path $installed 'my-notes'), $personal)
                Assert-Notes (Invoke-Setup -Expected 'have changed')
                Assert-Notes (Invoke-Setup -Remove -Expected 'have changed')
            }
            'legacy' {
                Remove-Item -LiteralPath $receipt -Force
                $note = Join-Path $installed 'my-notes'
                [IO.File]::WriteAllBytes($note, $personal)
                $null = Invoke-Setup -Expected "can't identify '$installed'"
                $null = Invoke-Setup -Remove -Expected "can't identify '$installed'"
                if ((Get-Content -LiteralPath $command)[1] -ne 'old' -or (Test-Path -LiteralPath $receipt) -or
                    [Convert]::ToBase64String([IO.File]::ReadAllBytes($note)) -cne [Convert]::ToBase64String($personal)) {
                    throw 'Setup changed the unrecognized installation.'
                }
                $saved = Join-Path $root 'saved-hotsplice'
                [IO.Directory]::Move($installed, $saved)
                $null = Invoke-Setup
                if ((Get-Content -LiteralPath $command)[1] -ne 'new' -or !(Test-Path -LiteralPath $receipt) -or
                    [Convert]::ToBase64String([IO.File]::ReadAllBytes((Join-Path $saved 'my-notes'))) -cne
                    [Convert]::ToBase64String($personal)) {
                    throw 'Migration did not preserve the saved copy and install the replacement.'
                }
            }
            'late-rollback' {
                Assert-Notes (Invoke-Setup -Expected 'simulated PATH publication failure')
                if ((Get-Content -LiteralPath $command)[1] -ne 'old' -or
                    (Get-Content -LiteralPath $receipt -Raw) -cne $before -or (Test-Path -LiteralPath $recovery)) {
                    throw 'The working command and receipt were not restored.'
                }
            }
            { $_ -in 'update', 'late-update', 'late-cleanup', 'late-known' } {
                $output = Invoke-Setup
                if ($scenario -in 'late-update', 'late-cleanup') { Assert-Notes $output }
                if ($scenario -eq 'late-known') { Assert-Notes $output 'hotsplice.exe' }
                if ((Get-Content -LiteralPath $command)[1] -ne 'new') { throw 'The new command is missing.' }
                if ($scenario -eq 'update' -and (Test-Path -LiteralPath $recovery)) { throw 'Clean backup remains.' }
            }
            { $_ -in 'remove', 'late-remove' } {
                $output = Invoke-Setup -Remove
                if ($scenario -eq 'late-remove') { Assert-Notes $output }
                if (Test-Path -LiteralPath $installed) { throw 'The command was not uninstalled.' }
                if ($scenario -eq 'remove' -and (Test-Path -LiteralPath $recovery)) { throw 'Clean backup remains.' }
            }
        }
        "PASS Windows/$scenario"
    }
} finally {
    foreach ($name in $variables) { [Environment]::SetEnvironmentVariable($name, $environment[$name]) }
    Remove-Item -LiteralPath $workspace -Recurse -Force
}
