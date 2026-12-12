param(
    [string]$Serial = "",
    [string]$Model = ""
)

$ErrorActionPreference = "Stop"
$adb = Join-Path $PSScriptRoot "..\out\android-tools\sdk\platform-tools\adb.exe"
if (-not (Test-Path $adb)) { $adb = "adb" }
$adbArgs = @()
if ($Serial) { $adbArgs += @("-s", $Serial) }

$dst = "/data/local/tmp/ollama-arm64"
Write-Host "Starting on-device Ollama (127.0.0.1:11434)..."
& $adb @adbArgs shell "pkill -f '$dst/bin/ollama' 2>/dev/null || true"
& $adb @adbArgs shell "nohup env HOME=$dst TMPDIR=$dst/tmp OLLAMA_MODELS=$dst/models OLLAMA_HOST=127.0.0.1:11434 LD_LIBRARY_PATH=$dst/lib:$dst/lib/ollama $dst/bin/ollama serve > $dst/server.log 2>&1 < /dev/null &"
Start-Sleep -Seconds 2
& $adb @adbArgs shell "env HOME=$dst OLLAMA_MODELS=$dst/models OLLAMA_HOST=127.0.0.1:11434 LD_LIBRARY_PATH=$dst/lib:$dst/lib/ollama $dst/bin/ollama list"

if ($Model) {
    Write-Host "Pulling $Model on phone..."
    & $adb @adbArgs shell "env HOME=$dst OLLAMA_MODELS=$dst/models OLLAMA_HOST=127.0.0.1:11434 LD_LIBRARY_PATH=$dst/lib:$dst/lib/ollama $dst/bin/ollama pull $Model"
}
