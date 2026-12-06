@echo off
setlocal DisableDelayedExpansion
set "CLEAN_SELF=%~f0"
powershell.exe -NoLogo -NoProfile -STA -Command "$ErrorActionPreference='Stop'; $src=[IO.File]::ReadAllText($env:CLEAN_SELF); & ([scriptblock]::Create(($src -split '### POWERSHELL ###',3)[2]))"
set "rc=%errorlevel%"
echo Press any key to close.
pause >nul
exit /b %rc%
### POWERSHELL ###
# Protect these exact names at every depth, including entire .git directories.
$KEEP_ANYWHERE = @('.git', '.gitignore', '.gitattributes')
# KEEP: Enter one relative path per line. Folders include all contents.
$KEEP = @(
  'Build'
  'Config'
  'Content'
  'Plugins/glTFRuntime'
  'Plugins/ShaderLibrary/Content'
  'Plugins/V3DRuntime/Content'
  'V3DSimulator.png'
)

$self = [IO.FileInfo]::new($env:CLEAN_SELF)
# Resolve the project from Config/Windows, regardless of the launch directory.
$platform = $self.Directory
$config = $platform.Parent
if ($platform.Name -ne 'Windows' -or $config.Name -ne 'Config' -or !$config.Parent) {
    throw 'Place this script in Config/Windows under the project root.'
}
foreach ($part in @($self, $platform, $config)) {
    if ($part.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Cannot use a linked script or folder: $($part.FullName)"
    }
}
$root = $config.Parent
if (!$root.Parent -or $root.FullName -eq $HOME -or $root.FullName.StartsWith('\\')) {
    throw 'Run this script in a local project folder.'
}
$KEEP = @($KEEP | ForEach-Object {
    $entry = $_.Replace('\','/')
    if ($entry -match '(^|/)(\.{0,2})(/|$)|[:*?]' -or !$entry.Trim()) { throw "Invalid path: $entry" }
    $entry
})
# Always protect the launchers, even if Config is removed from KEEP.
$KEEP += @("Config/Windows/$($self.Name)", 'Config/Mac/Cleanup.command')
$plan = [Collections.Generic.List[IO.FileSystemInfo]]::new()
function Scan-Folder($dir, [string]$prefix) {
    $retained = $false
    foreach ($child in $dir.GetFileSystemInfos()) {
        $path = $prefix + $child.Name
        if ($KEEP_ANYWHERE -contains $child.Name -or $KEEP -contains $path) {
            $retained = $true
            continue
        }
        if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Cannot safely inspect a link or reparse point: $path"
        }
        if ($child -is [IO.DirectoryInfo]) {
            $start = $plan.Count
            if (Scan-Folder $child ($path + '/')) {
                $retained = $true
                continue
            }
            # Only move a whole directory if no protected descendant exists.
            $plan.RemoveRange($start, ($plan.Count - $start))
        }
        $plan.Add($child)
    }
    return $retained
}
$null = Scan-Folder $root ''
if (!$plan.Count) { Write-Host 'Nothing to clean up.'; return }
Write-Host "Target folder: $($root.FullName)"
Write-Host 'Move these items and all their contents to the Recycle Bin:'
foreach ($item in $plan) { Write-Host "  $($item.FullName)" }
if ((Read-Host 'Type YES to continue') -cne 'YES') { Write-Host 'Canceled.'; return }

# Refresh the plan after the confirmation prompt.
$preview = $plan
$plan = [Collections.Generic.List[IO.FileSystemInfo]]::new()
$null = Scan-Folder $root ''
if ($plan.Count -ne $preview.Count) { throw 'The cleanup list changed. Run again.' }
for ($i = 0; $i -lt $plan.Count; $i++) {
    if ($preview[$i].FullName -cne $plan[$i].FullName) { throw 'The cleanup list changed. Run again.' }
}

# Windows Shell IFileOperation. Request recycling and warn if recycling is unavailable.
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
[ComImport, Guid("947AAB5F-0A5C-4C13-B4D6-4BF7836FC9F8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IFileOperation {
    void Advise(IntPtr sink, out uint cookie);
    void Unadvise(uint cookie);
    void SetOperationFlags(uint flags);
    void SetProgressMessage(IntPtr s);
    void SetProgressDialog(IntPtr d);
    void SetProperties(IntPtr p);
    void SetOwnerWindow(IntPtr w);
    void ApplyPropertiesToItem(IntPtr i);
    void ApplyPropertiesToItems(IntPtr i);
    void RenameItem(IntPtr i, IntPtr n, IntPtr s);
    void RenameItems(IntPtr i, IntPtr n);
    void MoveItem(IntPtr i, IntPtr d, IntPtr n, IntPtr s);
    void MoveItems(IntPtr i, IntPtr d);
    void CopyItem(IntPtr i, IntPtr d, IntPtr n, IntPtr s);
    void CopyItems(IntPtr i, IntPtr d);
    void DeleteItem(IntPtr i, IntPtr s);
    void DeleteItems(IntPtr i);
    void NewItem(IntPtr d, uint a, IntPtr n, IntPtr t, IntPtr s);
    void PerformOperations();
    void GetAnyOperationsAborted([MarshalAs(UnmanagedType.Bool)] out bool aborted);
}
public static class Recycle {
    [DllImport("shell32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
    static extern int SHCreateItemFromParsingName(string path, IntPtr ctx, ref Guid iid, out IntPtr item);
    public static void Send(string[] paths) {
        var op = (IFileOperation)Activator.CreateInstance(Type.GetTypeFromCLSID(
            new Guid("3AD05575-8857-4850-9277-11B85BDB8E09")));
        try {
            op.SetOperationFlags(0x00080000 | 0x0040 | 0x4000);
            Guid iid = new Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE");
            foreach (string path in paths) {
                IntPtr item;
                Marshal.ThrowExceptionForHR(SHCreateItemFromParsingName(path, IntPtr.Zero, ref iid, out item));
                try { op.DeleteItem(item, IntPtr.Zero); }
                finally { Marshal.Release(item); }
            }
            op.PerformOperations();
            bool aborted;
            op.GetAnyOperationsAborted(out aborted);
            if (aborted) throw new OperationCanceledException();
        } finally { Marshal.ReleaseComObject(op); }
    }
}
'@
[Recycle]::Send([string[]]@($plan | ForEach-Object { $_.FullName }))
foreach ($item in $plan) {
    $item.Refresh()
    if ($item.Exists) { throw "Failed to move $($item.FullName)" }
}
Write-Host 'Done.'
