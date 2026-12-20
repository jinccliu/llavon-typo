# 拉風糾錯版：和官方的拉風輸入法並排安裝，不修改官方的檔案。
param(
    [string]$UserSid = '',
    [string]$App = "$env:ProgramFiles\Llavon Typo",
    [string]$Ime = "$env:ProgramFiles\Llavon Typo IME",
    [string]$Startup = [Environment]::GetFolderPath('CommonStartup'),
    [string]$TestRoot = ''
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$self = '{FECE27BA-CD28-4B7B-A7A5-1E3D57A2E473}'; $selfProfile = '{27F9945B-C583-4756-B4D7-F9E577C603AD}'
$official = '{C262415B-2D5F-4DA8-A7F5-0798802ECFAC}'
$arches = 'x64', 'x86'; $names = @{ x64 = '64 位元'; x86 = '32 位元' }
$dllName = 'llavon-typo-ime.dll'
$want = @{ x64 = '150040EA2CB527796F20FB993BADEB94236CCBF13F4C01ECA6E63C4598A32228'; x86 = 'C8CB734F28A9AE866889BDD42911802066443F654618D144C57A888AAA322532' }
# 以前的做法是直接換掉官方的 DLL。這些是換上去的版本，看到就換回官方原檔。
$replaced = @{ x64 = @('A3A2A686045BE21F45EFF348CC95617BFE74274E6DFFC5388B1EC2E0A09FF874', '359C55179EBC7DBEF7596FCDE00B5AD5E24E601ECBF2EF8E08861B5896AA9624', '7C7F42BE69BD4CB2560D9EED18203A989FE5F05BCCB2F24D97F71331BC869B4B'); x86 = @('4FE28247677016AC3F01C9B4E05C7E567581BAAFF2A4152A044C5A551DDAA72C', 'FE1CBC38A2EB42A84FE1FBC88E94228084A4BC9B280A515693BE7A7E0B49BD47', '0C163EC1215C7EC3239641E59BA445E6DB493099FD1421F4B0C8FD9CDA325D90') }
$originals = @{ x64 = '5A5096A0A514C8C3AF90FCC9551B13E330A5880184B576F2E4DA6AC8C9E435A1'; x86 = 'CE0E66E80C2FCCD8B612FA241191F49A2038EEEF2630EC65C2C5E1CC7EECAE58' }
# 其中左 Shift 不切換中英的版本。
$quietShift = 'A3A2A686045BE21F45EFF348CC95617BFE74274E6DFFC5388B1EC2E0A09FF874', '359C55179EBC7DBEF7596FCDE00B5AD5E24E601ECBF2EF8E08861B5896AA9624'
function Get-Sha($p) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash }
function Stop-Here($text) { Write-Host $text -ForegroundColor Red; exit 1 }
if ($TestRoot) {
    # 測試：登錄寫到測試專用的機碼，不需要系統管理員，也不碰正在執行的糾錯程式。
    $base = 'HKCU:\Software\LlavonTypoInstallTest'
    $classes = @{ x64 = "$base\x64\Software\Classes\CLSID"; x86 = "$base\x86\Software\Classes\CLSID" }
    $regsvr = @{ x64 = "$TestRoot\regsvr-x64.exe"; x86 = "$TestRoot\regsvr-x86.exe" }
    $userKey = "$base\user\Software\Llavon Typo"; $quit = '--pipe llavon-typo-install-test --quit'
} else {
    if (-not [Environment]::Is64BitProcess) { Stop-Here '請用 64 位元的 PowerShell 執行，沒有做任何修改。' }
    $id = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not $id.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Stop-Here '需要系統管理員權限，沒有做任何修改。' }
    $classes = @{ x64 = 'HKLM:\SOFTWARE\Classes\CLSID'; x86 = 'HKLM:\SOFTWARE\Classes\WOW6432Node\CLSID' }
    $regsvr = @{ x64 = "$env:SystemRoot\System32\regsvr32.exe"; x86 = "$env:SystemRoot\SysWOW64\regsvr32.exe" }
    # 系統管理員可能是另一個帳號，所以個人設定要寫到平常使用的那個帳號。
    if ($UserSid -notmatch '^S-1-[0-9-]+$' -or -not (Test-Path -LiteralPath "Registry::HKEY_USERS\$UserSid\Software")) { $UserSid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value }
    $userKey = "Registry::HKEY_USERS\$UserSid\Software\Llavon Typo"; $quit = '--quit'
}
# 已登錄的 DLL 路徑；沒有登錄就是空的。
function Get-Server($arch, $clsid) {
    $key = Get-Item -LiteralPath "$($classes[$arch])\$clsid\InprocServer32" -ErrorAction SilentlyContinue
    if ($key) { [string]$key.GetValue('') }
}
function Register-Dll($arch, $dll) {
    $p = Start-Process -FilePath $regsvr[$arch] -ArgumentList '/s', "`"$dll`"" -Wait -PassThru -WindowStyle Hidden
    if ($p.ExitCode -ne 0 -or (Get-Server $arch $self) -ne $dll) { throw "$($names[$arch])輸入法登錄失敗（$($p.ExitCode)）" }
}
function Unregister-Dll($arch, $dll) {
    $p = Start-Process -FilePath $regsvr[$arch] -ArgumentList '/u', '/s', "`"$dll`"" -Wait -PassThru -WindowStyle Hidden
    if ($p.ExitCode -ne 0 -or (Get-Server $arch $self)) { throw "$($names[$arch])輸入法取消登錄失敗（$($p.ExitCode)）" }
}
function Stop-Companion {
    # 它損壞或被防毒擋住時，照樣要能重裝或移除。
    $exe = "$App\llavon-typo.exe"
    try { if (Test-Path -LiteralPath $exe) { Start-Process -FilePath $exe -ArgumentList $quit -Wait -WindowStyle Hidden } }
    catch { Write-Host "無法請糾錯程式結束，繼續處理。$_" -ForegroundColor Yellow }
}
# 把以前換掉的官方 DLL 換回來。做不到只提醒，因為不影響新的做法。
function Restore-Official {
    foreach ($arch in $arches) {
        $live = Get-Server $arch $official
        if (-not $live -or -not (Test-Path -LiteralPath $live) -or (Get-Sha $live) -notin $replaced[$arch]) { continue }
        $stamp = Get-Date -Format yyyyMMddHHmmss; $fresh = "$live.new-$stamp"; $aside = "$live.replaced-$stamp"
        try {
            $source = Get-ChildItem -LiteralPath (Split-Path $live) -File -Filter 'llavon-ime.dll.*' | Where-Object { (Get-Sha $_.FullName) -eq $originals[$arch] } | Select-Object -First 1
            if (-not $source) { throw '找不到原檔的備份，請再執行一次官方的安裝程式。' }
            Copy-Item -LiteralPath $source.FullName -Destination $fresh
            if ((Get-Sha $fresh) -ne $originals[$arch]) { throw '複製後內容不符。' }
            # 使用中的 DLL 不能覆寫，但可以改名。
            Move-Item -LiteralPath $live -Destination $aside
            try { Move-Item -LiteralPath $fresh -Destination $live } catch { Move-Item -LiteralPath $aside -Destination $live; throw }
            Write-Host "官方拉風的$($names[$arch]) DLL：已換回原檔。" -ForegroundColor Green
        } catch {
            if (Test-Path -LiteralPath $fresh) { Remove-Item -LiteralPath $fresh -Force -ErrorAction SilentlyContinue }
            Write-Host "官方拉風的$($names[$arch]) DLL 沒有換回原檔：$_" -ForegroundColor Yellow
        }
    }
}
# 刪除自己的資料夾。還在使用的檔案，等下次重新開機時由 Windows 刪除。
# Windows 只記路徑，所以先改成不會再用到的名稱，免得刪到之後重新安裝的檔案。
function Remove-Folder($path) {
    if (-not (Test-Path -LiteralPath $path)) { return }
    Get-ChildItem -LiteralPath $path -Recurse -File -Force | ForEach-Object { try { Remove-Item -LiteralPath $_.FullName -Force } catch {} }
    try { Remove-Item -LiteralPath $path -Recurse -Force; return } catch {}
    $tag = "old-$(Get-Date -Format yyyyMMddHHmmssfff)"
    $left = @(Get-ChildItem -LiteralPath $path -Recurse -File -Force | ForEach-Object { $gone = "$($_.FullName).$tag"; try { Move-Item -LiteralPath $_.FullName -Destination $gone; $gone } catch {} })
    # 資料夾只有在空的時候才會被刪除。
    $left += @(Get-ChildItem -LiteralPath $path -Recurse -Directory -Force | Sort-Object { $_.FullName.Length } -Descending | ForEach-Object FullName) + $path
    if ($TestRoot) { Add-Content -LiteralPath "$TestRoot\restart.txt" -Value $left -Encoding UTF8; Write-Host "$path 還在使用。" -ForegroundColor Yellow; return }
    if (-not ('LlavonTypo.Native' -as [type])) { Add-Type -Namespace LlavonTypo -Name Native -MemberDefinition '[DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)] public static extern bool MoveFileExW(string from, IntPtr to, uint flags);' }
    foreach ($item in $left) { [void][LlavonTypo.Native]::MoveFileExW($item, [IntPtr]::Zero, 4) }
    Write-Host "$path 還有檔案在使用，下次重新開機時會刪除。" -ForegroundColor Yellow
}
$appFiles = @{
    'ggml-base.dll' = 'E88E111B7E8E9E89DDC9E2B7F8623BBFDEA6F5DA3BDCD8D0BEDF3BEC85EB77EC'
    'ggml-cpu-alderlake.dll' = 'E4D42C2217A8333571CBCAAC7E7671AF2A9AF4BB1F965AEAB543DCD22CB99ECA'
    'ggml-cpu-cannonlake.dll' = '60AEBF076AB3450B68F0ADD6AE191F408DD954A05DED98FBAE6809464B604594'
    'ggml-cpu-cascadelake.dll' = '4D7188B5127194A4FDFBEF02EDC1B74AABBBEA678D5B2205BE900F31F3AB8F82'
    'ggml-cpu-haswell.dll' = '73DD50211CEC81218E9AEFC9489C791BB198E2D8980B468DB8DA8A28C74A6766'
    'ggml-cpu-icelake.dll' = 'AFAC0E276C22AEDFFC133D7BBAD164D800CB5CED144A2ECA15C747E3ECCB54ED'
    'ggml-cpu-sandybridge.dll' = '6375DCF3E9483DED2D10C9F9F2897CC3D48910E611F953BDF77D7BA85D389B5F'
    'ggml-cpu-skylakex.dll' = '89D19D90F860BBEB57D22045EE1EA6F47486F968B80832F921BD442828C07E09'
    'ggml-cpu-sse42.dll' = '86425BF755CD86F48297D4F05A5D28F6A71125B3FA3C8A1584D0149AF8715EE7'
    'ggml-cpu-x64.dll' = '2B4AD1238510C7B52FD3537C3361699FEA4EE9A0FE977EDA02630DCDBB39AF01'
    'ggml-vulkan.dll' = 'F78F2610B2CD7DBA6EAFE840F16C7BB786A203F6FD033099305881B1220F2EE0'
    'ggml.dll' = '43C352FEBF15FB00D85A27F6A0DDF7F3BCD21CA4D558C97611C8B47BEBC5AF9A'
    'llama.dll' = '794A5FBCB65F6BC4FE4EDE9E9D8D2A700FDA2D0273AEE0117C0D703850267B6B'
    'llavon-typo.exe' = '08204F6C089A4DCA0D21B21975285CCDB5D98936FC430CAC7A48C4C26A7FDC08'
    'vulkan-1.dll' = 'C89D7D906B89E5B320EF4998278866BAECC2198A745BD582F9B6E68F200FC612'
}
# 先全部檢查，有一項不對就完全不動。
foreach ($arch in $arches) {
    if (-not (Test-Path -LiteralPath "$here\$arch\$dllName") -or (Get-Sha "$here\$arch\$dllName") -ne $want[$arch]) { Stop-Here "$arch\${dllName}：安裝檔缺少或內容不對，已停止，沒有修改。" }
}
foreach ($f in $appFiles.Keys) {
    if (-not (Test-Path -LiteralPath "$here\app\$f") -or (Get-Sha "$here\app\$f") -ne $appFiles[$f]) { Stop-Here "app\${f}：安裝檔缺少或內容不對，已停止，沒有修改。" }
}
$officialDll = Get-Server x64 $official
$officialRoot = if ($officialDll) { Split-Path (Split-Path $officialDll) }
if (-not $officialRoot -or -not (Test-Path -LiteralPath "$officialRoot\bin\llavon-ime-service.exe")) { Stop-Here '找不到拉風輸入法。請先安裝官方的拉風，再執行一次。沒有做任何修改。' }
foreach ($f in 'bopomofo_char.json', 'tokenizer-v2.json') {
    if (-not (Test-Path -LiteralPath "$officialRoot\tables\$f")) { Stop-Here '這一版拉風太舊（需要 build 272 以後）。請先更新拉風，再執行一次。沒有做任何修改。' }
}
$stamp = Get-Date -Format yyyyMMddHHmmss
$shortcut = Join-Path $Startup '拉風近音糾錯.lnk'; $hadShortcut = Test-Path -LiteralPath $shortcut
# 每一版 DLL 放自己的資料夾，更新時不必動到使用中的檔案。
$version = $want.x64.Substring(0, 12) + $want.x86.Substring(0, 4); $target = "$Ime\$version"
$before = @{}; foreach ($arch in $arches) { $before[$arch] = Get-Server $arch $self }
$quietShiftBefore = (Test-Path -LiteralPath $officialDll) -and (Get-Sha $officialDll) -in $quietShift
$oldApp = $null; $newApp = $false; $newTarget = $false; $registered = @(); $temporary = @()
try {
    if (@($arches | Where-Object { -not (Test-Path -LiteralPath "$target\$_\$dllName") -or (Get-Sha "$target\$_\$dllName") -ne $want[$_] }).Count) {
        # 同一版的資料夾已經在但內容壞了，可能還在使用，所以另外放。
        if (Test-Path -LiteralPath $target) { $target = "$target-$stamp" }
        $newTarget = $true
        foreach ($arch in $arches) {
            New-Item -ItemType Directory -Path "$target\$arch" -Force | Out-Null
            Copy-Item -LiteralPath "$here\$arch\$dllName" -Destination "$target\$arch\$dllName"
            # 下載來的檔案會連「來自網際網路」的標記一起複製。內容接著就核對。
            Unblock-File -LiteralPath "$target\$arch\$dllName"
            $stream = [IO.File]::Open("$target\$arch\$dllName", 'Open', 'ReadWrite', 'Read'); try { $stream.Flush($true) } finally { $stream.Close() }
            if ((Get-Sha "$target\$arch\$dllName") -ne $want[$arch]) { throw "$arch\${dllName}：複製後內容不符" }
        }
    }
    Stop-Companion
    if (Test-Path -LiteralPath $App) { $oldApp = "$App.old-$stamp"; Move-Item -LiteralPath $App -Destination $oldApp }
    $newApp = $true
    New-Item -ItemType Directory -Path $App | Out-Null
    foreach ($f in $appFiles.Keys) {
        Copy-Item -LiteralPath "$here\app\$f" -Destination "$App\$f"
        Unblock-File -LiteralPath "$App\$f"
        if ((Get-Sha "$App\$f") -ne $appFiles[$f]) { throw "${f}：複製後內容不符" }
    }
    Write-Host "糾錯程式：已放到 $App" -ForegroundColor Green
    foreach ($arch in $arches) { $registered += $arch; Register-Dll $arch "$target\$arch\$dllName" }
    Write-Host '輸入法「拉風糾錯版（非官方）」：已登錄。' -ForegroundColor Green
    # 在非中文系統地區設定下，這個元件存不了中文檔名，所以先用英文檔名存，再改名。
    $plain = Join-Path $Startup "Llavon Typo.$stamp.lnk"; $temporary += $plain
    $link = (New-Object -ComObject WScript.Shell).CreateShortcut($plain)
    $link.TargetPath = "$App\llavon-typo.exe"; $link.WorkingDirectory = $App; $link.Description = 'Llavon IME typo suggestions'
    $link.Save()
    Move-Item -LiteralPath $plain -Destination $shortcut -Force
    Write-Host '登入時自動啟動：已設定。' -ForegroundColor Green
} catch {
    Write-Host "失敗：$_" -ForegroundColor Red
    # 每一步各自處理：一步還原不了，其他的照樣要還原。
    $script:clean = $true
    function Undo($what, [scriptblock]$step) { try { & $step } catch { $script:clean = $false; Write-Host "還原失敗，${what}。$_" -ForegroundColor Red } }
    foreach ($arch in $registered) {
        Undo "$($names[$arch])輸入法的登錄" {
            if ($before[$arch] -and (Test-Path -LiteralPath $before[$arch])) { Register-Dll $arch $before[$arch] } else { Unregister-Dll $arch "$here\$arch\$dllName" }
        }
    }
    foreach ($f in $temporary) { Undo "可以自己刪除 $f" { if (Test-Path -LiteralPath $f) { Remove-Item -LiteralPath $f -Force } } }
    if ($newTarget) { Undo "可以自己刪除 $target" { Remove-Folder $target; if ((Test-Path -LiteralPath $Ime) -and -not @(Get-ChildItem -LiteralPath $Ime -Force).Count) { Remove-Item -LiteralPath $Ime -Force } } }
    Undo "可以自己刪除 $App" { if ($newApp -and (Test-Path -LiteralPath $App)) { Remove-Item -LiteralPath $App -Recurse -Force } }
    Undo "請把 $oldApp 改名為 $App" {
        if ($oldApp -and (Test-Path -LiteralPath $oldApp)) {
            # 不然會搬進那個資料夾裡面。
            if (Test-Path -LiteralPath $App) { throw "請先刪除 $App" }
            Move-Item -LiteralPath $oldApp -Destination $App
        }
    }
    Undo "可以自己刪除 $shortcut" { if (-not $hadShortcut -and (Test-Path -LiteralPath $shortcut)) { Remove-Item -LiteralPath $shortcut -Force } }
    if ($script:clean) { Write-Host '已還原成原本的狀態。官方的拉風沒有被動到。' } else { Write-Host '有項目沒有還原，請照上面的說明處理。官方的拉風沒有被動到。' -ForegroundColor Red }
    if ($oldApp) { Write-Host '原本的糾錯程式如果正在執行，已經結束，下次登入時會再啟動。' }
    exit 1
}
# 以前換掉官方 DLL 的做法，到這裡就不需要了。左 Shift 的習慣照舊。
if ($quietShiftBefore) {
    try {
        if (-not (Test-Path -LiteralPath $userKey)) { New-Item -Path $userKey -Force | Out-Null }
        if ($null -eq (Get-Item -LiteralPath $userKey).GetValue('LeftShiftKeepsMode')) { New-ItemProperty -LiteralPath $userKey -Name LeftShiftKeepsMode -Value 1 -PropertyType DWord | Out-Null }
        # 搜尋框和市集的 App 也會載入輸入法，但要有這個權限才讀得到設定。
        $access = (Get-Item -LiteralPath $userKey).GetAccessControl('Access')
        foreach ($sid in 'S-1-15-2-1', 'S-1-15-2-2') { $access.AddAccessRule((New-Object Security.AccessControl.RegistryAccessRule((New-Object Security.Principal.SecurityIdentifier $sid), 'ReadKey', 'ContainerInherit', 'None', 'Allow'))) }
        Set-Acl -LiteralPath $userKey -AclObject $access
        Write-Host '左 Shift：照你原本的習慣，不切換中英。' -ForegroundColor Green
    } catch { Write-Host "左 Shift 的設定沒有存成功，可以在右下角圖示的選單裡勾選。$_" -ForegroundColor Yellow }
}
Restore-Official
# 以前的版本。
Get-ChildItem -LiteralPath (Split-Path $App) -Directory -Filter "$(Split-Path $App -Leaf).old-*" | ForEach-Object { Remove-Folder $_.FullName }
Get-ChildItem -LiteralPath $Ime -Directory | Where-Object { $_.FullName -ne $target } | ForEach-Object { Remove-Folder $_.FullName }
Write-Host '完成。請登出 Windows 再登入，然後按 Windows 鍵 + 空白鍵，選「拉風糾錯版（非官方）」。' -ForegroundColor Green
