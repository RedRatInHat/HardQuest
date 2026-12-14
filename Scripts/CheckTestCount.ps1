# Check both discovery and execution. A count alone cannot detect substitution.
# Exit 1 = contract failure, 2 = missing/stale/incomplete evidence.
param([string] $ReportDir = '', [string] $ProjectDir = '', [string] $RequiredFile = '',
      [string] $Prefix = '', [int] $Expected = -1)
$ErrorActionPreference = 'Stop'
if (!$ProjectDir) { $ProjectDir = Join-Path $PSScriptRoot '..' }
if (!$ReportDir) { $ReportDir = Join-Path $ProjectDir 'Saved\Automation\Headless' }
if (!$RequiredFile) { $RequiredFile = Join-Path $ProjectDir 'Scripts\RequiredTests.txt' }
function Read-Inventory([string]$File) {
    Get-Content -LiteralPath $File -Encoding UTF8 | ForEach-Object { $_.Trim() } |
        Where-Object { $_ -and !$_.StartsWith('#') -and $_.StartsWith($Prefix, [StringComparison]::Ordinal) }
}
try {
    $index = Get-Item -LiteralPath (Join-Path $ReportDir 'index.json')
    $inventory = Get-Item -LiteralPath (Join-Path $ReportDir 'registered.txt')
    if ($index.LastWriteTimeUtc -lt $inventory.LastWriteTimeUtc) { throw 'Report predates discovery' }
    $required = @(Read-Inventory $RequiredFile)
    $registered = @(Read-Inventory $inventory.FullName)
    if (!$required.Count) { throw "No approved cases for '$Prefix'" }
    $report = Get-Content -LiteralPath $index.FullName -Raw -Encoding UTF8 | ConvertFrom-Json
    foreach ($field in 'succeeded','succeededWithWarnings','failed','notRun','inProcess','tests') {
        if ($null -eq $report.$field) { throw "Missing report field $field" }
    }
    if ($report.inProcess -or $report.tests.Count -ne ($report.succeeded + $report.succeededWithWarnings + $report.failed + $report.notRun)) {
        throw 'Incomplete report or inconsistent totals'
    }
    $ran = @($report.tests | ForEach-Object { $_.fullTestPath })
} catch { Write-Output "Automation evidence missing: $_"; exit 2 }

$issues = [Collections.Generic.List[string]]::new()
function Compare-Inventory([string]$Stage, [object[]]$Names) {
    $actual = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($name in $Names) {
        if (!$actual.Add($name)) { $issues.Add("$Stage duplicate $name") }
    }
    foreach ($name in $required) {
        if (!$actual.Remove($name)) { $issues.Add("$Stage missing $name") }
    }
    foreach ($name in $actual) { $issues.Add("$Stage unreviewed $name") }
}
Compare-Inventory 'Discovery' $registered
Compare-Inventory 'Execution' $ran
foreach ($test in $report.tests) {
    if ($test.state -ne 'Success') { $issues.Add("$($test.state) $($test.fullTestPath)") }
}
if ($Expected -ge 0 -and $Expected -ne $ran.Count) { $issues.Add("Expected $Expected cases") }
if ($report.failed -or $report.notRun) { $issues.Add("Failures or skipped tests in summary") }
Write-Output "Required $($required.Count), registered $($registered.Count), executed $($ran.Count), warnings $($report.succeededWithWarnings)"
if ($issues.Count) { $issues; exit 1 }
exit 0
