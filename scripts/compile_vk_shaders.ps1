param(
    [string]$DxcPath = "E:\Tools\dxc\bin\x64\dxc.exe"
)
$ErrorActionPreference = "Stop"

if (-not (Test-Path $DxcPath)) {
    throw "dxc.exe not found at $DxcPath"
}

$root = Split-Path -Parent $PSScriptRoot
$srcDir = Join-Path $root "shaders\vk"
$outDir = Join-Path $root "resources\shaders\vk"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$shaders = @(
    @{ File = "brdf_lut.hlsl";      Entry = "CSMain"; Profile = "cs_6_0"; Out = "brdf_lut.comp.spv" },
    @{ File = "prefilter_env.hlsl"; Entry = "CSMain"; Profile = "cs_6_0"; Out = "prefilter_env.comp.spv" },
    @{ File = "grid_line.hlsl";     Entry = "VSMain"; Profile = "vs_6_0"; Out = "grid_line.vert.spv" },
    @{ File = "grid_line.hlsl";     Entry = "PSMain"; Profile = "ps_6_0"; Out = "grid_line.frag.spv" },
    @{ File = "background.hlsl";    Entry = "VSMain"; Profile = "vs_6_0"; Out = "background.vert.spv" },
    @{ File = "background.hlsl";    Entry = "PSMain"; Profile = "ps_6_0"; Out = "background.frag.spv" },
    @{ File = "shadow.hlsl";        Entry = "VSMain"; Profile = "vs_6_0"; Out = "shadow.vert.spv" },
    @{ File = "shadow.hlsl";        Entry = "PSMain"; Profile = "ps_6_0"; Out = "shadow.frag.spv" },
    @{ File = "pbr_mesh.hlsl";      Entry = "VSMain"; Profile = "vs_6_0"; Out = "pbr_mesh.vert.spv" },
    @{ File = "pbr_mesh.hlsl";      Entry = "PSMain"; Profile = "ps_6_0"; Out = "pbr_mesh.frag.spv" },
    @{ File = "post_bloom.hlsl";    Entry = "CSMain"; Profile = "cs_6_0"; Out = "post_bloom.comp.spv" },
    @{ File = "glare.hlsl";         Entry = "CSMain"; Profile = "cs_6_0"; Out = "glare.comp.spv" },
    @{ File = "pathtrace_rq.hlsl";  Entry = "CSMain"; Profile = "cs_6_5"; Out = "pathtrace_rq.comp.spv" },
    @{ File = "pt_atrous.hlsl";     Entry = "CSMain"; Profile = "cs_6_0"; Out = "pt_atrous.comp.spv" }
)

foreach ($s in $shaders) {
    $inFile = Join-Path $srcDir $s.File
    if (-not (Test-Path $inFile)) { continue }
    $outFile = Join-Path $outDir $s.Out
    Write-Host "Compiling $($s.File) [$($s.Entry) / $($s.Profile)] -> $($s.Out)"
    & $DxcPath "-spirv" "-fspv-target-env=vulkan1.2" "-T" $s.Profile "-E" $s.Entry "-O3" $inFile "-Fo" $outFile
    if ($LASTEXITCODE -ne 0) {
        throw "DXC failed for $($s.File) ($($s.Entry))"
    }
}
Write-Host "All Vulkan SPIR-V shaders compiled cleanly."
