# SPDX-License-Identifier: GPL-3.0-only
# Sets up Hot/Splice on a Windows PC, for your account only and without administrator rights:
#   irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.ps1 | iex
#
# 1. Downloads one fixed release from GitHub and checks it against SHA256SUMS.
# 2. Checks that hotsplice.exe is signed by PixelTools.
# 3. Puts Hot/Splice in %LOCALAPPDATA%\Programs\Hotsplice and adds that folder to your PATH.
# 4. If you have Claude Code or Codex, offers to connect it. You type the confirmation yourself.
# Run the 0.11.0 command above to upgrade to or repair 0.11.0.
# Do not rerun an older installer or use its uninstaller.
# For 0.10.2, quit Hot/Splice and your AI tools, then move the entire old copy
# somewhere safe outside setup's staging and recovery folders before installing.
# Keep your settings and matching command links. Check hotsplice --version
# before sorting through the saved copy.
#
# To remove a setup-managed copy:
#   & ([scriptblock]::Create((irm https://raw.githubusercontent.com/pixeltoolspost/hotsplice/v0.11.0/setup.ps1))) -Remove
#
# $env:HOTSPLICE_VERSION picks another release.
param([switch]$Remove)
& {
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'
    $version = if ($env:HOTSPLICE_VERSION) { $env:HOTSPLICE_VERSION } else { '0.11.0' }
    if ($version -cnotmatch '^[0-9A-Za-z.-]+$') { throw 'Choose a release version such as 0.11.0.' }
    $release = "https://github.com/pixeltoolspost/hotsplice/releases/download/v$version"
    $programs = Join-Path $env:LOCALAPPDATA 'Programs'
    $folder = Join-Path $programs 'Hotsplice'
    $old = "$folder.old"
    $stagingPath = "$folder.new"
    $receipt = '.hotsplice-install.json'
    $exe = Join-Path $folder 'hotsplice.exe'
    $scratch = Join-Path ([IO.Path]::GetTempPath()) ('hotsplice-' + [Guid]::NewGuid().ToString('N'))

    $agent = Join-Path $folder 'hotsplice-agent.cmd'
    $videos = [Environment]::GetFolderPath('MyVideos')
    if (!$videos) { $videos = Join-Path $env:USERPROFILE 'Videos' }
    $media = Join-Path $videos 'Hot-Splice'
    $state = Join-Path $env:LOCALAPPDATA 'hotsplice'

    # Change only the Hot/Splice entry, and keep entries that use %variables% as they are.
    function Set-HotsplicePath([bool]$Add, [switch]$CheckOnly) {
        $key = if ($CheckOnly) { [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $true) }
            else { [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment') }
        if (!$key -and $CheckOnly) { return }
        try {
            $path = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
            $parts = $path.Split(';')
            if (($parts -icontains $folder) -eq $Add) { return }
            $kind = if ($key.GetValueNames() -icontains 'Path') { $key.GetValueKind('Path') } else { [Microsoft.Win32.RegistryValueKind]::ExpandString }
            $new = if (!$Add) { ($parts | Where-Object { $_ -ine $folder }) -join ';' }
                elseif ($path) { "$($path.TrimEnd(';'));$folder" } else { $folder }
            if ($CheckOnly) { return }
            $key.SetValue('Path', $new, $kind)
        } finally { $key.Dispose() }
        # Clearing an unused variable tells Windows that the environment changed.
        try { [Environment]::SetEnvironmentVariable('HOTSPLICE_SETUP', $null, 'User') }
        catch { Write-Warning 'PATH was saved. Sign out and back in if new terminals do not see it.' }
    }

    function Test-Connected {
        if (!(Test-Path -LiteralPath $agent) -or !(Test-Path -LiteralPath $media)) { return $false }
        $ErrorActionPreference = 'Continue'
        (& $agent --root $media --json doctor 2>$null | Out-String) -match '"managed_setup":true'
    }

    function Get-InstallItem([string]$Path) {
        try { Get-Item -LiteralPath $Path -Force }
        catch [System.Management.Automation.ItemNotFoundException] { }
    }

    function Assert-Vacant([string]$Path) {
        if (Get-InstallItem $Path) { throw "Move '$Path' somewhere safe before retrying. Setup left it in place." }
    }

    function Test-PlainDirectory($Item) {
        $Item -and $Item.PSIsContainer -and !($Item.Attributes -band [IO.FileAttributes]::ReparsePoint)
    }

    function Test-PlainFile($Item) {
        if (!$Item -or $Item.PSIsContainer -or ($Item.Attributes -band [IO.FileAttributes]::ReparsePoint)) { return $false }
        if ([IO.Path]::DirectorySeparatorChar -eq [char]92) {
            # Hashes cover the main NTFS stream. Named streams can contain user data.
            return !(Get-Item -LiteralPath $Item.FullName -Stream '*' | Where-Object { $_.Stream -ne ':$DATA' })
        }
        $true
    }

    function Get-InstallInventory([string]$Root, [string]$Path = $Root) {
        if (!(Test-PlainDirectory (Get-InstallItem $Path))) { throw "Setup can't read directory '$Path' safely." }
        foreach ($item in (Get-ChildItem -LiteralPath $Path -Force | Sort-Object Name)) {
            $name = $item.FullName.Substring($Root.Length + 1)
            if (Test-PlainDirectory $item) {
                [ordered]@{ directory = $name }
                Get-InstallInventory $Root $item.FullName
            } elseif (!(Test-PlainFile $item)) {
                throw "Setup found an unverified file or link at '$($item.FullName)'."
            } elseif ($name -cne $receipt) {
                [ordered]@{ file = $name; sha256 = (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash }
            }
        }
    }

    function Get-ManagedInventory([string]$Path) {
        $item = Get-InstallItem $Path
        if (!$item) { return }
        $manifest = Join-Path $Path $receipt
        if (!(Test-PlainDirectory $item) -or !(Test-PlainFile (Get-InstallItem $manifest))) {
            throw "Setup can't identify '$Path'. Move that copy somewhere safe before retrying."
        }
        $actual = ConvertTo-Json -InputObject @(Get-InstallInventory $Path) -Compress
        if ((Get-Content -LiteralPath $manifest -Raw).Trim() -cne $actual) {
            throw "Files in '$Path' have changed. Move that copy somewhere safe before retrying."
        }
        $actual
    }

    function Expand-SetupPayload([string]$Archive, [string]$PackageName, [string]$Payload) {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $members = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
        $zip = [IO.Compression.ZipFile]::OpenRead($Archive)
        try {
            foreach ($entry in $zip.Entries) {
                # Windows ZIP tools can write backslash separators. Validate the
                # normalized archive path before using any part of it on disk.
                $entryPath = $entry.FullName.Replace([char]92, [char]47)
                if ($entryPath -ceq "$PackageName/") { continue }
                if (!$entryPath.StartsWith("$PackageName/", [StringComparison]::Ordinal)) {
                    throw "Unexpected path '$($entry.FullName)' in the downloaded package."
                }
                $isDirectory = $entryPath.EndsWith('/')
                $relative = $entryPath.Substring($PackageName.Length + 1)
                if ($isDirectory) { $relative = $relative.Substring(0, $relative.Length - 1) }
                if ($relative -match '//|(^|/)$|[ .](/|$)|[<>:"|?*\x00-\x1f]' -or !$relative -or $relative -ieq $receipt) {
                    throw "Unexpected path '$($entry.FullName)' in the downloaded package."
                }
                $name = $relative.Replace([char]47, [IO.Path]::DirectorySeparatorChar)
                $components = $relative.Split('/')
                $target = $Payload
                $parent = ''
                for ($index = 0; $index -lt $components.Count; $index++) {
                    if (!(Test-PlainDirectory (Get-InstallItem $target))) {
                        throw "Setup found an unverified folder at '$target'."
                    }
                    $component = $components[$index]
                    $target = Join-Path $target $component
                    if (!$isDirectory -and $index -eq $components.Count - 1) { break }
                    $parent = if ($parent) { Join-Path $parent $component } else { $component }
                    if (!(Get-InstallItem $target)) { $null = New-Item -ItemType Directory -Path $target }
                    if (!(Test-PlainDirectory (Get-InstallItem $target))) {
                        throw "Setup found an unverified folder at '$target'."
                    }
                    if (!$members.ContainsKey($parent)) { $members.Add($parent, '') }
                }
                if (!$isDirectory) {
                    $stream = $entry.Open()
                    try { $members.Add($name, (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash) }
                    finally { $stream.Dispose() }
                    # ExtractToFile opens the destination with CreateNew. A collision
                    # leaves the pre-existing file in place, even during extraction.
                    [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $false)
                }
            }
        } finally { $zip.Dispose() }
        $members
    }

    function Test-OwnedPath([string]$Root, [string]$Path) {
        # Check every component before reading or removing an individual file.
        for ($parent = [IO.Path]::GetDirectoryName($Path); $parent; $parent = [IO.Path]::GetDirectoryName($parent)) {
            if (!(Test-PlainDirectory (Get-InstallItem $parent))) { return $false }
            if ($parent -eq $Root) { return $true }
        }
        $false
    }

    function Remove-RecordedCopy([string]$Path, [string]$Recorded) {
        if (!(Get-InstallItem $Path)) { return }
        $claim = $null
        try {
            # The snapshot comes from before the move and is kept outside
            # the moved tree. A modified or unverifiable copy stays whole.
            if (!$Recorded -or (Get-ManagedInventory $Path) -cne $Recorded) {
                throw 'Could not verify the saved inventory.'
            }
            $records = @((ConvertFrom-Json -InputObject $Recorded))
            $claimPath = Join-Path $Path ('.hotsplice-cleanup-' + [Guid]::NewGuid().ToString('N'))
            $claim = (New-Item -ItemType Directory -Path $claimPath).FullName
            foreach ($record in $records) {
                if (!$record.file) { continue }
                $target = Join-Path $Path $record.file
                if (!(Test-OwnedPath $Path $target) -or !(Test-PlainFile (Get-InstallItem $target)) -or
                    !(Test-PlainDirectory (Get-InstallItem $claim))) {
                    throw "File '$target' changed during cleanup."
                }
                $claimed = Join-Path $claim ([IO.Path]::GetFileName($target))
                [IO.File]::Move($target, $claimed)
                if (!(Test-PlainFile (Get-InstallItem $claimed)) -or
                    (Get-FileHash -LiteralPath $claimed -Algorithm SHA256).Hash -cne $record.sha256) {
                    throw "File '$target' changed during cleanup. Kept it at '$claimed'."
                }
                [IO.File]::Delete($claimed)
            }
            for ($index = $records.Count - 1; $index -ge 0; $index--) {
                if (!$records[$index].directory) { continue }
                $target = Join-Path $Path $records[$index].directory
                if (!(Test-OwnedPath $Path $target) -or !(Test-PlainDirectory (Get-InstallItem $target))) {
                    throw "Directory '$target' changed during cleanup."
                }
                [IO.Directory]::Delete($target, $false)
            }
            $manifest = Join-Path $Path $receipt
            if (!(Test-OwnedPath $Path $manifest) -or !(Test-PlainFile (Get-InstallItem $manifest)) -or
                !(Test-PlainDirectory (Get-InstallItem $claim))) {
                throw "Inventory '$manifest' changed during cleanup."
            }
            $claimed = Join-Path $claim $receipt
            [IO.File]::Move($manifest, $claimed)
            if (!(Test-PlainFile (Get-InstallItem $claimed)) -or
                (Get-Content -LiteralPath $claimed -Raw).Trim() -cne $Recorded) {
                throw "Inventory '$manifest' changed during cleanup. Kept it at '$claimed'."
            }
            [IO.File]::Delete($claimed)
            [IO.Directory]::Delete($claim, $false)
            $claim = $null
            [IO.Directory]::Delete($Path, $false)
        } catch {
            Write-Warning "Kept changed, unverified or remaining files in '$Path'. $($_.Exception.Message)"
        } finally {
            if ($claim) { Remove-EmptyStage $claim }
        }
    }

    function Remove-EmptyStage([string]$Path) {
        if (!(Get-InstallItem $Path)) { return }
        try {
            if (!(Test-PlainDirectory (Get-InstallItem $Path))) { throw 'The directory changed.' }
            [IO.Directory]::Delete($Path, $false)
        } catch { Write-Warning "Kept other files in '$Path'." }
    }

    function Remove-Hotsplice {
        Assert-Vacant $old
        Assert-Vacant $stagingPath
        $previous = Get-ManagedInventory $folder
        if (Test-Connected) {
            if ([Console]::IsInputRedirected -or [Console]::IsOutputRedirected) { throw 'Paste this in a PowerShell window, so you can confirm. Nothing was removed.' }
            Write-Host 'First, disconnect your AI tool. Check the list, then type the code at the end.'
            & $agent --root $media uninstall
            if ($LASTEXITCODE -ne 0) { throw 'Nothing was removed.' }
        }
        if ($previous) {
            $latest = Get-ManagedInventory $folder
            if ($latest -cne $previous) { throw "The installation changed in '$folder'. Try again." }
            Set-HotsplicePath $false -CheckOnly
            # A same-volume rename never merges the installation with a recovery folder.
            try { [IO.Directory]::Move($folder, $old) }
            catch { throw "Couldn't move '$folder'. Close Hot/Splice and check '$old' before retrying." }
            try { Set-HotsplicePath $false }
            catch {
                $failure = $_
                try { [IO.Directory]::Move($old, $folder) }
                catch { throw "$($failure.Exception.Message) Couldn't restore '$folder'. Check '$old' for your previous copy." }
                throw $failure
            }
            Remove-RecordedCopy $old $previous
            Write-Host "Removed $folder."
        } else {
            Set-HotsplicePath $false
        }
        $env:Path = ($env:Path.Split(';') | Where-Object { $_ -ine $folder }) -join ';'
        # Folders you connected yourself keep their own settings files, so name them.
        $others = Get-ChildItem $state -Recurse -Filter setup.json -ErrorAction SilentlyContinue |
            ForEach-Object { (Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json) | ForEach-Object { $_.path } }
        if ($others) {
            Write-Host 'These files still mention Hot/Splice. Delete its entry from each one:'
            $others | ForEach-Object { Write-Host $_ }
        }
        if (Get-InstallItem $state) { Write-Host "Remaining Hot/Splice settings and history are in $state." }
        if (Get-ChildItem (Join-Path $env:APPDATA 'Claude\Claude Extensions') -Filter '*hotsplice*' -ErrorAction SilentlyContinue) {
            Write-Host 'In the Claude app, also remove Hot/Splice on the Extensions page in Settings.'
        }
        Write-Host "`nHot/Splice is removed. Your movies are still where you left them."
    }

    function Get-HotspliceVersionOutput($path) {
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) { return }
        $output = & $path --version
        if ($LASTEXITCODE -eq 0) { $output }
    }

    function Test-HotspliceVersion($output) {
        (($output | Select-Object -First 1) -replace '^Hot/Splice\s+', '') -eq $version
    }

    $stage = $null
    $payload = $null
    $incoming = $null
    $scratchOwned = $false
    $download = $null
    $sums = $null
    try {
        if ($Remove) { Remove-Hotsplice; return }
        Assert-Vacant $old
        Assert-Vacant $stagingPath
        $null = Get-ManagedInventory $folder
        if (![Environment]::Is64BitOperatingSystem) { throw 'Hot/Splice needs 64-bit Windows 10 or later.' }
        [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        New-Item -ItemType Directory -Path $scratch | Out-Null
        $scratchOwned = $true
        New-Item -ItemType Directory -Force -Path $programs | Out-Null

        $packageName = "hotsplice-$version-windows-x64"
        $file = "$packageName.zip"
        $download = Join-Path $scratch $file
        $sums = Join-Path $scratch 'SHA256SUMS'
        Write-Host "Downloading Hot/Splice $version. This can take a minute..."
        try {
            Invoke-WebRequest -UseBasicParsing "$release/$file" -OutFile $download
            Invoke-WebRequest -UseBasicParsing "$release/SHA256SUMS" -OutFile $sums
        } catch { throw "The download didn't finish. Check your internet connection, then paste the line again." }
        $expected = Get-Content $sums | ForEach-Object { , ($_ -split '\s+') } |
            Where-Object { $_[1] -eq $file } | ForEach-Object { $_[0] }
        if (!$expected) { throw "The release has no checksum for $file." }
        if ((Get-FileHash $download -Algorithm SHA256).Hash -ne $expected) {
            throw 'The download is damaged, so nothing was changed. Paste the line again.'
        }
        Write-Host 'Checked the download.'
        $stage = (New-Item -ItemType Directory -Path $stagingPath).FullName
        $payload = (New-Item -ItemType Directory -Path (Join-Path $stage $packageName)).FullName
        $members = Expand-SetupPayload $download $packageName $payload
        $records = @(Get-InstallInventory $payload)
        if ($records.Count -ne $members.Count) { throw "The staged files in '$stage' differ from the download." }
        foreach ($record in $records) {
            $name = if ($record.file) { $record.file } else { $record.directory }
            if (!$members.ContainsKey($name) -or $members[$name] -cne [string]$record.sha256) {
                throw "The staged file '$name' differs from the download."
            }
        }
        $manifest = Join-Path $payload $receipt
        $incoming = ConvertTo-Json -InputObject $records -Compress
        # Create the receipt without overwriting any file left at that path.
        $stream = [IO.File]::Open($manifest, [IO.FileMode]::CreateNew)
        try {
            $writer = [IO.StreamWriter]::new($stream)
            try { $writer.WriteLine($incoming) } finally { $writer.Dispose() }
        } finally { $stream.Dispose() }
        $stagedExe = Join-Path $payload 'hotsplice.exe'
        $signature = Get-AuthenticodeSignature $stagedExe
        if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'Bowdacious Media') {
            throw "hotsplice.exe isn't signed by PixelTools, so nothing was changed."
        }
        if (!(Test-HotspliceVersion (Get-HotspliceVersionOutput $stagedExe))) {
            throw "The staged command doesn't start. Setup left your installation in place."
        }
        Set-HotsplicePath $true -CheckOnly
        Assert-Vacant $old
        $previous = Get-ManagedInventory $folder
        $saved = $false
        $placed = $false
        try {
            if ($previous) {
                [IO.Directory]::Move($folder, $old)
                $saved = $true
            }
            [IO.Directory]::Move($payload, $folder)
            $placed = $true
            $versionOutput = Get-HotspliceVersionOutput $exe
            if (!(Test-HotspliceVersion $versionOutput)) { throw "The new command doesn't start." }
            Set-HotsplicePath $true
        } catch {
            $failure = $_
            try {
                if ($placed) { [IO.Directory]::Move($folder, $payload) }
                if ($saved) { [IO.Directory]::Move($old, $folder) }
            } catch {
                throw "$($failure.Exception.Message) Couldn't restore '$folder'. Check '$old' and '$stage' before retrying."
            }
            throw $failure
        }
        if ($env:Path.Split(';') -inotcontains $folder) { $env:Path = "$env:Path;$folder" }
        if ($saved) { Remove-RecordedCopy $old $previous }
        Write-Host "Put Hot/Splice in $folder."

        $clients = @()
        $names = @()
        if (Get-Command claude -ErrorAction SilentlyContinue) { $clients += 'claude'; $names += 'Claude Code' }
        if (Get-Command codex -ErrorAction SilentlyContinue) { $clients += 'codex'; $names += 'Codex' }
        $connected = $false
        if (!$clients) {
            Write-Host 'No AI tool to connect, so that step was skipped.'
        } else {
            $found = $names -join ' and '
            $ErrorActionPreference = 'Continue'
            if (!(New-Item -ItemType Directory -Force -Path $media)) {
                Write-Warning "Couldn't open '$media' to connect $found."
            } elseif (Test-Connected) {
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
        $versionOutput | Write-Output
        Write-Host "`nHot/Splice $version is ready."
        Write-Host 'Next: type hotsplice and press Enter. Then drag in your master.'
        if ($connected) { Write-Host "For AI: put your master and fix in $media, then open your AI tool there." }
    } catch {
        throw "Setup stopped. $($_.Exception.Message)"
    } finally {
        if ($stage) {
            if ($payload) { Remove-RecordedCopy $payload $incoming }
            Remove-EmptyStage $stage
        }
        if ($scratchOwned) {
            foreach ($path in $download, $sums) {
                if ($path -and (Test-PlainFile (Get-InstallItem $path))) {
                    try { [IO.File]::Delete($path) }
                    catch { Write-Warning "Couldn't clean up '$path'. $($_.Exception.Message)" }
                }
            }
            Remove-EmptyStage $scratch
        }
    }
}
