# Writes the plugin's default ViceHA.ini (kTemplate in src\viceha.cpp, the one source of it) to a file.
# Used by package.bat for the manual-install zip.
param([Parameter(Mandatory)][string]$Cpp, [Parameter(Mandatory)][string]$Out)
$lines = Get-Content -LiteralPath $Cpp -Encoding UTF8
$start = ($lines | Select-String -SimpleMatch 'const char* kTemplate =' | Select-Object -First 1).LineNumber
if (-not $start) { throw "kTemplate not found in $Cpp" }
$text = New-Object System.Text.StringBuilder
for ($i = $start; $i -lt $lines.Count; $i++) {
    $l = $lines[$i].Trim()
    if ($l -match '^"(.*)"\s*;?$') {
        [void]$text.Append(($Matches[1] -replace '\\r', "`r" -replace '\\n', "`n" -replace '\\"', '"' -replace '\\\\', '\'))
    }
    if ($l.EndsWith(';')) { break }
}
[System.IO.File]::WriteAllText($Out, $text.ToString(), (New-Object System.Text.UTF8Encoding $false))
