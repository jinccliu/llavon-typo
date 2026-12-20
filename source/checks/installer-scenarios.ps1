# 安裝與移除的情境測試。不需要系統管理員，登錄只寫在 HKCU\Software\LlavonTypoInstallTest。
# 要先在這個腳本的資料夾準備：
#   pkg\、pkg2\                  package.py 產生的兩個包，DLL 內容不同
#   fix\x64\、fix\x86\          orig.dll（官方 275）、typo.dll 和 shift.dll（以前換上去的版本）
#   regsvr-x64.exe、regsvr-x86.exe  用 cc.bat 編譯的 regsvr-test.cpp
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$T = "$root\t\有 空白 (1)"; $llavon = "$T\Llavon IME"; $bin = "$llavon\bin"; $app = "$T\Llavon Typo"; $ime = "$T\Llavon Typo IME"; $start = "$T\startup"
$base = 'HKCU:\Software\LlavonTypoInstallTest'; $self = '{FECE27BA-CD28-4B7B-A7A5-1E3D57A2E473}'; $official = '{C262415B-2D5F-4DA8-A7F5-0798802ECFAC}'
$sha = @{}; foreach ($p in 'fix\x64\orig', 'fix\x86\orig', 'fix\x64\typo', 'fix\x86\typo', 'fix\x64\shift', 'fix\x86\shift') { $sha[(Get-FileHash "$root\$p.dll").Hash] = $p.Split('\')[-1] }
foreach ($v in 'pkg', 'pkg2') { foreach ($a in 'x64', 'x86') { $sha[(Get-FileHash "$root\$v\$a\llavon-typo-ime.dll").Hash] = if ($v -eq 'pkg') { 'v1' } else { 'v2' } } }
function Name($p) { if (-not $p) { '-' } elseif (-not (Test-Path -LiteralPath $p)) { 'MISSING' } else { $h = (Get-FileHash -LiteralPath $p).Hash; if ($sha[$h]) { $sha[$h] } else { '?' } } }
function Live($a) { if ($a -eq 'x64') { "$bin\llavon-ime.dll" } else { "$bin\x86\llavon-ime.dll" } }
function Server($a, $c) { $k = Get-Item -LiteralPath "$base\$a\Software\Classes\CLSID\$c\InprocServer32" -ErrorAction SilentlyContinue; if ($k) { $k.GetValue('') } }
function Restart { if (-not (Test-Path "$root\restart.txt")) { return }
    foreach ($p in Get-Content "$root\restart.txt" -Encoding UTF8) { if (Test-Path -LiteralPath $p -PathType Leaf) { Remove-Item -LiteralPath $p -Force } elseif ((Test-Path -LiteralPath $p) -and -not @(Get-ChildItem -LiteralPath $p -Force).Count) { Remove-Item -LiteralPath $p -Force } }
    Remove-Item "$root\restart.txt" }
function Readable { $k = "$base\user\Software\Llavon Typo"; @((Get-Item -LiteralPath $k).GetAccessControl('Access').GetAccessRules($true, $false, [Security.Principal.SecurityIdentifier]) | Where-Object { $_.IdentityReference.Value -eq 'S-1-15-2-1' -and $_.RegistryRights -eq 'ReadKey' -and $_.AccessControlType -eq 'Allow' }).Count -eq 1 }
function New-State($kind = 'orig') {
    if (Test-Path "$root\restart.txt") { Remove-Item "$root\restart.txt" }
    if (Test-Path "$root\t") { Remove-Item "$root\t" -Recurse -Force }; if (Test-Path $base) { Remove-Item $base -Recurse -Force }
    New-Item -ItemType Directory "$bin\x86", "$llavon\tables", $start -Force | Out-Null; New-Item "$base\user\Software" -Force | Out-Null
    foreach ($a in 'x64', 'x86') { Copy-Item "$root\fix\$a\$kind.dll" (Live $a); $k = New-Item "$base\$a\Software\Classes\CLSID\$official\InprocServer32" -Force; Set-ItemProperty -LiteralPath $k.PSPath -Name '(default)' -Value (Live $a)
        if ($kind -ne 'orig') { Copy-Item "$root\fix\$a\orig.dll" "$(Live $a).orig" } }
    'x' | Set-Content "$bin\llavon-ime-service.exe"; '{}' | Set-Content "$llavon\tables\bopomofo_char.json"; '{}' | Set-Content "$llavon\tables\tokenizer-v2.json" }
function Invoke-Script($pkg, $name) { $o = & powershell -NoProfile -ExecutionPolicy Bypass -File "$root\$pkg\$name.ps1" -App $app -Ime $ime -Startup $start -TestRoot $root 2>&1 | Out-String; $script:code = $LASTEXITCODE; $script:out = $o; Write-Host ($o.Trim() -replace '(?m)^', '      ') }
$bad = 0
function State { $f = @(Get-ChildItem -LiteralPath $ime -Directory -ErrorAction SilentlyContinue).Count; $user = (Get-Item "$base\user\Software\Llavon Typo" -ErrorAction SilentlyContinue); $shift = if ($user) { $user.GetValue('LeftShiftKeepsMode') }
    $left = @(Get-ChildItem -LiteralPath $T -Directory -Filter 'Llavon Typo.old-*').Count + @(Get-ChildItem -LiteralPath $bin, "$bin\x86" -File -Filter '*.new-*').Count
    "official=$(Name (Live x64))/$(Name (Live x86)) mine=$(Name (Server x64 $self))/$(Name (Server x86 $self)) folders=$f app=$(Test-Path "$app\llavon-typo.exe") link=$(Test-Path "$start\拉風近音糾錯.lnk") shift=$shift left=$left" }
function Assert-State($what, $want, $exit) { $now = State; $ok = $now -eq $want -and $code -eq $exit; if (-not $ok) { $script:bad++ }; Write-Host "$(if ($ok) {'PASS'} else {'FAIL'}) $what -> $now exit=$code$(if (-not $ok) {"`n     wanted $want exit=$exit"})" }
function Assert($what, $ok) { if (-not $ok) { $script:bad++ }; Write-Host "$(if ($ok) {'PASS'} else {'FAIL'}) $what" }
$on = 'official=orig/orig mine=v1/v1 folders=1 app=True link=True shift= left=0'; $off = 'official=orig/orig mine=-/- folders=0 app=False link=False shift= left=0'
New-State; Invoke-Script pkg install; Assert-State 'install' $on 0
Assert 'nothing installed is marked as downloaded' (-not @(Get-ChildItem -LiteralPath $app, $ime, $start -Recurse -File | Where-Object { Get-Item -LiteralPath $_.FullName -Stream Zone.Identifier -ErrorAction SilentlyContinue }).Count)
Invoke-Script pkg install; Assert-State 'install again' $on 0
Invoke-Script pkg2 install; Assert-State 'upgrade' $on.Replace('v1/v1', 'v2/v2') 0
Set-Content -LiteralPath (Live x64) 'a later official build'; Set-Content -LiteralPath (Live x86) 'a later official build'
Invoke-Script pkg2 install; Assert-State 'install again after an official update' $on.Replace('v1/v1', 'v2/v2').Replace('orig/orig', '?/?') 0
Invoke-Script pkg2 uninstall; Assert-State 'uninstall after an official update' $off.Replace('orig/orig', '?/?') 0
Invoke-Script pkg2 uninstall; Assert-State 'uninstall again' $off.Replace('orig/orig', '?/?') 0
New-State; Invoke-Script pkg install; Invoke-Script pkg2 uninstall; Assert-State 'newer uninstaller' $off 0
# without a usable official input method nothing happens
New-State; Remove-Item "$base\x64\Software\Classes\CLSID\$official" -Recurse; Invoke-Script pkg install; Assert-State 'no official registration' $off 1
New-State; Remove-Item "$bin\llavon-ime-service.exe"; Invoke-Script pkg install; Assert-State 'no official service' $off 1
New-State; Remove-Item "$llavon\tables\tokenizer-v2.json"; Invoke-Script pkg install; Assert-State 'an official build that is too old' $off 1
# a PC where the official DLL had been replaced
foreach ($kind in 'typo', 'shift') { New-State $kind; Invoke-Script pkg install; Assert-State "from the replaced DLL ($kind)" $on.Replace('shift=', 'shift=1') 0
    Assert '  programs in an AppContainer can read the setting' (Readable); Invoke-Script pkg install; Assert '  and after another install' (Readable)
    Invoke-Script pkg uninstall; Assert-State "  then uninstall" $off 0 }
New-State typo; New-Item "$base\user\Software\Llavon Typo" -Force | Out-Null; New-ItemProperty "$base\user\Software\Llavon Typo" -Name LeftShiftKeepsMode -Value 0 -PropertyType DWord | Out-Null
Invoke-Script pkg install; Assert-State 'the choice of the user stays' $on.Replace('shift=', 'shift=0') 0
New-State typo; Remove-Item "$bin\llavon-ime.dll.orig"; Invoke-Script pkg install; Assert-State 'no copy of the original' $on.Replace('orig/orig', 'typo/orig').Replace('shift=', 'shift=1') 0
New-State typo; $hold = [IO.File]::Open("$bin\x86\llavon-ime.dll", 'Open', 'Read', 'Read'); Invoke-Script pkg install; $hold.Close(); Assert-State 'the replaced DLL cannot be moved' $on.Replace('orig/orig', 'orig/typo').Replace('shift=', 'shift=1') 0
# registration fails
foreach ($arch in 'x64', 'x86') {
    $env:LLAVON_TEST_REGSVR_FAIL = $arch
    New-State; Invoke-Script pkg install; Assert-State "$arch cannot be registered" $off 1
    New-State; $env:LLAVON_TEST_REGSVR_FAIL = ''; Invoke-Script pkg install; $env:LLAVON_TEST_REGSVR_FAIL = $arch
    Invoke-Script pkg2 install; Assert "$arch cannot be registered during an upgrade: says so and exits 1" ($code -eq 1)
    $env:LLAVON_TEST_REGSVR_FAIL = ''; Invoke-Script pkg2 install; Assert-State '  the same upgrade again' $on.Replace('v1/v1', 'v2/v2') 0
}
# DLLs in use
Add-Type -Namespace K -Name N -MemberDefinition '[DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)] public static extern IntPtr LoadLibraryExW(string n, IntPtr f, uint x); [DllImport("kernel32")] public static extern bool FreeLibrary(IntPtr h);'
New-State; Invoke-Script pkg install; $m = [K.N]::LoadLibraryExW((Server x64 $self), [IntPtr]::Zero, 1); Assert 'a program uses it' ($m -ne [IntPtr]::Zero)
Invoke-Script pkg2 install; Assert-State 'upgrade while in use' $on.Replace('v1/v1', 'v2/v2').Replace('folders=1', 'folders=2') 0
[void][K.N]::FreeLibrary($m); Invoke-Script pkg2 install; Assert-State 'the next install clears the old one' $on.Replace('v1/v1', 'v2/v2') 0
$m = [K.N]::LoadLibraryExW((Server x64 $self), [IntPtr]::Zero, 1); Invoke-Script pkg2 uninstall; Assert-State 'uninstall while in use' $off.Replace('folders=0', 'folders=1') 0
[void][K.N]::FreeLibrary($m); Invoke-Script pkg2 uninstall; Assert-State 'the next uninstall clears the rest' $off 0
# Windows deletes what was left at the next restart, whatever was installed in between
foreach ($case in 'uninstall', 'uninstall twice', 'newer and back', 'companion') {
    New-State; Invoke-Script pkg install
    $use = if ($case -eq 'companion') { "$app\llama.dll" } else { Server x64 $self }
    $m = [K.N]::LoadLibraryExW($use, [IntPtr]::Zero, 1); if ($m -eq [IntPtr]::Zero) { throw 'not loaded' }
    if ($case -eq 'newer and back') { Invoke-Script pkg2 install } else { Invoke-Script pkg uninstall }
    Assert "${case}: something is left for the restart" (Test-Path "$root\restart.txt")
    if ($case -eq 'uninstall twice') { [void][K.N]::FreeLibrary($m); $m = [IntPtr]::Zero; Invoke-Script pkg uninstall }
    Invoke-Script pkg install; if ($m -ne [IntPtr]::Zero) { [void][K.N]::FreeLibrary($m) }; Restart
    Assert-State "  $case, install, restart" $on 0
    Assert '  all files of the companion are there' (-not (Compare-Object (Get-ChildItem "$root\pkg\app" -Name) (Get-ChildItem $app -Name)))
}
New-State; Invoke-Script pkg install; $m = [K.N]::LoadLibraryExW((Server x64 $self), [IntPtr]::Zero, 1); Invoke-Script pkg uninstall; [void][K.N]::FreeLibrary($m); Restart; Assert-State 'uninstall while in use, restart' $off 0
# damaged installation
New-State; Invoke-Script pkg install; [IO.File]::WriteAllBytes((Server x86 $self), [byte[]](77, 90, 0, 0)); Invoke-Script pkg install; Assert-State 'a damaged DLL, then install' $on 0
[IO.File]::WriteAllBytes((Server x86 $self), [byte[]](77, 90, 0, 0)); [IO.File]::WriteAllBytes("$app\llavon-typo.exe", [byte[]](77, 90, 0, 0)); Invoke-Script pkg uninstall; Assert-State 'damaged files, then uninstall' $off 0
New-State; Invoke-Script pkg install; Remove-Item -LiteralPath $ime -Recurse -Force; Invoke-Script pkg uninstall; Assert-State 'the folder is gone, then uninstall' $off 0
# a damaged package
New-State; Copy-Item "$root\pkg" "$root\pkg3" -Recurse -Force; Add-Content "$root\pkg3\x86\llavon-typo-ime.dll" 'x'; Invoke-Script pkg3 install; Assert-State 'a damaged package' $off 1; Remove-Item "$root\pkg3" -Recurse -Force
Write-Host "failures: $bad"; Remove-Item "$root\t" -Recurse -Force; Remove-Item $base -Recurse -Force
