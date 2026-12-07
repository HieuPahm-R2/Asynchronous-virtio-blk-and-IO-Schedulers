# build_pdf.ps1 — sinh PDF báo cáo tuần 7 từ Markdown (W7-I01).
#
# Nguồn sự thật là file .md; PDF chỉ là đầu ra dẫn xuất. Không sửa tay PDF.
# Yêu cầu: pandoc >= 3.1 và Chrome/Edge (headless). Chạy từ repo root:
#
#   powershell -ExecutionPolicy Bypass -File docs\week07\tools\build_pdf.ps1
#   powershell -ExecutionPolicy Bypass -File docs\week07\tools\build_pdf.ps1 -Name report-hieu
#
# Mặc định sinh docs/week07/report-hieu.pdf từ docs/week07/report-hieu.md.

param(
    [string[]]$Name = @('report-hieu')
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
$weekDir = Join-Path $repoRoot 'docs\week07'
$css = Join-Path $repoRoot 'docs\week03\tools\print.css'

if (-not (Test-Path $css)) { throw "missing CSS: $css" }

$pandoc = (Get-Command pandoc -ErrorAction SilentlyContinue)
if (-not $pandoc) { throw 'pandoc not found in PATH (>= 3.1)' }
$pandoc = $pandoc.Source

$chromeCandidates = @(
    $env:CHROME_PATH,
    'C:\Program Files\Google\Chrome\Application\chrome.exe',
    'C:\Program Files (x86)\Google\Chrome\Application\chrome.exe',
    'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
    'C:\Program Files\Microsoft\Edge\Application\msedge.exe'
) | Where-Object { $_ -and (Test-Path $_) }
if (-not $chromeCandidates) { throw 'Chrome/Edge not found; set $env:CHROME_PATH' }
$chrome = $chromeCandidates[0]

$tmp = Join-Path $env:TEMP ('et4290-week07-pdf-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null

foreach ($docName in $Name) {
    $md = Join-Path $weekDir "$docName.md"
    $pdf = Join-Path $weekDir "$docName.pdf"
    if (-not (Test-Path $md)) { throw "missing source: $md" }

    $html = Join-Path $tmp "$docName.html"
    Write-Host "== pandoc: $docName.md -> $docName.html"
    & $pandoc $md -o $html --standalone --embed-resources --css $css `
        --metadata "lang=vi" --metadata "pagetitle=$docName" --from markdown `
        "--resource-path=$weekDir"
    if ($LASTEXITCODE -ne 0) { throw "pandoc failed for $docName" }

    $uri = ([System.Uri]$html).AbsoluteUri
    Write-Host "== chrome headless: $docName.html -> $docName.pdf"
    $errFile = Join-Path $tmp "$docName.chrome.err"
    $args = @(
        '--headless=new',
        '--disable-gpu',
        '--no-pdf-header-footer',
        '--allow-file-access-from-files',
        '--virtual-time-budget=5000',
        "--print-to-pdf=$pdf",
        $uri
    )
    $proc = Start-Process -FilePath $chrome -ArgumentList $args -Wait -PassThru `
        -NoNewWindow -RedirectStandardError $errFile
    if ($proc.ExitCode -ne 0) {
        Get-Content $errFile -ErrorAction SilentlyContinue | Write-Host
        throw "chrome failed for $docName (exit $($proc.ExitCode))"
    }
    if (-not (Test-Path $pdf)) { throw "chrome did not write $pdf" }

    # Đếm số trang và liệt kê text lỗi mã hoá nếu có pypdf.
    $py = (Get-Command python -ErrorAction SilentlyContinue)
    if ($py) {
        $code = "import sys;from pypdf import PdfReader;r=PdfReader(sys.argv[1]);print('   pages:',len(r.pages))"
        & $py.Source '-c' $code $pdf
    }
    $size = (Get-Item $pdf).Length
    Write-Host ("   OK {0} ({1} bytes)" -f (Split-Path $pdf -Leaf), $size)
}

Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
Write-Host '== done'
