# Downloads the 9 bundled CC0 2K OpenEXR preview environments from Poly Haven.
# All assets are CC0 1.0 Universal (https://polyhaven.com/license).
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$outDir = Join-Path $root 'resources\environments'
New-Item -ItemType Directory -Path $outDir -Force | Out-Null

$ids = @(
    'lago_disola',
    'aarfontein_sunrise',
    'valley_of_desolation',
    'waterkloof_farm',
    'herkulessaulen',
    'ferndale_studio_07',
    'abandoned_garage',
    'poolbeg',
    'ferndale_studio_01'
)

$headers = @{ 'User-Agent' = 'PBRMEditor/0.6.2 (https://github.com/BungoV/FO4-PBR-Material-Editor)' }
foreach ($id in $ids) {
    $files = Invoke-RestMethod -Uri "https://api.polyhaven.com/files/$id" -Headers $headers
    $exr = $files.hdri.'2k'.exr
    $url = $exr.url
    $expectedMd5 = $exr.md5
    $name = [System.IO.Path]::GetFileName(($url -split '\?')[0])
    $dst = Join-Path $outDir $name
    if (Test-Path $dst) {
        $cur = (Get-FileHash -LiteralPath $dst -Algorithm MD5).Hash.ToLower()
        if ($cur -eq $expectedMd5.ToLower()) {
            Write-Host "OK (cached) $name"
            continue
        }
    }
    Write-Host "Downloading $name ..."
    Invoke-WebRequest -Uri $url -OutFile $dst -Headers $headers
    $got = (Get-FileHash -LiteralPath $dst -Algorithm MD5).Hash.ToLower()
    if ($expectedMd5 -and $got -ne $expectedMd5.ToLower()) {
        throw "MD5 mismatch for ${name}: got $got, expected $expectedMd5"
    }
    Write-Host "OK $name"
}
Write-Host "All 9 CC0 Poly Haven 2K EXR environments are ready in $outDir"
