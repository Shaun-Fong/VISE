<#
  Rebuild the bundled Chinese UI fonts (viseFonts\ViseSans-*.ttf).

  The menu dictionary (gen.py) writes chars.txt with every code point the
  localized menu can draw.  This script instantiates the Noto Sans SC variable
  font at the two weights the overlay uses and subsets those instances to
  chars.txt plus the ASCII / general-punctuation ranges the overlay already
  renders.

  Requirements: Python 3 with fontTools (`python -m pip install fonttools brotli`).
  The 10 MB source font is downloaded once into build-zhc\fonts\ and is not
  committed.  The subset fonts are OFL 1.1; see viseFonts\LICENSE-NotoSansSC.txt.
#>
[CmdletBinding()]
param(
    [string]$Python = $(if ($env:VISE_PYTHON) { $env:VISE_PYTHON } else { 'python' })
)

$ErrorActionPreference = 'Stop'

$here = Split-Path -Parent $PSCommandPath
$root = (Resolve-Path (Join-Path $here '..\..\..\..')).Path
$cache = Join-Path $root 'build-zhc\fonts'
$source = Join-Path $cache 'NotoSansSC-VF.ttf'
$chars = Join-Path $here 'chars.txt'
$out = Join-Path $root 'viseFonts'

if (-not (Test-Path $chars)) {
    throw "chars.txt missing; run gen.py first so the font covers every UI glyph"
}

& $Python -c 'import fontTools' 2>&1 | Out-Null
if ($LASTEXITCODE -ne 0) {
    throw "fontTools not installed for '$Python' (python -m pip install fonttools brotli)"
}

New-Item -ItemType Directory -Force -Path $cache, $out | Out-Null

if (-not (Test-Path $source)) {
    $url = 'https://raw.githubusercontent.com/notofonts/noto-cjk/main/Sans/Variable/TTF/Subset/NotoSansSC-VF.ttf'
    Write-Output "downloading $url"
    Invoke-WebRequest -Uri $url -OutFile $source -UseBasicParsing
}

$weights = @(
    @{ Weight = 400; Style = 'Regular' },
    @{ Weight = 700; Style = 'Bold' }
)
# fontTools writes progress lines to stderr; PowerShell 5.1 turns a native
# command's stderr into NativeCommandError, which aborts under EAP=Stop even
# though the redirect goes to Out-Null. Keep it non-fatal and verify outputs.
$ErrorActionPreference = 'Continue'
foreach ($entry in $weights) {
    $w = $entry.Weight
    $instance = Join-Path $cache "NotoSansSC-$w-instance.ttf"
    & $Python -m fontTools.varLib.instancer $source "wght=$w" -o $instance 2>&1 | Out-Null
    if (-not (Test-Path $instance)) { throw "failed to instance Noto Sans SC at wght=$w" }

    $name = "ViseSans-$($entry.Style)"
    $dst = Join-Path $out "$name.ttf"
    & $Python -m fontTools.subset $instance "--text-file=$chars" `
        '--unicodes=U+0020-007E,U+00A0,U+2010-2027' `
        '--layout-features=*' '--name-IDs=*' '--name-languages=*' `
        "--output-file=$dst" 2>&1 | Out-Null
    if (-not (Test-Path $dst)) { throw "failed to subset $name" }
    Write-Output ("WROTE {0} {1} bytes" -f $dst, (Get-Item $dst).Length)
}
