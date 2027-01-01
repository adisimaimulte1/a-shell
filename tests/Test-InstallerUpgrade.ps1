# Run in a disposable Windows VM as administrator. Upgrade runs task migration.
#Requires -RunAsAdministrator
param(
 [Parameter(Mandatory)][string]$Installer,
 [Parameter(Mandatory)][string]$PreviousInstaller
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot
$version=(Get-Content "$root\VERSION" -Raw).Trim()
$work=Join-Path $env:TEMP ("A-Shell test "+[guid]::NewGuid().ToString('N'))
$target=Join-Path $work 'previous install'
$fresh=Join-Path $work 'new install'
New-Item -ItemType Directory -Path $work | Out-Null
try {
 & $Installer --verify-only
 if($LASTEXITCODE){throw 'Installer verification failed.'}
 & $Installer --extract-only $fresh
 if($LASTEXITCODE){throw 'Fresh extraction failed.'}
 & $PreviousInstaller --extract-only $target
 if($LASTEXITCODE){throw 'Previous installer extraction failed.'}
 $saved=@('state\test.txt','backup\test.txt','assets\icons\custom-test.ico')
 foreach($path in $saved){
  $file=Join-Path $target $path
  New-Item -ItemType Directory -Force -Path (Split-Path $file) | Out-Null
  Set-Content -LiteralPath $file -Value 'keep me'
 }
 $sid=[Security.Principal.WindowsIdentity]::GetCurrent().User.Value
 @('Y','') | & $Installer --ashell-console-hosted --ashell-elevated $target $sid
 if($LASTEXITCODE){throw 'Upgrade failed.'}
 foreach($path in $saved){
  if((Get-Content -LiteralPath (Join-Path $target $path) -Raw).Trim() -ne 'keep me'){throw "Lost $path"}
 }
 foreach($dir in @($fresh,$target)){
  if((Get-Content "$dir\VERSION" -Raw).Trim() -ne $version){throw "Wrong version in $dir"}
  $manifest=Get-Content "$dir\assets\package-manifest.json" -Raw | ConvertFrom-Json
  foreach($entry in $manifest.files){
   if((Get-FileHash -LiteralPath (Join-Path $dir $entry.path)).Hash -ne $entry.sha256){throw "Incorrect file in $dir - $($entry.path)"}
  }
 }
 Write-Output "[OK] Verified extraction, upgrade and saved files for $version."
} finally {
 Remove-Item -LiteralPath $work -Recurse -Force
}
