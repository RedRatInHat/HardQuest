# CI.Inventory / CI.Coverage / CI.Report. Black box fixtures use the public exit codes.
$ErrorActionPreference = 'Stop'
$dir = Join-Path ([IO.Path]::GetTempPath()) ('QuestGate-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    $names = @('SimpleCore.B', 'SimpleQuest.C.One', 'SimpleQuest.C.Two')
    $names | Set-Content (Join-Path $dir 'required.txt')
    function Confirm-Run([string]$Label, [int]$Code, [string[]]$Registered, [string[]]$Ran, [string]$Status = 'Success') {
        $Registered | Set-Content (Join-Path $dir 'registered.txt')
        $tests = @($Ran | ForEach-Object { @{ fullTestPath = $_; state = 'Success'; warnings = 0 } })
        $tests[0].state = $Status
        if ($Status -eq 'Warn') { $tests[0].state = 'Success'; $tests[0].warnings = 1 }
        $report = @{ tests=$tests; succeeded=$tests.Count-[int]($Status -ne 'Success'); failed=[int]($Status -eq 'Fail')
                     succeededWithWarnings=[int]($Status -eq 'Warn'); notRun=[int]($Status -eq 'NotRun'); inProcess=0 }
        $file = Join-Path $dir 'index.json'
        $report | ConvertTo-Json -Depth 5 | Set-Content $file
        if ($Label -eq 'Interrupted') { '{' | Set-Content $file }
        if ($Label -eq 'Old') { (Get-Item $file).LastWriteTimeUtc = [DateTime]::UtcNow.AddHours(-2) }
        & (Join-Path $PSHOME 'powershell.exe') -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'CheckTestCount.ps1') -ReportDir $dir -RequiredFile (Join-Path $dir 'required.txt') *> $null
        if ($LASTEXITCODE -ne $Code) { throw "$Label expected exit $Code, got $LASTEXITCODE" }
    }
    Confirm-Run Complete 0 $names $names
    Confirm-Run Warning 0 $names $names Warn
    Confirm-Run MissingModule 1 $names[1..2] $names[1..2]
    Confirm-Run MissingVariant 1 $names[0..1] $names[0..1]
    Confirm-Run Renamed 1 $names @($names[0], $names[1], 'SimpleQuest.C.Other')
    Confirm-Run Duplicate 1 $names @($names[0], $names[1], $names[1])
    Confirm-Run Failed 1 $names $names Fail
    Confirm-Run Skipped 1 $names $names NotRun
    Confirm-Run Old 2 $names $names
    Confirm-Run Interrupted 2 $names $names
    Confirm-Run CleanRetry 0 $names $names
    Write-Output 'Automation inventory checks passed.'
}
finally {
    Remove-Item -LiteralPath (Join-Path $dir 'required.txt'), (Join-Path $dir 'registered.txt'), (Join-Path $dir 'index.json') -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $dir -ErrorAction SilentlyContinue
}
