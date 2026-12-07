# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Tests the Windows installer (scripts\make-msi.ps1; issue #308, ADR 0352) by
# really installing and uninstalling it, so it runs on GitHub's own runners
# only, never on a person's PC: it stops anywhere else. CI's Windows job runs:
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
    static string Text(IntPtr w) { var s = new StringBuilder(2048); GetWindowText(w, s, 2048); return s.ToString(); }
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
function Start-App([string]$arguments = '') {
    $p = if ($arguments) { Start-Process $appExe -ArgumentList $arguments -PassThru } else { Start-Process $appExe -PassThru }
    for ($i = 0; $i -lt 100; $i++) {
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
    Assert ($properties.MSIRESTARTMANAGERCONTROL -eq 'DisableShutdown' -and $properties.REBOOT -eq 'ReallySuppress') 'it closes no app and never restarts Windows'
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
    $target = (New-Object -ComObject WScript.Shell).CreateShortcut($link).TargetPath
    Assert ($target -eq $appExe) "the shortcut opens $target"
    Set-Content $note 'mine'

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

#EXP
    foreach ($m in 'Disable', 'DisableShutdown', '0') {
        $app = Start-App
        $p = Start-Msi "exp $m ui" "/i $($d.Msi) MSIRESTARTMANAGERCONTROL=$m"
        Start-Sleep 5; Save-Screen 'exp'; Write-Host "  EXP $m ui: $([Win]::Read($p.Id))"
        [void][Win]::Click($p.Id, 'Cancel'); [void][Win]::Click($p.Id, 'Close'); [void]$p.WaitForExit(15000); if (-not $p.HasExited) { $p.Kill() }
        Write-Host "  EXP $m ui: code $($p.ExitCode) app dead: $($app.HasExited)"
        Invoke-Msi "exp $m qn" "/i $($d.Msi) /qn MSIRESTARTMANAGERCONTROL=$m" 0, 3010, 1603, 1602
        Start-Sleep 1; Write-Host "  EXP $m qn: app dead: $($app.HasExited)"
        if (-not $app.HasExited) { Stop-App $app }
        Invoke-Msi 'exp back' "/x $($d.Msi) /qn" 0, 3010, 1605
        Invoke-Msi 'exp back' "/i $($c.Msi) /qn" 0, 3010
    }
#EXPEND
    $app = Start-App
    Invoke-Msi 'Silent upgrade while the app runs' "/i $($d.Msi) /qn" 0, 3010
    Test-Alive $app
    Test-Installed $d.Dir '1.0.10'
    Stop-App $app

    $app = Start-App
    $p = Start-Msi 'Upgrade with windows while the app runs, cancelled' "/i $($e.Msi)"
    Wait-Window $p 'is running. Close it when'
    Test-Alive $app
    Push-Button $p 'Cancel'
    Wait-Msi $p 1602
    Test-Alive $app
    Test-Installed $d.Dir '1.0.10'

    $p = Start-Msi 'Upgrade with windows, the app closed when asked' "/i $($e.Msi)"
    Wait-Window $p 'is running. Close it when'
    Stop-App $app
    Push-Button $p 'Try again'
    Wait-Window $p 'find it in the Start menu as pun.ktu.red.3'
    Push-Button $p 'Close'
    Wait-Msi $p 0
    Test-Installed $e.Dir '1.1.0'

    $app = if ($Exe) { Start-App '--no-opengl' } else { Start-App }
    Invoke-Msi 'Silent reinstall while the real app runs' "/i $($f.Msi) /qn" 0, 3010
    Test-Alive $app
    Test-Installed $f.Dir '1.1.0'
    Stop-App $app

    $app = Start-App
    $p = Start-Msi 'Uninstall with a progress bar while the app runs' "/x $($f.Msi) /qb"
    Start-Sleep 8
    Save-Screen 'basic'
    Write-Host "  windows: $([Win]::Read($p.Id)) exited: $($p.HasExited)"
    if (-not $p.HasExited) { [void][Win]::Click($p.Id, 'Cancel') }
    [void]$p.WaitForExit(20000)
    Write-Host "  code: $($p.ExitCode)"
    Test-Alive $app

    Invoke-Msi 'Silent uninstall while the app runs' "/x $($f.Msi) /qn" 0, 3010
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
    Write-Host "The installer works ($([int]$watch.Elapsed.TotalSeconds) s)."
} catch {
    Write-Host "$_`n$($_.ScriptStackTrace)"
    if ($lastLog -and (Test-Path $lastLog)) {
        Write-Host "---- the end of $lastLog"
        Get-Content $lastLog -Tail 80 | Write-Host
    }
    exit 1
}
