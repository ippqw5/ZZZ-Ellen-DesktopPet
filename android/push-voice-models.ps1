param(
    [Parameter(Mandatory = $true)]
    [string]$ModelDir,
    [string]$Adb = "adb"
)

$ErrorActionPreference = "Stop"
$pkg = "io.github.zzzellen.desktop.pet"

if (!(Test-Path (Join-Path $ModelDir "stt\model.int8.onnx"))) {
    throw "Missing stt\model.int8.onnx under $ModelDir"
}
if (!(Test-Path (Join-Path $ModelDir "tts\decoder.int8.onnx"))) {
    throw "Missing tts\decoder.int8.onnx under $ModelDir"
}

$englishLexicon = Join-Path $ModelDir "tts\lexicon-en-us.txt"
$downloadedLexicon = $null
try {
    if (!(Test-Path -LiteralPath $englishLexicon -PathType Leaf)) {
        $downloadedLexicon = (New-TemporaryFile).FullName
        Invoke-WebRequest -UseBasicParsing `
            -Uri 'https://github.com/k2-fsa/sherpa-onnx/releases/download/tts-models/lexicon-en-us.txt' `
            -OutFile $downloadedLexicon
    }

    Write-Host "Staging offline voice models from $ModelDir to $pkg..."
    & $Adb shell "rm -rf /data/local/tmp/ellen_vm_stage && mkdir -p /data/local/tmp/ellen_vm_stage/stt /data/local/tmp/ellen_vm_stage/tts"
    if ($LASTEXITCODE -ne 0) { throw "Could not create the voice model staging directory." }
    & $Adb push (Join-Path $ModelDir "stt\.") /data/local/tmp/ellen_vm_stage/stt/
    if ($LASTEXITCODE -ne 0) { throw "Could not stage the STT models." }
    & $Adb push (Join-Path $ModelDir "tts\.") /data/local/tmp/ellen_vm_stage/tts/
    if ($LASTEXITCODE -ne 0) { throw "Could not stage the TTS models." }
    if ($downloadedLexicon) {
        & $Adb push $downloadedLexicon /data/local/tmp/ellen_vm_stage/tts/lexicon-en-us.txt
        if ($LASTEXITCODE -ne 0) { throw "Could not stage the English TTS lexicon." }
    }
} finally {
    if ($downloadedLexicon) {
        Remove-Item -LiteralPath $downloadedLexicon
    }
}
& $Adb shell "chmod -R a+rX /data/local/tmp/ellen_vm_stage"
& $Adb shell "run-as $pkg mkdir -p files && run-as $pkg rm -rf files/voice-models && run-as $pkg cp -r /data/local/tmp/ellen_vm_stage files/voice-models && rm -rf /data/local/tmp/ellen_vm_stage"
& $Adb shell "pm grant $pkg android.permission.RECORD_AUDIO 2>/dev/null || true"
Write-Host "Done! Offline voice models installed into $pkg/files/voice-models."
