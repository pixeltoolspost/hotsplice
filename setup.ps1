# SPDX-License-Identifier: GPL-3.0-only
# Sets up Hot/Splice on a Windows PC, for your account only and without administrator rights:
#   irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.10.2/setup.ps1 | iex
#
# 1. Downloads one fixed release from GitHub and checks it against SHA256SUMS.
# 2. Checks that hotsplice.exe is signed by PixelTools.
# 3. Puts Hot/Splice in %LOCALAPPDATA%\Programs\Hotsplice and adds that folder to your PATH.
# 4. If you have Claude Code or Codex, offers to connect it. You type the confirmation yourself.
# Run it again to repair or update. It keeps the old copy until the new one has passed its checks.
#
# To remove everything it added:
#   & ([scriptblock]::Create((irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.10.2/setup.ps1))) -Remove
#
# $env:HOTSPLICE_VERSION picks another release.
param([switch]$Remove)
& {
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'
    $version = if ($env:HOTSPLICE_VERSION) { $env:HOTSPLICE_VERSION } else { '0.10.2' }
    $release = "https://github.com/pixeltoolspost/hotsplice/releases/download/v$version"
    $programs = Join-Path $env:LOCALAPPDATA 'Programs'
    $folder = Join-Path $programs 'Hotsplice'
    $exe = Join-Path $folder 'hotsplice.exe'
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ('hotsplice-' + [Guid]::NewGuid().ToString('N'))

    $agent = Join-Path $folder 'hotsplice-agent.cmd'
    $media = Join-Path ([Environment]::GetFolderPath('MyVideos')) 'Hot-Splice'
    $state = Join-Path $env:LOCALAPPDATA 'hotsplice'

    # Change only the Hot/Splice entry, and keep entries that use %variables% as they are.
    function Set-HotsplicePath([bool]$Add) {
        $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
        try {
            $path = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            $parts = $path.Split(';')
            if (($parts -icontains $folder) -eq $Add) { return }
            $kind = if ($key.GetValueNames() -icontains 'Path') { $key.GetValueKind('Path') } else { [Microsoft.Win32.RegistryValueKind]::ExpandString }
            $new = if (!$Add) { ($parts | Where-Object { $_ -ine $folder }) -join ';' }
                elseif ($path) { "$($path.TrimEnd(';'));$folder" } else { $folder }
            $key.SetValue('Path', $new, $kind)
        } finally { $key.Dispose() }
        # Clearing an unused variable tells Windows that the environment changed.
        [Environment]::SetEnvironmentVariable('HOTSPLICE_SETUP', $null, 'User')
    }

    function Test-Connected {
        if (!(Test-Path -LiteralPath $agent) -or !(Test-Path -LiteralPath $media)) { return $false }
        $ErrorActionPreference = 'Continue'
        (& $agent --root $media --json doctor 2>$null | Out-String) -match '"managed_setup":true'
    }

    function Remove-Hotsplice {
        if (Test-Connected) {
            if ([Console]::IsInputRedirected -or [Console]::IsOutputRedirected) { throw 'Paste this in a PowerShell window, so you can confirm. Nothing was removed.' }
            Write-Host 'First, disconnect your AI tool. Check the list, then type the code at the end.'
            & $agent --root $media uninstall
            if ($LASTEXITCODE -ne 0) { throw 'Nothing was removed.' }
        }
        if (Test-Path -LiteralPath $folder) {
            # Renaming first means a copy in use is refused before anything is deleted.
            if (Test-Path -LiteralPath "$folder.old") { Remove-Item -LiteralPath "$folder.old" -Recurse -Force }
            try { Move-Item -LiteralPath $folder -Destination "$folder.old" }
            catch { throw 'Hot/Splice is in use. Close it and any AI tool connected to it, then paste the line again.' }
            Remove-Item -LiteralPath "$folder.old" -Recurse -Force
            Write-Host "Removed $folder."
        }
        Set-HotsplicePath $false
        $env:Path = ($env:Path.Split(';') | Where-Object { $_ -ine $folder }) -join ';'
        # Folders you connected yourself keep their own settings files, so name them.
        $others = Get-ChildItem $state -Recurse -Filter setup.json -ErrorAction SilentlyContinue |
            ForEach-Object { (Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json) | ForEach-Object { $_.path } }
        if ($others) {
            Write-Host 'These files still mention Hot/Splice. Delete its entry from each one:'
            $others | ForEach-Object { Write-Host $_ }
        } elseif (Test-Path -LiteralPath $state) { Remove-Item -LiteralPath $state -Recurse -Force }
        # Setup's own folders are left empty. Anything with a file in it stays.
        if (Test-Path -LiteralPath $media) {
            foreach ($name in '.agents', '.claude', '.codex') {
                $path = Join-Path $media $name
                if ((Test-Path -LiteralPath $path) -and !(Get-ChildItem -LiteralPath $path -Recurse -Force -File)) { Remove-Item -LiteralPath $path -Recurse -Force }
            }
            if (!(Get-ChildItem -LiteralPath $media -Force)) { Remove-Item -LiteralPath $media }
        }
        if (Get-ChildItem (Join-Path $env:APPDATA 'Claude\Claude Extensions') -Filter '*hotsplice*' -ErrorAction SilentlyContinue) {
            Write-Host 'In the Claude app, also remove Hot/Splice on the Extensions page in Settings.'
        }
        Write-Host "`nHot/Splice is removed. Your movies are still where you left them."
    }

    function Get-HotspliceVersion($path) {
        if (Test-Path -LiteralPath $path) { (& $path --version | Select-Object -First 1) -replace '^Hot/Splice\s+', '' }
    }

    try {
        if ($Remove) { Remove-Hotsplice; return }
        if (![Environment]::Is64BitOperatingSystem) { throw 'Hot/Splice needs 64-bit Windows 10 or later.' }
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        New-Item -ItemType Directory -Force -Path $scratch, $programs | Out-Null

        $file = "hotsplice-$version-windows-x64.zip"
        Write-Host "Downloading Hot/Splice $version. This can take a minute..."
        try {
            Invoke-WebRequest -UseBasicParsing "$release/$file" -OutFile "$scratch\$file"
            Invoke-WebRequest -UseBasicParsing "$release/SHA256SUMS" -OutFile "$scratch\SHA256SUMS"
        } catch { throw "The download didn't finish. Check your internet connection, then paste the line again." }
        $expected = Get-Content "$scratch\SHA256SUMS" | ForEach-Object { , ($_ -split '\s+') } |
            Where-Object { $_[1] -eq $file } | ForEach-Object { $_[0] }
        if (!$expected) { throw "The release has no checksum for $file." }
        if ((Get-FileHash "$scratch\$file" -Algorithm SHA256).Hash -ne $expected) {
            throw 'The download is damaged, so nothing was changed. Paste the line again.'
        }
        Write-Host 'Checked the download.'
        Expand-Archive -LiteralPath "$scratch\$file" -DestinationPath "$scratch\package"
        $new = Get-ChildItem "$scratch\package" -Recurse -Filter hotsplice.exe | Select-Object -First 1
        $signature = Get-AuthenticodeSignature $new.FullName
        if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'Bowdacious Media') {
            throw "hotsplice.exe isn't signed by PixelTools, so nothing was changed."
        }
        if ((Get-HotspliceVersion $new.FullName) -ne $version) { throw "Hot/Splice doesn't start on this PC, so nothing was changed." }
        $old = "$folder.old"
        if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old -Recurse -Force }
        if (Test-Path -LiteralPath $folder) {
            try { Move-Item -LiteralPath $folder -Destination $old }
            catch { throw 'Hot/Splice is in use. Close it and any AI tool connected to it, then paste the line again.' }
        }
        try { Move-Item -LiteralPath $new.DirectoryName -Destination $folder }
        catch {
            if (Test-Path -LiteralPath $old) { Move-Item -LiteralPath $old -Destination $folder }
            throw "Hot/Splice couldn't be copied to $folder."
        }
        if (Test-Path -LiteralPath $old) { Remove-Item -LiteralPath $old -Recurse -Force }
        Write-Host "Put Hot/Splice in $folder."

        Set-HotsplicePath $true
        if ($env:Path.Split(';') -inotcontains $folder) { $env:Path = "$env:Path;$folder" }

        $clients = @()
        $names = @()
        if (Get-Command claude -ErrorAction SilentlyContinue) { $clients += 'claude'; $names += 'Claude Code' }
        if (Get-Command codex -ErrorAction SilentlyContinue) { $clients += 'codex'; $names += 'Codex' }
        $connected = $false
        if (!$clients) {
            Write-Host 'No AI tool to connect, so that step was skipped.'
        } else {
            New-Item -ItemType Directory -Force -Path $media | Out-Null
            $found = $names -join ' and '
            $ErrorActionPreference = 'Continue'
            if (Test-Connected) {
                Write-Host "Your AI tool is already connected to $media."
            } else {
                $reason = & $agent --root $media setup --print --clients @clients 2>&1 | Select-Object -Last 1
                if ($LASTEXITCODE -ne 0) {
                    Write-Host "Didn't connect $found. $reason"
                } elseif ([Console]::IsInputRedirected -or [Console]::IsOutputRedirected) {
                    Write-Host "Didn't connect $found, because that needs you to type a confirmation in a PowerShell window."
                } else {
                    Write-Host "`nFound $found. Connect it to Hot/Splice?"
                    Write-Host "It will only see movies in $media."
                    Write-Host "The settings it adds are listed below. Type the code at the end to connect, or press Enter to skip.`n"
                    & $agent --root $media setup --clients @clients
                    $connected = $LASTEXITCODE -eq 0
                    if (!$connected) { Write-Host 'Skipped. Hot/Splice works without it. Paste the line again if you change your mind.' }
                }
            }
            $ErrorActionPreference = 'Stop'
        }

        Write-Host ''
        & $exe --version
        Write-Host "`nHot/Splice $version is ready."
        Write-Host 'Next: type hotsplice and press Enter. Then drag in your master.'
        if ($connected) { Write-Host "For AI: put your master and fix in $media, then open your AI tool there." }
    } catch {
        Write-Host "`nSetup stopped. $($_.Exception.Message)" -ForegroundColor Red
    } finally {
        if (Test-Path -LiteralPath $scratch) { Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue }
    }
}
