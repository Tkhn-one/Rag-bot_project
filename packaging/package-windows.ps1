[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$BuildDir,
    [Parameter(Mandatory)][string]$EmbeddingModel,
    [string]$GenerationModel,
    [Parameter(Mandatory)][string]$CrtDir,
    [Parameter(Mandatory)][string]$QtSourceArchive,
    [Parameter(Mandatory)][string]$ApacheLicense,
    [string]$OutputDir = (Join-Path $PSScriptRoot '../build/packages')
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$tar = (Get-Command tar.exe -CommandType Application).Source
$cache = @{}
foreach ($line in Get-Content -LiteralPath (Join-Path $build 'CMakeCache.txt')) {
    if ($line -match '^([^#/:][^:]*):[^=]+=(.*)$') { $cache[$Matches[1]] = $Matches[2] }
}
if ($cache['BUILD_GUI'] -ne 'ON' -or -not $cache['RAG_LLAMA_ARCHIVE'] -or
    $cache['CMAKE_GENERATOR_PLATFORM'] -ne 'x64') {
    throw 'BuildDir must contain an x64 GUI build with llama.cpp embeddings.'
}
$fat = $cache['WITH_LOCAL_LLM'] -eq 'ON'
$edition = if ($fat) { 'FAT' } else { 'THIN' }
if ($fat -ne [bool]$GenerationModel) {
    throw 'Pass GenerationModel for FAT only.'
}

function Get-VerifiedFile($Path, $Sha256) {
    $file = Get-Item -LiteralPath $Path
    if ($file.PSIsContainer -or (Get-FileHash -LiteralPath $file.FullName).Hash -ne $Sha256) {
        throw "Unexpected SHA-256 for $Path"
    }
    return $file.FullName
}

function Get-DependencyDir($Name) {
    if ($cache["FETCHCONTENT_SOURCE_DIR_$($Name.ToUpperInvariant())"]) {
        return $cache["FETCHCONTENT_SOURCE_DIR_$($Name.ToUpperInvariant())"]
    }
    $base = $cache['FETCHCONTENT_BASE_DIR']
    if (!$base) { $base = Join-Path $build '_deps' }
    return Join-Path $base "$Name-src"
}

$embedding = Get-VerifiedFile $EmbeddingModel '06507c7b42688469c4e7298b0a1e16deff06caf291cf0a5b278c308249c3e439'
if ($fat) {
    $generation = Get-VerifiedFile $GenerationModel '7485fe6f11af29433bc51cab58009521f205840f5b4ae3a32fa7f92e8534fdf5'
}
$qtSources = Get-VerifiedFile $QtSourceArchive '383dc907816338f0cba72088a524c07458dfc69ce684ca9132fcc4fe91c24b0b'
$apache = Get-VerifiedFile $ApacheLicense 'cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30'
$qt = (Resolve-Path -LiteralPath (Join-Path $cache['Qt6_DIR'] '../../..')).Path
$deploy = Join-Path $qt 'bin/windeployqt.exe'
$crt = Get-Item -LiteralPath $CrtDir
if ($crt.Name -ne 'Microsoft.VC143.CRT' -or $crt.Parent.Name -ne 'x64') {
    throw 'Use the x64 Microsoft.VC143.CRT directory from the MSVC Redist tree.'
}

$output = [IO.Path]::GetFullPath($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir))
New-Item -ItemType Directory -Force -Path $output | Out-Null
$name = "RagBot-$edition-win-x64"
$archive = Join-Path $output "$name.zip"
if (Test-Path -LiteralPath $archive) { throw "Archive already exists: $archive" }
$work = Join-Path $output ('package-' + [guid]::NewGuid().ToString('N'))
if ([IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($work)) -ne $output.TrimEnd('\')) {
    throw 'Invalid staging path.'
}

New-Item -ItemType Directory -Path $work | Out-Null
try {
    $stage = Join-Path $work $name
    $models = Join-Path $stage 'models'
    $licenses = Join-Path $stage 'licenses'
    $qtLicenses = Join-Path $licenses 'qtbase'
    $pdfLicenses = Join-Path $licenses 'pdfium'
    New-Item -ItemType Directory -Path $models, $qtLicenses, $pdfLicenses | Out-Null
    $exe = Join-Path $stage 'RagBot.exe'
    Copy-Item -LiteralPath (Join-Path $build 'Release/rag_gui.exe') $exe
    & $deploy --release --no-compiler-runtime --no-patchqt --no-translations --no-opengl-sw `
        --no-system-d3d-compiler --no-system-dxc-compiler --skip-plugin-types generic,networkinformation,tls $exe
    if ($LASTEXITCODE) { throw 'windeployqt failed.' }
    # Qt 6.10.3 copies the host's system ICU. Windows provides it on each target.
    $systemIcu = Join-Path $stage 'icuuc.dll'
    if (Test-Path -LiteralPath $systemIcu -PathType Leaf) { Remove-Item -LiteralPath $systemIcu }
    Set-Content -LiteralPath (Join-Path $stage 'qt.conf') -Value "[Paths]`nPrefix = .`nPlugins = ." -Encoding Ascii

    Copy-Item -LiteralPath (Join-Path $build 'Release/pdfium.dll') $stage
    Get-ChildItem -LiteralPath $crt.FullName -Filter '*.dll' -File | Copy-Item -Destination $stage
    foreach ($required in 'Qt6Core.dll','Qt6Gui.dll','Qt6Widgets.dll','platforms/qwindows.dll',
                          'pdfium.dll','msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll') {
        if (!(Test-Path -LiteralPath (Join-Path $stage $required) -PathType Leaf)) {
            throw "Deployment is missing $required"
        }
    }
    Copy-Item -LiteralPath $embedding (Join-Path $models 'Qwen3-Embedding-0.6B-Q8_0.gguf')
    if ($fat) { Copy-Item -LiteralPath $generation (Join-Path $models 'Qwen3-4B-Q4_K_M.gguf') }
    # Never publish a user's database, saved copies or other files left in demo.
    $demo = New-Item -ItemType Directory -Path (Join-Path $stage 'demo')
    $manifest = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'demo.sha256') -Encoding UTF8
    foreach ($entry in $manifest) {
        if ($entry -notmatch '^([0-9a-f]{64})  ([^/\\:]+\.(?:txt|pdf|docx))$') { throw 'Invalid demo manifest.' }
        $source = Get-VerifiedFile (Join-Path $root "data/demo/$($Matches[2])") $Matches[1]
        Copy-Item -LiteralPath $source -Destination $demo.FullName
    }
    if (@(Get-ChildItem -LiteralPath $demo.FullName -File).Count -ne 9) { throw 'Expected nine demo files.' }
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'START.txt') $stage
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'THIRD-PARTY.txt') $licenses

    $pdf = Get-DependencyDir 'pdfium_binary'
    Copy-Item -LiteralPath (Join-Path $pdf 'LICENSE'), (Join-Path $pdf 'licenses') -Destination $pdfLicenses -Recurse
    $llama = Get-DependencyDir 'llama_runtime'
    Copy-Item -LiteralPath (Join-Path $llama 'LICENSE') (Join-Path $licenses 'llama.cpp-MIT.txt')
    Copy-Item -LiteralPath (Join-Path $llama 'licenses/LICENSE-jsonhpp') (Join-Path $licenses 'nlohmann-json-MIT.txt')
    Copy-Item -LiteralPath (Join-Path (Get-DependencyDir 'miniz_sources') 'LICENSE') (Join-Path $licenses 'miniz.txt')
    Copy-Item -LiteralPath (Join-Path (Get-DependencyDir 'pugixml_sources') 'LICENSE.md') (Join-Path $licenses 'pugixml.txt')
    Copy-Item -LiteralPath $apache (Join-Path $licenses 'Qwen-Apache-2.0.txt')
    Copy-Item -LiteralPath $qtSources (Join-Path $qtLicenses 'qtbase-everywhere-src-6.10.3.tar.xz')
    Copy-Item -LiteralPath (Join-Path $qt 'sbom/qtbase-6.10.3.spdx') $qtLicenses
    & $tar -xf $qtSources -C $qtLicenses --strip-components 1 'qtbase-everywhere-src-6.10.3/LICENSES'
    if ($LASTEXITCODE) { throw 'Failed to extract Qt license texts.' }

    $pending = Join-Path $work "$name.zip"
    # Windows tar can encode Cyrillic paths in the OEM code page and lose the em dash.
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [IO.Compression.ZipFile]::CreateFromDirectory($stage, $pending,
        [IO.Compression.CompressionLevel]::NoCompression, $true, [Text.Encoding]::UTF8)
    $zip = [IO.Compression.ZipFile]::OpenRead($pending)
    try {
        $paths = $zip.Entries | ForEach-Object { $_.FullName.Replace('\', '/') }
        foreach ($file in Get-ChildItem -LiteralPath $demo.FullName -File) {
            if ($paths -cnotcontains "$name/demo/$($file.Name)") { throw "Invalid ZIP path for $($file.Name)" }
        }
    } finally {
        $zip.Dispose()
    }
    Move-Item -LiteralPath $pending -Destination $archive
    Get-FileHash -LiteralPath $archive
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
