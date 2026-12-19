[CmdletBinding()]
param([Parameter(Mandatory)][string]$OutputDir)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath $OutputDir).Path
$thin = Get-Item -LiteralPath (Join-Path $root 'RagBot-THIN-win-x64.zip')
$fat = Get-Item -LiteralPath (Join-Path $root 'RagBot-FAT-win-x64.zip')
# GitHub requires each release asset to be strictly smaller than 2 GiB.
$partSize = [long][Math]::Ceiling($fat.Length / 2.0)
if ($thin.Length -ge 2GB -or $partSize -ge 2GB) { throw 'Release assets exceed GitHub limits.' }

$assets = New-Item -ItemType Directory -Path (Join-Path $root 'github')
Copy-Item -LiteralPath $thin.FullName -Destination $assets.FullName
$buffer = New-Object byte[] (4MB)
$inputStream = $fat.OpenRead()
try {
    foreach ($suffix in '001','002') {
        $path = Join-Path $assets.FullName "$($fat.Name).$suffix"
        $part = [IO.File]::Open($path, [IO.FileMode]::CreateNew)
        try {
            $remaining = [Math]::Min($partSize, $inputStream.Length - $inputStream.Position)
            while ($remaining -gt 0) {
                $read = $inputStream.Read($buffer, 0, [Math]::Min([long]$buffer.Length, $remaining))
                if (!$read) { throw 'Unexpected end of archive.' }
                $part.Write($buffer, 0, $read)
                $remaining -= $read
            }
        } finally {
            $part.Dispose()
        }
    }
} finally {
    $inputStream.Dispose()
}

$checksums = foreach ($file in $thin, $fat) {
    $hash = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "$hash  $($file.Name)"
}
$checksums | Set-Content -LiteralPath (Join-Path $root 'SHA256SUMS.txt') -Encoding Ascii
$parts = Get-ChildItem -LiteralPath $assets.FullName -File | Sort-Object Name
$checksums += foreach ($part in $parts) {
    $hash = (Get-FileHash -LiteralPath $part.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $line = "$hash  $($part.Name)"
    if ($part.Name -eq $thin.Name) {
        if ($line -ne $checksums[0]) { throw 'THIN archive copy mismatch.' }
    } else {
        $line
    }
}
$checksums | Set-Content -LiteralPath (Join-Path $assets.FullName 'SHA256SUMS.txt') -Encoding Ascii
$checksums
