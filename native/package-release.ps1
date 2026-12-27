param(
  [Parameter(Mandatory)]
  [string]$Executable,
  [string]$Version,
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

function Get-ElectronZip {
  $electronVersion = '45.6.1'
  $sha256 = 'e7677a96d51a3c6f4eb6b3d9fc68600f50720e31b9d9ce2f5afab1bbe091348d'
  $name = "electron-v$electronVersion-win32-x64.zip"
  $cache = Join-Path (Split-Path $Executable -Parent) $name
  if ((Test-Path -LiteralPath $cache) -and (Get-FileHash -LiteralPath $cache).Hash -eq $sha256) {
    return $cache
  }

  $temporary = "$cache.$PID.download"
  try {
    Write-Host "downloading $name"
    $url = "https://github.com/electron/electron/releases/download/v$electronVersion/$name"
    Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $temporary
    if ((Get-FileHash -LiteralPath $temporary).Hash -ne $sha256) {
      throw "Invalid SHA-256 for $name."
    }
    Move-Item -LiteralPath $temporary -Destination $cache -Force
  } finally {
    if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary -Force }
  }
  return $cache
}

function Add-EditorRuntime($Zip, $ElectronPath) {
  $electron = [IO.Compression.ZipFile]::OpenRead($ElectronPath)
  try {
    foreach ($entry in $electron.Entries) {
      $path = $entry.FullName
      if (-not $entry.Name -or $path -in @('version', 'resources/default_app.asar')) { continue }
      if ($path.StartsWith('locales/') -and $entry.Name -notin @('en-US.pak', 'zh-CN.pak')) { continue }
      if ($path -eq 'electron.exe') { $path = 'ArknightsPetLayoutEditor.exe' }

      $output = $Zip.CreateEntry($path, [IO.Compression.CompressionLevel]::Optimal).Open()
      try {
        $inputStream = $entry.Open()
        try { $inputStream.CopyTo($output) } finally { $inputStream.Dispose() }
      } finally {
        $output.Dispose()
      }
    }
  } finally {
    $electron.Dispose()
  }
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

if ($WithEditor) {
  $electronPath = Get-ElectronZip
  Write-ReleaseZip "ArknightsPetLayoutEditor$suffix" {
    param($zip)
    Add-EditorRuntime $zip $electronPath
    Add-ZipFile $zip (Join-Path $root $license) 'SPINE-RUNTIMES-LICENSE.txt'

    $writer = [IO.StreamWriter]::new($zip.CreateEntry('resources/app/package.json').Open())
    try {
      $writer.Write((@{
        name = 'arknights-pet-layout-editor'
        main = 'tools/layout-editor/main.js'
      } | ConvertTo-Json -Compress))
    } finally {
      $writer.Dispose()
    }
    $editorFiles = @(
      'tools/operators.cjs', 'tools/layout-editor/main.js', 'tools/layout-editor/editor.js', 'tools/layout-editor/index.html',
      'public/vendor/spine-arknights.js'
    )
    foreach ($file in $editorFiles) {
      Add-ZipFile $zip (Join-Path $root $file) "resources/app/$file"
    }
    foreach ($file in $runtimeFilesByPath.GetEnumerator()) {
      Add-ZipFile $zip $file.Value "resources/app/public/$($file.Key)"
    }
  }
}
