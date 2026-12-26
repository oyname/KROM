# Project-local toolchains. Run from PowerShell with Python 3 and Git installed.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root 'out'
$sdk = Join-Path $out 'emsdk'
New-Item -ItemType Directory -Force $out | Out-Null
if (-not (Test-Path -LiteralPath $sdk)) {
    git init $sdk
    if ($LASTEXITCODE) { throw 'git init failed' }
    git -C $sdk fetch --depth 1 https://github.com/emscripten-core/emsdk.git 8a318c8b9a41a21936328f0fdff3498d46b7b518
    if ($LASTEXITCODE) { throw 'emsdk fetch failed' }
    git -C $sdk checkout --detach FETCH_HEAD
    if ($LASTEXITCODE) { throw 'emsdk checkout failed' }
}
foreach ($action in 'install', 'activate') {
    py -3 (Join-Path $sdk 'emsdk.py') $action 7.0.5
    if ($LASTEXITCODE) { throw "emsdk $action failed" }
}
function Install-KromDawnArchive($version, $name, $sha256, $directory) {
    $archive = Join-Path $out $name
    if (-not (Test-Path -LiteralPath $archive)) {
        Invoke-WebRequest "https://github.com/google/dawn/releases/download/$version/$name" -OutFile $archive
    }
    if ((Get-FileHash -LiteralPath $archive).Hash -ne $sha256) { throw "Checksum mismatch for $name" }
    $folder = Join-Path $out $directory
    New-Item -ItemType Directory -Force $folder | Out-Null
    tar.exe -xf $archive -C $folder
    if ($LASTEXITCODE) { throw "Could not extract $name" }
}
# The December native archive requires a newer MSVC runtime than VS 2022.
Install-KromDawnArchive 'v20260201.182244' 'Dawn-4764cd21387f41d979d6bdd662d08ec0f8bf267b-windows-latest-Release.tar.gz' '89607CDC4CCF17E8C5859F45C514A5E3ADEC7254467EF1F37BB99CA0F45061FB' 'dawn22'
Install-KromDawnArchive 'v20261225.195847' 'Dawn-2dbf4a96a139011949c7c57d096c4302482131f5-windows-latest-Release.tar.gz' 'A986598D238DF113CCBCE2101BA32A7106398A98BCECB7457F4E4F05BF127359' 'dawn'
Install-KromDawnArchive 'v20261225.195847' 'emdawnwebgpu_pkg-v20261225.195847.zip' '3AA7E856B3C7032A04A1206D8A2384FAA365BA107368DB65E48DA59868CF04C1' 'dawn'
Invoke-WebRequest 'https://raw.githubusercontent.com/google/dawn/2dbf4a96a139011949c7c57d096c4302482131f5/LICENSE' -OutFile (Join-Path $out 'dawn/LICENSE')
