param([Parameter(Mandatory=$true)][string]$Parameters)
$ErrorActionPreference = 'Stop'
$folder = Split-Path -LiteralPath $Parameters
$resultPath = Join-Path $folder 'install-result.json'
$utf8 = New-Object System.Text.UTF8Encoding($false)
$targetPath = $null
$originalSaved = $false
$parentExited = $false
$service = $null
$restartArgs = $null
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class MdoInstallerNative {
    [DllImport("shell32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr CommandLineToArgvW(string command, out int count);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr memory);
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr OpenSCManagerW(string machine, string database, uint access);
    [DllImport("advapi32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr OpenServiceW(IntPtr manager, string name, uint access);
    [DllImport("advapi32.dll")] static extern bool CloseServiceHandle(IntPtr handle);
    public static string[] Arguments(string command) {
        int count; IntPtr memory=CommandLineToArgvW(command,out count);
        if(memory==IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
        try { var args=new string[count]; for(int i=0;i<count;i++)
            args[i]=Marshal.PtrToStringUni(Marshal.ReadIntPtr(memory,i*IntPtr.Size));
            return args; } finally { LocalFree(memory); }
    }
    public static void CheckServiceStart(string name) {
        IntPtr manager=OpenSCManagerW(null,null,1); // SC_MANAGER_CONNECT
        if(manager==IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
        try { IntPtr service=OpenServiceW(manager,name,0x14); // START | QUERY_STATUS
            if(service==IntPtr.Zero) throw new System.ComponentModel.Win32Exception();
            CloseServiceHandle(service); } finally { CloseServiceHandle(manager); }
    }
}
'@
function Write-Result([string]$state, [string]$message) {
    $text = @{status=$state; message=$message} | ConvertTo-Json -Compress
    [IO.File]::WriteAllText($resultPath + '.tmp', $text, $utf8)
    Move-Item -LiteralPath ($resultPath + '.tmp') -Destination $resultPath -Force
}
function Quote-Argument([string]$argument) {
    # Windows CRT argument rules, including quotes and trailing backslashes.
    if ($argument.Length -gt 0 -and $argument -notmatch '[\s"]') { return $argument }
    $value = [regex]::Replace($argument, '(\\*)"', '$1$1\"')
    $value = [regex]::Replace($value, '(\\+)$', '$1$1')
    return '"' + $value + '"'
}
function Restart-App {
    if ($null -ne $service) {
        # Restart through SCM to retain the service account, arguments and policy.
        $service.WaitForStatus([ServiceProcess.ServiceControllerStatus]::Stopped,[TimeSpan]::FromSeconds(30))
        $service.Start()
        $service.WaitForStatus([ServiceProcess.ServiceControllerStatus]::Running,[TimeSpan]::FromSeconds(60))
        return
    }
    $start = New-Object Diagnostics.ProcessStartInfo
    $start.FileName = $targetPath
    $start.WorkingDirectory = [string]$parametersData.work_dir
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.Arguments = (($restartArgs | ForEach-Object { Quote-Argument ([string]$_) }) -join ' ')
    $process = [Diagnostics.Process]::Start($start)
    if ($null -eq $process) { throw 'Unable to restart mdo' }
    $process.Dispose()
}
function File-Hash([string]$path) {
    $stream = [IO.File]::Open($path,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::Read)
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-','').ToLowerInvariant() }
    finally { $stream.Dispose(); $sha.Dispose() }
}
try {
    $parametersData = Get-Content -LiteralPath $Parameters -Raw -Encoding UTF8 | ConvertFrom-Json
    $parent = [Diagnostics.Process]::GetProcessById([int]$parametersData.pid)
    if ($parametersData.path_format -eq 'home-relative-v1') {
        # Derive native locations at execution time. No installation directory
        # or Home location is persisted in the new admission document.
        $name = [string]$parametersData.target
        if (-not $name -or $name -ne [IO.Path]::GetFileName($name) -or $name -in @('.', '..')) {
            throw 'Invalid executable name in install parameters'
        }
        $targetPath = [IO.Path]::GetFullPath($parent.MainModule.FileName)
        if ([IO.Path]::GetFileName($targetPath) -ine $name) { throw 'Original executable name mismatch' }
        $parametersData | Add-Member -NotePropertyName work_dir -NotePropertyValue ([IO.Path]::GetDirectoryName($targetPath)) -Force
    } else {
        # PRE-1.0 compatibility: remove when old installer documents retire.
        $targetPath = [IO.Path]::GetFullPath([string]$parametersData.target)
    }
    $newPath = Join-Path $folder 'new.exe'
    $oldPath = Join-Path $folder 'old.exe'
    $expected = [string]$parametersData.sha256
    if ($expected -cnotmatch '^[0-9a-f]{64}$' -or -not (Test-Path -LiteralPath $targetPath -PathType Leaf)) {
        throw 'Invalid install parameters or missing running executable'
    }
    if ((File-Hash $newPath) -cne $expected) {
        throw 'Downloaded package hash changed before installation'
    }
    if ([IO.Path]::GetFullPath($parent.MainModule.FileName) -ine $targetPath) { throw 'Original executable path mismatch' }
    if ($parent.StartTime.ToUniversalTime().ToFileTimeUtc().ToString() -cne [string]$parametersData.identity) {
        throw 'The original process identity no longer matches'
    }
    $restartArgs = @($parametersData.args)
    if ($parametersData.path_format -eq 'home-relative-v1') {
        $homeRoot = [IO.Directory]::GetParent([IO.Directory]::GetParent($folder).FullName).FullName
        for ($i = 0; $i -lt $restartArgs.Count - 1; $i++) {
            if ($restartArgs[$i] -eq '--home' -and $restartArgs[$i + 1] -eq '.') { $restartArgs[$i + 1] = $homeRoot }
        }
    }
    if ($parametersData.restart_mode -eq 'original') {
        # xsAppArgument contains only app arguments; retain native --port etc. too.
        $record = Get-CimInstance Win32_Process -Filter ("ProcessId=" + $parent.Id)
        if (-not $record.CommandLine) { throw 'Unable to preserve the original startup arguments' }
        $arguments = [MdoInstallerNative]::Arguments($record.CommandLine)
        $restartArgs = @($arguments | Select-Object -Skip 1)
        # A relative --home was resolved from the original working directory.
        # Restart-App runs from the EXE directory. Pin the actual Home that
        # owns this verified package while retaining the native host options.
        if ($parametersData.path_format -eq 'home-relative-v1' -and
            $parametersData.args.Count -ge 3 -and $parametersData.args[0] -eq '--' -and
            $parametersData.args[1] -eq '--home' -and $parametersData.args[2] -eq '.') {
            $separator = [Array]::IndexOf($restartArgs, '--')
            if ($separator -ge 0) { $restartArgs = @($restartArgs | Select-Object -First $separator) }
            $restartArgs += @('--', '--home', $homeRoot)
            $restartArgs += @($parametersData.args | Select-Object -Skip 3)
        }
    }
    $services = @(Get-CimInstance Win32_Service -Filter ("ProcessId=" + $parent.Id))
    if ($services.Count) {
        if ($services.Count -ne 1 -or $services[0].ServiceType -ne 'Own Process') {
            throw 'Update requires a dedicated mdo Windows service'
        }
        # Verify the matching registration; never accept a service name from a request.
        $registered = [MdoInstallerNative]::Arguments([string]$services[0].PathName)
        if ([IO.Path]::GetFullPath($registered[0]) -ine $targetPath) { throw 'Service executable path mismatch' }
        [MdoInstallerNative]::CheckServiceStart([string]$services[0].Name)
        $service = New-Object ServiceProcess.ServiceController([string]$services[0].Name)
    }
    [IO.File]::WriteAllText((Join-Path $folder 'install.ready'),$expected,$utf8)
    $goPath = Join-Path $folder 'install.go'
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    while (-not (Test-Path -LiteralPath $goPath -PathType Leaf)) {
        if ([DateTime]::UtcNow -ge $deadline) { throw 'Application did not authorize installation' }
        Start-Sleep -Milliseconds 100
    }
    if ((Get-Content -LiteralPath $goPath -Raw -Encoding UTF8) -cne $expected) { throw 'Install authorization mismatch' }
    if (-not $parent.WaitForExit(120000)) { throw 'mdo is still running; no files were replaced' }
    $parentExited = $true
    $parent.Dispose()
    # Recheck after waiting. Keep the original until the replacement is ready.
    if ((File-Hash $newPath) -cne $expected) {
        throw 'Downloaded package changed while waiting for shutdown'
    }
    Copy-Item -LiteralPath $targetPath -Destination $oldPath -Force
    $originalSaved = $true
    # Same-directory atomic replacement prevents a truncated root executable.
    $swapPath = $targetPath + '.mdo-update'
    Copy-Item -LiteralPath $newPath -Destination $swapPath -Force
    if ((File-Hash $swapPath) -cne $expected) {
        throw 'Replacement copy checksum failed'
    }
    [IO.File]::Replace($swapPath,$targetPath,[NullString]::Value)
    Restart-App
    Write-Result 'success' ''
    foreach ($name in @('new.exe','install.ready','install.go','install.json')) {
        Remove-Item -LiteralPath (Join-Path $folder $name) -Force -ErrorAction SilentlyContinue
    }
} catch {
    $failure = $_.Exception.Message
    if ($swapPath) { Remove-Item -LiteralPath $swapPath -Force -ErrorAction SilentlyContinue }
    if ($originalSaved -and $parentExited) {
        try { Copy-Item -LiteralPath $oldPath -Destination $targetPath -Force } catch {}
    }
    try { Write-Result 'failed' $failure } catch {}
    if ($parentExited -and $targetPath) { try { Restart-App } catch {} }
    exit 1
}
