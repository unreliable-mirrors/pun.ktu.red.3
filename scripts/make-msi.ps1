# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Makes the Windows installer, pun.ktu.red.3-<version>-windows.msi (issues #308
# and #311, ADR 0352 and 0353), with what Windows has: the Windows Installer
# API and makecab. It only writes the MSI; it installs nothing.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\make-msi.ps1 `
#       -Version 3.0.1 -Files <folder> -Out <path>\pun.ktu.red.3-3.0.1-windows.msi
#
# -Version  x.y.z, numbers only (Windows Installer compares just these three)
# -Files    the folder with the files to ship: pun.ktu.red.3.exe, LICENSE,
#           THIRD-PARTY-NOTICES, CONTENT-LICENSE (each with or without .txt;
#           installed with it, as in the zip) and SOURCE.txt; and, if it's
#           there, the manual, pun.ktu.red.3-manual.pdf (ADR 0405, issue #376:
#           without it the MSI is made without the manual, and says so); and,
#           if it's there, onnxruntime.dll, ONNX Runtime for the NEURAL voices
#           (issue #348, ADR 0412: without it the app's CLASSIC voices still
#           speak; the site's release script requires it); and, if it's there,
#           punk-render.exe, the command-line renderer (issue #474, ADR 0492:
#           installed beside the app; PATH isn't changed). Anything else in
#           it is left out
# -Out      the MSI to write (replaced if it exists)
#
# What the MSI does:
# - For the current user only, without an admin prompt: the files go into
#   %LOCALAPPDATA%\Programs\pun.ktu.red.3, plus a Start menu shortcut,
#   "pun.ktu.red.3" (a file name can't hold the "/" of pun.ktu.red/3). With the
#   manual, a second one opens it: "pun.ktu.red.3 manual".
# - Or into another folder, chosen in its first window, or silently with
#   msiexec /i <msi> /qn APPDIR="D:\Music". A folder that isn't named
#   pun.ktu.red.3 gets one of that name inside. The folder is kept in HKCU, so
#   the next version goes there too; if it changes, the old one is cleared.
# - Windows' list of apps shows the app's icon (ADR 0355), the .ico in
#   assets\icon; the shortcut shows the exe's own.
# - A double click on a .punk3 opens it (ADR 0371): "pun.ktu.red/3 set",
#   with the exe's icon, under HKCU\Software\Classes. The app is only added to
#   the programs for .punk3 (OpenWithProgids); as the only one, Windows uses it.
#   A default the player chose, or another program's, stays. Not .punset, the
#   name from before the first release: the app still opens those itself.
# - Every build is its own product with the same upgrade code: it replaces an
#   older or equal version, and refuses to replace a newer one.
# - It never closes a running app and never restarts Windows. With its window
#   (a double click) it asks to close the app and try again. Silent (/qn), the
#   new version goes in while the running app plays on from the old exe, set
#   aside by Windows and deleted at the next restart.
# - Uninstalling removes these files, the shortcuts and our registry
#   entries; the folder only if it's empty. Settings, sounds, packs and sets stay.
#
# Tested by scripts\test-msi.ps1: installing, on GitHub's runner only; with
# -TablesOnly it just reads an MSI, anywhere.

param(
    [Parameter(Mandatory = $true)][string]$Version,
    [Parameter(Mandatory = $true)][string]$Files,
    [Parameter(Mandatory = $true)][string]$Out
)

$ErrorActionPreference = 'Stop'

# Never change these two: Windows finds the installed version by them.
$upgradeCode = '{D8A1D5C9-274E-4202-A54F-250FC2A629DD}'
$componentCode = '{E8A675EC-7C55-44A6-8557-0A5ACEC639CE}'

$name = 'pun.ktu.red/3'
$shortcut = 'pun.ktu.red.3'
$own = 'pun.ktu.red.3' # the name of the app's own folder
$icon = Join-Path (Split-Path $PSScriptRoot) 'assets\icon\pun.ktu.red.3.ico'

# Run by the first window's Install, as the user: can the folder be made and
# written? (Windows Installer itself only finds out halfway.) It leaves nothing
# behind. Where scripts are blocked, the window takes the folder unchecked.
$checkFolder = @'
var files = new ActiveXObject("Scripting.FileSystemObject");
var dir = Session.Property("APPDIR").replace(/\\+$/, ""), made = [], no = "";
function make(d) {
    if (files.FolderExists(d)) return;
    make(files.GetParentFolderName(d));
    files.CreateFolder(d);
    made.push(d);
}
try {
    if (!/^([a-z]:|\\\\[^\\]+\\[^\\]+)\\/i.test(dir)) throw "not a full path";
    make(dir);
    var test = files.BuildPath(dir, files.GetTempName());
    files.CreateTextFile(test, false).Close();
    files.DeleteFile(test);
} catch (e) { no = "1"; }
while (made.length) { try { files.DeleteFolder(made.pop()); } catch (e) { } }
Session.Property("FolderNo") = no;
'@
$key = 'Software\unreliable-mirrors\pun.ktu.red.3'
$classes = 'Software\Classes'
$setType = 'pun.ktu.red.3.set' # the ProgID; never change it: a default chosen in Windows names it

if ($Version -notmatch '^(\d{1,3})\.(\d{1,3})\.(\d{1,5})$' -or
    [int]$Matches[1] -gt 255 -or [int]$Matches[2] -gt 255 -or [int]$Matches[3] -gt 65535) {
    throw "-Version must be x.y.z (at most 255.255.65535), not '$Version'"
}

# Key (its name in the cabinet), source names, installed name (short|long).
$payload = @(
    @{ Key = 'app.exe'; From = @('pun.ktu.red.3.exe'); Name = 'PUN3.EXE|pun.ktu.red.3.exe' }
    @{ Key = 'license'; From = @('LICENSE.txt', 'LICENSE'); Name = 'LICENSE.txt' }
    @{ Key = 'notices'; From = @('THIRD-PARTY-NOTICES.txt', 'THIRD-PARTY-NOTICES'); Name = 'NOTICES.TXT|THIRD-PARTY-NOTICES.txt' }
    @{ Key = 'content'; From = @('CONTENT-LICENSE.txt', 'CONTENT-LICENSE'); Name = 'CONTENT.TXT|CONTENT-LICENSE.txt' }
    @{ Key = 'source'; From = @('SOURCE.txt'); Name = 'SOURCE.txt' }
    # Optional: CI's builds and older callers have no manual.
    @{ Key = 'manual'; From = @('pun.ktu.red.3-manual.pdf'); Name = 'MANUAL.PDF|pun.ktu.red.3-manual.pdf'; Optional = $true }
    # Optional: a build without the NEURAL voices has none (issue #348).
    @{ Key = 'onnxruntime'; From = @('onnxruntime.dll'); Name = 'ONNXRT.DLL|onnxruntime.dll'; Optional = $true }
    # Optional: older callers have no punk-render (issue #474); the site's
    # release script requires it. Beside the app; the MSI doesn't touch PATH.
    @{ Key = 'render.exe'; From = @('punk-render.exe'); Name = 'PUNKREND.EXE|punk-render.exe'; Optional = $true }
)
foreach ($f in $payload) {
    $f.Path = $f.From | ForEach-Object { Join-Path $Files $_ } |
        Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    if (-not $f.Path -and -not $f.Optional) { throw "no $($f.From[-1]) in $Files" }
}
$manual = [bool]($payload | Where-Object { $_.Key -eq 'manual' -and $_.Path })
$payload = @($payload | Where-Object { $_.Path })
if (-not $manual) { Write-Host "No pun.ktu.red.3-manual.pdf in ${Files}: the MSI is made without the manual and its shortcut." }
if (-not ($payload | Where-Object { $_.Key -eq 'onnxruntime' })) { Write-Host "No onnxruntime.dll in ${Files}: the MSI is made without the NEURAL voices' runtime." }
if (-not ($payload | Where-Object { $_.Key -eq 'render.exe' })) { Write-Host "No punk-render.exe in ${Files}: the MSI is made without the command-line renderer." }

$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
$work = Join-Path ([IO.Path]::GetTempPath()) ('pun-msi-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $work | Out-Null

# The API's objects have no type information PowerShell can use: late binding.
function Invoke-Com($object, [string]$method, [object[]]$arguments = @()) {
    [void]$coms.Add($object)
    # The API takes the bare objects, not PowerShell's wrappers.
    $bare = [object[]]@($arguments | ForEach-Object { $_.PSObject.BaseObject })
    $object.GetType().InvokeMember($method, 'InvokeMethod', $null, $object, $bare)
}
function Set-Com($object, [string]$property, [object[]]$arguments) {
    [void]$coms.Add($object)
    [void]$object.GetType().InvokeMember($property, 'SetProperty', $null, $object, $arguments)
}
$coms = New-Object System.Collections.ArrayList

function Invoke-Sql([string]$sql, $record = $null) {
    try {
        $view = Invoke-Com $db 'OpenView' @($sql)
        if ($null -eq $record) { [void](Invoke-Com $view 'Execute') }
        else { [void](Invoke-Com $view 'Execute' @($record)) }
        [void](Invoke-Com $view 'Close')
    } catch { throw "SQL failed: $sql`n$_" }
}

# Makes a table and fills it. Columns: 'Name TYPE', the first $keys of them the
# primary key. A $null leaves the cell empty.
function Add-Table([string]$table, [int]$keys, [string[]]$columns, [object[]]$rows) {
    $names = @($columns | ForEach-Object { '`' + ($_ -split ' ')[0] + '`' })
    $defs = @($columns | ForEach-Object { $n, $type = $_ -split ' ', 2; '`' + $n + '` ' + $type })
    Invoke-Sql ('CREATE TABLE `{0}` ({1} PRIMARY KEY {2})' -f $table, ($defs -join ', '), ($names[0..($keys - 1)] -join ', '))
    $insert = 'INSERT INTO `{0}` ({1}) VALUES ({2})' -f $table, ($names -join ', '), ((@('?') * $names.Count) -join ', ')
    foreach ($row in $rows) {
        if ($row.Count -ne $names.Count) { throw "$table`: $($row.Count) cells, not $($names.Count): $row" }
        $record = Invoke-Com $installer 'CreateRecord' @($names.Count)
        for ($i = 0; $i -lt $row.Count; $i++) {
            if ($null -eq $row[$i]) { continue }
            if ($row[$i] -is [int]) { Set-Com $record 'IntegerData' @(($i + 1), $row[$i]) }
            else { Set-Com $record 'StringData' @(($i + 1), [string]$row[$i]) }
        }
        Invoke-Sql $insert $record
    }
}

try {
    # ---- the cabinet -------------------------------------------------------
    # Copied under their keys, so makecab sees only short ASCII names.
    $ddf = @(
        '.Set MaxDiskSize=0', '.Set Cabinet=on', '.Set Compress=on'
        '.Set CompressionType=LZX', '.Set CompressionMemory=21'
        '.Set DiskDirectoryTemplate=.', '.Set CabinetNameTemplate=app.cab'
        '.Set InfFileName=cab.inf', '.Set RptFileName=cab.rpt'
    )
    foreach ($f in $payload) {
        $copy = Join-Path $work $f.Key
        Copy-Item -LiteralPath $f.Path $copy
        (Get-Item -LiteralPath $copy).IsReadOnly = $false
        $ddf += "$($f.Key) $($f.Key)"
    }
    Set-Content (Join-Path $work 'cab.ddf') $ddf -Encoding Ascii
    Push-Location $work
    try { $log = & "$env:SystemRoot\System32\makecab.exe" /F cab.ddf }
    finally { Pop-Location }
    if ($LASTEXITCODE -ne 0) { throw "makecab failed ($LASTEXITCODE):`n$($log -join "`n")" }

    # ---- the database ------------------------------------------------------
    $msi = Join-Path $work 'out.msi'
    $installer = New-Object -ComObject WindowsInstaller.Installer
    $db = Invoke-Com $installer 'OpenDatabase' @($msi, 3) # msiOpenDatabaseModeCreate

    Add-Table 'Property' 1 @('Property CHAR(72) NOT NULL', 'Value LONGCHAR NOT NULL LOCALIZABLE') @(
        , @('ProductName', $name)
        , @('ProductVersion', $Version)
        , @('ProductCode', [guid]::NewGuid().ToString('B').ToUpperInvariant())
        , @('UpgradeCode', $upgradeCode)
        , @('ProductLanguage', '1033')
        , @('Manufacturer', 'unreliable-mirrors')
        , @('ARPURLINFOABOUT', 'https://pun.ktu.red/3')
        , @('ARPNOMODIFY', '1')
        , @('ARPPRODUCTICON', 'app.ico')
        # No ALLUSERS: for the current user.
        , @('SecureCustomProperties', 'NEWERFOUND;OLDERFOUND;APPDIR;PREVIOUSDIR')
        # The files always land, whatever the versions of those on disk.
        , @('REINSTALLMODE', 'amus')
        # No Restart Manager: in a silent install it closes the app, which may be
        # on stage. (Without it, Windows Installer still sees that it runs.)
        , @('MSIRESTARTMANAGERCONTROL', 'Disable')
        , @('REBOOT', 'ReallySuppress')
        , @('DefaultUIFont', 'Body')
        , @('ErrorDialog', 'ErrorDlg')
        , @('CheckFolderScript', $checkFolder)
    )

    # One component: files in a user's profile need a key path in HKCU, and the
    # folder may be anywhere.
    Add-Table 'Directory' 1 @('Directory CHAR(72) NOT NULL', 'Directory_Parent CHAR(72)', 'DefaultDir CHAR(255) NOT NULL LOCALIZABLE') @(
        , @('TARGETDIR', $null, 'SourceDir')
        , @('LocalAppDataFolder', 'TARGETDIR', '.')
        , @('ProgramMenuFolder', 'TARGETDIR', '.')
        , @('ProgramsDir', 'LocalAppDataFolder', 'Programs')
        , @('APPDIR', 'ProgramsDir', "PUN3|$own")
    )
    Add-Table 'Component' 1 @('Component CHAR(72) NOT NULL', 'ComponentId CHAR(38)', 'Directory_ CHAR(72) NOT NULL', 'Attributes SHORT NOT NULL', 'Condition CHAR(255)', 'KeyPath CHAR(72)') @(
        , @('App', $componentCode, 'APPDIR', (4 + 256), $null, 'KeyPath') # registry key path, 64-bit
    )
    Add-Table 'Registry' 1 @('Registry CHAR(72) NOT NULL', 'Root SHORT NOT NULL', 'Key CHAR(255) NOT NULL LOCALIZABLE', 'Name CHAR(255) LOCALIZABLE', 'Value LONGCHAR LOCALIZABLE', 'Component_ CHAR(72) NOT NULL') @(
        , @('KeyPath', 1, $key, 'InstalledVersion', '[ProductVersion]', 'App') # HKCU
        , @('Folder', 1, $key, 'InstallFolder', '[APPDIR]', 'App')
        # .punk3 files. "*": the key goes whole on uninstall.
        , @('SetType', 1, "$classes\$setType", '*', $null, 'App')
        , @('SetName', 1, "$classes\$setType", $null, "$name set", 'App')
        , @('SetIcon', 1, "$classes\$setType\DefaultIcon", $null, '[#app.exe],0', 'App')
        , @('SetOpen', 1, "$classes\$setType\shell\open\command", $null, '"[#app.exe]" "%1"', 'App')
        # Only this value is ours under .punk3, so only this one goes.
        , @('SetFiles', 1, "$classes\.punk3\OpenWithProgids", $setType, $null, 'App')
    )
    # Windows Installer doesn't remember the folder: every later run (upgrade,
    # repair, uninstall) reads it here.
    Add-Table 'Signature' 1 @('Signature CHAR(72) NOT NULL', 'FileName CHAR(255) NOT NULL', 'MinVersion CHAR(20)', 'MaxVersion CHAR(20)', 'MinSize LONG', 'MaxSize LONG', 'MinDate LONG', 'MaxDate LONG', 'Languages CHAR(255)') @()
    Add-Table 'RegLocator' 1 @('Signature_ CHAR(72) NOT NULL', 'Root SHORT NOT NULL', 'Key CHAR(255) NOT NULL', 'Name CHAR(255)', 'Type SHORT') @(
        , @('Folder', 1, $key, 'InstallFolder', 2) # the value as it is
    )
    Add-Table 'AppSearch' 2 @('Property CHAR(72) NOT NULL', 'Signature_ CHAR(72) NOT NULL') @(
        , @('PREVIOUSDIR', 'Folder')
    )
    Add-Table 'Feature' 1 @('Feature CHAR(38) NOT NULL', 'Feature_Parent CHAR(38)', 'Title CHAR(64) LOCALIZABLE', 'Description CHAR(255) LOCALIZABLE', 'Display SHORT', 'Level SHORT NOT NULL', 'Directory_ CHAR(72)', 'Attributes SHORT NOT NULL') @(
        , @('Main', $null, $name, $null, 1, 1, $null, (8 + 16)) # never advertised, never absent
    )
    Add-Table 'FeatureComponents' 2 @('Feature_ CHAR(38) NOT NULL', 'Component_ CHAR(72) NOT NULL') @(
        , @('Main', 'App')
    )
    $sequence = 0
    Add-Table 'File' 1 @('File CHAR(72) NOT NULL', 'Component_ CHAR(72) NOT NULL', 'FileName CHAR(255) NOT NULL LOCALIZABLE', 'FileSize LONG NOT NULL', 'Version CHAR(72)', 'Language CHAR(20)', 'Attributes SHORT', 'Sequence SHORT NOT NULL') @(
        foreach ($f in $payload) {
            $item = Get-Item -LiteralPath (Join-Path $work $f.Key)
            $v = $item.VersionInfo
            $fileVersion = $null
            $language = $null
            if ($v.FileVersion) {
                $fileVersion = '{0}.{1}.{2}.{3}' -f $v.FileMajorPart, $v.FileMinorPart, $v.FileBuildPart, $v.FilePrivatePart
                $language = '1033'
            }
            $sequence++
            , @($f.Key, 'App', $f.Name, [int]$item.Length, $fileVersion, $language, 512, $sequence) # vital
        }
    )
    Add-Table 'Media' 1 @('DiskId SHORT NOT NULL', 'LastSequence SHORT NOT NULL', 'DiskPrompt CHAR(64) LOCALIZABLE', 'Cabinet CHAR(255)', 'VolumeLabel CHAR(32)', 'Source CHAR(72)') @(
        , @(1, $payload.Count, $null, '#app.cab', $null, $null)
    )
    Add-Table 'Shortcut' 1 @('Shortcut CHAR(72) NOT NULL', 'Directory_ CHAR(72) NOT NULL', 'Name CHAR(128) NOT NULL LOCALIZABLE', 'Component_ CHAR(72) NOT NULL', 'Target CHAR(72) NOT NULL', 'Arguments CHAR(255)', 'Description CHAR(255) LOCALIZABLE', 'Hotkey SHORT', 'Icon_ CHAR(72)', 'IconIndex SHORT', 'ShowCmd SHORT', 'WkDir CHAR(72)') @(
        , @('StartMenu', 'ProgramMenuFolder', "PUN3|$shortcut", 'App', '[#app.exe]', $null, $name, $null, $null, $null, 1, 'APPDIR')
        # The PDF's own icon, from the program that opens PDFs.
        if ($manual) { , @('Manual', 'ProgramMenuFolder', "PUN3MAN|$shortcut manual", 'App', '[#manual]', $null, "The $name manual", $null, $null, $null, 1, 'APPDIR') }
    )
    # On uninstall, our folder goes if it's empty. Never "Programs" itself.
    Add-Table 'RemoveFile' 1 @('FileKey CHAR(72) NOT NULL', 'Component_ CHAR(72) NOT NULL', 'FileName CHAR(255) LOCALIZABLE', 'DirProperty CHAR(72) NOT NULL', 'InstallMode SHORT NOT NULL') @(
        , @('AppDir', 'App', $null, 'APPDIR', 2)
        # Moved to another folder: ours go from the old one. (An upgrade has
        # removed them by now; the very same MSI again hasn't.)
        foreach ($f in $payload) { , @("Old_$($f.Key)", 'App', $f.Name, 'MovedFrom', 1) }
        , @('OldDir', 'App', $null, 'MovedFrom', 1)
    )

    # ---- upgrades ----------------------------------------------------------
    Add-Table 'Upgrade' 5 @('UpgradeCode CHAR(38) NOT NULL', 'VersionMin CHAR(20)', 'VersionMax CHAR(20)', 'Language CHAR(255)', 'Attributes LONG NOT NULL', 'Remove CHAR(255)', 'ActionProperty CHAR(72) NOT NULL') @(
        , @($upgradeCode, '0.0.0', $Version, $null, (256 + 512), $null, 'OLDERFOUND') # up to and with this one: replaced
        , @($upgradeCode, $Version, $null, $null, 2, $null, 'NEWERFOUND')             # newer: only detected
    )
    $newer = "A newer version of $name is already installed, so nothing was changed. To go back to [ProductVersion], uninstall the newer one first (Windows Settings, Apps). Your settings, sounds and sets stay."
    Add-Table 'LaunchCondition' 1 @('Condition CHAR(255) NOT NULL', 'Description CHAR(255) NOT NULL LOCALIZABLE') @(
        , @('Installed OR NOT ALLUSERS', "$name installs for the current user only (no ALLUSERS).")
    )
    Add-Table 'CustomAction' 1 @('Action CHAR(72) NOT NULL', 'Type SHORT NOT NULL', 'Source CHAR(72)', 'Target CHAR(255)') @(
        , @('RefuseDowngrade', 19, $null, $newer)
        # The very same MSI again: put everything back, instead of doing nothing.
        , @('InstallAgain', 51, 'REINSTALL', 'ALL')
        , @('KeepFolder', 51, 'APPDIR', '[PREVIOUSDIR]')
        , @('EndFolder', 51, 'APPDIR', '[APPDIR]\')
        , @('OwnFolder', 51, 'APPDIR', "[APPDIR]$own\")
        , @('MoveFolder', 51, 'MovedFrom', '[PREVIOUSDIR]')
        , @('CheckFolder', (53 + 64), 'CheckFolderScript', $null) # JScript in a property; go on if it can't run
    )
    # Uninstalling goes by the folder in the registry, whatever APPDIR says.
    $keep = 'PREVIOUSDIR AND (NOT APPDIR OR REMOVE)'
    # Always a folder of our own, so nobody else's files are in it.
    $noEnd = 'NOT ({0} >> "\")'
    $notOwn = 'NOT ({0} ~>> "\' + $own + '\")'
    $again = 'Installed AND NOT REINSTALL AND NOT REMOVE AND NOT RESUME'

    $sequenceColumns = @('Action CHAR(72) NOT NULL', 'Condition CHAR(255)', 'Sequence SHORT')
    Add-Table 'InstallExecuteSequence' 1 $sequenceColumns @(
        , @('FindRelatedProducts', $null, 25)
        , @('RefuseDowngrade', 'NEWERFOUND', 50)
        , @('AppSearch', $null, 60)
        , @('KeepFolder', $keep, 70)
        , @('EndFolder', "APPDIR AND NOT REMOVE AND $($noEnd -f 'APPDIR')", 71)
        , @('OwnFolder', "APPDIR AND NOT REMOVE AND $($notOwn -f 'APPDIR')", 72)
        , @('MoveFolder', 'PREVIOUSDIR AND APPDIR AND NOT REMOVE AND NOT (PREVIOUSDIR ~= APPDIR)', 73)
        , @('LaunchConditions', $null, 100)
        , @('InstallAgain', $again, 150)
        , @('CostInitialize', $null, 800)
        , @('FileCost', $null, 900)
        , @('CostFinalize', $null, 1000)
        , @('InstallValidate', $null, 1400)
        , @('InstallInitialize', $null, 1500)
        # Inside the transaction: if the new version fails, the old one is back.
        , @('RemoveExistingProducts', $null, 1510)
        , @('ProcessComponents', $null, 1600)
        , @('UnpublishFeatures', $null, 1800)
        , @('RemoveRegistryValues', $null, 2600)
        , @('RemoveShortcuts', $null, 3200)
        , @('RemoveFiles', $null, 3500)
        , @('InstallFiles', $null, 4000)
        , @('CreateShortcuts', $null, 4500)
        , @('WriteRegistryValues', $null, 5000)
        , @('RegisterUser', $null, 6000)
        , @('RegisterProduct', $null, 6100)
        , @('PublishFeatures', $null, 6300)
        , @('PublishProduct', $null, 6400)
        , @('InstallFinalize', $null, 6600)
    )
    Add-Table 'InstallUISequence' 1 $sequenceColumns @(
        , @('DoneDlg', $null, -1)
        , @('FailedDlg', $null, -3)
        , @('FindRelatedProducts', $null, 25)
        , @('NewerDlg', 'NEWERFOUND', 50)
        , @('AppSearch', $null, 60)
        , @('KeepFolder', $keep, 70)
        , @('EndFolder', "APPDIR AND NOT REMOVE AND $($noEnd -f 'APPDIR')", 71)
        , @('OwnFolder', "APPDIR AND NOT REMOVE AND $($notOwn -f 'APPDIR')", 72)
        , @('LaunchConditions', $null, 100)
        , @('InstallAgain', $again, 150)
        , @('CostInitialize', $null, 800)
        , @('FileCost', $null, 900)
        , @('CostFinalize', $null, 1000)
        , @('FolderDlg', 'NOT REMOVE AND NOT RESUME', 1100)
        , @('ProgressDlg', $null, 1280)
        , @('ExecuteAction', $null, 1300)
    )

    # ---- the windows -------------------------------------------------------
    # A double click asks for the folder, then: progress, "it's installed".
    Add-Table 'TextStyle' 1 @('TextStyle CHAR(72) NOT NULL', 'FaceName CHAR(32) NOT NULL', 'Size SHORT NOT NULL', 'Color LONG', 'StyleBits SHORT') @(
        , @('Body', 'Segoe UI', 9, $null, $null)
    )
    $title = "$name [ProductVersion]"
    $noAccess = "Windows doesn't allow writing in [2] without administrator rights. Cancel leaves everything as it was."
    Add-Table 'Dialog' 1 @('Dialog CHAR(72) NOT NULL', 'HCentering SHORT NOT NULL', 'VCentering SHORT NOT NULL', 'Width SHORT NOT NULL', 'Height SHORT NOT NULL', 'Attributes LONG', 'Title CHAR(128) LOCALIZABLE', 'Control_First CHAR(50) NOT NULL', 'Control_Default CHAR(50)', 'Control_Cancel CHAR(50)') @(
        # visible 1, modal 2, minimize 4, keep the progress window 16, error 65536
        , @('FolderDlg', 50, 50, 280, 110, 7, $title, 'Install', 'Install', 'Cancel')
        , @('NoFolderDlg', 50, 50, 280, 110, 3, $title, 'OK', 'OK', 'OK')
        , @('BrowseDlg', 50, 50, 280, 200, 3, $title, 'List', 'OK', 'Cancel')
        , @('ProgressDlg', 50, 50, 280, 90, 5, $title, 'Cancel', $null, 'Cancel')
        , @('DoneDlg', 50, 50, 280, 90, 7, $title, 'Close', 'Close', 'Close')
        , @('FailedDlg', 50, 50, 280, 90, 7, $title, 'Close', 'Close', 'Close')
        , @('NewerDlg', 50, 50, 280, 90, 7, $title, 'Close', 'Close', 'Close')
        , @('FilesInUse', 50, 50, 280, 90, 23, $title, 'Retry', 'Retry', 'Cancel') # the name Windows Installer looks for
        , @('ErrorDlg', 50, 50, 280, 110, 65543, $title, 'ErrorText', $null, $null)
    )
    Add-Table 'Control' 2 @('Dialog_ CHAR(72) NOT NULL', 'Control CHAR(50) NOT NULL', 'Type CHAR(20) NOT NULL', 'X SHORT NOT NULL', 'Y SHORT NOT NULL', 'Width SHORT NOT NULL', 'Height SHORT NOT NULL', 'Attributes LONG', 'Property CHAR(50)', 'Text LONGCHAR LOCALIZABLE', 'Control_Next CHAR(50)', 'Help CHAR(50) LOCALIZABLE') @(
        , @('FolderDlg', 'Text', 'Text', 12, 12, 256, 12, 3, $null, "Install $name for you only, in this folder:", $null, $null)
        , @('FolderDlg', 'Path', 'PathEdit', 12, 28, 190, 17, 3, 'APPDIR', $null, 'Change', $null)
        , @('FolderDlg', 'Change', 'PushButton', 208, 28, 60, 17, 3, $null, 'Change...', 'Install', $null)
        , @('FolderDlg', 'Note', 'Text', 12, 52, 256, 24, 3, $null, "If you choose another folder, the app gets its own folder in it: $own.", $null, $null)
        , @('FolderDlg', 'Install', 'PushButton', 142, 84, 60, 17, 3, $null, 'Install', 'Cancel', $null)
        , @('FolderDlg', 'Cancel', 'PushButton', 208, 84, 60, 17, 3, $null, 'Cancel', 'Path', $null)
        , @('NoFolderDlg', 'Text', 'Text', 12, 12, 256, 66, 3, $null, "$name can't go into that folder: Windows doesn't allow writing there without administrator rights.`r`n`r`nPlease choose another one.", $null, $null)
        , @('NoFolderDlg', 'OK', 'PushButton', 208, 84, 60, 17, 3, $null, 'OK', $null, $null)
        , @('BrowseDlg', 'Drive', 'DirectoryCombo', 12, 12, 190, 80, (3 + 131072), 'BROWSEDIR', $null, 'Up', $null) # fixed drives
        , @('BrowseDlg', 'Up', 'PushButton', 208, 12, 60, 17, 3, $null, 'Up', 'List', $null)
        , @('BrowseDlg', 'List', 'DirectoryList', 12, 34, 256, 110, 7, 'BROWSEDIR', $null, 'Path', $null)
        , @('BrowseDlg', 'Path', 'PathEdit', 12, 150, 256, 17, 3, 'BROWSEDIR', $null, 'OK', $null)
        , @('BrowseDlg', 'OK', 'PushButton', 142, 174, 60, 17, 3, $null, 'OK', 'Cancel', $null)
        , @('BrowseDlg', 'Cancel', 'PushButton', 208, 174, 60, 17, 3, $null, 'Cancel', 'Drive', $null)
        , @('ProgressDlg', 'Text', 'Text', 12, 12, 256, 14, 3, $null, 'One moment...', $null, $null)
        , @('ProgressDlg', 'Bar', 'ProgressBar', 12, 32, 256, 10, 65537, $null, $null, $null, $null)
        , @('ProgressDlg', 'Cancel', 'PushButton', 208, 64, 60, 17, 3, $null, 'Cancel', $null, $null)
        , @('DoneDlg', 'Installed', 'Text', 12, 12, 256, 44, 3, $null, "$name [ProductVersion] is installed.`r`n`r`nYou'll find it in the Start menu as $shortcut.", $null, $null)
        , @('DoneDlg', 'Removed', 'Text', 12, 12, 256, 44, 2, $null, "$name is uninstalled. Your settings, sounds and sets are still there.", $null, $null)
        , @('DoneDlg', 'Close', 'PushButton', 208, 64, 60, 17, 3, $null, 'Close', $null, $null)
        , @('FailedDlg', 'Text', 'Text', 12, 12, 256, 44, 3, $null, "That didn't work, and everything is as it was before.", $null, $null)
        , @('FailedDlg', 'Close', 'PushButton', 208, 64, 60, 17, 3, $null, 'Close', $null, $null)
        , @('NewerDlg', 'Text', 'Text', 12, 12, 256, 48, 3, $null, $newer, $null, $null)
        , @('NewerDlg', 'Close', 'PushButton', 208, 64, 60, 17, 3, $null, 'Close', $null, $null)
        , @('FilesInUse', 'Text', 'Text', 12, 12, 256, 38, 3, $null, "$name is running. Close it when you're ready, then choose Try again. Cancel leaves everything as it is.", $null, $null)
        , @('FilesInUse', 'Retry', 'PushButton', 142, 64, 60, 17, 3, $null, 'Try again', 'Cancel', $null)
        , @('FilesInUse', 'Cancel', 'PushButton', 208, 64, 60, 17, 3, $null, 'Cancel', 'Retry', $null)
        , @('ErrorDlg', 'ErrorText', 'Text', 12, 12, 256, 66, 3, $null, $null, $null, $null)
        # Windows Installer shows the buttons an error needs, and places them.
        foreach ($b in @('Abort', 'Cancel', 'Ignore', 'No', 'Ok', 'Retry', 'Yes')) {
            , @('ErrorDlg', $b.Substring(0, 1), 'PushButton', 110, 84, 60, 17, 3, $null, $b.Replace('Ok', 'OK'), $null, $null)
        }
    )
    Add-Table 'ControlEvent' 6 @('Dialog_ CHAR(72) NOT NULL', 'Control_ CHAR(50) NOT NULL', 'Event CHAR(50) NOT NULL', 'Argument CHAR(255) NOT NULL', 'Condition CHAR(255)', 'Ordering SHORT') @(
        , @('FolderDlg', 'Change', '[BROWSEDIR]', '[APPDIR]', '1', 1)
        , @('FolderDlg', 'Change', 'SpawnDialog', 'BrowseDlg', '1', 2)
        , @('FolderDlg', 'Install', '[APPDIR]', '[APPDIR]\', ($noEnd -f 'APPDIR'), 1)
        , @('FolderDlg', 'Install', '[APPDIR]', "[APPDIR]$own\", ($notOwn -f 'APPDIR'), 2)
        , @('FolderDlg', 'Install', 'DoAction', 'CheckFolder', '1', 3)
        , @('FolderDlg', 'Install', 'SpawnDialog', 'NoFolderDlg', 'FolderNo', 4)
        , @('FolderDlg', 'Install', 'SetTargetPath', 'APPDIR', 'NOT FolderNo', 5)
        , @('FolderDlg', 'Install', 'EndDialog', 'Return', 'NOT FolderNo', 6)
        , @('NoFolderDlg', 'OK', 'EndDialog', 'Return', '1', 1)
        , @('FolderDlg', 'Cancel', 'EndDialog', 'Exit', '1', 1)
        , @('BrowseDlg', 'Up', 'DirectoryListUp', '0', '1', 1)
        , @('BrowseDlg', 'OK', '[BROWSEDIR]', '[BROWSEDIR]\', ($noEnd -f 'BROWSEDIR'), 1)
        , @('BrowseDlg', 'OK', '[BROWSEDIR]', "[BROWSEDIR]$own\", ($notOwn -f 'BROWSEDIR'), 2)
        , @('BrowseDlg', 'OK', '[APPDIR]', '[BROWSEDIR]', '1', 3)
        , @('BrowseDlg', 'OK', 'EndDialog', 'Return', '1', 4)
        , @('BrowseDlg', 'Cancel', 'EndDialog', 'Return', '1', 1)
        , @('ProgressDlg', 'Cancel', 'EndDialog', 'Exit', '1', 1)
        , @('DoneDlg', 'Close', 'EndDialog', 'Return', '1', 1)
        , @('FailedDlg', 'Close', 'EndDialog', 'Exit', '1', 1)
        , @('NewerDlg', 'Close', 'EndDialog', 'Exit', '1', 1)
        , @('FilesInUse', 'Retry', 'EndDialog', 'Retry', '1', 1)
        , @('FilesInUse', 'Cancel', 'EndDialog', 'Exit', '1', 1)
        foreach ($b in @('Abort', 'Cancel', 'Ignore', 'No', 'Ok', 'Retry', 'Yes')) {
            , @('ErrorDlg', $b.Substring(0, 1), 'EndDialog', "Error$b", '1', 1)
        }
    )
    Add-Table 'ControlCondition' 4 @('Dialog_ CHAR(72) NOT NULL', 'Control_ CHAR(50) NOT NULL', 'Action CHAR(50) NOT NULL', 'Condition CHAR(255) NOT NULL') @(
        , @('DoneDlg', 'Installed', 'Hide', 'REMOVE="ALL"')
        , @('DoneDlg', 'Removed', 'Show', 'REMOVE="ALL"')
    )
    Add-Table 'EventMapping' 3 @('Dialog_ CHAR(72) NOT NULL', 'Control_ CHAR(50) NOT NULL', 'Event CHAR(50) NOT NULL', 'Attribute CHAR(50) NOT NULL') @(
        , @('ProgressDlg', 'Bar', 'SetProgress', 'Progress')
        , @('BrowseDlg', 'Drive', 'IgnoreChange', 'IgnoreChange') # a folder only highlighted in the list
    )
    Add-Table 'Error' 1 @('Error SHORT NOT NULL', 'Message LONGCHAR LOCALIZABLE') @(
        , @(1303, $noAccess)
    )
    # Windows Installer lists the programs in use here; without the table it
    # skips the FilesInUse window.
    Add-Table 'ListBox' 2 @('Property CHAR(72) NOT NULL', 'Order SHORT NOT NULL', 'Value CHAR(64) NOT NULL', 'Text CHAR(64) LOCALIZABLE') @()

    # ---- the icon, the cabinet's stream and the summary --------------------
    Add-Table 'Icon' 1 @('Name CHAR(72) NOT NULL', 'Data OBJECT NOT NULL') @()
    $record = Invoke-Com $installer 'CreateRecord' @(1)
    [void](Invoke-Com $record 'SetStream' @(1, $icon))
    Invoke-Sql "INSERT INTO ``Icon`` (``Name``, ``Data``) VALUES ('app.ico', ?)" $record
    $record = Invoke-Com $installer 'CreateRecord' @(1)
    [void](Invoke-Com $record 'SetStream' @(1, (Join-Path $work 'app.cab')))
    Invoke-Sql "INSERT INTO ``_Streams`` (``Name``, ``Data``) VALUES ('app.cab', ?)" $record

    $summary = $db.GetType().InvokeMember('SummaryInformation', 'GetProperty', $null, $db, @(20))
    foreach ($p in @(
            , @(2, 'Installation Database')
            , @(3, "$name $Version")
            , @(4, 'unreliable-mirrors')
            , @(5, 'Installer')
            , @(6, 'Installs for the current user, without administrator rights.')
            , @(7, 'x64;1033')
            , @(9, [guid]::NewGuid().ToString('B').ToUpperInvariant()) # the package code
            , @(14, 500)      # Windows Installer 5.0
            , @(15, (2 + 8))  # compressed; no elevation needed: no admin prompt
            , @(18, 'make-msi.ps1')
            , @(19, 2)        # opens read-only
        )) { Set-Com $summary 'Property' $p }
    [void](Invoke-Com $summary 'Persist')
    [void](Invoke-Com $db 'Commit')
    $coms.Reverse()
    foreach ($c in $coms) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($c) }
    $coms.Clear()

    # ==== SIGNING: the one place for it =====================================
    # Not signed for now (ADR 0352). Later: sign $msi here, e.g.
    #   signtool sign /fd SHA256 /tr <timestamp server> /td SHA256 ... $msi
    # The exe is signed before this script runs, so the zip has the same one.
    # ========================================================================

    Copy-Item -LiteralPath $msi $Out -Force # not moved: it gets its new folder's permissions
    Write-Host "$Out`: $((Get-Item -LiteralPath $Out).Length) bytes"
} finally {
    foreach ($c in $coms) { try { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($c) } catch { } }
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
