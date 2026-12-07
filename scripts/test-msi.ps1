# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Tests the Windows installer (scripts\make-msi.ps1; issues #308 and #311,
# ADR 0352 and 0353) by really installing and uninstalling it, so it runs on
# GitHub's own runners only, never on a person's PC: it stops anywhere else.
# CI's Windows job runs:
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-msi.ps1 -Exe <the built exe> -Logs <folder>
#
# -Exe   the real app, installed and started too; without it, dummies only
# -Logs  where msiexec's logs and the screenshots go (CI keeps them on failure)
#
# The dummies are tiny windowed programs that all have the same file version,
# so each test also shows that the new exe lands whatever its version says.

param(
    [string]$Exe = '',
    [string]$Logs = (Join-Path ([IO.Path]::GetTempPath()) 'pun-msi-logs')
)

if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') {
    Write-Host "test-msi.ps1 installs and uninstalls the app: it runs on GitHub's own runners only."
    exit 2
}

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$work = Join-Path $env:PUBLIC 'pun-msi-test' # where the second user can read it
New-Item -ItemType Directory -Force $work, $Logs | Out-Null
$Logs = (Resolve-Path $Logs).Path

$programs = Join-Path $env:LOCALAPPDATA 'Programs'
$appDir = Join-Path $programs 'pun.ktu.red.3'
$appExe = Join-Path $appDir 'pun.ktu.red.3.exe'
$link = Join-Path ([Environment]::GetFolderPath('Programs')) 'pun.ktu.red.3.lnk'
$settings = Join-Path $env:APPDATA 'pun.ktu.red.3\test-msi-settings.xml'
$note = Join-Path $appDir 'my own file.txt'

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class Win {
    delegate bool EnumProc(IntPtr w, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr w, EnumProc p, IntPtr l);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr w);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr w, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr w, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern bool PostMessage(IntPtr w, uint m, IntPtr a, IntPtr b);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr w, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr SendMessageTimeoutW(IntPtr w, uint m, IntPtr a, StringBuilder s, uint f, uint ms, out IntPtr r);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern uint PrivateExtractIconsW(string file, int index, int w, int h, IntPtr[] icons, uint[] ids, uint n, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool PostMessageW(IntPtr w, uint m, IntPtr a, IntPtr b);
    static string Class(IntPtr w) { var s = new StringBuilder(256); GetClassName(w, s, 256); return s.ToString(); }
    static bool IsEdit(IntPtr w) { return Class(w).ToLowerInvariant().Contains("edit"); }
    static string Text(IntPtr w) {
        var s = new StringBuilder(2048);
        IntPtr r;
        if (IsEdit(w)) SendMessageTimeoutW(w, 0x000D, (IntPtr)2048, s, 2, 2000, out r); // WM_GETTEXT: another process' edit field
        else GetWindowText(w, s, 2048);
        return s.ToString();
    }
    static List<IntPtr> Parts(int pid) {
        var all = new List<IntPtr>();
        EnumWindows((w, l) => {
            uint p; GetWindowThreadProcessId(w, out p);
            if (p == pid && IsWindowVisible(w)) {
                all.Add(w);
                EnumChildWindows(w, (c, m) => { if (IsWindowVisible(c)) all.Add(c); return true; }, IntPtr.Zero);
            }
            return true;
        }, IntPtr.Zero);
        return all;
    }
    public static string Read(int pid) {
        var s = new StringBuilder();
        foreach (var w in Parts(pid)) s.Append('[').Append(Text(w)).Append("] ");
        return s.ToString();
    }
    static IntPtr Find(int pid, string kind) {
        foreach (var w in Parts(pid)) if (kind == "edit" ? IsEdit(w) : Class(w) == kind) return w;
        return IntPtr.Zero;
    }
    static void Focus(IntPtr w) {
        PostMessageW(w, 0x0201, (IntPtr)1, (IntPtr)0x00020002); // a mouse click
        PostMessageW(w, 0x0202, IntPtr.Zero, (IntPtr)0x00020002);
    }
    public static string Path(int pid) { var w = Find(pid, "edit"); return w == IntPtr.Zero ? "" : Text(w); }
    // As a person does: click into the field, select all, type.
    public static bool Type(int pid, string text) {
        var w = Find(pid, "edit");
        if (w == IntPtr.Zero) return false;
        Focus(w);
        PostMessageW(w, 0x00B1, IntPtr.Zero, (IntPtr)(-1)); // EM_SETSEL
        foreach (var c in text) PostMessageW(w, 0x0102, (IntPtr)c, (IntPtr)1); // WM_CHAR
        return true;
    }
    public static bool Key(int pid, string kind, int key) {
        var w = Find(pid, kind);
        return w != IntPtr.Zero && PostMessageW(w, 0x0100, (IntPtr)key, (IntPtr)1); // WM_KEYDOWN
    }
    public static bool Click(int pid, string button) {
        foreach (var w in Parts(pid))
            if (Text(w).Replace("&", "") == button) { PostMessage(w, 0x00F5, IntPtr.Zero, IntPtr.Zero); return true; } // BM_CLICK
        return false;
    }
}
'@

function Assert($condition, [string]$what) {
    if (-not $condition) { throw "FAILED: $what" }
    Write-Host "  ok: $what"
}
# The Windows Installer API, late bound and with bare arguments, as in make-msi.ps1.
function Use-Com($object, [string]$kind, [string]$name, [object[]]$arguments = @()) {
    $bare = [object[]]@($arguments | ForEach-Object { $_.PSObject.BaseObject })
    $object.GetType().InvokeMember($name, $kind, $null, $object, $bare)
}
function Get-Hash([string]$path) { (Get-FileHash -LiteralPath $path).Hash }

$script:step = 0
function Start-Msi([string]$what, [string]$arguments) {
    $script:step++
    $log = Join-Path $Logs ('{0:d2}-{1}.log' -f $script:step, ($what -replace '[^\w.]+', '-'))
    Write-Host "$what`: msiexec $arguments"
    $p = Start-Process msiexec.exe -ArgumentList "$arguments /l*v `"$log`"" -PassThru
    [void]$p.Handle # keeps the exit code readable
    $script:lastLog = $log
    $p
}
function Wait-Msi($p, [int[]]$expected) {
    if (-not $p.WaitForExit(120000)) {
        Save-Screen 'timeout'
        throw "FAILED: msiexec still runs after two minutes; its windows: $([Win]::Read($p.Id))"
    }
    Assert ($expected -contains $p.ExitCode) "msiexec returned $($p.ExitCode), expected $($expected -join ' or ')"
    Assert (Test-Path -LiteralPath $settings) "the user's settings are there"
}
function Invoke-Msi([string]$what, [string]$arguments, [int[]]$expected = 0) {
    Wait-Msi (Start-Msi $what $arguments) $expected
}
function Save-Screen([string]$name) {
    try {
        $b = [Windows.Forms.SystemInformation]::VirtualScreen
        $image = New-Object Drawing.Bitmap $b.Width, $b.Height
        $g = [Drawing.Graphics]::FromImage($image)
        $g.CopyFromScreen($b.Location, [Drawing.Point]::Empty, $b.Size)
        $image.Save((Join-Path $Logs ('{0:d2}-{1}.png' -f $script:step, $name)))
    } catch { Write-Host "  (no screenshot: $_)" }
}
function Wait-Window($p, [string]$text) {
    for ($i = 0; $i -lt 300; $i++) {
        $seen = [Win]::Read($p.Id)
        if ($seen.Contains($text)) {
            Start-Sleep -Milliseconds 300
            Save-Screen 'window'
            Write-Host "  ok: the window says: $([Win]::Read($p.Id))"
            return
        }
        if ($p.HasExited) { throw "FAILED: msiexec ended ($($p.ExitCode)) before saying '$text'" }
        Start-Sleep -Milliseconds 200
    }
    Save-Screen 'timeout'
    throw "FAILED: no window says '$text'; seen: $seen"
}
function Push-Button($p, [string]$button) { Assert ([Win]::Click($p.Id, $button)) "pressed '$button'" }
function Set-Path($p, [string]$path) {
    Assert ([Win]::Type($p.Id, $path)) "typed $path"
    Start-Sleep -Milliseconds 500
    Assert ([Win]::Path($p.Id) -eq $path) "the field has $([Win]::Path($p.Id))"
}
# A double click: the first window, with the folder it should offer.
function Open-Msi([string]$what, $version, [string]$folder) {
    $p = Start-Msi $what "/i $($version.Msi)"
    Wait-Window $p 'for you only, in this folder' | Out-Null
    Assert ([Win]::Path($p.Id).TrimEnd('\') -eq $folder) "it offers $([Win]::Path($p.Id))"
    $p
}
function Close-Done($p) {
    Wait-Window $p 'find it in the Start menu as pun.ktu.red.3'
    Push-Button $p 'Close'
    Wait-Msi $p 0
}
# Where the app is from here on.
function Use-Folder([string]$folder) {
    $script:appDir = $folder
    $script:appExe = Join-Path $folder 'pun.ktu.red.3.exe'
}
function Start-App([string]$arguments = '') {
    $p = if ($arguments) { Start-Process $appExe -ArgumentList $arguments -PassThru } else { Start-Process $appExe -PassThru }
    for ($i = 0; $i -lt 300; $i++) {
        $p.Refresh()
        if ($p.HasExited) { throw "FAILED: the installed exe ended at once ($($p.ExitCode))" }
        if ($p.MainWindowHandle -ne 0) { break }
        Start-Sleep -Milliseconds 100
    }
    Assert ($p.MainWindowHandle -ne 0) 'the installed exe runs and has a window'
    $p
}
function Test-Alive($p) {
    Start-Sleep -Milliseconds 500
    $p.Refresh()
    Assert (-not $p.HasExited -and $p.Responding) 'the running app plays on'
}
function Stop-App($p) { $p.Kill(); $p.WaitForExit() }

# The installed products with our upgrade code.
function Get-Product { , @(Use-Com $installer GetProperty RelatedProducts @($upgradeCode) | ForEach-Object { $_ }) }
function Test-Installed([string]$from, [string]$version) {
    Assert ((Get-Hash $appExe) -eq (Get-Hash (Join-Path $from 'pun.ktu.red.3.exe'))) "the exe is $version's own"
    $codes = Get-Product
    Assert ($codes.Count -eq 1) 'exactly one version is installed'
    $name, $shown, $assignment = 'InstalledProductName', 'VersionString', 'AssignmentType' | ForEach-Object {
        Use-Com $installer GetProperty ProductInfo @($codes[0], $_) }
    Assert ($shown -eq $version -and $name -eq 'pun.ktu.red/3') "Windows lists $name $shown"
    Assert ($assignment -eq '0') 'for this user, not the whole machine'
    $shortcut = (New-Object -ComObject WScript.Shell).CreateShortcut($link)
    $target = $shortcut.TargetPath
    Assert ($target -eq $appExe) "the shortcut opens $target"
    Assert ($shortcut.IconLocation -eq ',0') "and shows the exe's icon"
    $shown = [Environment]::ExpandEnvironmentVariables((Use-Com $installer GetProperty ProductInfo @($codes[0], 'ProductIcon')))
    Assert ($shown -and (Get-Hash $shown) -eq (Get-Hash (Join-Path $root 'assets\icon\pun.ktu.red.3.ico'))) "Windows' list of apps has our icon: $shown"
    $stored = (Get-ItemProperty 'HKCU:\Software\unreliable-mirrors\pun.ktu.red.3').InstallFolder
    Assert ($stored -eq "$appDir\") "the registry has $stored"
}
# The exe's icon (ADR 0355), at each size, is the drawn image, pixel by pixel.
function Test-Icon([string]$exe) {
    foreach ($size in 16, 24, 32, 48, 256) {
        $handles = New-Object IntPtr[] 1
        [void][Win]::PrivateExtractIconsW($exe, 0, $size, $size, $handles, (New-Object uint32[] 1), 1, 0)
        Assert ($handles[0] -ne [IntPtr]::Zero) "the exe has an icon for $size px"
        $got = [Drawing.Icon]::FromHandle($handles[0]).ToBitmap()
        $drawn = New-Object Drawing.Bitmap (Join-Path $root "assets\icon\A-$size.png")
        $different = 0
        for ($y = 0; $y -lt $size; $y++) {
            for ($x = 0; $x -lt $size; $x++) {
                $p, $q = $got.GetPixel($x, $y), $drawn.GetPixel($x, $y)
                if ($p.A -ne $q.A -or ($q.A -and $p.ToArgb() -ne $q.ToArgb())) { $different++ }
            }
        }
        Assert ($got.Width -eq $size -and $different -eq 0) "its $size px image is A-$size.png ($different pixels differ)"
    }
}
function Test-Uninstalled {
    Assert ((Get-Product).Count -eq 0) 'nothing is installed'
    Assert (-not (Test-Path -LiteralPath $appExe)) 'the exe is gone'
    Assert (-not (Test-Path -LiteralPath $link)) 'the shortcut is gone'
    Assert (-not (Test-Path 'HKCU:\Software\unreliable-mirrors\pun.ktu.red.3')) 'the registry key is gone'
}

# A payload folder and its MSI; without an exe given, a dummy of its own.
function New-Version([string]$tag, [string]$version, [string]$exe = '') {
    $dir = Join-Path $work $tag
    New-Item -ItemType Directory -Force $dir | Out-Null
    $target = Join-Path $dir 'pun.ktu.red.3.exe'
    if ($exe) { Copy-Item -LiteralPath $exe $target }
    else {
        Add-Type -OutputType WindowsApplication -OutputAssembly $target -ReferencedAssemblies System.Windows.Forms -TypeDefinition @"
[assembly: System.Reflection.AssemblyFileVersion("1.0.0.0")]
public static class Dummy_$tag { public static void Main() {
    System.Windows.Forms.Application.Run(new System.Windows.Forms.Form { Text = "dummy $tag" }); } }
"@
    }
    foreach ($f in @('LICENSE', 'THIRD-PARTY-NOTICES', 'CONTENT-LICENSE')) { Copy-Item (Join-Path $root $f) $dir }
    Set-Content (Join-Path $dir 'SOURCE.txt') "source of $tag" -Encoding Ascii
    $msi = Join-Path $work "$tag.msi"
    & (Join-Path $PSScriptRoot 'make-msi.ps1') -Version $version -Files $dir -Out $msi
    [pscustomobject]@{ Dir = $dir; Msi = "`"$msi`""; Path = $msi; Version = $version }
}

$watch = [Diagnostics.Stopwatch]::StartNew()
try {
    $a = New-Version 'a' '1.0.1'
    $b = New-Version 'b' '1.0.2'
    $c = New-Version 'c' '1.0.2'
    $d = New-Version 'd' '1.0.10' # a number, not text: after 1.0.2
    $e = New-Version 'e' '1.1.0' $Exe
    $f = New-Version 'f' '1.1.0'
    $realArguments = if ($Exe) { '--no-opengl' } else { '' }

    Write-Host 'In the MSI: for the user, no elevation'
    $installer = New-Object -ComObject WindowsInstaller.Installer
    $db = Use-Com $installer InvokeMethod OpenDatabase @($e.Path, 0)
    $summary = Use-Com $db GetProperty SummaryInformation @(0)
    $word = Use-Com $summary GetProperty Property @(15)
    $template = Use-Com $summary GetProperty Property @(7)
    Assert (($word -band 8) -eq 8) "the no-elevation bit is set (Word Count $word)"
    Assert ($template -eq 'x64;1033') "the template is $template"
    $properties = @{}
    $view = Use-Com $db InvokeMethod OpenView @('SELECT `Property`, `Value` FROM `Property`')
    [void](Use-Com $view InvokeMethod Execute)
    while ($r = Use-Com $view InvokeMethod Fetch) {
        $key, $value = 1, 2 | ForEach-Object { Use-Com $r GetProperty StringData @($_) }
        $properties[$key] = $value
    }
    Assert (-not $properties.ContainsKey('ALLUSERS') -and -not $properties.ContainsKey('MSIINSTALLPERUSER')) 'no ALLUSERS'
    Assert ($properties.MSIRESTARTMANAGERCONTROL -eq 'Disable' -and $properties.REBOOT -eq 'ReallySuppress') 'it closes no app and never restarts Windows'
    $upgradeCode = $properties.UpgradeCode
    foreach ($o in @($view, $summary, $db)) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($o) }

    New-Item -ItemType Directory -Force (Split-Path $settings), $programs | Out-Null
    Set-Content $settings '<mine/>'
    Assert ((Get-Product).Count -eq 0) 'nothing is installed yet'

    Invoke-Msi 'ALLUSERS is refused' "/i $($a.Msi) /qn ALLUSERS=1" 1603
    Assert (-not (Test-Path $appDir)) 'nothing was installed'

    Invoke-Msi 'Install' "/i $($a.Msi) /qn"
    Test-Installed $a.Dir '1.0.1'
    $names = (Get-ChildItem $appDir | Sort-Object Name | ForEach-Object Name) -join ', '
    Assert ($names -eq 'CONTENT-LICENSE.txt, LICENSE.txt, pun.ktu.red.3.exe, SOURCE.txt, THIRD-PARTY-NOTICES.txt') "in ${appDir}: $names"
    Assert (Test-Path -LiteralPath $link) "the Start menu has $link"
    Set-Content $note 'mine'

    # The first MSI (#308) didn't store its folder: the usual one, then.
    Remove-ItemProperty 'HKCU:\Software\unreliable-mirrors\pun.ktu.red.3' InstallFolder
    Invoke-Msi 'Upgrade' "/i $($b.Msi) /qn"
    Test-Installed $b.Dir '1.0.2'
    Invoke-Msi 'Same version, another build' "/i $($c.Msi) /qn"
    Test-Installed $c.Dir '1.0.2'

    Set-Content $appExe 'broken'
    Remove-Item (Join-Path $appDir 'LICENSE.txt'), $link
    Invoke-Msi 'The very same MSI again' "/i $($c.Msi) /qn"
    Test-Installed $c.Dir '1.0.2'
    Assert ((Test-Path (Join-Path $appDir 'LICENSE.txt')) -and (Test-Path -LiteralPath $link)) 'what was missing is back'

    Invoke-Msi 'Downgrade' "/i $($a.Msi) /qn" 1603
    Assert (Select-String -LiteralPath $lastLog -SimpleMatch 'A newer version of pun.ktu.red/3 is already installed' -Quiet) 'the log says why'
    Test-Installed $c.Dir '1.0.2'
    $p = Start-Msi 'Downgrade with windows' "/i $($a.Msi)"
    Wait-Window $p 'A newer version of pun.ktu.red/3 is already installed'
    Push-Button $p 'Close'
    Wait-Msi $p 1602
    Test-Installed $c.Dir '1.0.2'

    # Left to itself, a silent install closes the app (the Restart Manager).
    $app = Start-App
    Invoke-Msi 'Silent upgrade while the app runs' "/i $($d.Msi) /qn" 0, 3010
    Test-Alive $app
    Test-Installed $d.Dir '1.0.10'
    Stop-App $app

    Invoke-Msi 'Upgrade to the real app' "/i $($e.Msi) /qn"
    Test-Installed $e.Dir '1.1.0'
    if ($Exe) { Test-Icon $appExe }
    $app = Start-App $realArguments
    $p = Open-Msi 'With windows while the real app runs, cancelled' $f $appDir
    Push-Button $p 'Install'
    Wait-Window $p 'is running. Close it when'
    Test-Alive $app
    Push-Button $p 'Cancel'
    Wait-Msi $p 1602
    Test-Alive $app
    Test-Installed $e.Dir '1.1.0'
    Invoke-Msi 'Silent while the real app runs' "/i $($f.Msi) /qn" 0, 3010
    Test-Alive $app
    Test-Installed $f.Dir '1.1.0'
    Stop-App $app

    $app = Start-App
    $p = Open-Msi 'With windows, the app closed when asked' $e $appDir
    Push-Button $p 'Install'
    Wait-Window $p 'is running. Close it when'
    Stop-App $app
    Push-Button $p 'Try again'
    Close-Done $p
    Test-Installed $e.Dir '1.1.0'

    $app = Start-App $realArguments
    $p = Start-Msi 'Uninstall with a progress bar while the app runs' "/x $($e.Msi) /qb"
    Wait-Window $p 'Retry' # Windows Installer's own window
    Push-Button $p 'Cancel'
    Wait-Msi $p 1602
    Test-Alive $app
    Invoke-Msi 'Silent uninstall while the app runs' "/x $($e.Msi) /qn" 0, 3010
    Test-Alive $app
    Test-Uninstalled
    Stop-App $app
    Assert ((Get-ChildItem $appDir | ForEach-Object Name) -eq 'my own file.txt') "only the user's own file is left in the folder"

    Remove-Item $note
    Invoke-Msi 'Install again' "/i $($a.Msi) /qn"
    Invoke-Msi 'Uninstall' "/x $($a.Msi) /qn"
    Test-Uninstalled
    Assert (-not (Test-Path $appDir)) 'the empty folder is gone'
    Assert (Test-Path $programs) "the Programs folder isn't"

    # ---- another folder ----------------------------------------------------
    $default = $appDir
    $place = Join-Path $env:SystemDrive 'pun folders'
    $music = Join-Path $place 'Music'
    $other = Join-Path $place 'Other'
    $locked = Join-Path $place 'Locked'
    New-Item -ItemType Directory -Force $music, $other, $locked | Out-Null
    $neighbour = Join-Path $music 'LICENSE.txt' # even with a name of ours
    Set-Content $neighbour 'the neighbour'
    & icacls $locked /deny "$($env:USERNAME):(OI)(CI)(WD,AD)" /Q | Out-Null # like Program Files for a user who isn't an admin

    $p = Open-Msi 'First window, cancelled' $a $default
    Push-Button $p 'Cancel'
    Wait-Msi $p 1602
    Assert (-not (Test-Path $default)) 'nothing was installed'

    $p = Open-Msi 'A folder that can not be written' $a $default
    Set-Path $p $locked
    Push-Button $p 'Install'
    Wait-Window $p "doesn't allow writing"
    Push-Button $p 'OK'
    Start-Sleep 1
    Assert (-not (Get-ChildItem $locked)) 'nothing is left there'
    Set-Path $p 'not a path'
    Push-Button $p 'Install'
    Wait-Window $p 'is unavailable' # Windows Installer's own
    Push-Button $p 'OK'
    Start-Sleep 1
    Set-Path $p $music
    Assert ([Win]::Key($p.Id, 'edit', 13)) 'pressed Enter'
    Close-Done $p
    Use-Folder (Join-Path $music 'pun.ktu.red.3')
    Test-Installed $a.Dir '1.0.1'
    Assert (-not (Test-Path $default)) 'nothing in the usual folder'

    Invoke-Msi 'A silent upgrade keeps the folder' "/i $($b.Msi) /qn"
    Test-Installed $b.Dir '1.0.2'

    $old = $appDir
    $app = Start-App
    $p = Open-Msi 'An upgrade to another folder, with Change, while the app runs' $c $appDir
    Push-Button $p 'Change...'
    Wait-Window $p '[Up]'
    Push-Button $p 'Up'
    Start-Sleep 1
    Save-Screen 'up'
    Assert ([Win]::Path($p.Id).TrimEnd('\') -eq $music) "Up goes to $([Win]::Path($p.Id))"
    Push-Button $p 'Up'
    Start-Sleep 1
    foreach ($key in 36, 40, 40) { [void][Win]::Key($p.Id, 'SysListView32', $key) } # Home, Down, Down: Locked, Music, Other
    Start-Sleep 1
    Save-Screen 'other'
    Assert ([Win]::Path($p.Id).TrimEnd('\') -eq $other) "highlighted: $([Win]::Path($p.Id))"
    Push-Button $p 'OK'
    Start-Sleep 1
    Save-Screen 'back'
    Use-Folder (Join-Path $other 'pun.ktu.red.3')
    Assert ([Win]::Path($p.Id).TrimEnd('\') -eq $appDir) "the first window has $([Win]::Path($p.Id))"
    Push-Button $p 'Install'
    Wait-Window $p 'is running. Close it when'
    Test-Alive $app
    Stop-App $app
    Push-Button $p 'Try again'
    Close-Done $p
    Test-Installed $c.Dir '1.0.2'
    Assert (-not (Test-Path $old)) 'the old folder is gone'
    Assert ((Get-Content $neighbour) -eq 'the neighbour') "the neighbour's file is there"

    Invoke-Msi 'Silent, to a folder that can not be written' "/i $($d.Msi) /qn APPDIR=`"$locked`"" 1603
    Test-Installed $c.Dir '1.0.2'

    $old = $appDir
    $p = Open-Msi 'The very same MSI again, to another folder' $c $appDir
    Set-Path $p $music
    $app = Start-App
    Push-Button $p 'Install'
    Wait-Window $p 'is running. Close it when'
    Test-Alive $app
    Stop-App $app
    Push-Button $p 'Try again'
    Close-Done $p
    Use-Folder (Join-Path $music 'pun.ktu.red.3')
    Test-Installed $c.Dir '1.0.2'
    Assert (-not (Test-Path $old)) 'the old folder is gone'

    $old = $appDir
    $app = Start-App
    Invoke-Msi 'Silent, the very same MSI again, to another folder, while the app runs' "/i $($c.Msi) /qn APPDIR=`"$other`"" 0, 3010
    Test-Alive $app
    Stop-App $app
    Use-Folder (Join-Path $other 'pun.ktu.red.3')
    Test-Installed $c.Dir '1.0.2'
    Assert (-not (Test-Path $old)) 'the old folder is gone'

    $old = $appDir
    Invoke-Msi 'Silent upgrade to a folder of its own' "/i $($d.Msi) /qn APPDIR=`"$music\PUN.ktu.red.3`""
    Use-Folder (Join-Path $music 'pun.ktu.red.3')
    Test-Installed $d.Dir '1.0.10'
    Assert (-not (Test-Path $old)) 'the old folder is gone'

    Set-Content (Join-Path $appDir 'my own file.txt') 'mine'
    Invoke-Msi 'Uninstall, whatever APPDIR says' "/x $($d.Msi) /qn APPDIR=`"$other`""
    Test-Uninstalled
    Assert ((Get-ChildItem $appDir | ForEach-Object Name) -eq 'my own file.txt') "only the user's own file is left in the folder"
    Assert ((Get-Content $neighbour) -eq 'the neighbour') "the neighbour's file is there"
    Write-Host "  left: $((Get-ChildItem $place -Recurse | ForEach-Object FullName) -join ', ')"
    Use-Folder $default

    # The runner's own user is an administrator with UAC off, so a user who
    # isn't one installs it too. (Windows Server lets such users install only
    # with this policy; Windows 10 and 11 do without.)
    Write-Host 'A user without administrator rights'
    $policy = 'HKLM:\Software\Policies\Microsoft\Windows\Installer'
    New-Item -Force $policy | Out-Null
    Set-ItemProperty $policy DisableMSI 0 -Type DWord
    $password = ConvertTo-SecureString ('Aa1!' + [guid]::NewGuid().ToString('N')) -AsPlainText -Force
    New-LocalUser puntest -Password $password | Out-Null
    Add-LocalGroupMember -SID S-1-5-32-545 -Member puntest # Users
    & icacls $work /grant 'puntest:(OI)(CI)M' /Q | Out-Null
    $credential = New-Object pscredential "$env:COMPUTERNAME\puntest", $password
    foreach ($action in @('i', 'x')) {
        $log = Join-Path $work "standard-user-$action.log"
        $p = Start-Process "$env:SystemRoot\System32\msiexec.exe" -ArgumentList "/$action $($a.Msi) /qn /l*v `"$log`"" -Credential $credential -LoadUserProfile -WorkingDirectory $work -PassThru
        [void]$p.Handle
        $done = $p.WaitForExit(120000)
        Copy-Item $log $Logs -ErrorAction SilentlyContinue
        Assert ($done -and $p.ExitCode -eq 0) "msiexec /$action returned $($p.ExitCode)"
        $there = Test-Path "$env:SystemDrive\Users\puntest\AppData\Local\Programs\pun.ktu.red.3\pun.ktu.red.3.exe"
        Assert ($there -eq ($action -eq 'i')) "in that user's own folder: $there"
    }
    # Program Files, which that user really can't write.
    $p = Start-Process "$env:SystemRoot\System32\msiexec.exe" -ArgumentList "/i $($a.Msi)" -Credential $credential -LoadUserProfile -WorkingDirectory $work -PassThru
    [void]$p.Handle
    Wait-Window $p 'for you only, in this folder'
    Set-Path $p $env:ProgramFiles
    Push-Button $p 'Install'
    Wait-Window $p "doesn't allow writing"
    Push-Button $p 'OK'
    Start-Sleep 1
    Push-Button $p 'Cancel'
    Wait-Msi $p 1602
    Write-Host "The installer works ($([int]$watch.Elapsed.TotalSeconds) s)."
} catch {
    Write-Host "$_`n$($_.ScriptStackTrace)"
    if ($lastLog -and (Test-Path $lastLog)) {
        Write-Host "---- the end of $lastLog"
        Get-Content $lastLog -Tail 80 | Write-Host
    }
    exit 1
}
