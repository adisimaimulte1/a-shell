param([string]$Output)
$ErrorActionPreference='Stop'
$projectRoot=Split-Path $PSScriptRoot
$version=(Get-Content -LiteralPath (Join-Path $projectRoot 'VERSION') -Raw).Trim()
if($version -notmatch '^\d+\.\d+\.\d+$'){throw 'VERSION must contain a semantic product version such as 1.9.7.'}
$buildId=(Get-Content -LiteralPath (Join-Path $projectRoot 'assets\build-id.txt') -Raw).Trim()
if([string]::IsNullOrWhiteSpace($buildId)){throw 'Missing build ID in assets\build-id.txt.'}
# Do not spend time compiling native helpers or produce an installer payload that
# Windows PowerShell 5.1 cannot parse. This is the same parser used by Setup.
$scriptFiles=@(Get-ChildItem -LiteralPath (Join-Path $projectRoot 'scripts') -Filter '*.ps1' -File)
$syntaxProblems=New-Object System.Collections.Generic.List[string]
foreach($scriptFile in $scriptFiles) {
 $tokens=$null
 $parseErrors=$null
 [void][Management.Automation.Language.Parser]::ParseFile($scriptFile.FullName,[ref]$tokens,[ref]$parseErrors)
 foreach($parseError in @($parseErrors)) {
  $syntaxProblems.Add(("{0}:{1}:{2}: {3}" -f $scriptFile.Name,$parseError.Extent.StartLineNumber,$parseError.Extent.StartColumnNumber,$parseError.Message))
 }
}
if($syntaxProblems.Count -gt 0){throw ("PowerShell syntax check failed before packaging:`n - "+($syntaxProblems -join "`n - "))}
Write-Output ('[OK] PowerShell syntax preflight passed for '+$scriptFiles.Count+' scripts.')
& (Join-Path $PSScriptRoot 'Build.ps1')
if(!$Output){$Output=Join-Path (Split-Path $projectRoot) 'A-Shell.zip'}
$outPath=[IO.Path]::GetFullPath($Output)
if($outPath.StartsWith($projectRoot.TrimEnd('\')+'\',[StringComparison]::OrdinalIgnoreCase)){throw 'Write the release ZIP outside the project folder.'}
# Only distribute indexed project files. A stray file must never become part
# of the installer just because a developer left it in the working directory.
if(!(Test-Path -LiteralPath (Join-Path $projectRoot '.git'))){throw 'Build from a Git checkout.'}
$tracked=@(& git -C $projectRoot -c core.quotepath=false ls-files --cached)
if($LASTEXITCODE -or $tracked -notcontains 'src/Installer.cs'){throw 'Cannot determine tracked package inputs.'}
$files=@(foreach($relative in $tracked){
 if($relative -in @('assets/package-manifest.json','assets/TODO','assets/windhawk/windows-11-taskbar-styler_1.9_764291.dll')){continue}
 if($relative -match '^(state|backup|\.git|\.codex|outputs)/|\.(log|zip)$'){continue}
 $item=Get-Item -LiteralPath (Join-Path $projectRoot $relative) -Force
 if($item.PSIsContainer){throw "Unexpected directory in package: $relative"}
 for($node=$item;$node.FullName -ne $projectRoot;){
  if(!$node -or ($node.Attributes -band [IO.FileAttributes]::ReparsePoint)){throw "Unsafe package path: $relative"}
  if($node -is [IO.DirectoryInfo]){$node=$node.Parent}else{$node=$node.Directory}
 }
 $item
})
$entries=@(foreach($file in $files){@{path=$file.FullName.Substring($projectRoot.Length+1).Replace('\','/');sha256=(Get-FileHash -LiteralPath $file.FullName).Hash}})
$manifestJson=(@{version=$version;files=$entries} | ConvertTo-Json -Depth 5).Replace("`r`n","`n")+"`n"
[IO.File]::WriteAllText((Join-Path $projectRoot 'assets\package-manifest.json'),$manifestJson,[Text.UTF8Encoding]::new($false))
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zipStream=[IO.File]::Open($outPath,[IO.FileMode]::Create)
$archive=New-Object IO.Compression.ZipArchive($zipStream,[IO.Compression.ZipArchiveMode]::Create)
try {
 foreach($file in @($files)+@(Get-Item (Join-Path $projectRoot 'assets\package-manifest.json'))) {
  $relative=$file.FullName.Substring($projectRoot.Length+1).Replace('\','/')
  [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive,$file.FullName,('A-Shell/'+$relative),[IO.Compression.CompressionLevel]::Optimal)
 }
} finally {$archive.Dispose();$zipStream.Dispose()}
Write-Output "Created $outPath with $($files.Count+1) files. Personal state and logs excluded."
