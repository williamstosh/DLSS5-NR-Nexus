using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using System.Threading;

namespace NexusSetup {
 internal sealed class NnmAssetPlan { internal string Name,Version,Status,Sha256; internal long Bytes,DownloadBytes; }
 internal sealed class NnmInstallProgress { internal string Phase,Item; internal long Bytes,Total; }
 internal sealed class NnmInstallPlan {
 internal string Exe,Version,OriginalApi,EffectiveApi,Architecture,Route,State,Startup,Reason,Confirmation;
 internal long RequiredBytes;
 internal List<NnmAssetPlan> Assets=new List<NnmAssetPlan>();
 internal IDictionary<string,object> Raw=new Dictionary<string,object>();
 internal string RequestedApi,GraphicsRoute,InstalledVersion,OwnerConfirmation;
 internal bool Native,NeedsHost;
 internal NnmRelease Release;
 internal NnmAsset Converter;
 }
 internal sealed class NnmInstallResult { internal bool Success; internal string Status,Reason; internal IDictionary<string,object> Raw; internal NnmInstallPlan Plan; }
 internal sealed class NnmInstallService {
 readonly NnmAssets assets;
 readonly string store,engineOverride;
 readonly bool privateOnly,testPrivateVulkan;
 readonly object gate=new object();
 string engine,shell;
 internal NnmInstallService(string cacheRoot=null,string testStoreRoot=null,string engineRoot=null,bool privateRuntimeOnly=false,string offlineAssets=null,bool testPrivateVulkan=false){
 store=testStoreRoot;engineOverride=engineRoot;privateOnly=privateRuntimeOnly;this.testPrivateVulkan=testPrivateVulkan;if(testPrivateVulkan&&String.IsNullOrWhiteSpace(store))throw new ArgumentException("Private Vulkan fixture option requires a test store.");
 assets=new NnmAssets(cacheRoot??Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"NR Nexus Manager","Cache"),offlineAssets,testStoreRoot!=null);
 }
 string EnsureEngine(){
 lock(gate){
 if(engine!=null)return engine;if(engineOverride!=null)return engine=Path.GetFullPath(engineOverride);
 var a=Assembly.GetExecutingAssembly();var files=new Dictionary<string,byte[]>();
 foreach(string name in a.GetManifestResourceNames().Where(n=>n.StartsWith("NNM.Engine.",StringComparison.Ordinal))){
 using(var s=a.GetManifestResourceStream(name))using(var m=new MemoryStream()){s.CopyTo(m);files.Add(name.Substring("NNM.Engine.".Length),m.ToArray());}}
 if(!files.ContainsKey("Bridge/Manage.ps1")||!files.ContainsKey("Vulkan/Manage.ps1"))throw new InvalidDataException("Installation engine is missing.");
 string key=NnmAssets.HashText(String.Join("|",files.OrderBy(f=>f.Key).Select(f=>f.Key+":"+NnmAssets.Hash(new MemoryStream(f.Value)))));
 engine=NnmAssets.Inside(assets.Root,"engine/"+key.ToLowerInvariant());
 foreach(var f in files){string path=NnmAssets.Inside(engine,f.Key);if(File.Exists(path)&&Same(NnmAssets.Hash(path),NnmAssets.Hash(new MemoryStream(f.Value))))continue;Directory.CreateDirectory(Path.GetDirectoryName(path));File.WriteAllBytes(path,f.Value);}
 return engine;
 }}
 string EnsureShell(Action<NnmInstallProgress> progress,CancellationToken ct){
 lock(gate){
 if(shell!=null)return shell;
 if(!privateOnly){string candidate=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),@"PowerShell\7\pwsh.exe");
 if(File.Exists(candidate)&&FileVersionInfo.GetVersionInfo(candidate).FileMajorPart>=7&&OfficialSetup.VerifyAuthenticode(candidate)==0)return shell=candidate;}
 return shell=assets.PrivateShell(progress,ct);
 }}
 IDictionary<string,object> Run(bool native,IEnumerable<string> args,Action<NnmInstallProgress> progress,CancellationToken ct){
 ct.ThrowIfCancellationRequested();string root=EnsureEngine(),exe=EnsureShell(progress,ct);ct.ThrowIfCancellationRequested();
 var all=new List<string>{"-NoLogo","-NoProfile","-NonInteractive","-File",Path.Combine(root,native?@"Vulkan\Manage.ps1":@"Bridge\Manage.ps1")};all.AddRange(args);all.Add("-Json");
 if(store!=null)all.AddRange(new[]{"-TestStoreRoot",store});
 string temp=NnmAssets.Inside(assets.Root,"temp");Directory.CreateDirectory(temp);
 var si=new ProcessStartInfo(exe,String.Join(" ",all.Select(GameManager.Quote))){WorkingDirectory=root,UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true,StandardOutputEncoding=Encoding.UTF8,StandardErrorEncoding=Encoding.UTF8};
 foreach(string v in new[]{"TEMP","TMP","TMPDIR"})si.EnvironmentVariables[v]=temp;
 si.EnvironmentVariables["PSModuleAnalysisCachePath"]=Path.Combine(temp,"ModuleAnalysisCache");si.EnvironmentVariables["POWERSHELL_TELEMETRY_OPTOUT"]="1";si.EnvironmentVariables["POWERSHELL_UPDATECHECK"]="Off";si.EnvironmentVariables.Remove("PSModulePath");
 using(var p=Process.Start(si)){var so=p.StandardOutput.ReadToEndAsync();var se=p.StandardError.ReadToEndAsync();p.WaitForExit();string output=so.GetAwaiter().GetResult(),err=se.GetAwaiter().GetResult();if(p.ExitCode!=0)throw new InvalidOperationException(String.IsNullOrWhiteSpace(err)?output:err);var data=NnmAssets.Json().DeserializeObject(output.Trim()) as IDictionary<string,object>;if(data==null)throw new InvalidDataException("Invalid installation response.");return data;}
 }
 List<string> BridgeArgs(string action,string exe,string api,string route,string package){
 var a=new List<string>{"-Action",action,"-GameExe",exe,"-Api",api??"Auto","-PackageRoot",package??EnsureEngine(),"-ConverterCache",NnmAssets.Inside(assets.Root,"converters")};if(!String.IsNullOrEmpty(route))a.AddRange(new[]{"-GraphicsRoute",route});return a;
 }
 List<string> NativeArgs(string action,string exe,string mode,string package){var args=new List<string>{"-Action",action,"-GameExe",exe,"-ManagedNative","-Mode",mode,"-PackageRoot",package??EnsureEngine()};if(testPrivateVulkan&&mode=="Vulkan")args.Add("-TestPrivateVulkan");return args;}
 static string Or(string a,string b){return String.IsNullOrWhiteSpace(a)?b:a;}
 static bool Same(string a,string b){return String.Equals(a,b,StringComparison.OrdinalIgnoreCase);}
 static bool Newer(string requested,string installed){Version a,b; if(!Version.TryParse((requested??"").Split('-')[0],out a)||!Version.TryParse((installed??"").Split('-')[0],out b))return false;int cmp=a.CompareTo(b);return cmp>0||(cmp==0&&!requested.Contains("-")&&installed.Contains("-"));}
 static long Long(string v){long n;return Int64.TryParse(v,out n)?n:0;}
 void Asset(NnmInstallPlan p,NnmAsset a){if(a!=null&&!p.Assets.Any(x=>Same(x.Sha256,a.Sha256)))p.Assets.Add(assets.Describe(a));}
 NnmInstallPlan Inspect(string exe,string api,string route,Action<NnmInstallProgress> progress,CancellationToken ct){
 exe=Path.GetFullPath(exe); NnmAssets.Report(progress,"Inspect",Path.GetFileName(exe));
 var b=Run(false,BridgeArgs("Inspect",exe,api,route,null),progress,ct);var n=Run(true,NativeArgs("Status",exe,"DX",null),progress,ct);
 var g=b.Obj("graphicsPlan");var i=b.Obj("installation");string bs=i.Str("status"),ns=n.Str("status"),selected=b.Str("selectedApi");
 var p=new NnmInstallPlan{Exe=exe,RequestedApi=api??"Auto",GraphicsRoute=route,OriginalApi=Or(g.Str("original"),selected),EffectiveApi=Or(g.Str("renderer"),selected),Architecture=b.Str("bits")=="64"?"x64":"x86",Route=Or(g.Str("route"),b.Str("route")),State="NotInstalled",Startup="Normal",Reason=g.Str("message")};
 foreach(var kv in i??new Dictionary<string,object>())p.Raw[kv.Key]=kv.Value;p.Raw["inspection"]=b;p.Raw["nativeStatus"]=n;
 bool hb=bs=="Installed"||bs=="Incomplete"||bs=="Pending",hn=ns=="Installed"||ns=="Incomplete"||ns=="Pending";
 p.Native=!hb&&(hn||b.Str("route")=="NativeX64"||(b.Str("bits")=="64"&&(g.Str("route")==""||g.Str("route")=="native")&&(selected=="D3D11"||selected=="D3D12"||selected=="Vulkan")));
 if(p.Native){p.Raw.Remove("sourceConfig");p.Raw.Remove("carrierConfig");foreach(var kv in n)p.Raw[kv.Key]=kv.Value;p.Route=n.Str("mode")=="Vulkan"||selected=="Vulkan"?"NativeVulkan":"NativeDX";p.Startup=Or(n.Str("startup"),"Normal");p.InstalledVersion=n.Str("version");p.State=Or(ns,"NotInstalled");}
 else{if(hb&&g.Str("action")=="needs-choice"&&!String.IsNullOrEmpty(i.Str("api"))){p.EffectiveApi=i.Str("api");p.Reason=null;}p.Startup=Or(i.Str("startup"),Or(g.Str("startup"),"Normal"));if(p.Startup=="Standard")p.Startup="Normal";p.InstalledVersion=i.Str("version");p.State=Or(bs,"NotInstalled");}
 if(hb&&hn){p.State="Conflict";p.Reason="Multiple installation routes.";}
 else if(b.Flag("banned")||b.Str("route")=="Blocked"){p.State="Unsupported";p.Reason="Blocked by compatibility list.";}
 else if(bs=="RhiManaged"||!String.IsNullOrEmpty(b.Str("rhiMethod"))){p.State="RhiManaged";p.Reason="Manage this installation in RHI.";}
 else if(!hb&&!hn){
 if(g.Str("action")=="conflict")p.State="Conflict";
 else if(g.Str("action")=="needs-choice"||b.Str("route")=="SelectApi")p.State="NeedsChoice";
 else if(g.Str("action")=="unsupported")p.State="Unsupported";
 else if(bs=="External"||ns=="External"){p.State="External";p.Reason="Existing unmanaged Nexus files.";}}
 if(p.Native&&!new[]{"RhiManaged","Conflict","Unsupported","External","Pending"}.Contains(p.State)){var host=Run(true,NativeArgs("HostPlan",exe,p.Route=="NativeVulkan"?"Vulkan":"DX",null),progress,ct);p.Raw["hostPlan"]=host;if(host.Str("status")!="Ready"){p.State="Conflict";p.Reason=host.Str("reason");}p.Startup=Or(host.Str("startup"),p.Startup);p.NeedsHost=Same(host.Obj("host").Str("action"),"Install");}
 var c=g.Obj("asset");if(g.Str("action")=="install"&&c!=null)p.Converter=new NnmAsset(c.Str("name"),c.Str("version"),c.Str("url"),c.Str("sha256"),Long(c.Str("bytes")));
 p.Raw["installedVersion"]=p.InstalledVersion; p.Confirmation=NnmAssets.HashText(String.Join("|",new[]{b.Str("targetToken"),n.Str("targetToken"),p.Raw.Obj("hostPlan").Str("targetToken"),p.State,p.Route,p.InstalledVersion,p.EffectiveApi}));p.OwnerConfirmation=p.Confirmation;return p;
 }
 internal NnmInstallResult Status(string exe,Action<NnmInstallProgress> progress=null,CancellationToken cancellation=default(CancellationToken)){
 try{var p=Inspect(exe,"Auto",null,progress,cancellation);if(p.State=="Installed"){lock(gate){p.Release=assets.Release(null,cancellation);}p.Version=p.Release.Version;if(Newer(p.Version,p.InstalledVersion))p.State="UpdateAvailable";else if(Newer(p.InstalledVersion,p.Version))p.Version=p.InstalledVersion;}return Result(p,true,p.State,p.Reason,p.Raw);}catch(Exception e){return Result(null,false,"Error",e.Message,null);}}
 internal NnmInstallPlan Plan(string exe,string version=null,string api="Auto",string graphicsRoute=null,Action<NnmInstallProgress> progress=null,CancellationToken cancellation=default(CancellationToken)){
  var p=Inspect(exe,api,graphicsRoute,progress,cancellation);
 bool latest=String.IsNullOrWhiteSpace(version)||Same(version,"latest");
 if(p.State=="Pending"){p.Version=p.InstalledVersion;return p;}
 try{lock(gate){p.Release=assets.Release(version,cancellation);}}
 catch(OperationCanceledException){throw;}
 catch(Exception e){if(!(p.State=="Installed"||p.State=="Incomplete"))throw;p.Version=p.InstalledVersion;p.Reason=e.Message;return p;}
 p.Version=p.Release.Version;
 if(latest&&Newer(p.InstalledVersion,p.Version)&&(p.State=="Installed"||p.State=="Incomplete")){
     p.Version=p.InstalledVersion;p.Release=null;p.Reason="No verified release metadata for this installed version.";return p;
 }
 if(p.State=="Installed"&&(Newer(p.Version,p.InstalledVersion)||(!String.IsNullOrWhiteSpace(version)&&!Same(version,"latest")&&!Same(p.InstalledVersion,p.Version))))p.State="UpdateAvailable";
 if(new[]{"NotInstalled","Incomplete","UpdateAvailable"}.Contains(p.State)){Asset(p,p.Release.Manifest);Asset(p,assets.ChooseBase(p.Release,!p.Native));if(!p.Native)Asset(p,p.Release.Bridge);if(p.NeedsHost||!p.Native)Asset(p,NnmAssets.Official);Asset(p,p.Converter);p.RequiredBytes=p.Assets.Sum(a=>a.DownloadBytes);}
 p.Confirmation=NnmAssets.HashText(p.Confirmation+"|"+p.Release.Identity);return p;
 }
 static NnmInstallResult Result(NnmInstallPlan p,bool success,string status,string reason,IDictionary<string,object> raw){return new NnmInstallResult{Plan=p,Success=success,Status=status,Reason=reason,Raw=raw??new Dictionary<string,object>()};}
 internal NnmInstallResult Execute(NnmInstallPlan plan,string operation,Action<NnmInstallProgress> progress=null,CancellationToken cancellation=default(CancellationToken),string sharedToken=null){
 try{if(plan==null)throw new ArgumentNullException("plan");bool install=Same(operation,"Install")||Same(operation,"Update"),recover=Same(operation,"Recover"),uninstall=Same(operation,"Uninstall");if(!install&&!recover&&!uninstall)throw new ArgumentException("Unknown operation.");
 var p=install?Plan(plan.Exe,plan.Version,plan.RequestedApi,plan.GraphicsRoute,progress,cancellation):Inspect(plan.Exe,plan.RequestedApi,plan.GraphicsRoute,progress,cancellation);
 if((install?p.Confirmation!=plan.Confirmation:p.OwnerConfirmation!=plan.OwnerConfirmation))return Result(p,false,"PlanChanged","Review changed installation state.",p.Raw);
 if(new[]{"RhiManaged","External","Conflict","NeedsChoice","Unsupported"}.Contains(p.State))return Result(p,false,p.State,p.Reason,p.Raw);
 if(p.State=="Pending"&&!recover)return Result(p,false,"Pending","Recover this installation first.",p.Raw);
 if(install&&p.State=="Installed"||uninstall&&p.State=="NotInstalled"||recover&&p.State!="Pending")return Result(p,true,p.State,"No change needed.",p.Raw);
 string package=null,setup=null,archive=null;
 if(install){if(p.Release==null)return Result(p,false,"Error","No verified release metadata for this installed version.",p.Raw);package=assets.PreparePackage(p.Release,!p.Native,EnsureEngine(),progress,cancellation);if(p.NeedsHost||!p.Native)setup=assets.Acquire(NnmAssets.Official,progress,cancellation);if(p.Converter!=null)archive=assets.Acquire(p.Converter,progress,cancellation);}
 var confirmed=install?Plan(plan.Exe,plan.Version,plan.RequestedApi,plan.GraphicsRoute,progress,cancellation):Inspect(plan.Exe,plan.RequestedApi,plan.GraphicsRoute,progress,cancellation);if(install?confirmed.Confirmation!=plan.Confirmation:confirmed.OwnerConfirmation!=plan.OwnerConfirmation)return Result(confirmed,false,"PlanChanged","Game changed during preparation.",confirmed.Raw);
 NnmAssets.Report(progress,"Install",operation);cancellation.ThrowIfCancellationRequested();IDictionary<string,object> raw;
 if(p.Native){string mode=p.Route=="NativeVulkan"?"Vulkan":"DX",op=install?"Install":"Uninstall";
 if(recover)raw=Run(true,NativeArgs("Recover",p.Exe,mode,package),progress,cancellation);
 else{var a=NativeArgs("Plan",p.Exe,mode,package);a.AddRange(new[]{"-Operation",op});if(setup!=null)a.AddRange(new[]{"-OfficialSetupPath",setup});var preview=Run(true,a,progress,cancellation);if(String.IsNullOrEmpty(preview.Str("token")))return Result(p,false,Or(preview.Str("status"),"Conflict"),preview.Str("reason"),preview);if(preview.Flag("requiresSharedConfirmation")){if(String.IsNullOrEmpty(sharedToken))return Result(p,false,"NeedsConfirmation","The selected path is shared.",preview);if(sharedToken!=preview.Str("token"))return Result(p,false,"PlanChanged","The shared destination changed; review it again.",preview);a.Add("-ConfirmSharedPath");}a[1]="Apply";a.AddRange(new[]{"-ExpectedPlan",preview.Str("token"),"-Yes","-UpgradeExisting"});raw=Run(true,a,progress,cancellation);}}
 else{string action=recover?"Recover":uninstall?"Uninstall":p.State=="NotInstalled"?"Install":"Update";var a=BridgeArgs(action,p.Exe,p.RequestedApi,p.GraphicsRoute,package);if(setup!=null)a.AddRange(new[]{"-OfficialSetupPath",setup});if(archive!=null)a.AddRange(new[]{"-ConverterArchive",archive});a.Add("-AcceptDependencies");if(recover)raw=Run(false,a,progress,cancellation);else{var preview=Run(false,a.Concat(new[]{"-WhatIf"}),progress,cancellation);if(String.IsNullOrEmpty(preview.Str("token")))return Result(p,false,Or(preview.Str("action"),"Conflict"),preview.Str("message"),preview);a.AddRange(new[]{"-ExpectedPlan",preview.Str("token")});raw=Run(false,a,progress,cancellation);}}
 var s=Inspect(p.Exe,p.RequestedApi,p.GraphicsRoute,progress,CancellationToken.None);s.Raw["operationResult"]=raw;
 // A removed bridge no longer supplies a renderer hint for a delayed-import game.
 // The verified removal of its ownership record is independent of the next install choice.
 bool removedAmbiguous=uninstall&&!p.Native&&s.State=="NeedsChoice"&&raw.Str("action")=="Uninstall"&&
     s.Raw.Obj("inspection").Obj("installation").Str("status")=="NotInstalled"&&(s.Architecture=="x86"||s.Raw.Obj("nativeStatus").Str("status")=="NotInstalled");
 bool ok=install?s.State=="Installed":uninstall?s.State=="NotInstalled"||removedAmbiguous:s.State!="Pending";
 return Result(s,ok,removedAmbiguous?"NotInstalled":s.State,ok?"":Or(raw.Str("message"),s.Reason),s.Raw);
 }catch(OperationCanceledException){return Result(plan,false,"Cancelled","Cancelled before game files were changed.",null);}catch(Exception e){return Result(plan,false,"Error",e.Message,null);}}
 internal NnmInstallResult Launch(NnmInstallPlan plan,Action<NnmInstallProgress> progress=null,CancellationToken cancellation=default(CancellationToken)){
 try{var p=Inspect(plan.Exe,plan.RequestedApi,plan.GraphicsRoute,progress,cancellation);if(p.State!="Installed")return Result(p,false,p.State,p.Reason,p.Raw);IDictionary<string,object> launch;if(p.Startup=="LaunchVulkan"||p.Startup=="PrivateVulkan")launch=Run(false,BridgeArgs("LaunchVulkan",p.Exe,p.RequestedApi,p.GraphicsRoute,null),progress,cancellation);else if(p.Startup=="LaunchNativeVulkan")launch=Run(true,NativeArgs("LaunchNativeVulkan",p.Exe,"Vulkan",null),progress,cancellation);else{cancellation.ThrowIfCancellationRequested();using(var proc=Process.Start(new ProcessStartInfo(p.Exe){WorkingDirectory=Path.GetDirectoryName(p.Exe),UseShellExecute=true})){if(proc==null)return Result(p,false,"Error","No game process was created.",p.Raw);launch=new Dictionary<string,object>{{"pid",proc.Id},{"exe",p.Exe},{"status","Launched"}};}}p.Raw["launchResult"]=launch;p.Raw["pid"]=Long(launch.Str("pid"));if(Long(launch.Str("pid"))<=0)return Result(p,false,Or(launch.Str("status"),"Error"),Or(launch.Str("reason"),"No game process was created."),p.Raw);return Result(p,true,"Launched","",p.Raw);}catch(Exception e){return Result(plan,false,"Error",e.Message,null);}}
 }
}
