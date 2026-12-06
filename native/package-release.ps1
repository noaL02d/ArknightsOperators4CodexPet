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

$operator = 'assets/operators/char_1015_aglna2'
$operatorSource = Join-Path $root "public/$operator"
$manifest = Get-Content -LiteralPath (Join-Path $operatorSource 'pet.json') -Raw -Encoding UTF8 | ConvertFrom-Json
$license = 'public/vendor/SPINE-RUNTIMES-LICENSE.txt'
$runtimeFilesByPath = [ordered]@{}
$runtimeFiles = @('pet.json', $manifest.avatar)
foreach ($model in @($manifest.models.base, $manifest.models.battle)) {
  $runtimeFiles += @($model.skel, $model.atlas, $model.texture)
}
foreach ($file in $runtimeFiles) {
  if (-not $file) { throw 'Missing runtime asset path in pet.json.' }
  $runtimeFilesByPath["$operator/$file"] = Join-Path $operatorSource $file
}

New-Item -ItemType Directory -Force -Path $release | Out-Null
Write-ReleaseZip "ArknightsPet$suffix" {
  param($zip)
  Add-ZipFile $zip $Executable 'ArknightsPet.exe'
  Add-ZipFile $zip (Join-Path $root $license) 'SPINE-RUNTIMES-LICENSE.txt'
  foreach ($file in $runtimeFilesByPath.GetEnumerator()) {
    Add-ZipFile $zip $file.Value $file.Key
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
      'tools/layout-editor/main.js', 'tools/layout-editor/editor.js', 'tools/layout-editor/index.html',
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
