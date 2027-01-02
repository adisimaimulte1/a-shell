param([string]$Color='default',[ValidateSet('Apply','Restore','Check','Notify')][string]$Action='Apply')
$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot 'Appearance.Helpers.ps1')
. (Join-Path $PSScriptRoot 'Color.Support.ps1')
if($Action -eq 'Notify'){Send-AShellMaterialPreferenceChange;return}
. (Join-Path $PSScriptRoot 'Features.Support.ps1')
$root=Split-Path $PSScriptRoot
$snapshot=Join-Path $root 'state\accent-before.clixml'
$sid=[Security.Principal.WindowsIdentity]::GetCurrent().User.Value
if($Action -eq 'Check'){Get-AShellColorValues;return}
if($Action -eq 'Apply'){
 if($Color -eq 'list'){Show-AShellColorPresets;return}
 $selection=Resolve-AShellColor $Color
 $Color=$selection.Stored
 $saved=Get-AShellDesiredAccent $root
 $active=Read-RegistryValue 'HKCU:\Software\A-Shell' 'AccentColor'
 if($saved -eq $Color -and $active.Exists -and [string]$active.Value -eq $selection.Hex) {
  Write-Output ('[SKIP] Color is already '+$selection.Name+'. Nothing changed.')
  return
 }
}
. (Join-Path $PSScriptRoot 'State.Helpers.ps1')
Enter-AShellOperation
$previous=@()
$restorePreference=$false
try {
 $previous=Get-AShellColorValues
 if($Action -eq 'Apply') {
  if(!(Test-Path $snapshot)) {
   New-Item -ItemType Directory (Split-Path $snapshot) -Force | Out-Null
   @{Sid=$sid;Values=$previous} | Export-Clixml $snapshot
  }
  if((Import-Clixml $snapshot).Sid -ne $sid){throw 'Accent backup belongs to another account.'}
  $confirmation=if($selection.Rain -eq 'rainbow'){'[OK] Color: rainbow. Windows highlight is white; rain is rainbow.'}
  elseif($selection.Rain -eq 'purple-orange'){'[OK] Color: purple-and-orange. Windows accent is purple; rain includes a centered orange heart.'}
  else {'[OK] Color: '+$selection.Name+' (#'+$selection.Hex+'). Windows accent + rain synchronized.'}
  # Finish disk I/O before the renderer changes. Roll the preference back
  # if the registry update or renderer acknowledgement fails.
  $desiredPath=Join-Path $root 'state\desired-accent.txt'
  $hadPreference=[IO.File]::Exists($desiredPath)
  if($hadPreference){$previousPreference=[IO.File]::ReadAllBytes($desiredPath)}
  $restorePreference=$true
  Set-AShellDesiredAccent $root $Color
  Set-AShellAccent $selection.Hex $selection.Rain -DeferBroadcast
  $restorePreference=$false
  Write-Output $confirmation
 } elseif(Test-Path $snapshot) {
  $saved=Import-Clixml $snapshot
  if($saved.Sid -ne $sid){throw 'Accent backup belongs to another account.'}
  foreach($value in $saved.Values){Write-RegistryValue $value}
  Send-AShellColorChange
  Write-Output '[OK] Previous Windows accent and Matrix color restored.'
 }
} catch {
 if($restorePreference){
  if($hadPreference){[IO.File]::WriteAllBytes($desiredPath,$previousPreference)}
  else{[IO.File]::Delete($desiredPath)}
 }
 foreach($value in $previous){Write-RegistryValue $value}
 $restoreMode='solid'
 if($restorePreference -and $hadPreference){
  $oldName=[Text.Encoding]::ASCII.GetString($previousPreference).Trim()
  if($oldName -eq 'RAINBOW'){$restoreMode='rainbow'}
  if($oldName -eq 'PURPLE_ORANGE'){$restoreMode='purple-orange'}
 }
 try {Send-AShellColorChange $restoreMode} catch {}
 throw
} finally {Exit-AShellOperation}
