@echo off
setlocal EnableExtensions DisableDelayedExpansion
chcp 65001 >nul
title VISE - VI 脚本扩展器 一键安装程序
set "VISE_SCRIPT_PATH=%~f0"
set "VISE_BUNDLE_DIR=%~dp0"
set "VISE_ARG1=%~1"
set "VISE_ARG2=%~2"
set "VISE_ARG3=%~3"
set "VISE_NONINTERACTIVE=0"
if /I "%~1"=="/install" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="--install" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="-install" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="/uninstall" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="--uninstall" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="-uninstall" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="/help" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="--help" set "VISE_NONINTERACTIVE=1"
if /I "%~1"=="-h" set "VISE_NONINTERACTIVE=1"
if "%~1"=="/?" set "VISE_NONINTERACTIVE=1"
set "PS_EXE=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
if not exist "%PS_EXE%" set "PS_EXE=powershell.exe"
rem 清空 PSModulePath，避免从 pwsh 启动时 Windows PowerShell 5.1 加载不兼容的 PowerShell 7 模块。
set "PSModulePath="
"%PS_EXE%" -NoProfile -ExecutionPolicy Bypass -Command "$ErrorActionPreference='Stop'; $p=$env:VISE_SCRIPT_PATH; $src=[System.IO.File]::ReadAllText($p); $m='#__VISE_'+'PS_START__'; $i=$src.IndexOf($m); if($i -lt 0){throw 'Installer payload marker not found.'}; $code=$src.Substring($i+$m.Length); & ([scriptblock]::Create($code))"
set "VISE_EXIT=%ERRORLEVEL%"
if not "%VISE_EXIT%"=="0" (
    if "%VISE_NONINTERACTIVE%"=="0" (
        echo.
        echo [ERROR] VISE 安装程序已退出，退出代码 %VISE_EXIT%。
        pause
    )
)
exit /b %VISE_EXIT%
#__VISE_PS_START__

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

# ---------------------------------------------------------------------------
# 常量与配置
# ---------------------------------------------------------------------------
$FLUXER_URL    = 'https://fluxer.gg/qVj9nZUv'
$NATIVE_DB_URL = 'https://letilav0.github.io/VISE/'

$PRIMARY_RUNNER_EXES = @(
    'larp.exe',
    'larpcity.exe',
    'larp-city.exe',
    'larp-dilih.exe',
    'larpslop.exe',
    'dilih.exe',
    'vodka.exe',
    'minixs.exe',
    'jaxe.exe',
    'jaxe-cli.exe',
    'vesper.exe',
    'victory.exe',
    'revictory.exe',
    'foxhound.exe',
    'darner.exe',
    'oceandrive.exe',
    'gimzzy.exe',
    'ditto.exe',
    'xmem.exe',
    'xmem-win.exe',
    'vice.exe',
    'scarlett.exe'
)
$RUNNER_EXES = @($PRIMARY_RUNNER_EXES + @('game_scarlett_master.exe'))
$RUNNER_PROCS = @(
    'larp',
    'larpcity',
    'larp-city',
    'larp-dilih',
    'larpslop',
    'dilih',
    'vodka',
    'minixs',
    'jaxe',
    'jaxe-cli',
    'vesper',
    'victory',
    'revictory',
    'foxhound',
    'darner',
    'oceandrive',
    'gimzzy',
    'ditto',
    'xmem',
    'xmem-win',
    'vice',
    'scarlett',
    'game_scarlett_master'
)

$MANIFEST_NAME = '.vise-install-manifest.json'
$UTF8_NO_BOM   = [System.Text.UTF8Encoding]::new($false)

# User config files inside plugins/ that must NEVER be overwritten on upgrade or removed on uninstall.
$PRESERVED_PLUGIN_FILES = @(
    'plugins/vise-menu-settings.json',
    'plugins/vise-mnk.ini'
)

$DEFAULT_VISE_INI = @(
    '[vise]'
    'tick_hz = 60'
    'log_level = info'
    'enable_luau_watch = true'
) -join "`n"
$DEFAULT_VISE_INI += "`n"

$DEFAULT_MODS_README = "Drop loose override files into subfolders matching RAGE mounts:`r`n" +
    "  mods/common/data/handling.meta  ->  common:/data/handling.meta`r`n" +
    "  mods/platform/data/...          ->  platform:/data/...`r`n" +
    "  mods/g/common.rpf               ->  g:/common.rpf`r`n`r`n" +
    "For single-file streaming overrides and brand-new add-on assets (zero .rpf copying), drop files into mods/stream/ (see mods/stream/README.txt).`r`n"

$DEFAULT_STREAM_README = "VISE Layer 2 Streaming Overrides & Add-Ons (mods/stream/)`r`n" +
    "=========================================================`r`n" +
    "Drop individual RAGE9 streaming files (.zft, .zdr, .ztd, .zcd, .zdd, .zbn, .zmap, .ztyp, .zmt, etc.) directly into this folder (or any subfolder) to override stock streaming assets or register brand-new add-on assets without copying .rpf archives.`r`n`r`n" +
    "Examples:`r`n" +
    "  mods/stream/adder.zdr              -> overrides existing streaming drawable`r`n" +
    "  mods/stream/my_pack/custom.ztd     -> registers brand-new add-on texture dictionary`r`n`r`n" +
    "Notes:`r`n" +
    "- Subfolders are scanned recursively.`r`n" +
    "- README.txt, .txt, .md, and .ini files are ignored.`r`n" +
    "- Symlinks, '..' traversal, and paths longer than 250 bytes are rejected.`r`n"

# Resolve bundle directory from %~dp0 so CWD never matters.
$BundleDir = [System.IO.Path]::GetFullPath($env:VISE_BUNDLE_DIR).TrimEnd('\')
if ($BundleDir -match '^[A-Za-z]:$') {
    $BundleDir += '\'
}
$BundleFolderName = Split-Path -Leaf $BundleDir

# ---------------------------------------------------------------------------
# 控制台与界面辅助函数
# ---------------------------------------------------------------------------
function Test-IsInteractiveConsole {
    try {
        return (-not [Console]::IsInputRedirected) -and (-not [Console]::IsOutputRedirected)
    } catch {
        return $false
    }
}

function Clear-ScreenSafe {
    if (Test-IsInteractiveConsole) {
        try { Clear-Host } catch {}
    }
}

function Read-PromptLine {
    param([string]$PromptText)
    Write-Host -NoNewline $PromptText -ForegroundColor White
    try {
        $line = [Console]::ReadLine()
        return $line
    } catch {
        return $null
    }
}

function Wait-ForEnter {
    param([string]$Message = '按 Enter 键返回菜单...')
    Write-Host ''
    $null = Read-PromptLine "  $Message"
}

function Show-Banner {
    Clear-ScreenSafe
    try { $Host.UI.RawUI.WindowTitle = 'VISE - VI 脚本扩展器 一键安装程序' } catch {}
    Write-Host ''
    Write-Host '  ======================================================================' -ForegroundColor Cyan
    Write-Host '   __      __  _____   _____   ______' -ForegroundColor Cyan
    Write-Host '   \ \    / / |_   _| / ____| |  ____|' -ForegroundColor Cyan
    Write-Host '    \ \  / /    | |  | (___   | |__' -ForegroundColor Cyan
    Write-Host '     \ \/ /     | |   \___ \  |  __|' -ForegroundColor Cyan
    Write-Host '      \  /     _| |_  ____) | | |____' -ForegroundColor Cyan
    Write-Host '       \/     |_____||_____/  |______|' -ForegroundColor Cyan
    Write-Host ''
    Write-Host '         VISE - VI 脚本扩展器 一键安装程序' -ForegroundColor White
    Write-Host '  ======================================================================' -ForegroundColor Cyan
    Write-Host "  安装包 : $BundleDir" -ForegroundColor DarkGray
    Write-Host '  Fluxer : https://fluxer.gg/qVj9nZUv   |   文档: letilav0.github.io/VISE' -ForegroundColor DarkGray
    Write-Host ''
}

function Write-Info {
    param([string]$Text)
    Write-Host "  [*] $Text" -ForegroundColor Cyan
}

function Write-Ok {
    param([string]$Text)
    Write-Host "  [OK] $Text" -ForegroundColor Green
}

function Write-Warn {
    param([string]$Text)
    Write-Host "  [!] $Text" -ForegroundColor Yellow
}

function Write-Err {
    param([string]$Text)
    Write-Host "  [ERROR] $Text" -ForegroundColor Red
}

function Open-UrlSafe {
    param(
        [Parameter(Mandatory = $true)][string]$Url,
        [Parameter(Mandatory = $true)][string]$Label
    )
    Write-Info "正在打开 $Label ($Url)..."
    try {
        Start-Process $Url | Out-Null
        Write-Ok '已在默认浏览器中打开。'
    } catch {
        Write-Warn '无法自动启动浏览器。请手动打开以下链接：'
        Write-Host "      $Url" -ForegroundColor White
    }
}

# ---------------------------------------------------------------------------
# 路径与文件辅助函数（对空格、括号、方括号、&、! 等通配符安全）
# ---------------------------------------------------------------------------
function Normalize-DirPath {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return '' }
    try {
        $full = [System.IO.Path]::GetFullPath($Path)
        $trimmed = $full.TrimEnd('\')
        if ($trimmed -match '^[A-Za-z]:$') {
            return ($trimmed + '\')
        }
        return $trimmed
    } catch {
        return ''
    }
}

function Ensure-Directory {
    param([Parameter(Mandatory = $true)][string]$DirPath)
    if (-not [System.IO.Directory]::Exists($DirPath)) {
        [void][System.IO.Directory]::CreateDirectory($DirPath)
    }
}

function Copy-FileLiteral {
    param(
        [Parameter(Mandatory = $true)][string]$Source,
        [Parameter(Mandatory = $true)][string]$Destination,
        [bool]$Overwrite = $true
    )
    $parent = [System.IO.Path]::GetDirectoryName($Destination)
    if (-not [string]::IsNullOrWhiteSpace($parent)) {
        Ensure-Directory -DirPath $parent
    }
    [System.IO.File]::Copy($Source, $Destination, $Overwrite)
}

function Sanitize-UserPath {
    param([string]$Raw)
    if ([string]::IsNullOrWhiteSpace($Raw)) { return '' }
    $p = $Raw.Trim()
    # Handle terminals that paste "& 'C:\path'" on drag-and-drop.
    if ($p.StartsWith('& ')) {
        $p = $p.Substring(2).Trim()
    }
    while ($p.Length -ge 2 -and (
        ($p.StartsWith('"') -and $p.EndsWith('"')) -or
        ($p.StartsWith("'") -and $p.EndsWith("'"))
    )) {
        $p = $p.Substring(1, $p.Length - 2).Trim()
    }
    $p = $p.Trim('"', "'").Trim()
    return $p
}

function Test-BundleReady {
    $xinputPath = Join-Path $BundleDir 'xinput1_4.dll'
    $corePath   = Join-Path $BundleDir 'vise_core.dll'
    return ([System.IO.File]::Exists($xinputPath)) -and ([System.IO.File]::Exists($corePath))
}

function Test-LooksLikeTempZip {
    return ($BundleDir -match '\\Temp[0-9A-Za-z_]*_.*\.zip(\\|$)')
}

function Show-MissingPayloadMessage {
    Write-Err '未在 Install-VISE.cmd 旁边找到必需的 VISE 文件（xinput1_4.dll / vise_core.dll）！'
    Write-Host ''
    if (Test-LooksLikeTempZip) {
        Write-Host '  看起来你直接在 ZIP 压缩包内双击了 Install-VISE.cmd。' -ForegroundColor Yellow
    } else {
        Write-Host '  你是否直接在 ZIP 压缩包内双击了 Install-VISE.cmd，' -ForegroundColor Yellow
        Write-Host '  或者把 Install-VISE.cmd 移到了已解压文件之外？' -ForegroundColor Yellow
    }
    Write-Host '  请右键点击 ZIP 文件 -> “全部解压...”，打开解压后的' -ForegroundColor Yellow
    Write-Host '  文件夹，然后从那里运行 Install-VISE.cmd。' -ForegroundColor Yellow
}

function Get-RunnerExesInDir {
    param(
        [Parameter(Mandatory = $true)][string]$Dir,
        [switch]$PrimaryOnly
    )
    $found = [System.Collections.Generic.List[string]]::new()
    if (-not [System.IO.Directory]::Exists($Dir)) {
        return @()
    }
    $list = if ($PrimaryOnly) { $PRIMARY_RUNNER_EXES } else { $RUNNER_EXES }
    foreach ($exe in $list) {
        $candidate = Join-Path $Dir $exe
        if ([System.IO.File]::Exists($candidate)) {
            $found.Add($exe)
        }
    }
    return @($found)
}

function Test-IsPureGameDataFolder {
    param([Parameter(Mandatory = $true)][string]$Dir)
    if (-not [System.IO.Directory]::Exists($Dir)) {
        return $false
    }
    $anyExe = @(Get-ChildItem -LiteralPath $Dir -Filter '*.exe' -File -ErrorAction SilentlyContinue | Select-Object -First 1)
    if ($anyExe.Count -gt 0) {
        return $false
    }
    try {
        $rpfFiles = @(Get-ChildItem -LiteralPath $Dir -Filter '*.rpf' -File -ErrorAction SilentlyContinue | Select-Object -First 1)
        if ($rpfFiles.Count -gt 0) {
            return $true
        }
    } catch {}
    return $false
}

function Test-HasViseInstalled {
    param([Parameter(Mandatory = $true)][string]$Dir)
    if (-not [System.IO.Directory]::Exists($Dir)) {
        return $false
    }
    return (
        [System.IO.File]::Exists((Join-Path $Dir 'vise_core.dll')) -or
        [System.IO.File]::Exists((Join-Path $Dir $MANIFEST_NAME))
    )
}

function Get-FileSha256Lower {
    param([Parameter(Mandatory = $true)][string]$LiteralPath)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        $fs = [System.IO.File]::OpenRead($LiteralPath)
        try {
            $hashBytes = $sha.ComputeHash($fs)
            return ([System.BitConverter]::ToString($hashBytes)).Replace('-', '').ToLowerInvariant()
        } finally {
            $fs.Dispose()
        }
    } finally {
        $sha.Dispose()
    }
}

function Get-RunningRunners {
    $results = [System.Collections.Generic.List[object]]::new()
    foreach ($procName in $RUNNER_PROCS) {
        $procs = @()
        try {
            $procs = @(Get-Process -Name $procName -ErrorAction SilentlyContinue)
        } catch {}
        foreach ($proc in $procs) {
            $exePath = $null
            try { $exePath = $proc.Path } catch {}
            if ([string]::IsNullOrWhiteSpace($exePath)) {
                try {
                    $cim = Get-CimInstance -ClassName Win32_Process -Filter "ProcessId=$($proc.Id)" -ErrorAction SilentlyContinue
                    if ($null -ne $cim -and -not [string]::IsNullOrWhiteSpace($cim.ExecutablePath)) {
                        $exePath = $cim.ExecutablePath
                    }
                } catch {}
            }
            $dirPath = if (-not [string]::IsNullOrWhiteSpace($exePath)) {
                Normalize-DirPath (Split-Path -Parent $exePath)
            } else {
                ''
            }
            $results.Add([PSCustomObject]@{
                Name    = $procName + '.exe'
                Pid     = $proc.Id
                ExePath = $exePath
                DirPath = $dirPath
            })
        }
    }
    return @($results)
}

function Resolve-SubfolderRedirect {
    param(
        [Parameter(Mandatory = $true)][string]$Dir,
        [Parameter(Mandatory = $true)][string]$Mode # 'install' or 'uninstall'
    )

    $primaryHere = @(Get-RunnerExesInDir -Dir $Dir -PrimaryOnly)
    if ($primaryHere.Count -gt 0) {
        return [PSCustomObject]@{
            DirPath    = $Dir
            RunnerExes = $primaryHere
            Redirected = $false
        }
    }

    # CRITICAL CNF-Larp / GIMZZY / Ignition rule: auto-redirect <root> -> <root>\bin\ when bin\ has a runner exe.
    $binDir = Join-Path $Dir 'bin'
    if ([System.IO.Directory]::Exists($binDir)) {
        $binExes = @(Get-RunnerExesInDir -Dir $binDir -PrimaryOnly)
        if ($binExes.Count -gt 0) {
            $normBin = Normalize-DirPath $binDir
            $verb = if ($Mode -eq 'uninstall') { '从以下位置卸载' } else { '安装到' }
            Write-Info "检测到 CNF-Larp/GIMZZY 的 bin\ 文件夹 -> $verb $normBin"
            return [PSCustomObject]@{
                DirPath    = $normBin
                RunnerExes = $binExes
                Redirected = $true
            }
        }
    }

    # Ignition / fork root folders: auto-redirect <root> -> <root>\<fork>\bin\ when present.
    foreach ($sub in @('larp\bin', 'vodka\bin', 'minixs\bin', 'jaxe\bin', 'dilih\bin')) {
        $forkBinDir = Join-Path $Dir $sub
        if ([System.IO.Directory]::Exists($forkBinDir)) {
            $forkBinExes = @(Get-RunnerExesInDir -Dir $forkBinDir -PrimaryOnly)
            if ($forkBinExes.Count -gt 0) {
                $normForkBin = Normalize-DirPath $forkBinDir
                $verb = if ($Mode -eq 'uninstall') { '从以下位置卸载' } else { '安装到' }
                Write-Info "检测到 runner 的 $sub\ 文件夹 -> $verb $normForkBin"
                return [PSCustomObject]@{
                    DirPath    = $normForkBin
                    RunnerExes = $forkBinExes
                    Redirected = $true
                }
            }
        }
    }

    # Rust runner repo roots (e.g. VIctory / ReVIctory): auto-redirect to target\release or target\diag.
    foreach ($sub in @('target\release', 'target\diag')) {
        $subDir = Join-Path $Dir $sub
        if ([System.IO.Directory]::Exists($subDir)) {
            $subExes = @(Get-RunnerExesInDir -Dir $subDir -PrimaryOnly)
            if ($subExes.Count -gt 0) {
                $normSub = Normalize-DirPath $subDir
                $verb = if ($Mode -eq 'uninstall') { '从以下位置卸载' } else { '安装到' }
                Write-Info "在 $sub\ 中检测到 runner -> $verb $normSub"
                return [PSCustomObject]@{
                    DirPath    = $normSub
                    RunnerExes = $subExes
                    Redirected = $true
                }
            }
        }
    }

    # Fallback: check full runner list including game_scarlett_master.exe directly in $Dir.
    $allHere = @(Get-RunnerExesInDir -Dir $Dir)
    return [PSCustomObject]@{
        DirPath    = $Dir
        RunnerExes = $allHere
        Redirected = $false
    }
}

function Find-CandidateRunnerFolders {
    $seen = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $candidates = [System.Collections.Generic.List[object]]::new()
    $sw = [System.Diagnostics.Stopwatch]::StartNew()

    $addCandidate = {
        param([string]$Dir, [string]$ExeName, [bool]$IsRunning, [string]$Source)
        $norm = Normalize-DirPath $Dir
        if ([string]::IsNullOrWhiteSpace($norm)) { return }
        if (-not [System.IO.Directory]::Exists($norm)) { return }
        if ($seen.Add($norm)) {
            $candidates.Add([PSCustomObject]@{
                DirPath       = $norm
                ExeName       = $ExeName
                IsRunning     = $IsRunning
                ViseInstalled = (Test-HasViseInstalled -Dir $norm)
                Source        = $Source
            })
        }
    }

    $inspectDir = {
        param([string]$Dir, [string]$Source)
        if ([string]::IsNullOrWhiteSpace($Dir)) { return }
        if (-not [System.IO.Directory]::Exists($Dir)) { return }
        $exes = @(Get-RunnerExesInDir -Dir $Dir -PrimaryOnly)
        if ($exes.Count -gt 0) {
            & $addCandidate $Dir $exes[0] $false $Source
        }
        # Check CNF-Larp/GIMZZY/fork bin\, Ignition <fork>\bin\, and Rust target\ folders.
        foreach ($sub in @('bin', 'larp\bin', 'vodka\bin', 'minixs\bin', 'jaxe\bin', 'dilih\bin', 'target\release', 'target\diag')) {
            $subDir = Join-Path $Dir $sub
            if ([System.IO.Directory]::Exists($subDir)) {
                $subExes = @(Get-RunnerExesInDir -Dir $subDir -PrimaryOnly)
                if ($subExes.Count -gt 0) {
                    & $addCandidate $subDir $subExes[0] $false $Source
                }
            }
        }
    }

    # 1. Running runner processes first (highest priority).
    foreach ($rr in @(Get-RunningRunners)) {
        if (-not [string]::IsNullOrWhiteSpace($rr.DirPath)) {
            & $addCandidate $rr.DirPath $rr.Name $true 'running process'
        }
    }

    # 2. Known default runner/launcher locations (%LOCALAPPDATA%\cnf-larp, Ignition, etc.).
    $localApp = $env:LOCALAPPDATA
    if (-not [string]::IsNullOrWhiteSpace($localApp)) {
        foreach ($knownRel in @('cnf-larp', 'cnf-larp\bin', 'vodka', 'vodka\bin', 'minixs', 'minixs\bin', 'jaxe', 'jaxe\bin', 'Ignition', 'Ignition\larp', 'Ignition\larp\bin', 'Ignition\vodka', 'Ignition\vodka\bin', 'Ignition\minixs', 'Ignition\minixs\bin', 'Ignition\jaxe', 'Ignition\jaxe\bin')) {
            & $inspectDir (Join-Path $localApp $knownRel) 'LocalAppData'
        }
        $ignRoot = Join-Path $localApp 'Ignition'
        if ([System.IO.Directory]::Exists($ignRoot)) {
            try {
                foreach ($ignSub in @(Get-ChildItem -LiteralPath $ignRoot -Directory -ErrorAction SilentlyContinue | Select-Object -First 25)) {
                    & $inspectDir $ignSub.FullName 'Ignition'
                }
            } catch {}
        }
    }
    $roamingApp = $env:APPDATA
    if (-not [string]::IsNullOrWhiteSpace($roamingApp)) {
        & $inspectDir (Join-Path $roamingApp 'Ignition') 'AppData'
    }

    # 3. Bundle directory, its parent, and sibling directories.
    & $inspectDir $BundleDir 'bundle folder'
    $bundleParent = Split-Path -Parent $BundleDir
    if (-not [string]::IsNullOrWhiteSpace($bundleParent) -and [System.IO.Directory]::Exists($bundleParent)) {
        & $inspectDir $bundleParent 'parent folder'
        try {
            $siblings = @(Get-ChildItem -LiteralPath $bundleParent -Directory -ErrorAction SilentlyContinue | Select-Object -First 40)
            foreach ($sib in $siblings) {
                if ($sw.ElapsedMilliseconds -gt 1800) { break }
                & $inspectDir $sib.FullName 'nearby folder'
            }
        } catch {}
    }

    # 4. Common user folders (Desktop, Downloads, Documents).
    $userRoots = @(
        [Environment]::GetFolderPath('Desktop'),
        (Join-Path $env:USERPROFILE 'Downloads'),
        [Environment]::GetFolderPath('MyDocuments')
    )
    foreach ($root in $userRoots) {
        if ($sw.ElapsedMilliseconds -gt 1800) { break }
        if ([string]::IsNullOrWhiteSpace($root) -or -not [System.IO.Directory]::Exists($root)) { continue }
        & $inspectDir $root 'user folder'
        try {
            $subDirs = @(Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue | Select-Object -First 60)
            foreach ($sd in $subDirs) {
                if ($sw.ElapsedMilliseconds -gt 1800) { break }
                & $inspectDir $sd.FullName 'user folder'
            }
        } catch {}
    }

    # 5. Fixed drives: targeted scan of common runner / Games folders.
    $namePatterns = @(
        '*larp*', '*cnf*', '*gimzzy*', '*ignition*', '*vodka*', '*minixs*', '*jaxe*', '*dilih*', '*ditto*',
        '*vesper*', '*victory*', '*foxhound*', '*darner*', '*oceandrive*', '*xmem*',
        '*runner*', '*gta*', '*vise*'
    )
    try {
        $drives = @([System.IO.DriveInfo]::GetDrives() | Where-Object { $_.DriveType -eq [System.IO.DriveType]::Fixed -and $_.IsReady })
        foreach ($drv in $drives) {
            if ($sw.ElapsedMilliseconds -gt 2000) { break }
            $driveRoot = $drv.RootDirectory.FullName
            $topDirs = @()
            try {
                $topDirs = @(Get-ChildItem -LiteralPath $driveRoot -Directory -ErrorAction SilentlyContinue)
            } catch {}
            foreach ($td in $topDirs) {
                if ($sw.ElapsedMilliseconds -gt 2000) { break }
                $matchTop = $false
                foreach ($pat in $namePatterns) {
                    if ($td.Name -like $pat) { $matchTop = $true; break }
                }
                if ($matchTop) {
                    & $inspectDir $td.FullName 'drive scan'
                    try {
                        $nested = @(Get-ChildItem -LiteralPath $td.FullName -Directory -ErrorAction SilentlyContinue | Select-Object -First 25)
                        foreach ($nd in $nested) {
                            if ($sw.ElapsedMilliseconds -gt 2000) { break }
                            & $inspectDir $nd.FullName 'drive scan'
                        }
                    } catch {}
                } elseif ($td.Name -ieq 'Games' -or $td.Name -ieq 'Modding' -or $td.Name -ieq 'Emulators') {
                    try {
                        $gameDirs = @(Get-ChildItem -LiteralPath $td.FullName -Directory -ErrorAction SilentlyContinue | Select-Object -First 35)
                        foreach ($gd in $gameDirs) {
                            if ($sw.ElapsedMilliseconds -gt 2000) { break }
                            & $inspectDir $gd.FullName 'Games folder'
                        }
                    } catch {}
                }
            }
        }
    } catch {}

    return @($candidates)
}

function Show-FolderBrowserDialog {
    param([string]$Description = '选择你的 runner 文件夹（包含 larp.exe、vodka.exe、minixs.exe、jaxe.exe、vesper.exe、victory.exe 或其他 fork 的 .exe）')
    try {
        Add-Type -AssemblyName System.Windows.Forms -ErrorAction Stop
        $owner = New-Object System.Windows.Forms.Form
        $owner.TopMost = $true
        $owner.StartPosition = [System.Windows.Forms.FormStartPosition]::CenterScreen
        $owner.Opacity = 0
        $owner.ShowInTaskbar = $false

        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = $Description
        $dlg.ShowNewFolderButton = $false
        try {
            $res = $dlg.ShowDialog($owner)
            if ($res -eq [System.Windows.Forms.DialogResult]::OK -and -not [string]::IsNullOrWhiteSpace($dlg.SelectedPath)) {
                return $dlg.SelectedPath
            }
        } finally {
            $dlg.Dispose()
            $owner.Dispose()
        }
    } catch {
        Write-Warn '当前会话无法使用文件夹选择对话框。请改为粘贴或拖放文件夹路径。'
    }
    return ''
}

function Resolve-ExplicitTargetPath {
    param(
        [Parameter(Mandatory = $true)][string]$RawPath,
        [Parameter(Mandatory = $true)][string]$Mode
    )

    $cleaned = Sanitize-UserPath $RawPath
    if ([string]::IsNullOrWhiteSpace($cleaned)) {
        Write-Err '目标路径为空。'
        return $null
    }

    if ([System.IO.File]::Exists($cleaned)) {
        $leafName = Split-Path -Leaf $cleaned
        $parentDir = Split-Path -Parent $cleaned
        Write-Info "检测到文件 '$leafName' -> 使用其所在文件夹：$parentDir"
        $cleaned = $parentDir
    }

    $targetDir = Normalize-DirPath $cleaned
    if ([string]::IsNullOrWhiteSpace($targetDir) -or -not [System.IO.Directory]::Exists($targetDir)) {
        Write-Err "目标文件夹不存在：$RawPath"
        return $null
    }

    $resolved = Resolve-SubfolderRedirect -Dir $targetDir -Mode $Mode
    $targetDir = $resolved.DirPath
    $runnerExes = @($resolved.RunnerExes)

    if ($runnerExes.Count -eq 0 -and $Mode -eq 'install' -and (Test-IsPureGameDataFolder -Dir $targetDir)) {
        Write-Err "目标看起来是未包含 runner 可执行文件的 GTA VI .rpf 原始数据文件夹：$targetDir"
        Write-Host '      请改选你的 runner 文件夹（例如 larp\bin\、vesper\ 或 victory\）。' -ForegroundColor Yellow
        return $null
    }

    if ($runnerExes.Count -gt 0) {
        Write-Ok "已验证 runner：$($runnerExes -join ', ') 位于 $targetDir"
    } elseif ($Mode -eq 'uninstall' -and (Test-HasViseInstalled -Dir $targetDir)) {
        Write-Ok "在 $targetDir 中检测到已安装的 VISE"
    } else {
        Write-Warn "在 '$targetDir' 中未找到已知的 runner 可执行文件；将继续使用指定目标。"
    }

    return [PSCustomObject]@{
        DirPath    = $targetDir
        RunnerExes = $runnerExes
    }
}

function Resolve-TargetRunnerFolder {
    param(
        [Parameter(Mandatory = $true)][string]$Mode # 'install' or 'uninstall'
    )

    Write-Info '正在扫描 runner 文件夹（larp、vodka、minixs、jaxe、dilih、vesper、victory、foxhound、darner、oceandrive 等）...'
    $detected = @(Find-CandidateRunnerFolders)

    while ($true) {
        Write-Host ''
        if ($detected.Count -gt 0) {
            Write-Host '  检测到的 runner 文件夹：' -ForegroundColor White
            for ($i = 0; $i -lt $detected.Count; $i++) {
                $item = $detected[$i]
                $tags = [System.Collections.Generic.List[string]]::new()
                $tags.Add($item.ExeName)
                if ($item.IsRunning) { $tags.Add('运行中') }
                if ($item.ViseInstalled) { $tags.Add('VISE 已安装') }
                $tagText = "[$($tags -join ' | ')]"
                $color = if ($item.IsRunning) { 'Yellow' } elseif ($item.ViseInstalled) { 'Green' } else { 'Cyan' }
                Write-Host ("    [{0}] {1}  " -f ($i + 1), $item.DirPath) -NoNewline -ForegroundColor White
                Write-Host $tagText -ForegroundColor $color
            }
            Write-Host ''
            Write-Host '  输入上方序号，粘贴/拖放文件夹（或 runner .exe），' -ForegroundColor Gray
            Write-Host '  输入 B 打开文件夹浏览，或按 Enter / 0 取消。' -ForegroundColor Gray
        } else {
            Write-Warn '未自动检测到 runner 文件夹。'
            Write-Host ''
            Write-Host '  在下方粘贴或拖放你的 runner 文件夹（或 runner .exe），' -ForegroundColor Gray
            Write-Host '  输入 B 打开文件夹浏览，或按 Enter / 0 取消。' -ForegroundColor Gray
        }
        Write-Host ''

        $rawInput = Read-PromptLine '  目标文件夹 > '
        if ($null -eq $rawInput) { return $null }
        $trimmed = $rawInput.Trim()
        if ([string]::IsNullOrWhiteSpace($trimmed) -or $trimmed -eq '0' -or $trimmed -ieq 'q' -or $trimmed -ieq 'cancel') {
            return $null
        }

        $chosenPath = ''
        if ($trimmed -ieq 'b' -or $trimmed -ieq 'browse') {
            $chosenPath = Show-FolderBrowserDialog
            if ([string]::IsNullOrWhiteSpace($chosenPath)) {
                continue
            }
        } elseif ($trimmed -match '^\d+$') {
            $idx = [int]$trimmed - 1
            if ($idx -ge 0 -and $idx -lt $detected.Count) {
                $chosenPath = $detected[$idx].DirPath
            } else {
                Write-Warn "无效选择 '$trimmed'。请选择 1..$($detected.Count) 或粘贴文件夹路径。"
                continue
            }
        } else {
            $chosenPath = Sanitize-UserPath $trimmed
        }

        if ([string]::IsNullOrWhiteSpace($chosenPath)) {
            Write-Warn '路径为空。请重试。'
            continue
        }

        # If the user dragged or pasted the runner .exe itself, use its parent folder cleanly.
        if ([System.IO.File]::Exists($chosenPath)) {
            $leafName = Split-Path -Leaf $chosenPath
            $parentDir = Split-Path -Parent $chosenPath
            Write-Info "检测到文件 '$leafName' -> 使用其所在文件夹：$parentDir"
            $chosenPath = $parentDir
        }

        $targetDir = Normalize-DirPath $chosenPath
        if ([string]::IsNullOrWhiteSpace($targetDir) -or -not [System.IO.Directory]::Exists($targetDir)) {
            Write-Err "文件夹不存在：$chosenPath"
            continue
        }

        # Auto-redirect CNF-Larp/GIMZZY bin\, Ignition larp\bin\, or Rust target\release.
        $resolved = Resolve-SubfolderRedirect -Dir $targetDir -Mode $Mode
        $targetDir = $resolved.DirPath
        $runnerExes = @($resolved.RunnerExes)

        # Block raw .rpf-only game data folders (no runner exe).
        if ($runnerExes.Count -eq 0 -and (Test-IsPureGameDataFolder -Dir $targetDir)) {
            Write-Host ''
            Write-Host '  ====================================================================' -ForegroundColor Red
            Write-Err  '文件夹选择错误！'
            Write-Host '      这看起来是你的 GTA VI .rpf 游戏文件文件夹（没有 runner .exe）。' -ForegroundColor Red
            Write-Host '      请改选你的 RUNNER 文件夹（即 larp.exe、vodka.exe、minixs.exe、jaxe.exe、' -ForegroundColor Yellow
            Write-Host '      vesper.exe、victory.exe 或其他 fork 的 .exe 所在的位置）。' -ForegroundColor Yellow
            Write-Host '  ====================================================================' -ForegroundColor Red
            continue
        }

        if ($runnerExes.Count -gt 0) {
            if ($runnerExes.Count -eq 1 -and $runnerExes[0] -ieq 'game_scarlett_master.exe') {
                Write-Warn '注意：检测到 game_scarlett_master.exe。大多数 runner（CNF-Larp、Vesper、VIctory）使用各自的 runner 文件夹（例如 larp\bin\）。'
            }
            Write-Ok "已验证 runner：$($runnerExes -join ', ') 位于 $targetDir"
            return [PSCustomObject]@{
                DirPath    = $targetDir
                RunnerExes = $runnerExes
            }
        }

        # For uninstall, allow proceeding if VISE files are already present even without a known exe.
        if ($Mode -eq 'uninstall' -and (Test-HasViseInstalled -Dir $targetDir)) {
            Write-Ok "在 $targetDir 中检测到已安装的 VISE"
            return [PSCustomObject]@{
                DirPath    = $targetDir
                RunnerExes = @()
            }
        }

        # Neither a known runner nor game folder -> warn clearly and require explicit confirmation.
        Write-Host ''
        Write-Warn "在以下位置未找到受支持的 runner 可执行文件（$($RUNNER_EXES -join ', ')）："
        Write-Host "      $targetDir" -ForegroundColor White
        $otherExes = @()
        try {
            $otherExes = @(Get-ChildItem -LiteralPath $targetDir -Filter '*.exe' -File -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Name -First 8)
        } catch {}
        if ($otherExes.Count -gt 0) {
            Write-Host "      此处的其他 .exe 文件：$($otherExes -join ', ')" -ForegroundColor DarkGray
        } else {
            Write-Host '      此文件夹中完全没有 .exe 文件。' -ForegroundColor DarkGray
        }
        $confirm = Read-PromptLine '  仍要继续使用此文件夹吗（自定义/重命名的 runner）？[y/N]: '
        if ($null -ne $confirm -and $confirm.Trim() -match '^[Yy]') {
            return [PSCustomObject]@{
                DirPath    = $targetDir
                RunnerExes = $otherExes
            }
        }
    }
}

function Wait-ForRunnerClosed {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [bool]$Interactive = $true
    )
    while ($true) {
        $runningHere = @(Get-RunningRunners | Where-Object {
            -not [string]::IsNullOrWhiteSpace($_.DirPath) -and ($_.DirPath -ieq $TargetDir)
        })
        if ($runningHere.Count -eq 0) {
            return $true
        }
        $names = ($runningHere | ForEach-Object { "$($_.Name) (PID $($_.Pid))" }) -join ', '
        Write-Host ''
        Write-Warn "runner 当前正在从此文件夹运行：$names"
        Write-Host '      请在安装/卸载前关闭 runner，以免 DLL 被锁定。' -ForegroundColor Yellow
        if (-not $Interactive) {
            return $false
        }
        $ans = Read-PromptLine '  关闭后按 Enter 重新检查，或输入 C 取消：'
        if ($null -eq $ans -or $ans.Trim() -ieq 'c' -or $ans.Trim() -ieq 'cancel') {
            return $false
        }
    }
}

function Copy-DirectoryRecursiveTracked {
    param(
        [Parameter(Mandatory = $true)][string]$SourceDir,
        [Parameter(Mandatory = $true)][string]$DestRoot,
        [Parameter(Mandatory = $true)][string]$RelRoot,
        [Parameter(Mandatory = $true)][System.Collections.Generic.List[string]]$TrackedFiles,
        [Parameter(Mandatory = $true)][bool]$SameFolder,
        [string[]]$PreserveIfExists = @()
    )
    $normSrc = Normalize-DirPath $SourceDir
    if ([string]::IsNullOrWhiteSpace($normSrc) -or -not [System.IO.Directory]::Exists($normSrc)) {
        return 0
    }
    $destBase = Join-Path $DestRoot $RelRoot
    Ensure-Directory -DirPath $destBase

    $preserveSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($pf in $PreserveIfExists) {
        [void]$preserveSet.Add(($pf -replace '\\', '/'))
    }

    $count = 0
    $files = @(Get-ChildItem -LiteralPath $normSrc -File -Recurse -ErrorAction Stop)
    foreach ($f in $files) {
        $relInside = $f.FullName.Substring($normSrc.Length).TrimStart('\', '/')
        $relTarget = ($RelRoot + '/' + ($relInside -replace '\\', '/'))
        $destFile  = Join-Path $DestRoot ($relTarget -replace '/', '\')
        if ($preserveSet.Contains($relTarget) -and [System.IO.File]::Exists($destFile)) {
            Write-Info "已保留现有 $relTarget"
            continue
        }
        if (-not $SameFolder) {
            Copy-FileLiteral -Source $f.FullName -Destination $destFile -Overwrite $true
        }
        $TrackedFiles.Add($relTarget)
        $count++
    }
    return $count
}

# ---------------------------------------------------------------------------
# 安装 / 升级核心实现（返回整数退出代码）
# ---------------------------------------------------------------------------
function Invoke-InstallCore {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [string[]]$RunnerExes = @(),
        [bool]$Interactive = $true
    )

    if (-not (Test-BundleReady)) {
        Show-MissingPayloadMessage
        return 2
    }

    $sameFolder = ($TargetDir -ieq $BundleDir)

    if (-not (Wait-ForRunnerClosed -TargetDir $TargetDir -Interactive $Interactive)) {
        Write-Err 'runner 进程仍在从目标文件夹运行；请关闭后重试。'
        return 3
    }

    Write-Host ''
    Write-Info "正在将 VISE 安装到：$TargetDir"
    if ($sameFolder) {
        Write-Info '安装包已直接解压到 runner 文件夹内；正在就地校验布局。'
    }

    $trackedFiles = [System.Collections.Generic.List[string]]::new()
    $iniStatus = '已创建'

    try {
        # 1. Backup a pre-existing non-VISE xinput1_4.dll ONCE (NEVER overwrite existing backup!).
        $srcXinput    = Join-Path $BundleDir 'xinput1_4.dll'
        $targetXinput = Join-Path $TargetDir 'xinput1_4.dll'
        $xinputBak    = Join-Path $TargetDir 'xinput1_4.dll.pre-vise.bak'
        if (-not $sameFolder -and [System.IO.File]::Exists($targetXinput) -and -not [System.IO.File]::Exists($xinputBak)) {
            if (-not (Test-HasViseInstalled -Dir $TargetDir)) {
                $srcHash = Get-FileSha256Lower -LiteralPath $srcXinput
                $dstHash = Get-FileSha256Lower -LiteralPath $targetXinput
                if ($srcHash -cne $dstHash) {
                    Copy-FileLiteral -Source $targetXinput -Destination $xinputBak -Overwrite $false
                    Write-Info '已将原有的 xinput1_4.dll 备份为 xinput1_4.dll.pre-vise.bak'
                }
            }
        }
        $hasXinputBackup = [System.IO.File]::Exists($xinputBak)

        # 2. Core runtime DLLs.
        foreach ($dll in @('xinput1_4.dll', 'vise_core.dll')) {
            $src = Join-Path $BundleDir $dll
            $dst = Join-Path $TargetDir $dll
            if (-not $sameFolder) {
                Copy-FileLiteral -Source $src -Destination $dst -Overwrite $true
            }
            $trackedFiles.Add($dll)
            Write-Ok "已安装 $dll"
        }

        # 2b. Machine-readable bundle manifest (when present in bundle).
        $srcBundleManifest = Join-Path $BundleDir 'vise-bundle.json'
        if ([System.IO.File]::Exists($srcBundleManifest)) {
            $dstBundleManifest = Join-Path $TargetDir 'vise-bundle.json'
            if (-not $sameFolder) {
                Copy-FileLiteral -Source $srcBundleManifest -Destination $dstBundleManifest -Overwrite $true
            }
            $trackedFiles.Add('vise-bundle.json')
            Write-Ok '已安装 vise-bundle.json'
        }

        # 3. vise.ini: preserve existing config unconditionally on upgrade; create default only if missing.
        $bundleIni = Join-Path $BundleDir 'vise.ini'
        $targetIni = Join-Path $TargetDir 'vise.ini'
        $bundleIniText = if ([System.IO.File]::Exists($bundleIni)) {
            [System.IO.File]::ReadAllText($bundleIni)
        } else {
            $DEFAULT_VISE_INI
        }

        if ([System.IO.File]::Exists($targetIni)) {
            $iniStatus = '已保留（沿用现有配置）'
            Write-Ok '已保留现有 vise.ini'
        } else {
            [System.IO.File]::WriteAllText($targetIni, $bundleIniText, $UTF8_NO_BOM)
            $iniStatus = '已创建'
            Write-Ok '已创建默认 vise.ini'
        }
        $trackedFiles.Add('vise.ini')

        # 4. Copy profiles/, plugins/ (preserving user plugin configs), scripts/ (preserving user scripts), tools/.
        $profilesCount = Copy-DirectoryRecursiveTracked -SourceDir (Join-Path $BundleDir 'profiles') -DestRoot $TargetDir -RelRoot 'profiles' -TrackedFiles $trackedFiles -SameFolder $sameFolder
        Write-Ok "已安装 profiles/（$profilesCount 个文件）"

        $pluginsCount = Copy-DirectoryRecursiveTracked -SourceDir (Join-Path $BundleDir 'plugins') -DestRoot $TargetDir -RelRoot 'plugins' -TrackedFiles $trackedFiles -SameFolder $sameFolder -PreserveIfExists $PRESERVED_PLUGIN_FILES
        Write-Ok "已安装 plugins/（$pluginsCount 个文件）"

        $fontsDir = Join-Path $BundleDir 'viseFonts'
        if ([System.IO.Directory]::Exists($fontsDir)) {
            $fontsCount = Copy-DirectoryRecursiveTracked -SourceDir $fontsDir -DestRoot $TargetDir -RelRoot 'viseFonts' -TrackedFiles $trackedFiles -SameFolder $sameFolder
            Write-Ok "已安装 viseFonts/（$fontsCount 个文件）"
        }

        $scriptsCount = Copy-DirectoryRecursiveTracked -SourceDir (Join-Path $BundleDir 'scripts') -DestRoot $TargetDir -RelRoot 'scripts' -TrackedFiles $trackedFiles -SameFolder $sameFolder
        Write-Ok "已安装 scripts/（$scriptsCount 个文件）"

        # Clean up legacy pre-v0.4 active starter files that were moved into
        # plugins/.disabled/ or scripts/examples/ so upgrades do not keep old hotkeys active.
        $retiredDefaults = @(
            @{ Active = 'plugins\hello.asi';        Moved = 'plugins\.disabled\hello.asi' }
            @{ Active = 'scripts\vise_trainer.luau'; Moved = 'scripts\examples\vise_trainer.luau' }
            @{ Active = 'scripts\reminder.luau';     Moved = 'scripts\examples\reminder.luau' }
        )
        foreach ($item in $retiredDefaults) {
            $oldFile   = Join-Path $TargetDir $item.Active
            $movedFile = Join-Path $TargetDir $item.Moved
            if ([System.IO.File]::Exists($oldFile) -and [System.IO.File]::Exists($movedFile)) {
                try {
                    [System.IO.File]::Delete($oldFile)
                    Write-Ok "Removed retired starter '$($item.Active)' (now in $($item.Moved))"
                } catch {}
            }
        }

        $bundleToolsDir = Join-Path $BundleDir 'tools'
        if ([System.IO.Directory]::Exists($bundleToolsDir)) {
            $toolsCount = Copy-DirectoryRecursiveTracked -SourceDir $bundleToolsDir -DestRoot $TargetDir -RelRoot 'tools' -TrackedFiles $trackedFiles -SameFolder $sameFolder
            Write-Ok "已安装 tools/（$toolsCount 个文件）"
        }

        # 5. Prepare mods/ and mods/stream/ (preserving any user mods!).
        $modsDir   = Join-Path $TargetDir 'mods'
        $streamDir = Join-Path $modsDir 'stream'
        Ensure-Directory -DirPath $modsDir
        Ensure-Directory -DirPath $streamDir

        $bundleModsDir = Join-Path $BundleDir 'mods'
        if ([System.IO.Directory]::Exists($bundleModsDir)) {
            $null = Copy-DirectoryRecursiveTracked -SourceDir $bundleModsDir -DestRoot $TargetDir -RelRoot 'mods' -TrackedFiles $trackedFiles -SameFolder $sameFolder
        }

        $dstModsReadme   = Join-Path $modsDir 'README.txt'
        $dstStreamReadme = Join-Path $streamDir 'README.txt'
        if (-not [System.IO.File]::Exists($dstModsReadme)) {
            [System.IO.File]::WriteAllText($dstModsReadme, $DEFAULT_MODS_README, $UTF8_NO_BOM)
            $trackedFiles.Add('mods/README.txt')
        }
        if (-not [System.IO.File]::Exists($dstStreamReadme)) {
            [System.IO.File]::WriteAllText($dstStreamReadme, $DEFAULT_STREAM_README, $UTF8_NO_BOM)
            $trackedFiles.Add('mods/stream/README.txt')
        }
        Write-Ok '已准备 mods/ 和 mods/stream/（现有用户 mod 已保留）'

        # 6. Save clean install manifest for reliable future uninstall.
        $uniqueTracked = @($trackedFiles | Select-Object -Unique | Sort-Object)
        $manifestObj = [ordered]@{
            schema                    = 'vise.installer_manifest.v1'
            installed_at_utc          = [DateTime]::UtcNow.ToString('o')
            bundle_name               = $BundleFolderName
            runner_exes               = @($RunnerExes)
            backed_up_existing_xinput = $hasXinputBackup
            installed_files           = $uniqueTracked
        }
        $manifestPath = Join-Path $TargetDir $MANIFEST_NAME
        $manifestJson = ($manifestObj | ConvertTo-Json -Depth 4) + "`n"
        [System.IO.File]::WriteAllText($manifestPath, $manifestJson, $UTF8_NO_BOM)

        # 7. Summary banner.
        $installedPlugins = @()
        try {
            $installedPlugins = @(Get-ChildItem -LiteralPath (Join-Path $TargetDir 'plugins') -Filter '*.asi' -File -ErrorAction SilentlyContinue | Sort-Object Name | Select-Object -ExpandProperty Name)
        } catch {}

        Write-Host ''
        Write-Host '  ====================================================================' -ForegroundColor Green
        Write-Host '   VISE 安装成功！' -ForegroundColor Green
        Write-Host '  ====================================================================' -ForegroundColor Green
        Write-Host "  目标文件夹    : $TargetDir" -ForegroundColor White
        if ($RunnerExes.Count -gt 0) {
            Write-Host "  Runner        : $($RunnerExes -join ', ')" -ForegroundColor White
        }
        Write-Host "  插件          : $($installedPlugins -join ', ')" -ForegroundColor White
        Write-Host "  配置          : vise.ini ($iniStatus)" -ForegroundColor White
        Write-Host ''
        Write-Host '  后续步骤：' -ForegroundColor Cyan
        Write-Host '    1. 照常启动你的 runner —— VISE 会自动加载。' -ForegroundColor Gray
        if ($installedPlugins -contains 'vise-menu.asi') {
            Write-Host '    2. 在游戏中按 F4 打开 VISE 修改器菜单。' -ForegroundColor Gray
        }
        if ($installedPlugins -contains 'vise-mnk.asi') {
            Write-Host '    3. 键鼠支持（vise-mnk.asi）默认启用（F2 = 鼠标视角）。' -ForegroundColor Gray
        }
        Write-Host '    4. 将 Luau 脚本放入 scripts/（自动热重载），将资源' -ForegroundColor Gray
        Write-Host '       覆盖/附加内容放入 mods/ 或 mods/stream/。' -ForegroundColor Gray
        Write-Host '    5. 需要帮助或想获取 mod？加入 Fluxer：https://fluxer.gg/qVj9nZUv' -ForegroundColor Gray
        Write-Host ''
        return 0
    } catch [System.UnauthorizedAccessException] {
        Write-Host ''
        Write-Err "写入 '$TargetDir' 时权限被拒绝。"
        Write-Host '      请尝试右键点击 Install-VISE.cmd -> “以管理员身份运行”，' -ForegroundColor Yellow
        Write-Host '      或将你的 runner 文件夹移出 Program Files。' -ForegroundColor Yellow
        return 1
    } catch [System.IO.IOException] {
        Write-Host ''
        Write-Err "文件复制失败（文件可能被正在运行的 runner 锁定）：$($_.Exception.Message)"
        Write-Host '      请完全关闭 runner，然后重新运行 Install-VISE.cmd。' -ForegroundColor Yellow
        return 3
    } catch {
        Write-Host ''
        Write-Err "安装失败：$($_.Exception.Message)"
        return 1
    }
}

# ---------------------------------------------------------------------------
# 卸载核心实现（返回整数退出代码）
# ---------------------------------------------------------------------------
function Invoke-UninstallCore {
    param(
        [Parameter(Mandatory = $true)][string]$TargetDir,
        [bool]$Interactive = $true
    )

    if (-not (Wait-ForRunnerClosed -TargetDir $TargetDir -Interactive $Interactive)) {
        Write-Err 'runner 进程仍在从目标文件夹运行；请关闭后重试。'
        return 3
    }

    # Gather files to remove (manifest + known VISE files).
    $manifestPath = Join-Path $TargetDir $MANIFEST_NAME
    $filesToRemove = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)

    if ([System.IO.File]::Exists($manifestPath)) {
        try {
            $mData = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
            if ($null -ne $mData.installed_files) {
                foreach ($rf in @($mData.installed_files)) {
                    if (-not [string]::IsNullOrWhiteSpace($rf)) {
                        [void]$filesToRemove.Add(($rf -replace '\\', '/'))
                    }
                }
            }
        } catch {
            Write-Warn "无法解析 $MANIFEST_NAME；将回退到标准 VISE 文件列表。"
        }
    }

    # Standard VISE files (covers manual/Ignition installs too; never includes runner exes, SDL3.dll, or user mods/saves).
    $knownViseFiles = @(
        'xinput1_4.dll',
        'vise_core.dll',
        'vise-bundle.json',
        'vise.ini',
        'vise.ini.bak',
        'vise.log',
        'profiles/1.0.2.1.json',
        'profiles/natives.1.0.2.1.json',
        'profiles/natives.example.json',
        'profiles/schema.json',
        'plugins/hello.asi',
        'plugins/.disabled/hello.asi',
        'plugins/vise-luau.asi',
        'plugins/vise-menu.asi',
        'plugins/vise-vfs.asi',
        'plugins/vise-mnk.asi',
        'scripts/reminder.luau',
        'scripts/vise_trainer.luau',
        'mods/README.txt',
        'mods/stream/README.txt',
        'tools/vise-manage.py',
        'tools/vise-manage.ps1',
        'tools/vise-manage.sh'
    )
    foreach ($kf in $knownViseFiles) {
        [void]$filesToRemove.Add($kf)
    }

    # Also include bundle scripts/lib and scripts/examples filenames if bundle is present.
    foreach ($sub in @('scripts\lib', 'scripts\examples')) {
        $srcSub = Join-Path $BundleDir $sub
        if ([System.IO.Directory]::Exists($srcSub)) {
            foreach ($bf in @(Get-ChildItem -LiteralPath $srcSub -Filter '*.luau' -File -ErrorAction SilentlyContinue)) {
                $rel = ($sub -replace '\\', '/') + '/' + $bf.Name
                [void]$filesToRemove.Add($rel)
            }
        }
    }

    # Protected files that must NEVER be deleted by uninstall.
    $protectedSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    [void]$protectedSet.Add('SDL3.dll')
    foreach ($pf in $PRESERVED_PLUGIN_FILES) {
        [void]$protectedSet.Add(($pf -replace '\\', '/'))
    }

    # Filter to files that actually exist in TargetDir AND never delete .exe, SDL3.dll, or traversal paths.
    $existingTargets = [System.Collections.Generic.List[string]]::new()
    foreach ($rel in @($filesToRemove | Sort-Object)) {
        $normRel = $rel -replace '\\', '/'
        if ($normRel -match '\.\.' -or [System.IO.Path]::IsPathRooted($normRel)) { continue }
        if ($normRel -match '\.exe$') { continue }
        if ($protectedSet.Contains($normRel)) { continue }
        $full = Join-Path $TargetDir ($normRel -replace '/', '\')
        if ([System.IO.File]::Exists($full)) {
            $existingTargets.Add($normRel)
        }
    }
    $hasManifest = [System.IO.File]::Exists($manifestPath)
    $xinputBak = Join-Path $TargetDir 'xinput1_4.dll.pre-vise.bak'
    $hasBackup = [System.IO.File]::Exists($xinputBak)

    if ($existingTargets.Count -eq 0 -and -not $hasManifest -and -not $hasBackup) {
        Write-Host ''
        Write-Warn "在以下位置未找到 VISE 文件：$TargetDir"
        return 4
    }

    Write-Host ''
    Write-Host "  目标文件夹：$TargetDir" -ForegroundColor White
    Write-Host "  要移除的 VISE 文件（$($existingTargets.Count)）：" -ForegroundColor Yellow
    foreach ($rel in $existingTargets) {
        Write-Host "    - $rel" -ForegroundColor DarkGray
    }
    if ($hasBackup) {
        Write-Host '  将恢复的备份：xinput1_4.dll.pre-vise.bak -> xinput1_4.dll' -ForegroundColor Cyan
    }
    Write-Host ''
    Write-Host '  你的 runner .exe、SDL3.dll、游戏存档以及自定义 mod/脚本/插件都不会被改动。' -ForegroundColor Green

    if ($Interactive) {
        $confirm = Read-PromptLine '  确认卸载 VISE 吗？[y/N]: '
        if ($null -eq $confirm -or $confirm.Trim() -notmatch '^[Yy]') {
            Write-Info '已取消卸载。'
            return 0
        }
    }

    $removedCount = 0
    try {
        foreach ($rel in $existingTargets) {
            $full = Join-Path $TargetDir ($rel -replace '/', '\')
            if ([System.IO.File]::Exists($full)) {
                [System.IO.File]::Delete($full)
                $removedCount++
            }
        }
        if ($hasManifest -and [System.IO.File]::Exists($manifestPath)) {
            [System.IO.File]::Delete($manifestPath)
        }

        # Always restore pre-existing non-VISE xinput1_4.dll if backup exists!
        $targetXinput = Join-Path $TargetDir 'xinput1_4.dll'
        if ([System.IO.File]::Exists($xinputBak)) {
            if ([System.IO.File]::Exists($targetXinput)) {
                [System.IO.File]::Delete($targetXinput)
            }
            [System.IO.File]::Move($xinputBak, $targetXinput)
            Write-Ok '已从 xinput1_4.dll.pre-vise.bak 恢复原有的 xinput1_4.dll'
        }

        # Remove VISE directories ONLY if completely empty (never touch user files!).
        $dirsToPrune = @(
            'mods\stream',
            'mods',
            'scripts\lib',
            'scripts\examples',
            'scripts',
            'plugins',
            'profiles',
            'tools'
        )
        $keptNonEmpty = [System.Collections.Generic.List[string]]::new()
        foreach ($d in $dirsToPrune) {
            $fullDir = Join-Path $TargetDir $d
            if ([System.IO.Directory]::Exists($fullDir)) {
                $children = @(Get-ChildItem -LiteralPath $fullDir -Force -ErrorAction SilentlyContinue)
                if ($children.Count -eq 0) {
                    [System.IO.Directory]::Delete($fullDir, $false)
                } else {
                    $keptNonEmpty.Add($d)
                }
            }
        }

        Write-Host ''
        Write-Host '  ====================================================================' -ForegroundColor Green
        Write-Host "   VISE 已干净卸载！（已移除 $removedCount 个文件）" -ForegroundColor Green
        Write-Host '  ====================================================================' -ForegroundColor Green
        if ($keptNonEmpty.Count -gt 0) {
            Write-Info "已保留包含你自定义文件的非空文件夹：$($keptNonEmpty -join ', ')"
        }
        Write-Host '  runner 可执行文件、SDL3.dll、自定义 mod/脚本以及存档均未改动。' -ForegroundColor Gray
        return 0
    } catch {
        Write-Host ''
        Write-Err "卸载时发生错误：$($_.Exception.Message)"
        Write-Host '      请确认 runner 已关闭，然后重试。' -ForegroundColor Yellow
        return 1
    }
}

# ---------------------------------------------------------------------------
# 交互式菜单包装函数
# ---------------------------------------------------------------------------
function Invoke-InstallViseInteractive {
    param([string]$PreselectedPath = '')
    Show-Banner
    Write-Host '  --- 安装 / 更新 VISE ---' -ForegroundColor White
    Write-Host ''

    if (-not (Test-BundleReady)) {
        Show-MissingPayloadMessage
        Wait-ForEnter
        return
    }

    $selection = if (-not [string]::IsNullOrWhiteSpace($PreselectedPath)) {
        Resolve-ExplicitTargetPath -RawPath $PreselectedPath -Mode 'install'
    } else {
        Resolve-TargetRunnerFolder -Mode 'install'
    }
    if ($null -eq $selection) {
        Write-Info '已取消安装。'
        Wait-ForEnter
        return
    }

    $null = Invoke-InstallCore -TargetDir $selection.DirPath -RunnerExes $selection.RunnerExes -Interactive $true
    Wait-ForEnter
}

function Invoke-UninstallViseInteractive {
    Show-Banner
    Write-Host '  --- 卸载 VISE ---' -ForegroundColor White
    Write-Host ''

    $selection = Resolve-TargetRunnerFolder -Mode 'uninstall'
    if ($null -eq $selection) {
        Write-Info '已取消卸载。'
        Wait-ForEnter
        return
    }

    $null = Invoke-UninstallCore -TargetDir $selection.DirPath -Interactive $true
    Wait-ForEnter
}

function Show-CliUsage {
    Write-Host 'VISE 一键安装程序命令行用法：' -ForegroundColor Cyan
    Write-Host '  Install-VISE.cmd                           启动交互式安装菜单'
    Write-Host '  Install-VISE.cmd /install   "<runner_dir>" 非交互式安装 / 升级'
    Write-Host '  Install-VISE.cmd /uninstall "<runner_dir>" 非交互式干净卸载'
    Write-Host '  Install-VISE.cmd /help                     显示此帮助文本'
    Write-Host ''
    Write-Host '退出代码：0=正常，1=错误/参数无效，2=缺少安装包 DLL，3=Runner 正在运行/被锁定，4=没有可卸载的内容'
}

# ---------------------------------------------------------------------------
# 入口点：命令行模式与交互式菜单
# ---------------------------------------------------------------------------
$arg1 = if ($null -ne $env:VISE_ARG1) { $env:VISE_ARG1.Trim() } else { '' }
$arg2 = if ($null -ne $env:VISE_ARG2) { $env:VISE_ARG2.Trim() } else { '' }

if (-not [string]::IsNullOrWhiteSpace($arg1)) {
    switch -Regex ($arg1.ToLowerInvariant()) {
        '^(/|\-\-?)install$' {
            if (-not (Test-BundleReady)) {
                Show-MissingPayloadMessage
                exit 2
            }
            if ([string]::IsNullOrWhiteSpace($arg2)) {
                Write-Err '缺少 /install 的目标文件夹。'
                Show-CliUsage
                exit 1
            }
            $sel = Resolve-ExplicitTargetPath -RawPath $arg2 -Mode 'install'
            if ($null -eq $sel) {
                exit 1
            }
            $code = Invoke-InstallCore -TargetDir $sel.DirPath -RunnerExes $sel.RunnerExes -Interactive $false
            exit $code
        }
        '^(/|\-\-?)uninstall$' {
            if ([string]::IsNullOrWhiteSpace($arg2)) {
                Write-Err '缺少 /uninstall 的目标文件夹。'
                Show-CliUsage
                exit 1
            }
            $sel = Resolve-ExplicitTargetPath -RawPath $arg2 -Mode 'uninstall'
            if ($null -eq $sel) {
                exit 1
            }
            $code = Invoke-UninstallCore -TargetDir $sel.DirPath -Interactive $false
            exit $code
        }
        '^(/(\?|help)|\-\-?help|\-h)$' {
            Show-CliUsage
            exit 0
        }
        default {
            # Dragging a runner folder or .exe directly onto Install-VISE.cmd in Windows Explorer.
            if ($arg1.StartsWith('/') -or $arg1.StartsWith('-')) {
                Write-Err "未知参数：$arg1"
                Show-CliUsage
                exit 1
            }
            Invoke-InstallViseInteractive -PreselectedPath $arg1
            exit 0
        }
    }
}

# 交互式主菜单循环
while ($true) {
    Show-Banner

    if (-not (Test-BundleReady)) {
        Write-Warn '未在 Install-VISE.cmd 旁边找到安装包 DLL（xinput1_4.dll / vise_core.dll）。'
        Write-Host '      请先完整解压 ZIP 压缩包，再选择 [1] 安装。' -ForegroundColor Yellow
        Write-Host ''
    }

    Write-Host '  你想执行什么操作？' -ForegroundColor White
    Write-Host ''
    Write-Host '    [1] 安装 / 更新 VISE            （一键安装到你的 runner 文件夹）' -ForegroundColor Green
    Write-Host '    [2] 卸载 VISE                   （干净移除；保留 runner 和存档）' -ForegroundColor Yellow
    Write-Host '    [3] 打开 VISE Fluxer 社区       (https://fluxer.gg/qVj9nZUv)' -ForegroundColor Cyan
    Write-Host '    [4] 打开 VISE Native DB         (https://letilav0.github.io/VISE/)' -ForegroundColor Cyan
    Write-Host '    [0] 退出' -ForegroundColor DarkGray
    Write-Host ''

    $choice = Read-PromptLine '  请选择操作 [1-4，0 退出]: '
    if ($null -eq $choice) {
        break
    }

    switch ($choice.Trim()) {
        '1' { Invoke-InstallViseInteractive }
        '2' { Invoke-UninstallViseInteractive }
        '3' {
            Open-UrlSafe -Url $FLUXER_URL -Label 'VISE Fluxer 社区'
            Wait-ForEnter
        }
        '4' {
            Open-UrlSafe -Url $NATIVE_DB_URL -Label 'VISE Native DB'
            Wait-ForEnter
        }
        '0' { break }
        'q' { break }
        'Q' { break }
        default {
            Write-Warn "未知选项 '$choice'。请输入 1、2、3、4 或 0。"
            Start-Sleep -Milliseconds 900
        }
    }

    if ($choice.Trim() -in @('0', 'q', 'Q')) {
        break
    }
}
exit 0
