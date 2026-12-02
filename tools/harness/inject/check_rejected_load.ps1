# Loads d3d11.dll into a process that is not the [Loader] target, the way the
# injector's global hook loads it into every GUI process. DllMain must reject
# the process cleanly (ERROR_DLL_INIT_FAILED) and the process must survive
# the unload.
param(
	[string]$Dll = "$PSScriptRoot/../../../x64/Release/d3d11.dll"
)
$ErrorActionPreference = 'Stop'

$dir = Join-Path ([IO.Path]::GetTempPath()) "3dm-rejected-load-$([guid]::NewGuid())"
New-Item -ItemType Directory $dir | Out-Null
try {
	Copy-Item (Resolve-Path $Dll) (Join-Path $dir 'd3d11.dll')
	Set-Content (Join-Path $dir 'd3dx.ini') "[Loader]`ntarget = NoSuchGame.exe`nloader = NoSuchLoader.exe`n"

	$child = @'
Add-Type -Namespace Native -Name Kernel32 -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] public static extern IntPtr LoadLibraryW(string path);'
$handle = [Native.Kernel32]::LoadLibraryW($args[0])
$err = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
Write-Output "handle=$handle error=$err"
if ($handle -ne [IntPtr]::Zero) { exit 2 }
if ($err -ne 1114) { exit 3 }
exit 0
'@
	$script = Join-Path $dir 'load.ps1'
	Set-Content $script $child
	# A crash in the unload does not always end the process: .NET can report
	# it as a stack overflow and hang, so the child gets a deadline.
	$log = Join-Path $dir 'load.txt'
	$process = Start-Process pwsh -ArgumentList '-NoProfile', '-NonInteractive', '-File', "`"$script`"", "`"$(Join-Path $dir 'd3d11.dll')`"" `
		-NoNewWindow -PassThru -RedirectStandardOutput $log
	if (!$process.WaitForExit(30000)) {
		$process.Kill($true)
		$process.WaitForExit()
		Get-Content $log -ErrorAction SilentlyContinue
		Write-Output 'FAIL: the process loading the DLL did not exit within 30 s'
		exit 1
	}
	$code = $process.ExitCode
	Get-Content $log
	switch ($code) {
		0 { break }
		2 { Write-Output 'FAIL: the DLL accepted a process that is not the [Loader] target'; exit 1 }
		3 { Write-Output 'FAIL: the load failed with an error other than ERROR_DLL_INIT_FAILED (1114); a missing dependency gives 126'; exit 1 }
		default { Write-Output ("FAIL: the process loading the DLL crashed with 0x{0:X8}" -f $code); exit 1 }
	}
	Write-Output 'OK: rejected load failed with ERROR_DLL_INIT_FAILED and the process survived'
} finally {
	Remove-Item -Recurse -Force $dir -ErrorAction SilentlyContinue
}
