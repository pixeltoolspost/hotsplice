# SPDX-License-Identifier: GPL-3.0-only
param([Parameter(Mandatory)][ValidateSet('Add', 'Remove')][string]$Operation)
$ErrorActionPreference = 'Stop'
$key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
$record = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Software\PixelTools\Hotsplice')
try {
    $directory = $PSScriptRoot
    $path = [string]$key.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
    $kind = if ($key.GetValueNames() -icontains 'Path') { $key.GetValueKind('Path') }
            else { [Microsoft.Win32.RegistryValueKind]::ExpandString }
    if ($kind -notin 'String', 'ExpandString') { throw 'User PATH is neither a string nor an expandable string.' }
    $parts = $path.Split(';')
    $hasEntry = $parts -icontains $directory
    if ($Operation -eq 'Add' -and !$hasEntry) {
        $newPath = if ($path) { "$path;$directory" } else { $directory }
        if ($newPath.Length -ge 32767) { throw 'User PATH is full. Remove unused entries and rerun the installer.' }
        $record.SetValue('PathAdded', $directory)
        $key.SetValue('Path', $newPath, $kind)
    } elseif ($Operation -eq 'Remove' -and $record.GetValue('PathAdded') -eq $directory) {
        $remaining = [System.Collections.Generic.List[string]]::new()
        $removed = $false
        foreach ($part in $parts) {
            if (!$removed -and $part -ieq $directory) { $removed = $true }
            else { $remaining.Add($part) }
        }
        if ($removed) {
            $key.SetValue('Path', ($remaining -join ';'), $kind)
        }
        $record.DeleteValue('PathAdded', $false)
    }
} finally {
    $record.Dispose()
    $key.Dispose()
}
