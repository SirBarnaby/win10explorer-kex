<#
.SYNOPSIS
 Runs Sandbox lab stages on a fresh guest, start to finish, with no one at the
 keyboard: start the guest, run the stages, file the records, close the guest.

.DESCRIPTION
 Host side. The guest is the renderer-production lab (Renderer.wsb), whose
 logon script (Proof-Guest.ps1) polls results\request.json.

 1. Refuses to start while another Sandbox runs (it asks an earlier lab guest
    to close itself first).
 2. Moves the old contents of the results folder to results-archive\<time>, so
    no record from an earlier guest can be mistaken for this run's.
 3. Starts Windows Sandbox on a desktop of its own that is never shown, in a
    job that ends the guest if this script ends for any reason.
 4. Waits for ready.json and checks that every guest component matches the host.
 5. Runs the whole suite (-Stages all) or only the named stages, and prints each
    stage result as it lands.
 6. Copies the results folder to -EvidenceDirectory, with lab-run.json: timings,
    stage results and the hashes of every binary and script the guest used.
 7. Asks the guest to close itself (Close-Guest.ps1) and waits until it is gone.

 The owner's desk is never touched: the Windows Sandbox client runs on its own
 Windows desktop (CreateDesktop), not on the one the owner sees. Windows gives
 the pointer and the keys only to the desktop that is shown, so the client can
 neither move the owner's pointer nor get the owner's keys, and no window of it
 ever appears. The guest's simulated input stays inside the guest. If a Sandbox
 window shows up on the visible desktop after all, the guest is ended at once.

 Exit code: 0 all stages passed, 1 a stage failed, 2 the lab itself failed.

.EXAMPLE
 .\sandbox\Invoke-LabRun.ps1 -Stages final-combined,caption-ink -EvidenceDirectory evidence\lab-speed\try1
#>
param(
 [string[]]$Stages=@('all'),
 [Parameter(Mandatory)][string]$EvidenceDirectory,
 [int]$ReadyTimeoutSeconds=300,
 # The guest enforces each stage's own limit (up to 25 min); this is the
 # host's last line of defence if the guest stops answering altogether.
 [int]$RunTimeoutMinutes=90,
 [switch]$KeepGuest
)
$ErrorActionPreference='Stop'
$lab=Join-Path $PSScriptRoot '..\evidence\header-rebuild-20261104\renderer-production\guest-20261109'|Resolve-Path|Select-Object -ExpandProperty Path
$payload="$lab\payload";$results="$lab\results";$wsb="$lab\Renderer.wsb"
$known='setup-rehearsal','final-combined','setup-self-test','strip-switching','strip-overflow','strip-reorder','strip-drag','strip-timing','renderer-modes','caption-ink','options','footprint','starter','migration','keepalive'
$full=$Stages.Count-eq 1-and $Stages[0]-eq 'all'
if(-not $full){$unknown=@($Stages|Where-Object {$_-notin $known});if($unknown.Count){throw "Unknown stage(s): $($unknown-join ', '). Known: $($known-join ', ')"}}
$EvidenceDirectory=[IO.Path]::GetFullPath((Join-Path (Get-Location) $EvidenceDirectory))
if(Test-Path $EvidenceDirectory){throw "Evidence directory already exists: $EvidenceDirectory"}

Add-Type -TypeDefinition @'
using System;using System.Collections.Generic;using System.ComponentModel;using System.Runtime.InteropServices;
namespace Lab{public static class Desk{
 delegate bool EnumProc(IntPtr h,IntPtr l);
 [StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)] struct Startup{public int cb;public string reserved,desktop,title;public int x,y,cx,cy,xc,yc,fill,flags;public short show,cbr;public IntPtr r2,i,o,e;}
 [StructLayout(LayoutKind.Sequential)] struct Process{public IntPtr process,thread;public int pid,tid;}
 [StructLayout(LayoutKind.Sequential)] struct Limits{public long t1,t2;public uint flags;public UIntPtr w1,w2;public uint active;public UIntPtr affinity;public uint priority,scheduling;
  public ulong io1,io2,io3,io4,io5,io6;public UIntPtr m1,m2,m3,m4;}
 [DllImport("user32.dll",CharSet=CharSet.Unicode,SetLastError=true)] static extern IntPtr CreateDesktopW(string name,IntPtr a,IntPtr b,int flags,uint access,IntPtr s);
 [DllImport("user32.dll",CharSet=CharSet.Unicode,SetLastError=true)] static extern IntPtr OpenDesktopW(string name,int flags,bool inherit,uint access);
 [DllImport("user32.dll",SetLastError=true)] static extern bool EnumDesktopWindows(IntPtr d,EnumProc f,IntPtr l);
 [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
 [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
 [DllImport("kernel32.dll",CharSet=CharSet.Unicode,SetLastError=true)] static extern bool CreateProcessW(string app,System.Text.StringBuilder line,IntPtr a,IntPtr b,bool inherit,uint flags,IntPtr env,string dir,ref Startup s,out Process p);
 [DllImport("kernel32.dll",SetLastError=true)] static extern IntPtr CreateJobObjectW(IntPtr a,IntPtr name);
 [DllImport("kernel32.dll",SetLastError=true)] static extern bool SetInformationJobObject(IntPtr j,int c,ref Limits l,int n);
 [DllImport("kernel32.dll",SetLastError=true)] static extern bool AssignProcessToJobObject(IntPtr j,IntPtr p);
 [DllImport("kernel32.dll")] static extern uint ResumeThread(IntPtr t);
 [DllImport("kernel32.dll")] static extern bool TerminateProcess(IntPtr p,uint code);
 [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
 static IntPtr lab,shown,job; // Held until this process ends.
 static IntPtr Need(IntPtr h){if(h==IntPtr.Zero)throw new Win32Exception();return h;}
 static void Need(bool ok){if(!ok)throw new Win32Exception();}
 // keep: the guest outlives this process.
 public static int Start(string line,bool keep){
  if(shown==IntPtr.Zero)shown=Need(OpenDesktopW("Default",0,false,0x41)); // DESKTOP_READOBJECTS|DESKTOP_ENUMERATE
  if(lab==IntPtr.Zero)lab=Need(CreateDesktopW("KexLab",IntPtr.Zero,IntPtr.Zero,0,0x10000000,IntPtr.Zero));
  var s=new Startup();s.cb=Marshal.SizeOf(typeof(Startup));s.desktop="WinSta0\\KexLab";Process p;
  var text=new System.Text.StringBuilder(line);
  // Suspended, out of the caller's job where that is allowed.
  if(!CreateProcessW(null,text,IntPtr.Zero,IntPtr.Zero,false,0x01000004,IntPtr.Zero,null,ref s,out p))
   Need(CreateProcessW(null,new System.Text.StringBuilder(line),IntPtr.Zero,IntPtr.Zero,false,4,IntPtr.Zero,null,ref s,out p));
  try{
   if(!keep){
    if(job==IntPtr.Zero){job=Need(CreateJobObjectW(IntPtr.Zero,IntPtr.Zero));var l=new Limits();l.flags=0x2000;Need(SetInformationJobObject(job,9,ref l,Marshal.SizeOf(typeof(Limits))));} // KILL_ON_JOB_CLOSE
    Need(AssignProcessToJobObject(job,p.process));
   }
   ResumeThread(p.thread);
  }catch{TerminateProcess(p.process,1);throw;}
  finally{CloseHandle(p.thread);CloseHandle(p.process);}
  return p.pid;
 }
 static int Count(IntPtr desktop,int[] pids){
  int n=0;var set=new HashSet<int>(pids);
  EnumDesktopWindows(desktop,(h,l)=>{uint pid;GetWindowThreadProcessId(h,out pid);if(set.Contains((int)pid)&&IsWindowVisible(h))n++;return true;},IntPtr.Zero);
  return n;
 }
 public static int OnLab(int[] pids){return Count(lab,pids);}
 public static int OnShown(int[] pids){return Count(shown,pids);}
}}
'@
# No guest window may ever be on the desktop the owner sees.
function Assert-DeskFree{
 if([Lab.Desk]::OnShown([int[]]@(Get-Guest|ForEach-Object Id))){
  Stop-LabGuest;$record.guestWindowOnOwnersDesktop=$true;throw 'A Windows Sandbox window came up on the visible desktop; the guest was ended at once.'
 }
}
function Say([string]$text){Write-Host ('[{0}] {1}' -f (Get-Date).ToString('HH:mm:ss'),$text)}
function Get-Guest{@(Get-Process -Name WindowsSandbox,WindowsSandboxClient -ErrorAction SilentlyContinue)}
# Ends this lab's guest, and no other, without asking it.
function Stop-LabGuest{
 foreach($g in @(Get-CimInstance Win32_Process -Filter "Name='WindowsSandbox.exe'"|Where-Object {$_.CommandLine-and $_.CommandLine.Contains($wsb)})){
  Get-CimInstance Win32_Process -Filter "Name='WindowsSandboxClient.exe'"|Where-Object ParentProcessId -eq $g.ProcessId|ForEach-Object {Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue}
  Stop-Process -Id $g.ProcessId -Force -ErrorAction SilentlyContinue
 }
 [void](Wait-GuestGone 20)
}
# The guest reads request.json as soon as it appears: write it whole, then rename.
function Send-Request([string]$file){
 $temp="$results\request.tmp"
 ([ordered]@{action='script';file=$file}|ConvertTo-Json)|Set-Content $temp -Encoding UTF8
 Move-Item $temp "$results\request.json" -Force
}
function Wait-GuestGone([int]$seconds){
 $deadline=(Get-Date).AddSeconds($seconds)
 while((Get-Date)-lt $deadline){if(-not(Get-Guest).Count){return $true};Start-Sleep -Seconds 1}
 -not(Get-Guest).Count
}
function Close-LabGuest{
 if(-not(Get-Guest).Count){return 0}
 $start=Get-Date;Send-Request 'Close-Guest.ps1'
 if(Wait-GuestGone 120){return [int]((Get-Date)-$start).TotalSeconds}
 -1
}
function Get-Hashes([string]$directory,[string[]]$include){
 $map=[ordered]@{}
 Get-ChildItem $directory -File -Include $include -Recurse:$false -ErrorAction SilentlyContinue|Sort-Object Name|
  ForEach-Object {$map[$_.Name]=(Get-FileHash $_.FullName).Hash}
 $map
}

$timing=[ordered]@{started=(Get-Date).ToString('o')}
$record=[ordered]@{stages=if($full){'all'}else{$Stages};evidence=$EvidenceDirectory;timing=$timing}
$exit=2
try{
 # 1. One guest at a time.
 if((Get-Guest).Count){
  if(Test-Path "$results\ready.json"){Say 'A lab guest is still running; asking it to close.';if((Close-LabGuest)-lt 0){throw 'The running guest did not close. Close the Windows Sandbox window, then run this again.'}}
  else{throw 'Another Windows Sandbox is running. Close it, then run this again.'}
 }
 # 2. Start from an empty results folder.
 $old=@(Get-ChildItem $results -Force)
 if($old.Count){$archive="$lab\results-archive\$((Get-Date).ToString('yyyyMMdd-HHmmss'))";New-Item -ItemType Directory $archive -Force|Out-Null;$old|Move-Item -Destination $archive;Say "Moved $($old.Count) earlier result item(s) to $archive"}
 # 3. Fresh guest, on its own desktop.
 $null=[Lab.Desk]::Start("`"$env:WINDIR\System32\WindowsSandbox.exe`" `"$wsb`"",[bool]$KeepGuest)
 $launched=Get-Date;Say 'Guest starting on its own desktop.'
 # 3b. Its window has to be there, and not on the owner's desktop.
 $hidden=$false
 while(-not $hidden-and((Get-Date)-$launched).TotalSeconds-lt 60){
  Assert-DeskFree;$hidden=[Lab.Desk]::OnLab([int[]]@(Get-Guest|ForEach-Object Id))-gt 0
  if(-not $hidden){Start-Sleep -Milliseconds 100}
 }
 if(-not $hidden){Stop-LabGuest;throw 'The Windows Sandbox window did not come up on the lab desktop; the guest was ended.'}
 $record.guestWindowOffDesktop=$true;Say 'Sandbox window is off the visible desktop.'
 # 4. Ready, with the exact component image.
 $ready=$null
 while(((Get-Date)-$launched).TotalSeconds-lt $ReadyTimeoutSeconds){
  Assert-DeskFree
  if(Test-Path "$results\ready.json"){try{$ready=Get-Content "$results\ready.json" -Raw|ConvertFrom-Json;break}catch{}}
  Start-Sleep -Seconds 2
 }
 if(-not $ready){throw "The guest was not ready after $ReadyTimeoutSeconds s."}
 if(-not $ready.ready){throw "The guest failed to start the lab: $($ready.error)"}
 $mismatch=@($ready.components|Where-Object {-not $_.matchesHost})
 if($mismatch.Count){throw "Guest components differ from the host: $(($mismatch.path)-join ', '). See docs/solutions on the component gate."}
 $timing.readySeconds=[int]((Get-Date)-$launched).TotalSeconds;Say "Guest ready after $($timing.readySeconds) s; components match the host."
 # 5. Run.
 $dispatched=Get-Date
 if($full){Send-Request 'Run-U10Suite.ps1';$summaryPattern='u10-suite.json'}
 else{Set-Content "$results\rerun-stages.txt" $Stages -Encoding UTF8;Send-Request 'Run-U10Rerun.ps1';$summaryPattern='u10-suite-rerun-*.json'}
 Say "Running $(if($full){'the full suite'}else{$Stages-join ', '})."
 $summary=$null;$reported=0;$lastBeat=Get-Date
 while($true){
  if(((Get-Date)-$dispatched).TotalMinutes-gt $RunTimeoutMinutes){throw "No complete suite after $RunTimeoutMinutes min."}
  if(Test-Path "$results\request-error.json"){throw "The guest refused the request: $((Get-Content "$results\request-error.json" -Raw|ConvertFrom-Json).error)"}
  if(-not(Get-Guest).Count){throw 'The guest closed during the run.'}
  Assert-DeskFree
  $file=Get-ChildItem $results -Filter $summaryPattern -File|Where-Object LastWriteTime -ge $dispatched.AddSeconds(-2)|Sort-Object LastWriteTime -Descending|Select-Object -First 1
  if($file){try{$summary=Get-Content $file.FullName -Raw|ConvertFrom-Json}catch{$summary=$null}}
  if($summary){
   foreach($stage in @($summary.stages)[$reported..(@($summary.stages).Count-1)]|Where-Object {$_}){
    Say ('{0,-16} {1,5} s  {2}' -f $stage.name,$stage.seconds,$(if($stage.error){"FAILED: $($stage.error)"}else{'passed'}));$reported++;$lastBeat=Get-Date
   }
   if($summary.complete){break}
  }
  if(((Get-Date)-$lastBeat).TotalSeconds-ge 60){Say "  still running ($reported stage(s) done, $([int]((Get-Date)-$dispatched).TotalMinutes) min)";$lastBeat=Get-Date}
  Start-Sleep -Seconds 3
 }
 $timing.suiteSeconds=[int]((Get-Date)-$dispatched).TotalSeconds;$timing.settle=$summary.settle
 $failed=@($summary.stages|Where-Object error)
 $record.summaryFile=$file.Name;$record.stageResults=$summary.stages
 $record.passed=-not $failed.Count-and @($summary.stages).Count-gt 0
 $exit=if($record.passed){0}else{1}
}catch{
 $record.labError=$_.Exception.Message;Say "LAB ERROR: $($_.Exception.Message)"
}finally{
 # 6. File the records, whatever happened.
 $record.guestComponents=if($ready){$ready.components}else{$null}
 $record.binaries=[ordered]@{final=Get-Hashes "$payload\final" '*.exe','*.dll';proof=Get-Hashes "$payload\proof" '*.exe','*.dll'}
 $record.scripts=Get-Hashes $payload '*.ps1','*.py'
 New-Item -ItemType Directory $EvidenceDirectory -Force|Out-Null
 & robocopy.exe $results "$EvidenceDirectory\results" /E /R:1 /W:1 /NFL /NDL /NJH /NJS /NP|Out-Null
 # 7. Close the guest.
 if(-not $KeepGuest){$timing.closeSeconds=Close-LabGuest;if($timing.closeSeconds-lt 0){Stop-LabGuest;Say 'The guest did not close by itself within 2 min; it was ended.'}}
 $timing.finished=(Get-Date).ToString('o');$timing.totalSeconds=[int]((Get-Date)-[datetime]$timing.started).TotalSeconds
 $record.exitCode=$exit
 $record|ConvertTo-Json -Depth 8|Set-Content "$EvidenceDirectory\lab-run.json" -Encoding UTF8
 Say "Done in $([math]::Round($timing.totalSeconds/60,1)) min: $(switch($exit){0{'all stages passed'}1{'a stage failed'}default{'lab error'}}). Records: $EvidenceDirectory"
}
exit $exit
