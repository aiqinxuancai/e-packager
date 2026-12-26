[CmdletBinding()]
param(
	[string]$Win32PackagerPath = "",
	[string]$X64PackagerPath = "",
	[string]$TemplatePath = ""
)

[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$ErrorActionPreference = "Stop"
$PSNativeCommandUseErrorActionPreference = $false

$repoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($Win32PackagerPath)) {
	$Win32PackagerPath = Join-Path $repoRoot "bin\Win32\Release\e-packager.exe"
}
if ([string]::IsNullOrWhiteSpace($X64PackagerPath)) {
	$X64PackagerPath = Join-Path $repoRoot "bin\x64\Release\e-packager.exe"
}
if ([string]::IsNullOrWhiteSpace($TemplatePath)) {
	$TemplatePath = Join-Path $repoRoot "eproj\e-console-exe-new-proj.e"
}

$Win32PackagerPath = [System.IO.Path]::GetFullPath($Win32PackagerPath)
$X64PackagerPath = [System.IO.Path]::GetFullPath($X64PackagerPath)
$TemplatePath = [System.IO.Path]::GetFullPath($TemplatePath)
foreach ($path in @($Win32PackagerPath, $X64PackagerPath, $TemplatePath)) {
	if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
		throw "Required file not found: $path"
	}
}

function Invoke-Packager {
	param(
		[Parameter(Mandatory)][string]$Executable,
		[Parameter(Mandatory)][string[]]$Arguments
	)

	$output = & $Executable @Arguments 2>&1 | Out-String
	if ($LASTEXITCODE -ne 0) {
		throw "e-packager failed with exit code $LASTEXITCODE`ncommand: $Executable $($Arguments -join ' ')`n$output"
	}
	return $output.Trim()
}

function Write-Utf8BomFile {
	param(
		[Parameter(Mandatory)][string]$Path,
		[Parameter(Mandatory)][string]$Content
	)

	$normalized = $Content -replace "`r?`n", "`r`n"
	[System.IO.File]::WriteAllText($Path, $normalized, [System.Text.UTF8Encoding]::new($true))
}

$source = @"
.版本 2

.程序集 程序集1

.子程序 _启动子程序, 整数型
.局部变量 文本数组, 文本型, , "0"
.局部变量 数量, 整数型

文本数组 ＝ 分割文本 (“甲,乙”, “,”, )
数量 ＝ 取数组成员数 (文本数组)
数量 ＝ krnln::打开文件 (“sample.txt”, , )
打开文件 (“sample.txt”)
返回 (0)
"@

$tempRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("e-packager-support-command-resolution-" + [guid]::NewGuid().ToString("N"))
$workspace = Join-Path $tempRoot "workspace"
$win32Output = Join-Path $tempRoot "win32.e"
$x64Output = Join-Path $tempRoot "x64.e"
[System.IO.Directory]::CreateDirectory($tempRoot) | Out-Null

try {
	# Win32 reads the native .fne metadata; x64 must fall back to this exported text workspace.
	Invoke-Packager -Executable $Win32PackagerPath -Arguments @("unpack", $TemplatePath, $workspace) | Out-Null
	Write-Utf8BomFile -Path (Join-Path $workspace "src\程序集1.txt") -Content $source
	Write-Utf8BomFile -Path (Join-Path $workspace "src\.DLL声明.txt") -Content @"
.版本 2
.DLL命令 打开文件, 逻辑型, "example.dll", "OpenF"
    .参数 文件名, 文本型
"@


	Invoke-Packager -Executable $Win32PackagerPath -Arguments @("pack", $workspace, $win32Output) | Out-Null
	Invoke-Packager -Executable $X64PackagerPath -Arguments @("pack", $workspace, $x64Output) | Out-Null

	$win32Hash = (Get-FileHash -LiteralPath $win32Output -Algorithm SHA256).Hash
	$x64Hash = (Get-FileHash -LiteralPath $x64Output -Algorithm SHA256).Hash
	if ($win32Hash -ne $x64Hash) {
		throw "Support command resolution differs between native and text metadata paths: Win32=$win32Hash x64=$x64Hash"
	}

	Invoke-Packager -Executable $Win32PackagerPath -Arguments @("unpack", $win32Output, (Join-Path $tempRoot "win32-roundtrip"), "--main-only") | Out-Null
	Invoke-Packager -Executable $X64PackagerPath -Arguments @("unpack", $x64Output, (Join-Path $tempRoot "x64-roundtrip"), "--main-only") | Out-Null
	# IDE 显示文本省略库限定符。直接检查原生调用头，修改源码后再查一次。
	foreach ($arch in @("win32", "x64")) {
		$workspace = Join-Path $tempRoot "$arch-roundtrip"
		$exe = if ($arch -eq "win32") { $Win32PackagerPath } else { $X64PackagerPath }
		foreach ($round in 1, 2) {
			$map = Get-Content -Raw -Encoding UTF8 "$workspace/project/.native_source_map.json" | ConvertFrom-Json
			$method = $map[0].methods[0]
			$bytes = [Convert]::FromBase64String($method.expressionData)
			$lines = [Convert]::FromBase64String($method.lineOffset)
			$support = [BitConverter]::ToInt32($lines, 8) + 25
			$dll = [BitConverter]::ToInt32($lines, 12)
			if ($bytes[$support] -ne 0x21 -or [BitConverter]::ToInt32($bytes, $support + 1) -ne 156 -or
				[BitConverter]::ToInt16($bytes, $support + 5) -ne 0 -or
				[BitConverter]::ToInt16($bytes, $dll + 5) -ne -3) {
				throw "同名 DLL 与支持库命令的调用身份未保留 ($arch/$round)"
			}
			if ($round -eq 1) {
				$page = Join-Path $workspace 'src/程序集1.txt'
				Write-Utf8BomFile $page ([IO.File]::ReadAllText($page) + "`n' 触发语义重建`n")
				$packed = Join-Path $tempRoot "$arch-edited.e"
				Invoke-Packager $exe @("pack", $workspace, $packed) | Out-Null
				$workspace = Join-Path $tempRoot "$arch-edited"
				Invoke-Packager $Win32PackagerPath @("unpack", $packed, $workspace, "--main-only") | Out-Null
			}
		}
	}
	Write-Host "PASS support command resolution parity SHA256=$win32Hash"
}
finally {
	$resolvedTempRoot = [System.IO.Path]::GetFullPath($tempRoot)
	$systemTempRoot = [System.IO.Path]::GetFullPath([System.IO.Path]::GetTempPath())
	if ($resolvedTempRoot.StartsWith($systemTempRoot, [System.StringComparison]::OrdinalIgnoreCase) -and
		[System.IO.Path]::GetFileName($resolvedTempRoot).StartsWith("e-packager-support-command-resolution-", [System.StringComparison]::Ordinal)) {
		Remove-Item -LiteralPath $resolvedTempRoot -Recurse -Force
	}
}
