# SPDX-License-Identifier: AGPL-3.0-only
# Copyright (C) 2026 unreliable-mirrors

# Tests the Windows installer (scripts\make-msi.ps1; issues #308 and #311,
# ADR 0352 and 0353; #343, ADR 0371) by really installing and uninstalling it,
# so it runs on GitHub's own runners only, never on a person's PC: it stops
# anywhere else. With -TablesOnly it installs nothing: it only makes an MSI and
# reads its tables, so that runs anywhere.
# CI's Windows job runs:
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-msi.ps1 -Exe <the built exe> -Logs <folder>
#
# -Exe   the real app, installed and started too; without it, dummies only
# -PunkRender  with -Exe: the built punk-render.exe (issue #474, ADR 0492),
#        shipped beside it; installed, and asked for its --version
# -Logs  where msiexec's logs and the screenshots go (CI keeps them on failure)
# -TablesOnly  make an MSI (of -Exe, or of a dummy) and check what's in it
# -Msi   with -TablesOnly: check this MSI instead of making one
#
# The dummies are tiny windowed programs that all have the same file version,
# so each test also shows that the new exe lands whatever its version says.
# All but the first MSI carry a stand-in for the manual (#376, ADR 0405), so the
# tests see it and its Start menu shortcut come, go and come back on upgrades.

param(
    [string]$Exe = '',
    [string]$PunkRender = '',
    [string]$Logs = (Join-Path ([IO.Path]::GetTempPath()) 'pun-msi-logs'),
    [switch]$TablesOnly,
    [string]$Msi = ''
)

if ($Msi -and -not $TablesOnly) { throw '-Msi goes with -TablesOnly' }
if ($PunkRender -and -not $Exe) { throw '-PunkRender goes with -Exe' }
if (-not $TablesOnly -and ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted')) {
    Write-Host "test-msi.ps1 installs and uninstalls the app: it runs on GitHub's own runners only. (-TablesOnly installs nothing.)"
    exit 2
}

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
if ($TablesOnly) { $work = Join-Path ([IO.Path]::GetTempPath()) ('pun-msi-tables-' + [guid]::NewGuid().ToString('N')) }
else {
    $work = Join-Path $env:PUBLIC 'pun-msi-test' # where the second user can read it
    New-Item -ItemType Directory -Force $Logs | Out-Null
    $Logs = (Resolve-Path $Logs).Path
}
New-Item -ItemType Directory -Force $work | Out-Null

$programs = Join-Path $env:LOCALAPPDATA 'Programs'
$appDir = Join-Path $programs 'pun.ktu.red.3'
$appExe = Join-Path $appDir 'pun.ktu.red.3.exe'
$link = Join-Path ([Environment]::GetFolderPath('Programs')) 'pun.ktu.red.3.lnk'
$manualName = 'pun.ktu.red.3-manual.pdf' # ADR 0405, issue #376
$manualLink = Join-Path ([Environment]::GetFolderPath('Programs')) 'pun.ktu.red.3 manual.lnk'
$settings = Join-Path $env:APPDATA 'pun.ktu.red.3\test-msi-settings.xml'
$note = Join-Path $appDir 'my own file.txt'
$classes = 'HKCU:\Software\Classes'
$setType = 'pun.ktu.red.3.set' # what a .punk3 is to Windows (its ProgID)
$rival = '' # another program's ProgID that is the default for .punk3

Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System.Windows.Forms -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
// Counts the shell's "file types changed" messages, which make Explorer read the
// types and their icons again.
public class TypesChanged : System.Windows.Forms.NativeWindow {
    [StructLayout(LayoutKind.Sequential)] struct Entry { public IntPtr Folder; [MarshalAs(UnmanagedType.Bool)] public bool Below; }
    [DllImport("shell32.dll")] static extern uint SHChangeNotifyRegister(IntPtr w, int sources, int events, uint message, int n, ref Entry e);
    [DllImport("shell32.dll")] static extern IntPtr SHChangeNotification_Lock(IntPtr change, uint pid, out IntPtr items, out int what);
    [DllImport("shell32.dll")] static extern bool SHChangeNotification_Unlock(IntPtr l);
    public static volatile int Count;
    public static volatile bool Listening;
    public static void Listen() {
        var t = new System.Threading.Thread(() => {
            var w = new TypesChanged();
            w.CreateHandle(new System.Windows.Forms.CreateParams());
            var all = new Entry { Below = true };
            Listening = SHChangeNotifyRegister(w.Handle, 0x8002, 0x08000000, 0x8001, 1, ref all) != 0; // SHCNE_ASSOCCHANGED
            System.Windows.Forms.Application.Run();
            GC.KeepAlive(w); // else .NET may drop the window, and with it every message
        });
        t.SetApartmentState(System.Threading.ApartmentState.STA);
        t.IsBackground = true;
        t.Start();
    }
    protected override void WndProc(ref System.Windows.Forms.Message m) {
        if (m.Msg == 0x8001) {
            IntPtr items; int what;
            var l = SHChangeNotification_Lock(m.WParam, (uint)m.LParam.ToInt64(), out items, out what);
            if (l != IntPtr.Zero) { if ((what & 0x08000000) != 0) Count++; SHChangeNotification_Unlock(l); }
        }
        base.WndProc(ref m);
    }
}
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
    [DllImport("shlwapi.dll", CharSet = CharSet.Unicode)] static extern int AssocQueryStringW(int flags, int what, string type, string verb, StringBuilder s, ref int n);
    // What Explorer uses for a file type: 1 the open command, 3 its name, 15 its icon.
    public static string Assoc(string type, int what) {
        int n = 2048;
        var s = new StringBuilder(n);
        int r = AssocQueryStringW(0, what, type, null, s, ref n);
        return r == 0 ? s.ToString() : "nothing (0x" + r.ToString("x8") + ")";
    }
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
    $script:toldBefore = [TypesChanged]::Count
    $script:installs = $arguments.StartsWith('/i ')
    $p = Start-Process msiexec.exe -ArgumentList "$arguments /l*v `"$log`"" -PassThru
    [void]$p.Handle # keeps the exit code readable
    $script:lastLog = $log
    $p
}
function Wait-Msi($p, [int[]]$expected) {
    $told = $script:toldBefore
    if (-not $p.WaitForExit(120000)) {
        Save-Screen 'timeout'
        throw "FAILED: msiexec still runs after two minutes; its windows: $([Win]::Read($p.Id))"
    }
    Assert ($expected -contains $p.ExitCode) "msiexec returned $($p.ExitCode), expected $($expected -join ' or ')"
    # Issue #363: Windows Installer has Explorer read the types and icons again
    # after each install and upgrade; not after an uninstall.
    if ($p.ExitCode -in 0, 3010 -and $script:installs) {
        for ($i = 0; $i -lt 50 -and [TypesChanged]::Count -eq $told; $i++) { Start-Sleep -Milliseconds 200 }
        Assert ([TypesChanged]::Count -gt $told) "the shell heard that file types changed: $([TypesChanged]::Count - $told) time(s)"
    }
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
    # The manual, in the MSIs that were given one (not in the first's, as before #376).
    $pdf = Join-Path $appDir $manualName
    if (Test-Path -LiteralPath (Join-Path $from $manualName)) {
        Assert ((Test-Path -LiteralPath $pdf) -and (Get-Hash $pdf) -eq (Get-Hash (Join-Path $from $manualName))) "the manual is $version's own"
        Assert (Test-Path -LiteralPath $manualLink) "the Start menu has $manualLink"
        $target = (New-Object -ComObject WScript.Shell).CreateShortcut($manualLink).TargetPath
        Assert ($target -eq $pdf) "it opens $target"
    } else {
        Assert (-not (Test-Path -LiteralPath $pdf) -and -not (Test-Path -LiteralPath $manualLink)) "$version has no manual and no shortcut to it"
    }
    # punk-render, in the MSIs that carry it (issue #474).
    $render = Join-Path $appDir 'punk-render.exe'
    if (Test-Path -LiteralPath (Join-Path $from 'punk-render.exe')) {
        Assert ((Test-Path -LiteralPath $render) -and (Get-Hash $render) -eq (Get-Hash (Join-Path $from 'punk-render.exe'))) "punk-render.exe is $version's own, beside the app"
    } else {
        Assert (-not (Test-Path -LiteralPath $render)) "$version has no punk-render.exe"
    }
    $shown = [Environment]::ExpandEnvironmentVariables((Use-Com $installer GetProperty ProductInfo @($codes[0], 'ProductIcon')))
    Assert ($shown -and (Get-Hash $shown) -eq (Get-Hash (Join-Path $root 'assets\icon\pun.ktu.red.3.ico'))) "Windows' list of apps has our icon: $shown"
    $stored = (Get-ItemProperty 'HKCU:\Software\unreliable-mirrors\pun.ktu.red.3').InstallFolder
    Assert ($stored -eq "$appDir\") "the registry has $stored"
    Test-SetType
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
# The default value of a key; nothing without the key.
function Get-Default([string]$key) { $k = Get-Item -LiteralPath $key -ErrorAction SilentlyContinue; if ($k) { $k.GetValue('') } }
# The programs for .punk3.
function Get-Candidate { $k = Get-Item "$classes\.punk3\OpenWithProgids" -ErrorAction SilentlyContinue; if ($k) { $k.GetValueNames() } }
# A .punk3 is ours (ADR 0371), and its default is nobody's or the other program's.
function Test-SetType {
    $open = "`"$appExe`" `"%1`""
    Assert ((Get-Default "$classes\$setType") -eq 'pun.ktu.red/3 set') 'a .punk3 is a pun.ktu.red/3 set'
    $got = Get-Default "$classes\$setType\shell\open\command"
    Assert ($got -eq $open) "opened by $got"
    $got = Get-Default "$classes\$setType\DefaultIcon"
    Assert ($got -eq "$appExe,0") "its icon: $got"
    Assert (@(Get-Candidate) -contains $setType) 'the app is one of the programs for .punk3'
    Assert ([string](Get-Default "$classes\.punk3") -eq $rival) "the default for .punk3 is '$rival'"
    Assert (-not (Test-Path "$classes\.punset")) 'nothing for .punset'
    if ($rival) { return }
    Assert ([Win]::Assoc('.punk3', 1) -eq $open) "Windows opens a .punk3 with $([Win]::Assoc('.punk3', 1))"
    Assert ([Win]::Assoc('.punk3', 3) -eq 'pun.ktu.red/3 set') "calls it $([Win]::Assoc('.punk3', 3))"
    Assert ([Win]::Assoc('.punk3', 15) -eq "$appExe,0") "and shows the icon $([Win]::Assoc('.punk3', 15))"
}
# A double click on a set (with a dummy installed: it shows what it got).
function Test-DoubleClick([string]$tag) {
    $set = Join-Path $work 'my set.punk3'
    Set-Content $set 'a set'
    Start-Process $set
    $want = "dummy $tag [$set]"
    for ($i = 0; $i -lt 150; $i++) {
        $p = Get-Process pun.ktu.red.3 -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -eq $want }
        if ($p) { break }
        Start-Sleep -Milliseconds 200
    }
    if (-not $p) { Save-Screen 'double-click' }
    Assert $p "a double click on a set starts the app with it: $want"
    Stop-App $p
}
function Test-Uninstalled {
    Assert (-not (Test-Path "$classes\$setType")) 'the file type is gone'
    if ($rival) { Assert ((Get-Default "$classes\.punk3") -eq $rival -and (@(Get-Candidate) -join ', ') -eq $rival) "the other program still has .punk3" }
    else { Assert (-not (Test-Path "$classes\.punk3")) 'nothing is left for .punk3' }
    Assert ((Get-Product).Count -eq 0) 'nothing is installed'
    Assert (-not (Test-Path -LiteralPath $appExe)) 'the exe is gone'
    Assert (-not (Test-Path -LiteralPath $link)) 'the shortcut is gone'
    Assert (-not (Test-Path -LiteralPath (Join-Path $appDir $manualName))) 'the manual is gone'
    Assert (-not (Test-Path -LiteralPath $manualLink)) "the manual's shortcut is gone"
    Assert (-not (Test-Path 'HKCU:\Software\unreliable-mirrors\pun.ktu.red.3')) 'the registry key is gone'
}

# A payload folder and its MSI; without an exe given, a dummy of its own. A
# stand-in for the manual (the site's release makes the real one), unless
# -NoManual: an MSI as the first ones were, or from a caller without it.
function New-Version([string]$tag, [string]$version, [string]$exe = '', [switch]$NoManual) {
    $dir = Join-Path $work $tag
    New-Item -ItemType Directory -Force $dir | Out-Null
    $target = Join-Path $dir 'pun.ktu.red.3.exe'
    if ($exe) {
        Copy-Item -LiteralPath $exe $target
        # ONNX Runtime, which the build puts beside it (issue #348).
        $ort = Join-Path (Split-Path -LiteralPath $exe) 'onnxruntime.dll'
        if (Test-Path -LiteralPath $ort) { Copy-Item -LiteralPath $ort $dir }
        # The command-line renderer, beside it as in the zip (issue #474).
        if ($PunkRender) { Copy-Item -LiteralPath $PunkRender (Join-Path $dir 'punk-render.exe') }
    } else {
        Add-Type -OutputType WindowsApplication -OutputAssembly $target -ReferencedAssemblies System.Windows.Forms -TypeDefinition @"
[assembly: System.Reflection.AssemblyFileVersion("1.0.0.0")]
public static class Dummy_$tag { public static void Main(string[] args) {
    System.Windows.Forms.Application.Run(new System.Windows.Forms.Form { Text = "dummy $tag" + (args.Length > 0 ? " [" + string.Join("|", args) + "]" : "") }); } }
"@
    }
    foreach ($f in @('LICENSE', 'THIRD-PARTY-NOTICES', 'CONTENT-LICENSE')) { Copy-Item (Join-Path $root $f) $dir }
    Set-Content (Join-Path $dir 'SOURCE.txt') "source of $tag" -Encoding Ascii
    if (-not $NoManual) {
        $pdf = "%PDF-1.4`n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj`n2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj`n" +
            "3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 200]>>endobj`ntrailer<</Root 1 0 R>>`n% manual of $tag`n%%EOF`n"
        [IO.File]::WriteAllText((Join-Path $dir $manualName), $pdf, [Text.Encoding]::ASCII)
    }
    $msi = Join-Path $work "$tag.msi"
    & (Join-Path $PSScriptRoot 'make-msi.ps1') -Version $version -Files $dir -Out $msi
    [pscustomobject]@{ Dir = $dir; Msi = "`"$msi`""; Path = $msi; Version = $version }
}

# The rows of a query, each an array of strings.
function Get-Row($db, [string]$sql, [int]$columns) {
    $view = Use-Com $db InvokeMethod OpenView @($sql)
    [void](Use-Com $view InvokeMethod Execute)
    while ($r = Use-Com $view InvokeMethod Fetch) {
        , @(1..$columns | ForEach-Object { Use-Com $r GetProperty StringData @($_) })
        [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($r)
    }
    [void](Use-Com $view InvokeMethod Close)
    [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($view)
}
# What's in an MSI, opened read-only; returns its upgrade code. $manual: it was
# given the manual ($true) or not ($false); $null: either (an MSI from elsewhere).
# $render: the same for punk-render.exe.
function Test-Tables([string]$path, $manual = $null, $render = $null) {
    Write-Host "In ${path}: for the user, no elevation"
    $db = Use-Com $installer InvokeMethod OpenDatabase @($path, 0)
    $summary = Use-Com $db GetProperty SummaryInformation @(0)
    $word = Use-Com $summary GetProperty Property @(15)
    $template = Use-Com $summary GetProperty Property @(7)
    Assert (($word -band 8) -eq 8) "the no-elevation bit is set (Word Count $word)"
    Assert ($template -eq 'x64;1033') "the template is $template"
    $properties = @{}
    foreach ($r in Get-Row $db 'SELECT `Property`, `Value` FROM `Property`' 2) { $properties[$r[0]] = $r[1] }
    Assert (-not $properties.ContainsKey('ALLUSERS') -and -not $properties.ContainsKey('MSIINSTALLPERUSER')) 'no ALLUSERS'
    Assert ($properties.MSIRESTARTMANAGERCONTROL -eq 'Disable' -and $properties.REBOOT -eq 'ReallySuppress') 'it closes no app and never restarts Windows'

    # Root 1 is HKCU; a key, its value's name (empty: the default) and the value.
    $own = 'Software\unreliable-mirrors\pun.ktu.red.3'
    $type = "Software\Classes\$setType"
    $expected = @(
        "1 | $own | InstalledVersion | [ProductVersion]"
        "1 | $own | InstallFolder | [APPDIR]"
        "1 | $type | * | " # goes whole on uninstall
        "1 | $type |  | pun.ktu.red/3 set"
        "1 | $type\DefaultIcon |  | [#app.exe],0"
        "1 | $type\shell\open\command |  | `"[#app.exe]`" `"%1`""
        "1 | Software\Classes\.punk3\OpenWithProgids | $setType | "
    )
    $rows = @(Get-Row $db 'SELECT `Root`, `Key`, `Name`, `Value`, `Component_` FROM `Registry`' 5)
    $got = @($rows | ForEach-Object { $_[0..3] -join ' | ' })
    foreach ($line in $expected) { Assert ($got -ccontains $line) "the registry entry $line" }
    Assert ($got.Count -eq $expected.Count) "and no others ($($got.Count))"
    Assert (-not @($rows | Where-Object { $_[4] -ne 'App' })) 'they come and go with the app'
    $file = @(Get-Row $db 'SELECT `File`, `Component_`, `FileName` FROM `File`' 3 | Where-Object { $_[0] -eq 'app.exe' })
    Assert ($file.Count -eq 1 -and $file[0][1] -eq 'App' -and $file[0][2] -like '*|pun.ktu.red.3.exe') '[#app.exe] is the exe, where it gets installed'
    $file = @(Get-Row $db 'SELECT `File`, `Component_`, `FileName` FROM `File`' 3 | Where-Object { $_[0] -eq 'manual' })
    $links = @(Get-Row $db 'SELECT `Shortcut`, `Directory_`, `Name`, `Component_`, `Target` FROM `Shortcut`' 5 | ForEach-Object { $_ -join ' | ' })
    $expected = @('StartMenu | ProgramMenuFolder | PUN3|pun.ktu.red.3 | App | [#app.exe]')
    if ($null -eq $manual) { $manual = $file.Count -gt 0 }
    if ($manual) {
        Assert ($file.Count -eq 1 -and $file[0][1] -eq 'App' -and $file[0][2] -ceq "MANUAL.PDF|$manualName") "[#manual] is the manual, $($file[0][2])"
        $expected += 'Manual | ProgramMenuFolder | PUN3MAN|pun.ktu.red.3 manual | App | [#manual]'
    } else { Assert ($file.Count -eq 0) 'no manual' }
    foreach ($line in $expected) { Assert ($links -ccontains $line) "the shortcut $line" }
    Assert ($links.Count -eq $expected.Count) "and no others ($($links.Count))"
    # punk-render beside the app (issue #474), when it was given; PATH stays
    # as it is: no Environment table.
    $file = @(Get-Row $db 'SELECT `File`, `Component_`, `FileName` FROM `File`' 3 | Where-Object { $_[0] -eq 'render.exe' })
    if ($null -eq $render) { $render = $file.Count -gt 0 }
    if ($render) {
        Assert ($file.Count -eq 1 -and $file[0][1] -eq 'App' -and $file[0][2] -ceq 'PUNKREND.EXE|punk-render.exe') "[#render.exe] is punk-render.exe, beside the app: $($file[0][2])"
    } else { Assert ($file.Count -eq 0) 'no punk-render.exe' }
    $tables = @(Get-Row $db 'SELECT `Name` FROM `_Tables`' 1 | ForEach-Object { $_[0] })
    Assert ($tables -notcontains 'Environment') 'no Environment table: PATH is left alone'
    $at = @{}
    foreach ($r in Get-Row $db 'SELECT `Action`, `Sequence` FROM `InstallExecuteSequence`' 2) { $at[$r[0]] = [int]$r[1] }
    Assert ($at.RemoveExistingProducts -lt $at.RemoveRegistryValues -and $at.RemoveRegistryValues -lt $at.WriteRegistryValues) "an upgrade removes the old version's entries, then writes its own"
    foreach ($o in @($summary, $db)) { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($o) }
    $properties.UpgradeCode
}

if ($TablesOnly) {
    try {
        $installer = New-Object -ComObject WindowsInstaller.Installer
        if ($Msi) { [void](Test-Tables (Resolve-Path -LiteralPath $Msi).Path) }
        else {
            [void](Test-Tables (New-Version 'tables' '1.0.0' $Exe).Path $true ([bool]$PunkRender))
            [void](Test-Tables (New-Version 'bare' '1.0.0' $Exe -NoManual).Path $false ([bool]$PunkRender))
        }
        Write-Host 'The tables are right. Nothing was installed.'
    } finally { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
    exit 0
}

$watch = [Diagnostics.Stopwatch]::StartNew()
try {
    $a = New-Version 'a' '1.0.1' -NoManual # as before #376; the others have one
    $b = New-Version 'b' '1.0.2'
    $c = New-Version 'c' '1.0.2'
    $d = New-Version 'd' '1.0.10' # a number, not text: after 1.0.2
    $e = New-Version 'e' '1.1.0' $Exe
    $f = New-Version 'f' '1.1.0'
    $realArguments = if ($Exe) { '--no-opengl' } else { '' }

    $installer = New-Object -ComObject WindowsInstaller.Installer
    [void](Test-Tables $a.Path $false $false)
    $upgradeCode = Test-Tables $e.Path $true ([bool]$PunkRender)
    [TypesChanged]::Listen()

    New-Item -ItemType Directory -Force (Split-Path $settings), $programs | Out-Null
    Set-Content $settings '<mine/>'
    Assert ((Get-Product).Count -eq 0) 'nothing is installed yet'

    Invoke-Msi 'ALLUSERS is refused' "/i $($a.Msi) /qn ALLUSERS=1" 1603
    Assert (-not (Test-Path $appDir)) 'nothing was installed'

    Assert ([TypesChanged]::Listening) 'listening for the shell''s messages'
    Invoke-Msi 'Install' "/i $($a.Msi) /qn"
    Test-Installed $a.Dir '1.0.1'
    Test-DoubleClick 'a'
    $names = (Get-ChildItem $appDir | Sort-Object Name | ForEach-Object Name) -join ', '
    Assert ($names -eq 'CONTENT-LICENSE.txt, LICENSE.txt, pun.ktu.red.3.exe, SOURCE.txt, THIRD-PARTY-NOTICES.txt') "in ${appDir}: $names"
    Assert (Test-Path -LiteralPath $link) "the Start menu has $link"
    Set-Content $note 'mine'

    # The first MSI (#308) didn't store its folder: the usual one, then. Those up
    # to 3.0.2 had no file type.
    Remove-ItemProperty 'HKCU:\Software\unreliable-mirrors\pun.ktu.red.3' InstallFolder
    Remove-Item "$classes\$setType", "$classes\.punk3" -Recurse
    Invoke-Msi 'Upgrade' "/i $($b.Msi) /qn"
    Test-Installed $b.Dir '1.0.2'
    Invoke-Msi 'Same version, another build' "/i $($c.Msi) /qn"
    Test-Installed $c.Dir '1.0.2'

    Set-Content $appExe 'broken'
    Remove-Item (Join-Path $appDir 'LICENSE.txt'), (Join-Path $appDir $manualName), $link, $manualLink
    Remove-Item "$classes\$setType" -Recurse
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
    # ONNX Runtime beside the real app, when its build has one (issue #348).
    $ort = Join-Path $e.Dir 'onnxruntime.dll'
    if (Test-Path -LiteralPath $ort) {
        Assert ((Get-Hash (Join-Path $appDir 'onnxruntime.dll')) -eq (Get-Hash $ort)) 'onnxruntime.dll is installed beside it'
    }
    # punk-render runs from where it's installed (issue #474).
    if ($PunkRender) {
        $said = & (Join-Path $appDir 'punk-render.exe') --version
        Assert ($LASTEXITCODE -eq 0 -and "$said" -match '^punk-render \d+\.\d+\.\d+') "the installed punk-render.exe --version says $said"
    }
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
    Write-Host 'Another program is the default for .punk3'
    $rival = 'other.program'
    New-Item -Force "$classes\.punk3\OpenWithProgids" | Out-Null
    Set-Item "$classes\.punk3" $rival
    Set-ItemProperty "$classes\.punk3\OpenWithProgids" $rival ''
    Invoke-Msi 'Install again' "/i $($a.Msi) /qn"
    Test-Installed $a.Dir '1.0.1'
    Invoke-Msi 'An upgrade beside the other program' "/i $($b.Msi) /qn"
    Test-Installed $b.Dir '1.0.2'
    Invoke-Msi 'Uninstall' "/x $($b.Msi) /qn"
    Test-Uninstalled
    Remove-Item "$classes\.punk3" -Recurse
    $rival = ''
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
        # 5 minutes (issue #475): the first install as a new user also makes
        # that user's profile, slow on a busy runner; 2 minutes ran out once.
        $limit = 300
        $done = $p.WaitForExit($limit * 1000)
        Copy-Item $log $Logs -ErrorAction SilentlyContinue
        Assert $done "msiexec /$action ended within $limit s"
        Assert ($p.ExitCode -eq 0) "msiexec /$action returned $($p.ExitCode)"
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
