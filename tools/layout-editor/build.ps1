# Build the small Windows host. The WebView2 runtime is supplied by Windows/the user.
param([Parameter(Mandatory)][string]$OutputDirectory)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$native = Join-Path $root 'native/src'
$version = '1.0.4402.50'
$sha256 = 'ce932a5fc2e49a050839434eec3d31f8ff0b7cb8e2ffcc79cb541b256f4b1f2b'
$name = "microsoft.web.webview2.$version.nupkg"
$sdk = Join-Path $root 'native/build/webview2-sdk'
$cache = Join-Path $sdk $name
$target = & g++ -dumpmachine
if ($LASTEXITCODE -ne 0 -or $target -ne 'x86_64-w64-mingw32') {
  throw 'The editor requires the x86_64-w64-mingw32 compiler.'
}
New-Item -ItemType Directory -Force -Path $OutputDirectory, $sdk | Out-Null
if (!(Test-Path -LiteralPath $cache) -or (Get-FileHash -LiteralPath $cache).Hash -ne $sha256) {
  $tmp = "$cache.$PID.download"
  try {
    Write-Host "Downloading WebView2 SDK $version"
    Invoke-WebRequest -UseBasicParsing -Uri "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$version/$name" -OutFile $tmp
    if ((Get-FileHash -LiteralPath $tmp).Hash -ne $sha256) { throw 'Invalid WebView2 SDK SHA-256.' }
    Move-Item -LiteralPath $tmp -Destination $cache -Force
  } finally {
    if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp }
  }
}

$files = @{
  'build/native/include/WebView2.h' = 'WebView2.h'
  'build/native/x64/WebView2Loader.dll' = 'WebView2Loader.dll'
  'LICENSE.txt' = 'WebView2-LICENSE.txt'
  'NOTICE.txt' = 'WebView2-NOTICE.txt'
}
$zip = [IO.Compression.ZipFile]::OpenRead($cache)
try {
  foreach ($file in $files.GetEnumerator()) {
    $destination = if ($file.Value -eq 'WebView2.h') { $sdk } else { $OutputDirectory }
    $path = Join-Path $destination $file.Value
    [IO.Compression.ZipFileExtensions]::ExtractToFile($zip.GetEntry($file.Key), $path, $true)
  }
} finally {
  $zip.Dispose()
}

$exe = Join-Path $OutputDirectory 'ArknightsPetLayoutEditor.exe'
$flags = @(
  '-std=c++17', '-Os', '-DNDEBUG', '-DUNICODE', '-D_UNICODE',
  '-DWIN32_LEAN_AND_MEAN', '-D_WIN32_WINNT=0x0A00',
  '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
  '-I', $sdk, '-I', $native, '-municode', '-mwindows', '-s', '-static'
)
& g++ @flags "$PSScriptRoot/win32.cpp" "$native/image.cpp" -lole32 -luuid -luser32 -lgdi32 -lshell32 -o $exe
if ($LASTEXITCODE) { throw 'Layout editor build failed.' }
Write-Host "Built $exe"
