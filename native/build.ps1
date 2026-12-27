param(
  [switch]$Console,
  [switch]$Clean,
  [switch]$WithEditor,
  [ValidatePattern('^\d+\.\d+\.\d+(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?$')]
  [string]$Version
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root 'build'
$exe = Join-Path $build 'ArknightsPet.exe'

if (-not $Console) {
  $target = & g++ -dumpmachine
  if ($LASTEXITCODE -ne 0 -or $target -ne 'x86_64-w64-mingw32') {
    throw 'The Windows x64 release requires an x86_64-w64-mingw32 compiler.'
  }
}

if ($Clean -and (Test-Path $build)) {
  Get-ChildItem -LiteralPath $build -File -Filter *.o | Remove-Item -Force
  foreach ($file in @($exe, (Join-Path $build 'pet.res'))) {
    if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file -Force }
  }
}
New-Item -ItemType Directory -Force -Path $build | Out-Null

$mode = if ($Console) { 'console' } else { 'gui' }
$stamp = Join-Path $build 'mode.txt'
if (-not (Test-Path $stamp) -or (Get-Content -LiteralPath $stamp -Raw).Trim() -ne $mode) {
  Get-ChildItem $build -Filter *.o | Remove-Item -Force
  Set-Content -LiteralPath $stamp -Value $mode
}

$sources = @(
  (Join-Path $root 'src/main.cpp'),
  (Join-Path $root 'src/operator.cpp'),
  (Join-Path $root 'src/config.cpp'),
  (Join-Path $root 'src/renderer.cpp'),
  (Join-Path $root 'src/spine_player.cpp'),
  (Join-Path $root 'src/image.cpp'),
  (Join-Path $root 'src/spine_extension.cpp'),
  (Join-Path $root 'src/session.cpp'),
  (Join-Path $root 'src/hook_pipe.cpp'),
  (Join-Path $root 'src/card_window.cpp'),
  (Join-Path $root 'src/codex_ui.cpp'),
  (Join-Path $root 'vendor/sqlite/sqlite3.c')
)
$sources += Get-ChildItem (Join-Path $root 'vendor/spine-cpp/src/spine') -Filter *.cpp |
  ForEach-Object { $_.FullName }

$common = @(
  '-std=c++17',
  '-O2',
  '-DNDEBUG',
  '-DUNICODE',
  '-D_UNICODE',
  '-DWIN32_LEAN_AND_MEAN',
  '-fno-strict-aliasing',
  '-I', (Join-Path $root 'src'),
  '-I', (Join-Path $root 'vendor/spine-cpp/include'),
  '-I', (Join-Path $root 'vendor/sqlite')
)

$sqliteFlags = @(
  '-DSQLITE_THREADSAFE=0',
  '-DSQLITE_OMIT_LOAD_EXTENSION',
  '-DSQLITE_DEFAULT_MEMSTATUS=0',
  '-DSQLITE_OMIT_DEPRECATED',
  '-DSQLITE_DQS=0'
)

if ($Console) {
  $common += @('-DPET_CONSOLE', '-mconsole')
} else {
  $common += @('-municode', '-mwindows')
}

$sources = $sources | Sort-Object @{Expression = { if ($_ -like '*vendor*') { 0 } else { 1 } }}, @{Expression = { $_ }}
$objects = @()
function Get-NewestWriteTime($Files) {
  ($Files | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1).LastWriteTimeUtc
}
$scriptFile = Get-Item -LiteralPath $PSCommandPath
$spineHeaders = Get-ChildItem (Join-Path $root 'vendor/spine-cpp/include') -Recurse -File -Filter *.h
$sqliteHeader = Get-Item -LiteralPath (Join-Path $root 'vendor/sqlite/sqlite3.h')
$stbHeaders = Get-ChildItem (Join-Path $root 'vendor') -File -Filter 'stb_*.h'
$appHeaders = Get-ChildItem (Join-Path $root 'src') -File -Filter *.h
$spineTime = Get-NewestWriteTime (@($scriptFile) + $spineHeaders)
$sqliteTime = Get-NewestWriteTime @($scriptFile, $sqliteHeader)
$appTime = Get-NewestWriteTime (@($scriptFile, $sqliteHeader) + $appHeaders + $spineHeaders + $stbHeaders)
foreach ($source in $sources) {
  $name = [System.IO.Path]::GetFileNameWithoutExtension($source)
  $object = Join-Path $build ($name + '.o')
  $dependencyTime = if ($source.EndsWith('.c')) {
    $sqliteTime
  } elseif ($source.StartsWith((Join-Path $root 'src') + '\', [StringComparison]::OrdinalIgnoreCase)) {
    $appTime
  } else {
    $spineTime
  }
  if ((Test-Path $object) -and
      ((Get-Item $object).LastWriteTimeUtc -gt (Get-Item $source).LastWriteTimeUtc) -and
      ((Get-Item $object).LastWriteTimeUtc -gt $dependencyTime)) {
    $objects += $object
    continue
  }
  Write-Host "g++ $name"
  if ($source.EndsWith('.c')) {
    $cFlags = @('-std=c11') + ($common | Where-Object { $_ -ne '-std=c++17' })
    & gcc @cFlags @sqliteFlags -c $source -o $object
  } else {
    & g++ @common -c $source -o $object
  }
  if ($LASTEXITCODE -ne 0) { throw "compile failed: $source" }
  $objects += $object
}

Write-Host 'linking'
$resource = Join-Path $build 'pet.res'
$resourceTime = Get-NewestWriteTime (Get-Item -LiteralPath (Join-Path $root 'pet.rc'), (Join-Path $root 'pet.manifest'))
if (-not (Test-Path $resource) -or
    (Get-Item $resource).LastWriteTimeUtc -le $resourceTime) {
  & windres (Join-Path $root 'pet.rc') -O coff -o $resource
  if ($LASTEXITCODE -ne 0) { throw 'windres failed' }
}
$linkFlags = @()
if ($Console) {
  $linkFlags += '-mconsole'
} else {
  $linkFlags += @('-municode', '-mwindows', '-s')
}
& g++ @linkFlags @objects $resource -o $exe -ld3d11 -ldxgi -ldcomp -luser32 -lgdi32 -lshell32 -lole32 -loleaut32 -luiautomationcore -luuid -lcomctl32 -lwinmm -ladvapi32 -static
if ($LASTEXITCODE -ne 0) { throw 'link failed' }

$size = (Get-Item $exe).Length / 1MB
Write-Host ("built {0} ({1:N2} MB)" -f $exe, $size)

# Stage a local marketplace. The installed plugin runs without access to the source tree.
$market = Join-Path $build '.agents/plugins'
$plugin = Join-Path $build 'plugins/arknights-pet'
New-Item -ItemType Directory -Force -Path $market, "$plugin/.codex-plugin", "$plugin/hooks" | Out-Null
Copy-Item -LiteralPath "$root/plugin/marketplace.json" -Destination $market -Force
Copy-Item -LiteralPath "$root/plugin/plugin.json" -Destination "$plugin/.codex-plugin" -Force
Copy-Item -LiteralPath "$root/plugin/hooks.json" -Destination "$plugin/hooks" -Force
Copy-Item -LiteralPath "$root/plugin/Watch-CodexReadState.ps1" -Destination $plugin -Force
Copy-Item -LiteralPath "$root/plugin/Install-CodexPlugin.cmd" -Destination $build -Force
$relay = Join-Path $plugin 'ArknightsPetHook.exe'
$relaySource = Join-Path $root 'plugin/relay.cpp'
$pipeObject = Join-Path $build 'hook_pipe.o'
if (-not (Test-Path $relay) -or (Get-Item $relay).LastWriteTimeUtc -le
    (Get-NewestWriteTime (Get-Item $relaySource, $pipeObject))) {
  & g++ -std=c++17 -Os -s -static -mconsole -DWIN32_LEAN_AND_MEAN -I "$root/src" $relaySource $pipeObject -o $relay -ladvapi32
  if ($LASTEXITCODE -ne 0) { throw 'Hook relay build failed' }
}

$assetsSource = Join-Path (Split-Path $root -Parent) 'public/assets'
if (Test-Path $assetsSource) {
  $assetsTarget = Join-Path $build 'assets'
  New-Item -ItemType Directory -Force -Path $assetsTarget | Out-Null
  Copy-Item -Path (Join-Path $assetsSource '*') -Destination $assetsTarget -Recurse -Force
  Copy-Item -LiteralPath $exe -Destination $plugin -Force
  New-Item -ItemType Directory -Force -Path "$plugin/assets" | Out-Null
  Copy-Item -Path (Join-Path $assetsSource '*') -Destination "$plugin/assets" -Recurse -Force
  Copy-Item -LiteralPath "$root/../public/vendor/SPINE-RUNTIMES-LICENSE.txt" -Destination $plugin -Force
  Write-Host 'copied assets'
}

if (-not $Console) {
  & (Join-Path $root 'package-release.ps1') -Executable $exe -Version $Version -WithEditor:$WithEditor
}
