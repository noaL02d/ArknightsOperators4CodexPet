param(
  [Parameter(Mandatory, ParameterSetName='Pet')]
  [string]$Executable,
  [Parameter(Mandatory, ParameterSetName='Editor')]
  [switch]$EditorOnly,
  [ValidatePattern('^(?:\d+\.\d+\.\d+(?:-[0-9A-Za-z]+(?:[.-][0-9A-Za-z]+)*)?)?$')]
  [string]$Version,
  [Parameter(ParameterSetName='Pet')]
  [switch]$WithEditor
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

$root = Split-Path $PSScriptRoot -Parent
$release = Join-Path $root 'release'
$suffix = if ($Version) { "-$Version-win64.zip" } else { '-win64.zip' }

function Write-ReleaseZip($Name, [scriptblock]$WriteEntries) {
  $output = Join-Path $release $Name
  $temporary = Join-Path $release ([guid]::NewGuid().ToString() + '.tmp')
  try {
    $zip = [IO.Compression.ZipFile]::Open($temporary, [IO.Compression.ZipArchiveMode]::Create)
    try {
      & $WriteEntries $zip
    } finally {
      $zip.Dispose()
    }

    if ([IO.File]::Exists($output)) {
      [IO.File]::Replace($temporary, $output, [NullString]::Value)
    } else {
      [IO.File]::Move($temporary, $output)
    }
  } finally {
    if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary -Force }
  }
  Write-Host ('packaged {0} ({1:N2} MB)' -f $output, ((Get-Item -LiteralPath $output).Length / 1MB))
}

function Add-ZipFile($Zip, $Path, $Name) {
  [IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
    $Zip, $Path, $Name.Replace('\', '/'), [IO.Compression.CompressionLevel]::Optimal) | Out-Null
}

$license = 'public/vendor/SPINE-RUNTIMES-LICENSE.txt'
$runtimeFilesByPath = [ordered]@{}
$operatorRoot = Join-Path $root 'public/assets/operators'
foreach ($folder in Get-ChildItem -LiteralPath $operatorRoot -Directory) {
  $manifestPath = Join-Path $folder.FullName 'pet.json'
  if (-not (Test-Path -LiteralPath $manifestPath)) { continue }
  $manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8 | ConvertFrom-Json
  if ($manifest.id -ne $folder.Name) { throw "Wrong operator ID in $manifestPath" }
  $runtimeFiles = @('pet.json')
  if ($manifest.avatar) { $runtimeFiles += $manifest.avatar }
  foreach ($model in @($manifest.models.base,$manifest.models.battle)) {
    if (-not $model) { continue }
    $runtimeFiles += @($model.skel,$model.atlas)
    if ($model.atlas -match '(^[/\\]|:|(^|[/\\])\.\.([/\\]|$))') { throw 'Invalid atlas path.' }
    $atlasPath = Join-Path $folder.FullName $model.atlas
    $pages = (Get-Content -LiteralPath $atlasPath -Raw -Encoding UTF8).Trim() -split '\r?\n\s*\r?\n'
    foreach ($page in $pages) {
      $name = ($page -split '\r?\n')[0].Trim()
      if ($name -match '(^[/\\]|:|(^|[/\\])\.\.([/\\]|$))') { throw 'Invalid texture path.' }
      $parent = Split-Path $model.atlas -Parent
      if ($parent) { $name = Join-Path $parent $name }
      $runtimeFiles += $name
    }
  }
  foreach ($file in $runtimeFiles) {
    if (-not $file -or $file -match '(^[/\\]|:|(^|[/\\])\.\.([/\\]|$))') { throw "Invalid asset in $manifestPath" }
    $path = Join-Path $folder.FullName $file
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing asset $path" }
    $runtimeFilesByPath["assets/operators/$($folder.Name)/$file"] = $path
  }
}
if (!$runtimeFilesByPath.Count) { throw 'No operator manifests found.' }

New-Item -ItemType Directory -Force -Path $release | Out-Null
if (!$EditorOnly) {
  Write-ReleaseZip "ArknightsPet$suffix" {
    param($zip)
    Add-ZipFile $zip $Executable 'ArknightsPet.exe'
    foreach ($file in @('Install-CodexPlugin.cmd', '.agents/plugins/marketplace.json',
                         'plugins/arknights-pet/.codex-plugin/plugin.json',
                         'plugins/arknights-pet/hooks/hooks.json',
                         'plugins/arknights-pet/Watch-CodexReadState.ps1',
                         'plugins/arknights-pet/ArknightsPetHook.exe')) {
      Add-ZipFile $zip (Join-Path (Split-Path $Executable -Parent) $file) $file
    }
    Add-ZipFile $zip (Join-Path $root $license) 'SPINE-RUNTIMES-LICENSE.txt'
    Add-ZipFile $zip $Executable 'plugins/arknights-pet/ArknightsPet.exe'
    Add-ZipFile $zip (Join-Path $root $license) 'plugins/arknights-pet/SPINE-RUNTIMES-LICENSE.txt'
    foreach ($file in $runtimeFilesByPath.GetEnumerator()) {
      Add-ZipFile $zip $file.Value $file.Key
      Add-ZipFile $zip $file.Value "plugins/arknights-pet/$($file.Key)"
    }
  }
}

if ($WithEditor -or $EditorOnly) {
  $editorBuild = Join-Path $PSScriptRoot 'build/layout-editor'
  & (Join-Path $root 'tools/layout-editor/build.ps1') -OutputDirectory $editorBuild
  # Keep the build directory runnable. Package only declared files, never local layouts.
  $editorResources = [ordered]@{ 'SPINE-RUNTIMES-LICENSE.txt' = (Join-Path $root $license) }
  foreach ($file in @('tools/layout-editor/index.html', 'tools/layout-editor/editor.js',
                      'tools/layout-editor/host.js', 'tools/layout-editor/resolve-animations.js',
                      'public/vendor/spine-arknights.js')) {
    $editorResources["resources/app/$file"] = Join-Path $root $file
  }
  foreach ($file in $runtimeFilesByPath.GetEnumerator()) {
    $editorResources["resources/app/public/$($file.Key)"] = $file.Value
  }
  foreach ($file in $editorResources.GetEnumerator()) {
    $target = Join-Path $editorBuild $file.Key
    New-Item -ItemType Directory -Force -Path (Split-Path $target -Parent) | Out-Null
    Copy-Item -LiteralPath $file.Value -Destination $target -Force
  }
  Write-ReleaseZip "ArknightsPetLayoutEditor$suffix" {
    param($zip)
    $hostFiles = @('ArknightsPetLayoutEditor.exe', 'WebView2Loader.dll',
                   'WebView2-LICENSE.txt', 'WebView2-NOTICE.txt')
    foreach ($file in $hostFiles + $editorResources.Keys) {
      Add-ZipFile $zip (Join-Path $editorBuild $file) $file
    }
  }
}
