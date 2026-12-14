# Run the trusted version of this script on the candidate checkout.
param([string] $ProjectDir = (Join-Path $PSScriptRoot '..'),
      [string] $RequiredFile = (Join-Path $ProjectDir 'Scripts/RequiredTests.txt'))
$ErrorActionPreference = 'Stop'
$original = 'b3b994de44b411615db7b80e5d834d61bf4eff83'
$accepted = '06dcc605d1abddc8b708fb172bd04d23526f0af6'
$source = git -C $ProjectDir grep -h -E 'IMPLEMENT_.*AUTOMATION_TEST|Simple(Core|Quest|UI)\.' $original -- '*/Private/Tests/*.cpp'
if ($LASTEXITCODE) { throw 'Cannot read upstream source from Git. Fetch both pinned revisions.' }
$names = [regex]::Matches(($source -join [Environment]::NewLine),'IMPLEMENT_\w+AUTOMATION_TEST\(\w+,\s*"([^"]+)"')
$prior = @(git -C $ProjectDir show "$($accepted):Scripts/RequiredTests.txt")
if ($LASTEXITCODE -or $names.Count -ne 138 -or $prior.Count -ne 449) { throw 'Incomplete acceptance baseline' }
$now = Get-Content -LiteralPath $RequiredFile -Encoding UTF8
foreach ($match in $names) {
    $name = $match.Groups[1].Value
    if ($prior -cnotcontains $name) { throw "Missing original upstream check $name" }
}
foreach ($name in $prior) {
    if ($now -cnotcontains $name) { throw "Missing accepted check $name" }
}
Write-Output "Accepted names preserved (138 original, 449 accepted, $($now.Count) now). Compare test bodies and fixtures separately."
