param([string]$Exe = (Join-Path $PSScriptRoot '..\native\build\ArknightsPet.exe'),
      [switch]$Stress)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$fixture = Join-Path $root ('native\build\fixtures-' + [guid]::NewGuid().ToString('N'))
$source = Join-Path $root 'public\assets\operators\char_1015_aglna2'
$assets = Join-Path $fixture 'assets'
$packages = Join-Path $assets 'operators'
$previous = $env:APPDATA
$env:APPDATA = $fixture
function Invoke-PetCheck {
  # A downstream pipeline also waits for the GUI-subsystem release executable.
  $log = & $Exe @args | Out-String -Stream
  if ($LASTEXITCODE) { throw "Failed ($LASTEXITCODE) $args" }
  return $log
}
try {
  New-Item -ItemType Directory -Path $packages -Force | Out-Null
  Copy-Item -LiteralPath $source -Destination (Join-Path $packages 'char_1015_aglna2') -Recurse
  foreach ($model in @('build','front')) {
    $id = "test_$model"
    $dir = Join-Path $packages "$id\spine"
    New-Item -ItemType Directory -Path $dir -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $source "spine\$model") -Destination $dir -Recurse
    & node (Join-Path $PSScriptRoot 'operator-template.mjs') --assets $assets --id $id --exe $Exe
    if ($LASTEXITCODE) {throw 'Manifest generation failed'}
    $result = Invoke-PetCheck --assets $assets --operator $id --selftest
    if ($result -notcontains 'behavior: PASS') { throw "State test failed for $id" }
    if ($model -eq 'build' -and ($result -match '^state skill')) {throw 'Battle state on base-only model'}
    if ($model -eq 'front' -and ($result -match '^state stand')) {throw 'Base state on battle-only model'}
  }
  $null = Invoke-PetCheck --selftest-questions
  & node (Join-Path $PSScriptRoot 'test-watcher.mjs') $Exe
  if ($LASTEXITCODE) {throw 'Session watcher test failed'}
  foreach ($state in @('stand','sit','lie','default','skill1','skill2','skill3')) {
    $form = if ($state -in @('stand','sit','lie')) {'base'} else {'battle'}
    $png = Join-Path $fixture "$state.png"
    $log = Invoke-PetCheck --snapshot $png --form $form --base $state --battle $state --dot --scale 1 --frames 300 --trace-placement
    $anchors = @($log -match '^anchor ' | Select-Object -Unique)
    $offsets = @($log -match '^offset ' | Select-Object -Unique)
    if ($anchors.Count -ne 1 -or $anchors[0] -ne 'anchor 190.500 242.000') {throw "Origin changed in $state"}
    if ($offsets.Count -ne 1) {throw "Offset changed within $state"}
    if ($state -eq 'default') { $combatOffset = $offsets[0] }
    if ($form -eq 'battle' -and $offsets[0] -ne $combatOffset) {throw "Inconsistent battle origin for $state"}
    if ($form -eq 'base' -or $state -eq 'default') {
      $hips = @($log -match '^hip ')
      if ($hips.Count -ne 300) {throw "Missing hip samples in $state"}
      $x = $hips | ForEach-Object { [double]($_ -split ' ')[1] } | Measure-Object -Average
      $y = $hips | ForEach-Object { [double]($_ -split ' ')[2] } | Measure-Object -Average -Minimum -Maximum
      if ([math]::Abs($x.Average - 190.5) -gt 1 -or [math]::Abs($y.Average - 242) -gt 1) {throw "Mean hip drift in $state"}
      if ($state -in @('stand','lie') -and $y.Maximum - $y.Minimum -lt 4) {throw "Motion suppressed in $state"}
      Write-Host ('{0} hip mean ({1:F2}, {2:F2}), range Y {3:F2}..{4:F2}' -f $state,$x.Average,$y.Average,$y.Minimum,$y.Maximum)
    }
    if ((Get-Item -LiteralPath $png).Length -lt 4000) {throw "Empty snapshot for $state"}
  }
  $takeoff = Invoke-PetCheck --snapshot (Join-Path $fixture 'takeoff.png') --form battle --battle skill2 --action skill2TakeoffEnd --frames 30 --trace-placement
  if (@($takeoff -match '^offset ' | Where-Object { $_ -ne $combatOffset }).Count) {throw 'Takeoff origin changed'}
  $travel = $takeoff -match '^hip ' | ForEach-Object { [double]($_ -split ' ')[2] } | Measure-Object -Maximum -Minimum
  if ($travel.Maximum - $travel.Minimum -lt 50) {throw 'Takeoff travel suppressed'}
  $interaction = Invoke-PetCheck --snapshot (Join-Path $fixture 'sit-interact.png') --form base --base sit --action click --frames 180 --trace-placement --scale 1
  $ys = $interaction -match '^hip ' | ForEach-Object { [double]($_ -split ' ')[2] } | Measure-Object -Minimum -Maximum
  if ($ys.Count -ne 180 -or $ys.Minimum -lt 235 -or $ys.Maximum -gt 249) {throw 'Jump during sit / interact'}
  foreach ($kind in @('list','question','plan')) {
    $null = Invoke-PetCheck --snapshot (Join-Path $fixture "$kind.png") --card $kind
  }
  foreach ($action in @('click','drag','toggle')) {
    $null = Invoke-PetCheck --snapshot (Join-Path $fixture "$action.png") --form battle --battle skill2 --left --action $action --frames 6 --dot
  }
  if ($Stress) {
    $log = @(Invoke-PetCheck --assets $assets --stress-load 100)
    if ($log -notcontains 'loads=100 remaining textures=0') {throw 'Texture count mismatch'}
    Write-Host $log[-1]
  }
  $file = Join-Path $packages 'test_build\pet.json'
  [IO.File]::WriteAllText($file,'{"version":2,"spineVersion":"4.2","models":{}}')
  $invalid = Start-Process -FilePath $Exe -ArgumentList @('--assets', ('"' + $assets + '"'), '--validate-operator', 'test_build') -WindowStyle Hidden -Wait -PassThru -RedirectStandardError (Join-Path $fixture 'invalid.log')
  if (!$invalid.ExitCode) {throw 'Invalid manifest accepted'}
  Write-Host "PASS. Fixtures and snapshots in $fixture"
} finally {
  $env:APPDATA = $previous
}
