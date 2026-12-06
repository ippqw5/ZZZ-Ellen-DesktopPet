<#
.SYNOPSIS
    ZZZ-Ellen-DesktopPet Python 环境一键配置与升档脚本（支持 Windows PowerShell 5.1 / PowerShell 7）。
.DESCRIPTION
    按功能档位在隔离虚拟环境（.venv）中安装/升级 Python 依赖，并自动写入便携配置目录
    config/ellen/chat/{config,stt,tts}.json（仅合并更新字段，保留已有配置、记忆与会话）。
    支持随时从低档位平滑升级至高档位，也支持纯 3D 模式跳过安装。

    档位说明：
      1 / agent       - 基础档：Python 3.10+ 虚拟环境（0 pip 依赖），支持 AI 文字对话、MCP、Windows OneCore 语音
      2 / stt-cpu     - 语音 CPU 档：在档位 1 基础上安装 faster-whisper（CPU int8 本地麦克风转写）
      3 / stt-cuda    - 语音 GPU 档：在档位 2 基础上安装 CUDA 12 运行库（nvidia-cublas/cudnn，免装 CUDA Toolkit）
      4 / gpt-sovits  - 完整音色档：在语音档基础上接入艾莲 GPT-SoVITS 情绪朗读（API 或本地环境）

.EXAMPLE
    .\setup-python.ps1
    .\setup-python.ps1 -Status
    .\setup-python.ps1 -Tier agent
    .\setup-python.ps1 -Tier stt-cpu -Mirror tuna
    .\setup-python.ps1 -Tier stt-cuda -Mirror tuna
    .\setup-python.ps1 -Tier gpt-sovits -GptSovitsUrl http://127.0.0.1:9880/tts
#>
[CmdletBinding()]
param(
    [ValidateSet('', '1', '2', '3', '4', 'agent', 'stt-cpu', 'stt-cuda', 'gpt-sovits')]
    [string]$Tier = '',

    [ValidateSet('official', 'tuna', 'aliyun')]
    [string]$Mirror = 'official',

    [string]$Python = '',
    [string]$VenvDir = '',
    [string]$DataDir = '',

    [string]$GptSovitsUrl = '',
    [string]$GptSovitsRoot = '',
    [string]$GptSovitsConfig = '',
    [string]$EmotionRefsPath = '',
    [string]$TtsPython = '',

    [switch]$Status,
    [switch]$AutoInstallPython,
    [switch]$NonInteractive
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

try {
    [Console]::InputEncoding = [System.Text.UTF8Encoding]::new($false)
    [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
    $OutputEncoding = [System.Text.UTF8Encoding]::new($false)
} catch {}

# ---------------------------------------------------------------------------
# Path resolution (works in both unpacked Release folder and Git repo tools/)
# ---------------------------------------------------------------------------
$ScriptDir = $PSScriptRoot
$IsPortableLayout = (Test-Path (Join-Path $ScriptDir 'zzz-ellen-desktop-pet.exe')) -or
                    (Test-Path (Join-Path $ScriptDir 'agent_bridge.py'))

if ($IsPortableLayout) {
    $AppRoot = $ScriptDir
    $ToolsDir = Join-Path $AppRoot 'tools'
    $BridgeDir = $AppRoot
    $DefaultDataDir = Join-Path $AppRoot 'config\ellen'
    $DefaultVenvDir = Join-Path $AppRoot '.venv'
} else {
    $RepoRoot = Split-Path -Parent $ScriptDir
    $AppRoot = $RepoRoot
    $ToolsDir = $ScriptDir
    $BridgeDir = $ScriptDir
    $ReleaseDir = Join-Path $RepoRoot 'build\Release'
    if (Test-Path $ReleaseDir) {
        $DefaultDataDir = Join-Path $ReleaseDir 'config\ellen'
    } else {
        $DefaultDataDir = Join-Path $RepoRoot 'config\ellen'
    }
    $DefaultVenvDir = Join-Path $RepoRoot '.venv'
}

if (-not $VenvDir) { $VenvDir = $DefaultVenvDir }
if (-not $DataDir) { $DataDir = $DefaultDataDir }

$VenvDir = [System.IO.Path]::GetFullPath($VenvDir)
$DataDir = [System.IO.Path]::GetFullPath($DataDir)
$ChatDir = Join-Path $DataDir 'chat'
$VenvPython = Join-Path $VenvDir 'Scripts\python.exe'
$ReqSttCpu = Join-Path $ToolsDir 'requirements-stt.txt'
$ReqSttCuda = Join-Path $ToolsDir 'requirements-stt-cuda.txt'

# ---------------------------------------------------------------------------
# Helpers (Windows PowerShell 5.1 compatible)
# ---------------------------------------------------------------------------
function Write-Title([string]$Text) {
    Write-Host ''
    Write-Host "============================================================" -ForegroundColor Cyan
    Write-Host "  $Text" -ForegroundColor Cyan
    Write-Host "============================================================" -ForegroundColor Cyan
}

function Write-Info([string]$Text)  { Write-Host "[信息] $Text" -ForegroundColor Gray }
function Write-Ok([string]$Text)    { Write-Host "[完成] $Text" -ForegroundColor Green }
function Write-Warn([string]$Text)  { Write-Host "[提示] $Text" -ForegroundColor Yellow }
function Write-Err([string]$Text)   { Write-Host "[错误] $Text" -ForegroundColor Red }

function ConvertTo-OrderedMap($Obj) {
    $map = [ordered]@{}
    if ($null -eq $Obj) { return $map }
    if ($Obj -is [System.Collections.IDictionary]) {
        foreach ($k in $Obj.Keys) { $map[$k] = $Obj[$k] }
        return $map
    }
    if ($Obj -is [PSCustomObject]) {
        foreach ($p in $Obj.PSObject.Properties) {
            $map[$p.Name] = $p.Value
        }
        return $map
    }
    return $map
}

function Read-JsonMap([string]$Path) {
    if (-not (Test-Path $Path)) { return [ordered]@{} }
    try {
        $raw = [System.IO.File]::ReadAllText($Path, [System.Text.UTF8Encoding]::new($false))
        if ([string]::IsNullOrWhiteSpace($raw)) { return [ordered]@{} }
        return ConvertTo-OrderedMap ($raw | ConvertFrom-Json)
    } catch {
        Write-Warn "配置文件解析失败，将保留原文件备份并重写: $Path"
        Copy-Item -Path $Path -Destination "$Path.bak" -Force -ErrorAction SilentlyContinue
        return [ordered]@{}
    }
}

function Write-JsonMap([string]$Path, $Map) {
    $parent = Split-Path -Parent $Path
    if (-not (Test-Path $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $json = ($Map | ConvertTo-Json -Depth 10) + "`n"
    [System.IO.File]::WriteAllText($Path, $json, [System.Text.UTF8Encoding]::new($false))
}

function Get-PipIndexArgs([string]$MirrorName) {
    switch ($MirrorName) {
        'tuna'   { return @('-i', 'https://pypi.tuna.tsinghua.edu.cn/simple') }
        'aliyun' { return @('-i', 'https://mirrors.aliyun.com/pypi/simple') }
        default  { return @() }
    }
}

function Test-PythonCandidate([string]$ExePath) {
    if (-not $ExePath -or -not (Test-Path $ExePath)) { return $null }
    try {
        # Note: Windows Store stub exits 9009 without printing version, whereas a real
        # Microsoft Store Python installation exits 0 and reports its actual version and executable.
        $out = & $ExePath -c "import sys; print(f'{sys.version_info.major}.{sys.version_info.minor}.{sys.version_info.micro}'); print(sys.executable)" 2>$null
        if ($LASTEXITCODE -ne 0 -or -not $out) { return $null }
        $lines = @($out | ForEach-Object { ([string]$_).Trim() } | Where-Object { $_ -ne '' })
        if ($lines.Count -lt 1) { return $null }
        if ($lines[0] -notmatch '^\d+\.\d+\.\d+$') { return $null }
        $v = [version]$lines[0]
        if ($v.Major -eq 3 -and $v.Minor -ge 10) {
            $realExe = if ($lines.Count -ge 2 -and (Test-Path $lines[1])) { $lines[1] } else { [System.IO.Path]::GetFullPath($ExePath) }
            return [PSCustomObject]@{
                Executable = $realExe
                Version    = $v
            }
        }
    } catch {}
    return $null
}

function Find-Python310Plus([string]$ExplicitPath) {
    if ($ExplicitPath) {
        $checked = Test-PythonCandidate $ExplicitPath
        if ($checked) { return $checked }
        throw "指定的 Python 不可用或版本低于 3.10: $ExplicitPath"
    }

    # Prefer existing venv base python or py launcher 3.12 -> 3.11 -> 3.10 -> 3.13
    $pyLauncher = Get-Command py.exe -ErrorAction SilentlyContinue
    if ($pyLauncher) {
        foreach ($tag in @('-3.12', '-3.11', '-3.10', '-3.13', '-3')) {
            try {
                $found = & $pyLauncher.Source $tag -c "import sys; print(sys.executable)" 2>$null
                if ($LASTEXITCODE -eq 0 -and $found) {
                    $checked = Test-PythonCandidate ($found | Select-Object -First 1).Trim()
                    if ($checked) { return $checked }
                }
            } catch {}
        }
    }

    foreach ($cmdName in @('python.exe', 'python3.exe')) {
        $cmds = Get-Command $cmdName -All -ErrorAction SilentlyContinue
        foreach ($c in $cmds) {
            $checked = Test-PythonCandidate $c.Source
            if ($checked) { return $checked }
        }
    }

    $searchRoots = @(
        (Join-Path $env:LOCALAPPDATA 'Programs\Python'),
        'C:\Program Files',
        'C:\Python312',
        'C:\Python311',
        'C:\Python310'
    )
    foreach ($root in $searchRoots) {
        if (-not (Test-Path $root)) { continue }
        $direct = Join-Path $root 'python.exe'
        $checked = Test-PythonCandidate $direct
        if ($checked) { return $checked }
        $dirs = Get-ChildItem -Path $root -Directory -Filter 'Python3*' -ErrorAction SilentlyContinue |
            Sort-Object Name -Descending
        foreach ($dir in $dirs) {
            $cand = Test-PythonCandidate (Join-Path $dir.FullName 'python.exe')
            if ($cand) { return $cand }
        }
    }
    return $null
}

function Install-PythonViaWinget {
    $winget = Get-Command winget.exe -ErrorAction SilentlyContinue
    if (-not $winget) { return $false }
    Write-Info '正在通过 winget 安装 Python 3.12（用户级安装，无需管理员权限）...'
    & $winget.Source install -e --id Python.Python.3.12 --scope user --accept-package-agreements --accept-source-agreements
    return ($LASTEXITCODE -eq 0)
}

function Test-HasNvidiaGpu {
    $smi = Get-Command nvidia-smi.exe -ErrorAction SilentlyContinue
    if ($smi) {
        try {
            & $smi.Source --query-gpu=name --format=csv,noheader 2>$null | Out-Null
            if ($LASTEXITCODE -eq 0) { return $true }
        } catch {}
    }
    try {
        $gpus = Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue
        foreach ($g in $gpus) {
            if ($g.Name -match 'NVIDIA') { return $true }
        }
    } catch {}
    return $false
}

function Get-CurrentEnvironmentStatus {
    $cfgMap = Read-JsonMap (Join-Path $ChatDir 'config.json')
    $sttMap = Read-JsonMap (Join-Path $ChatDir 'stt.json')
    $ttsMap = Read-JsonMap (Join-Path $ChatDir 'tts.json')

    $configuredPy = if ($cfgMap.Contains('pythonExecutable')) { [string]$cfgMap['pythonExecutable'] } else { '' }
    $activePy = $null
    if (Test-Path $VenvPython) {
        $activePy = Test-PythonCandidate $VenvPython
    } elseif ($configuredPy) {
        $activePy = Test-PythonCandidate $configuredPy
    }

    $hasFasterWhisper = $false
    $hasCudaLibs = $false
    $cudaDevices = 0

    if ($activePy) {
        $probe = @"
import importlib.util, json, os, sys
from pathlib import Path
fw = importlib.util.find_spec('faster_whisper') is not None
nv_cublas = False
nv_cudnn = False
for p in sys.path:
    if not p: continue
    nr = Path(p) / 'nvidia'
    if (nr / 'cublas' / 'bin').is_dir(): nv_cublas = True
    if (nr / 'cudnn' / 'bin').is_dir(): nv_cudnn = True
cuda_n = 0
if fw:
    try:
        sys.path.insert(0, r'$BridgeDir')
        import stt_server
        stt_server._register_nvidia_dll_dirs()
        import ctranslate2
        cuda_n = int(ctranslate2.get_cuda_device_count())
    except Exception:
        cuda_n = 0
print(json.dumps({'fw': fw, 'cublas': nv_cublas, 'cudnn': nv_cudnn, 'cuda': cuda_n}))
"@
        try {
            $out = & $activePy.Executable -c $probe 2>$null
            if ($LASTEXITCODE -eq 0 -and $out) {
                $info = ($out | Select-Object -Last 1) | ConvertFrom-Json
                $hasFasterWhisper = [bool]$info.fw
                $hasCudaLibs = ([bool]$info.cublas -and [bool]$info.cudnn)
                $cudaDevices = [int]$info.cuda
            }
        } catch {}
    }

    $ttsBackend = if ($ttsMap.Contains('backend')) { [string]$ttsMap['backend'] } else { '' }
    $hasGptSovits = ($ttsBackend -eq 'gpt_sovits') -or
        ($ttsMap.Contains('gptSovitsUrl') -and [string]$ttsMap['gptSovitsUrl']) -or
        ($ttsMap.Contains('gptSovitsRoot') -and [string]$ttsMap['gptSovitsRoot'])

    $level = 0
    $levelName = '未配置（纯 3D 桌宠模式）'
    if ($activePy -and $configuredPy -and (Test-Path $configuredPy)) {
        $level = 1
        $levelName = '档位 1 - 基础档 (agent: 文字对话 / MCP / OneCore 语音)'
        if ($hasFasterWhisper) {
            $level = 2
            $levelName = '档位 2 - 语音 CPU 档 (stt-cpu: faster-whisper CPU)'
            if ($hasCudaLibs -or ($sttMap.Contains('device') -and [string]$sttMap['device'] -eq 'cuda' -and $cudaDevices -gt 0)) {
                $level = 3
                $levelName = '档位 3 - 语音 GPU 档 (stt-cuda: faster-whisper CUDA)'
            }
        }
        if ($hasGptSovits) {
            $level = 4
            $levelName = '档位 4 - 完整音色档 (gpt-sovits: 含艾莲情绪朗读)'
        }
    }

    $agents = @()
    foreach ($cli in @('codex', 'dsh', 'agy')) {
        if (Get-Command $cli -ErrorAction SilentlyContinue) {
            $agents += $cli
        }
    }

    return [PSCustomObject]@{
        Level            = $level
        LevelName        = $levelName
        VenvExists       = (Test-Path $VenvPython)
        ActivePython     = $activePy
        ConfiguredPython = $configuredPy
        HasFasterWhisper = $hasFasterWhisper
        HasCudaLibs      = $hasCudaLibs
        CudaDevices      = $cudaDevices
        HasGptSovits     = $hasGptSovits
        HasNvidiaGpu     = (Test-HasNvidiaGpu)
        DetectedAgents   = $agents
    }
}

function Show-StatusReport($St) {
    Write-Title 'ZZZ-Ellen-DesktopPet Python 环境状态'
    Write-Host "  应用目录   : $AppRoot"
    Write-Host "  虚拟环境   : $VenvDir"
    Write-Host "  配置目录   : $ChatDir"
    Write-Host "  当前档位   : $($St.LevelName)" -ForegroundColor Green
    if ($St.ActivePython) {
        Write-Host "  Python     : $($St.ActivePython.Version) ($($St.ActivePython.Executable))"
    } else {
        Write-Host "  Python     : 尚未配置" -ForegroundColor Yellow
    }
    Write-Host "  STT 引擎   : $(if ($St.HasFasterWhisper) { '已安装 faster-whisper' } else { '未安装' })"
    Write-Host "  STT CUDA   : $(if ($St.HasCudaLibs) { "已安装 CUDA 12 运行库 (可用 GPU: $($St.CudaDevices))" } elseif ($St.HasNvidiaGpu) { '检测到 NVIDIA GPU，尚未安装 CUDA 运行库' } else { '未检测到 NVIDIA GPU' })"
    Write-Host "  GPT-SoVITS : $(if ($St.HasGptSovits) { '已配置 chat/tts.json' } else { '未配置（默认使用 Windows OneCore 中文语音）' })"
    $agentStr = if ($St.DetectedAgents.Count -gt 0) { $St.DetectedAgents -join ', ' } else { '未检测到（可在设置 → Agent → 后端配置中手动添加）' }
    Write-Host "  Agent CLI  : $agentStr"
}

function Normalize-Tier([string]$Raw) {
    switch ($Raw.Trim().ToLowerInvariant()) {
        '1'          { return 'agent' }
        'agent'      { return 'agent' }
        '2'          { return 'stt-cpu' }
        'stt-cpu'    { return 'stt-cpu' }
        '3'          { return 'stt-cuda' }
        'stt-cuda'   { return 'stt-cuda' }
        '4'          { return 'gpt-sovits' }
        'gpt-sovits' { return 'gpt-sovits' }
        default      { return '' }
    }
}

function Ensure-BaseVenv {
    if (Test-Path $VenvPython) {
        $existing = Test-PythonCandidate $VenvPython
        if ($existing) {
            Write-Ok "复用已有虚拟环境: $VenvDir (Python $($existing.Version))"
            return $existing
        }
        Write-Warn "检测到旧的无效虚拟环境，将重建: $VenvDir"
        Remove-Item -Recurse -Force $VenvDir
    }

    $basePy = Find-Python310Plus $Python
    if (-not $basePy) {
        Write-Warn '未检测到 Python 3.10+。'
        $shouldInstall = $AutoInstallPython.IsPresent
        if (-not $shouldInstall -and -not $NonInteractive) {
            $winget = Get-Command winget.exe -ErrorAction SilentlyContinue
            if ($winget) {
                $ans = Read-Host '是否通过 winget 自动安装 Python 3.12（用户级，无需管理员权限）？[Y/n]'
                if ([string]::IsNullOrWhiteSpace($ans) -or $ans -match '^[Yy]') {
                    $shouldInstall = $true
                }
            }
        }
        if ($shouldInstall) {
            if (Install-PythonViaWinget) {
                $basePy = Find-Python310Plus ''
            }
        }
        if (-not $basePy) {
            Write-Err '请先安装 Python 3.10 或 3.12（勾选 Add python.exe to PATH）：https://www.python.org/downloads/windows/'
            throw '缺少 Python 3.10+'
        }
    }

    Write-Info "使用 Python $($basePy.Version) 创建隔离虚拟环境: $VenvDir"
    & $basePy.Executable -m venv $VenvDir
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $VenvPython)) {
        throw "创建虚拟环境失败: $VenvDir"
    }
    $venvObj = Test-PythonCandidate $VenvPython
    Write-Ok "虚拟环境创建完成: $VenvPython"
    return $venvObj
}

function Update-ChatConfigPython([string]$PyPath) {
    $cfgPath = Join-Path $ChatDir 'config.json'
    $cfg = Read-JsonMap $cfgPath
    $cfg['pythonExecutable'] = $PyPath
    Write-JsonMap $cfgPath $cfg
    Write-Ok "已写入统一 Python 路径到: $cfgPath"
}

function Invoke-PipInstall([string[]]$PackagesArgs) {
    $pipArgs = Get-PipIndexArgs $Mirror
    & $VenvPython -m pip install @PackagesArgs @pipArgs
    if ($LASTEXITCODE -eq 0) { return }
    if ($Mirror -ne 'official') {
        Write-Warn "镜像源 ($Mirror) 安装失败，自动回退到官方源 (pypi.org) 重试..."
        & $VenvPython -m pip install @PackagesArgs
        if ($LASTEXITCODE -eq 0) { return }
    }
    throw 'pip 安装 STT 依赖失败，请检查网络连接或尝试 -Mirror official / tuna / aliyun。'
}

function Install-SttPackages([bool]$WithCuda) {
    $pipArgs = Get-PipIndexArgs $Mirror
    Write-Info '检查并更新 pip...'
    & $VenvPython -m pip install --upgrade pip @pipArgs
    if ($LASTEXITCODE -ne 0) {
        Write-Warn 'pip 升级失败，将继续使用当前 pip 安装依赖。'
    }

    if ($WithCuda) {
        if (Test-Path $ReqSttCuda) {
            Write-Info '正在安装 STT + CUDA 12 运行库（faster-whisper + nvidia-cublas-cu12 + nvidia-cudnn-cu12）...'
            Invoke-PipInstall @('-r', $ReqSttCuda)
        } else {
            Write-Info '正在安装 STT + CUDA 12 运行库...'
            Invoke-PipInstall @('faster-whisper==1.2.1', 'nvidia-cublas-cu12', 'nvidia-cudnn-cu12')
        }
    } else {
        if (Test-Path $ReqSttCpu) {
            Write-Info '正在安装本地语音转写依赖（faster-whisper==1.2.1）...'
            Invoke-PipInstall @('-r', $ReqSttCpu)
        } else {
            Write-Info '正在安装本地语音转写依赖（faster-whisper==1.2.1）...'
            Invoke-PipInstall @('faster-whisper==1.2.1')
        }
    }
    Write-Ok 'STT 依赖安装完成。'
}

function Update-SttConfig([string]$Device, [string]$ComputeType) {
    $sttPath = Join-Path $ChatDir 'stt.json'
    $stt = Read-JsonMap $sttPath
    if (-not $stt.Contains('model')) { $stt['model'] = 'small' }
    $stt['device'] = $Device
    $stt['computeType'] = $ComputeType
    Write-JsonMap $sttPath $stt
    Write-Ok "已更新 STT 配置 ($Device / $ComputeType): $sttPath"
}

function Configure-GptSovits {
    $ttsPath = Join-Path $ChatDir 'tts.json'
    $tts = Read-JsonMap $ttsPath

    $mode = ''
    if ($GptSovitsUrl) {
        $mode = 'api'
    } elseif ($GptSovitsRoot -or $GptSovitsConfig) {
        $mode = 'local'
    } elseif (-not $NonInteractive) {
        Write-Host ''
        Write-Host '请选择 GPT-SoVITS 接入方式：' -ForegroundColor Cyan
        Write-Host '  [1] 连接已运行的 GPT-SoVITS api_v2.py 服务（推荐，填写 HTTP URL）'
        Write-Host '  [2] 进程内加载本地 GPT-SoVITS 目录与权重配置文件'
        Write-Host '  [3] 暂不配置（保持 Windows OneCore 中文语音）'
        $pick = (Read-Host '请输入选项 [1/2/3，默认 1]').Trim()
        if ($pick -eq '' -or $pick -eq '1') { $mode = 'api' }
        elseif ($pick -eq '2') { $mode = 'local' }
        else { $mode = 'skip' }
    } else {
        Write-Warn '非交互模式未传入 -GptSovitsUrl 或 -GptSovitsRoot，跳过 tts.json 修改。'
        $mode = 'skip'
    }

    if ($mode -eq 'api') {
        $url = $GptSovitsUrl
        if (-not $url -and -not $NonInteractive) {
            $defaultUrl = if ($tts.Contains('gptSovitsUrl') -and $tts['gptSovitsUrl']) { [string]$tts['gptSovitsUrl'] } else { 'http://127.0.0.1:9880/tts' }
            $entered = (Read-Host "请输入 GPT-SoVITS TTS API 地址 [默认 $defaultUrl]").Trim()
            $url = if ($entered) { $entered } else { $defaultUrl }
        }
        $tts['backend'] = 'gpt_sovits'
        $tts['gptSovitsUrl'] = $url
        Write-JsonMap $ttsPath $tts
        Write-Ok "已配置 GPT-SoVITS API 模式 ($url): $ttsPath"
    } elseif ($mode -eq 'local') {
        $root = $GptSovitsRoot
        $cfg = $GptSovitsConfig
        $refs = $EmotionRefsPath
        $tpy = $TtsPython
        if (-not $NonInteractive) {
            if (-not $root) { $root = (Read-Host '请输入 GPT-SoVITS 根目录路径（例如 D:\GPT-SoVITS）').Trim() }
            if (-not $cfg)  { $cfg  = (Read-Host '请输入推理配置 YAML 路径（例如 D:\GPT-SoVITS\GPT_SoVITS\configs\ellen_tts_infer.yaml）').Trim() }
            if (-not $refs) { $refs = (Read-Host '请输入情绪参考音频配置 JSON 路径（可选，直接回车跳过）').Trim() }
            if (-not $tpy)  { $tpy  = (Read-Host '请输入 GPT-SoVITS 专用 python.exe 路径（可选，回车复用统一 .venv）').Trim() }
        }
        if (-not $root -or -not (Test-Path $root)) { Write-Warn "提示：GPT-SoVITS 目录当前不存在: $root" }
        if ($cfg -and -not (Test-Path $cfg))       { Write-Warn "提示：推理配置文件当前不存在: $cfg" }
        if ($refs -and -not (Test-Path $refs))     { Write-Warn "提示：情绪参考 JSON 当前不存在: $refs" }
        if ($tpy -and -not (Test-Path $tpy))       { Write-Warn "提示：指定的 TTS Python 当前不存在: $tpy" }

        $tts['backend'] = 'gpt_sovits'
        if ($root) { $tts['gptSovitsRoot'] = $root }
        if ($cfg)  { $tts['gptSovitsConfig'] = $cfg }
        if ($refs) { $tts['emotionRefsPath'] = $refs }
        if ($tpy)  { $tts['pythonExecutable'] = $tpy }
        Write-JsonMap $ttsPath $tts
        Write-Ok "已配置 GPT-SoVITS 本地模式: $ttsPath"
    }
}

function Invoke-SelfCheck([string]$TargetTier) {
    Write-Info '正在运行安装自检...'
    $checkCode = @"
import ctypes, json, sys
sys.path.insert(0, r'$BridgeDir')
import agent_bridge
import ellen_mcp
import tts_server

res = {'python': sys.version.split()[0], 'core': True, 'stt': False, 'cuda_devices': 0, 'cublas_loaded': False}
if '$TargetTier' in ('stt-cpu', 'stt-cuda', 'gpt-sovits'):
    try:
        import stt_server
        stt_server._register_nvidia_dll_dirs()
        import faster_whisper
        import ctranslate2
        res['stt'] = True
        res['cuda_devices'] = int(ctranslate2.get_cuda_device_count())
        if '$TargetTier' in ('stt-cuda', 'gpt-sovits'):
            try:
                ctypes.WinDLL('cublas64_12.dll')
                res['cublas_loaded'] = True
            except OSError:
                res['cublas_loaded'] = False
    except Exception as exc:
        res['stt_error'] = str(exc)
print(json.dumps(res, ensure_ascii=False))
"@
    $raw = & $VenvPython -c $checkCode
    if ($LASTEXITCODE -ne 0) {
        throw '自检执行失败，请检查上方输出。'
    }
    $r = ($raw | Select-Object -Last 1) | ConvertFrom-Json
    Write-Ok "基础模块自检通过 (Python $($r.python): agent_bridge / ellen_mcp / tts_server)"
    if ($TargetTier -in @('stt-cpu', 'stt-cuda')) {
        if (-not $r.stt) {
            throw "STT 自检失败: $($r.stt_error)"
        }
        Write-Ok "STT 模块自检通过 (faster-whisper 已就绪，可用 CUDA 设备数: $($r.cuda_devices))"
        if ($TargetTier -eq 'stt-cuda') {
            if ($r.cublas_loaded -and $r.cuda_devices -gt 0) {
                Write-Ok 'CUDA 12 运行库 (cublas64_12.dll) 与 GPU 设备检测通过！'
            } else {
                Write-Warn "CUDA 运行库已安装，但当前未能启用 GPU (cublas=$($r.cublas_loaded), devices=$($r.cuda_devices))；运行时将自动安全回退到 CPU/int8。"
            }
        }
    }
}

# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
$currentStatus = Get-CurrentEnvironmentStatus
Show-StatusReport $currentStatus

if ($Status) {
    exit 0
}

$selectedTier = Normalize-Tier $Tier
if (-not $selectedTier) {
    if ($NonInteractive) {
        throw '非交互模式必须指定 -Tier (agent | stt-cpu | stt-cuda | gpt-sovits)。'
    }
    Write-Host ''
    Write-Host '请选择要安装或升级的目标档位（已有低档环境会自动原位增量升级）：' -ForegroundColor Cyan
    Write-Host '  [1] 基础档 (agent)        — AI 文字对话 + MCP 看屏幕/控桌宠 + Windows 系统语音（0 pip 依赖，秒装）'
    Write-Host '  [2] 语音 CPU 档 (stt-cpu) — 档位 1 + 本地麦克风转写 faster-whisper（CPU int8，约 150 MB）'
    Write-Host '  [3] 语音 GPU 档 (stt-cuda)— 档位 2 + NVIDIA CUDA 12 运行库（GPU float16，免装 CUDA Toolkit）'
    Write-Host '  [4] 完整音色档 (gpt-sovits)— 接入艾莲 GPT-SoVITS 5 档情绪朗读（保留并复用已有 STT 环境）'
    Write-Host '  [0] 退出（不安装 Python，纯享 3D 桌宠）'
    Write-Host ''
    $recommended = if ($currentStatus.Level -lt 1) { '1' }
                   elseif ($currentStatus.Level -eq 1) { if ($currentStatus.HasNvidiaGpu) { '3' } else { '2' } }
                   elseif ($currentStatus.Level -eq 2) { if ($currentStatus.HasNvidiaGpu) { '3' } else { '4' } }
                   else { '4' }
    $choice = (Read-Host "请输入档位编号 [0-4，回车默认 $recommended]").Trim()
    if ($choice -eq '') { $choice = $recommended }
    if ($choice -eq '0') {
        Write-Info '已退出。直接双击 zzz-ellen-desktop-pet.exe 即可体验纯 3D 桌宠模式。'
        exit 0
    }
    $selectedTier = Normalize-Tier $choice
    if (-not $selectedTier) {
        throw "无效的档位选项: $choice"
    }

    if ($selectedTier -in @('stt-cpu', 'stt-cuda') -or ($selectedTier -eq 'gpt-sovits' -and -not $currentStatus.HasFasterWhisper)) {
        Write-Host ''
        Write-Host '选择 PyPI 下载源：' -ForegroundColor Cyan
        Write-Host '  [1] 官方源 (pypi.org，默认)'
        Write-Host '  [2] 清华镜像 (pypi.tuna.tsinghua.edu.cn，失败自动回退官方源)'
        Write-Host '  [3] 阿里云镜像 (mirrors.aliyun.com，失败自动回退官方源)'
        $mChoice = (Read-Host '请输入编号 [1-3，默认 1]').Trim()
        if ($mChoice -eq '2') { $Mirror = 'tuna' }
        elseif ($mChoice -eq '3') { $Mirror = 'aliyun' }
        else { $Mirror = 'official' }
    }
}

Write-Title "开始配置目标档位: $selectedTier"

# Step 1: Always ensure .venv + chat/config.json
$null = Ensure-BaseVenv
Update-ChatConfigPython $VenvPython

# Step 2: Tier-specific installation / upgrade
switch ($selectedTier) {
    'agent' {
        Write-Info '基础档无需安装第三方 pip 包。'
    }
    'stt-cpu' {
        Install-SttPackages -WithCuda $false
        Update-SttConfig -Device 'cpu' -ComputeType 'int8'
    }
    'stt-cuda' {
        if (-not $currentStatus.HasNvidiaGpu) {
            Write-Warn '未检测到 NVIDIA 显卡，仍将安装 CUDA 12 运行库；若运行时无可用 GPU，stt_server.py 会自动回退到 CPU/int8。'
        }
        Install-SttPackages -WithCuda $true
        Update-SttConfig -Device 'cuda' -ComputeType 'float16'
    }
    'gpt-sovits' {
        if (-not $currentStatus.HasFasterWhisper) {
            $wantStt = $false
            if (-not $NonInteractive) {
                $ans = (Read-Host '当前尚未安装麦克风转写 (faster-whisper)，是否一并升级安装？[Y/n]').Trim()
                if ($ans -eq '' -or $ans -match '^[Yy]') { $wantStt = $true }
            }
            if ($wantStt) {
                $useCuda = $currentStatus.HasNvidiaGpu
                Install-SttPackages -WithCuda $useCuda
                if ($useCuda) {
                    Update-SttConfig -Device 'cuda' -ComputeType 'float16'
                } else {
                    Update-SttConfig -Device 'cpu' -ComputeType 'int8'
                }
            }
        }
        Configure-GptSovits
    }
}

# Step 3: Self-check and final status
Invoke-SelfCheck $selectedTier
$finalStatus = Get-CurrentEnvironmentStatus
Show-StatusReport $finalStatus

Write-Host ''
Write-Ok '配置全部完成！现在可以启动 zzz-ellen-desktop-pet.exe，或在「设置 → Agent」中检测并启用后端。'
Write-Info '后续如需升级到更高档位，再次运行本脚本选择高档位即可原位增量升级。'
