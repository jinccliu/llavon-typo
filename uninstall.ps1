# 移除拉風糾錯版。官方的拉風輸入法會留著。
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
$failed = $false
if (-not $TestRoot) {
    # 從目前帳號的輸入法清單移除，和官方的解除安裝一樣。
    try {
        Add-Type -Namespace LlavonTypo -Name Input -MemberDefinition '[DllImport("input.dll", CharSet=CharSet.Unicode)] public static extern bool InstallLayoutOrTip(string tip, uint flags);'
        [void][LlavonTypo.Input]::InstallLayoutOrTip("0404:$self$selfProfile", 1)
    } catch { }
}
foreach ($arch in $arches) {
    $live = Get-Server $arch $self
    if (-not $live) { Write-Host "$($names[$arch])輸入法：沒有登錄，略過。"; continue }
    # 已安裝的檔案可能壞了或不見了；取消登錄不需要是同一個檔案。
    $dll = @("$here\$arch\$dllName", $live) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    try { if (-not $dll) { throw '找不到 DLL' }; Unregister-Dll $arch $dll; Write-Host "$($names[$arch])輸入法：已取消登錄。" -ForegroundColor Green }
    catch { $failed = $true; Write-Host "$_" -ForegroundColor Red }
}
$shortcut = Join-Path $Startup '拉風近音糾錯.lnk'
if (Test-Path -LiteralPath $shortcut) { Remove-Item -LiteralPath $shortcut -Force; Write-Host '登入時自動啟動：已取消。' -ForegroundColor Green }
Stop-Companion
Restore-Official
if ($failed) { Stop-Here '輸入法沒有完全移除，所以保留了檔案。請把上面的訊息貼到 https://github.com/jinccliu/llavon-typo/issues' }
@($App, $Ime) + @(Get-ChildItem -LiteralPath (Split-Path $App) -Directory -Filter "$(Split-Path $App -Leaf).old-*" | ForEach-Object FullName) | ForEach-Object { Remove-Folder $_ }
if (Test-Path -LiteralPath $userKey) { Remove-Item -LiteralPath $userKey -Recurse -Force }
Write-Host '完成。請登出 Windows 再登入。官方的拉風輸入法還在，按 Windows 鍵 + 空白鍵就能選。' -ForegroundColor Green
