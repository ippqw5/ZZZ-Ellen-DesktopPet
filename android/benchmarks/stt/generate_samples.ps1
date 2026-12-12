param(
    [Parameter(Mandatory = $true)]
    [string]$OutputDir,
    [string]$ChineseVoice = 'Microsoft Huihui Desktop',
    [string]$EnglishVoice = 'Microsoft David Desktop'
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Speech
$cases = Get-Content -Raw -Encoding UTF8 (Join-Path $PSScriptRoot 'cases.json') | ConvertFrom-Json
$output = (New-Item -ItemType Directory -Force -Path $OutputDir).FullName
$format = [System.Speech.AudioFormat.SpeechAudioFormatInfo]::new(
    16000, [System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, [System.Speech.AudioFormat.AudioChannel]::Mono)
$speech = [System.Speech.Synthesis.SpeechSynthesizer]::new()

try {
    $speech.SelectVoice($EnglishVoice)
    $speech.SelectVoice($ChineseVoice)
    $englishName = [System.Security.SecurityElement]::Escape($EnglishVoice)
    foreach ($case in $cases) {
        $line = $case.text -creplace '\bDLC\b', 'D L C' -creplace '\bAPI\b', 'A P I' -creplace '\bOpenAI\b', 'Open A I'
        $body = [System.Security.SecurityElement]::Escape($line)
        if ($line -match '\p{IsCJKUnifiedIdeographs}') {
            $speech.SelectVoice($ChineseVoice)
            $body = [regex]::Replace($body, "[A-Za-z]+(?:[ ]+[A-Za-z]+)*", {
                param($match)
                '<voice name="' + $englishName + '" xml:lang="en-US">' + $match.Value + '</voice>'
            })
            $language = 'zh-CN'
        } else {
            $speech.SelectVoice($EnglishVoice)
            $language = 'en-US'
        }
        $ssml = '<speak version="1.0" xmlns="http://www.w3.org/2001/10/synthesis" xml:lang="' +
            $language + '">' + $body + '</speak>'
        $speech.SetOutputToWaveFile((Join-Path $output $case.file), $format)
        $speech.SpeakSsml($ssml)
    }
} finally {
    $speech.Dispose()
}

Write-Host "Generated $($cases.Count) WAV files in $output ($ChineseVoice / $EnglishVoice)."
