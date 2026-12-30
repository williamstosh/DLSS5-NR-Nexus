using System;
using System.IO;
using System.Linq;
using System.Collections.Generic;
using System.Threading;
using System.Diagnostics;
namespace NexusSetup {
    class InstallAcceptance {
        static int tests;
        static string version="2.3.0";
        static void Check(bool condition,string name) {
            if(!condition)throw new Exception("FAILED "+name);
            tests++;Console.WriteLine("PASS "+name);
        }
        static Dictionary<string,string> Snapshot(string dir) {
            return Directory.GetFiles(dir,"*",SearchOption.AllDirectories).ToDictionary(p=>p,p=>NnmAssets.Hash(p));
        }
        static bool Equal(Dictionary<string,string> a,Dictionary<string,string> b) {
            return a.Count==b.Count&&a.All(x=>b.ContainsKey(x.Key)&&b[x.Key]==x.Value);
        }
        static void Test(NnmInstallService manager,string exe,bool native,bool vulkan=false) {
            string dir=Path.GetDirectoryName(exe);var before=Snapshot(dir);
            var status=manager.Status(exe);Check(status.Success&&status.Status=="NotInstalled","clean status: "+status.Status+" "+status.Reason);
            var plan=manager.Plan(exe,version);Check(plan.State=="NotInstalled"&&plan.Native==native,"correct route");
            Check(Equal(before,Snapshot(dir)),"preview zero game changes");
            if(vulkan)Check(plan.Route=="NativeVulkan"&&plan.Startup=="LaunchNativeVulkan"&&plan.NeedsHost,"private Vulkan route and startup");
            var stop=new CancellationTokenSource();stop.Cancel();
            var cancelled=manager.Execute(plan,"Install",null,stop.Token);
            Check(!cancelled.Success&&Equal(before,Snapshot(dir)),"cancel zero game changes");
            var r=manager.Execute(plan,"Install");
            Check(r.Success&&r.Status=="Installed","actual installation "+r.Reason);
            Check(File.Exists(Path.Combine(dir,native?"renodx-dlss5.addon64":"renodx-dlss5-bridge.addon32")),"correct addon");
            Check(native?!Directory.Exists(Path.Combine(dir,"NR-Nexus-Carrier")):File.Exists(Path.Combine(dir,"ddraw.dll")),"correct direct or converter route");
            if(vulkan)Check(File.Exists(Path.Combine(dir,"NR-Nexus-Vulkan","ReShade64.dll"))&&File.Exists(Path.Combine(dir,"NR-Nexus-Vulkan","ReShade64.json")),"official private Vulkan layer");
            var installed=Snapshot(dir);var again=manager.Plan(exe,version);
            Check(again.State=="Installed"&&again.Raw.Str("installedVersion")==version&&again.Raw.Str("installedAddonSha256").Length==64,"actual owned version metadata");
            Check(native ? File.Exists(again.Raw.Str("config"))&&String.IsNullOrEmpty(again.Raw.Str("sourceConfig"))&&String.IsNullOrEmpty(again.Raw.Str("carrierConfig")) : File.Exists(again.Raw.Str("sourceConfig"))&&File.Exists(again.Raw.Str("carrierConfig")),"configuration owner matches installed runtime route");
            var noop=manager.Execute(again,"Update");
            Check(noop.Success&&Equal(installed,Snapshot(dir)),"same-version update zero game changes");
            var remove=manager.Execute(again,"Uninstall");
            Check(remove.Success&&remove.Status=="NotInstalled","actual uninstall "+remove.Reason);
            Check(Equal(before,Snapshot(dir)),"byte-identical baseline restored");
        }
        static void TestPublishedUpgrade(NnmInstallService manager,string exe) {
            string dir=Path.GetDirectoryName(exe),ini=Path.Combine(dir,"ReShade.ini");
            var original="[RenoDX.DLSS5]\r\nNRIntensity=0.43\r\nNNMTestUnknown=retained\r\n";
            File.WriteAllText(ini,original);var before=Snapshot(dir);
            var oldPlan=manager.Plan(exe,"2.3.0");
            Check(oldPlan.State=="NotInstalled"&&manager.Execute(oldPlan,"Install").Success,"published version installation before upgrade");
            var installed=manager.Plan(exe,"2.3.0");
            var oldHash=installed.Raw.Str("installedAddonSha256");
            Check(installed.Raw.Str("installedVersion")=="2.3.0"&&oldHash.Length==64,"published version identity");
            var candidate=manager.Plan(exe,version);
            Check(candidate.State=="UpdateAvailable"&&candidate.Version==version,"explicit newer candidate is update available");
            var upgraded=manager.Execute(candidate,"Update");
            Check(upgraded.Success&&upgraded.Status=="Installed","actual cross-version update "+upgraded.Reason);
            var after=manager.Plan(exe,version);
            Check(after.Raw.Str("installedVersion")==version&&after.Raw.Str("installedAddonSha256").Length==64&&after.Raw.Str("installedAddonSha256")!=oldHash,"actual new addon version and digest");
            var text=File.ReadAllText(ini);
            Check(text.Contains("NRIntensity=0.43")&&text.Contains("NNMTestUnknown=retained"),"upgrade preserves existing settings and unknown keys");
            var remove=manager.Execute(after,"Uninstall");
            Check(remove.Success&&remove.Status=="NotInstalled"&&Equal(before,Snapshot(dir)),"cross-version uninstall restores original file hashes");
        }
        static string Run(string shell,string script,string[] args,string temp,int expected) {
            var command=new[]{"-NoLogo","-NoProfile","-NonInteractive","-File",script}.Concat(args).Concat(new[]{"-Json"});
            var start=new ProcessStartInfo(shell,String.Join(" ",command.Select(GameManager.Quote))) {UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true};
            foreach(string name in new[]{"TEMP","TMP","TMPDIR"})start.EnvironmentVariables[name]=temp; start.EnvironmentVariables["PSModuleAnalysisCachePath"]=Path.Combine(temp,"ModuleAnalysisCache"); start.EnvironmentVariables["POWERSHELL_TELEMETRY_OPTOUT"]="1";
            using(var p=Process.Start(start)){
                var stdout=p.StandardOutput.ReadToEndAsync();var stderr=p.StandardError.ReadToEndAsync();p.WaitForExit();
                if(p.ExitCode!=expected)throw new Exception("Unexpected engine exit "+p.ExitCode+": "+stderr.Result+" "+stdout.Result);
                return stdout.Result;
            }
        }
        static void RecoverNative(NnmInstallService manager,string[] args,bool offlineOwner=false) {
            string exe=Path.Combine(args[1],"native","game.exe"),dir=Path.GetDirectoryName(exe);
            var before=Snapshot(dir);var assets=new NnmAssets(args[0],args[3],true);
            string shell=assets.PrivateShell(null,CancellationToken.None);
            var release=assets.Release(version,CancellationToken.None);
            string package=assets.PreparePackage(release,false,args[2],null,CancellationToken.None);
            string setup=assets.Acquire(NnmAssets.Official,null,CancellationToken.None);
            string script=Path.Combine(args[2],"Vulkan","Manage.ps1");
            string temp=Path.Combine(args[0],"temp");
            var baseArgs=new[]{"-Action","Plan","-Operation","Install","-ManagedNative","-Mode","DX","-GameExe",exe,"-PackageRoot",package,"-OfficialSetupPath",setup,"-TestStoreRoot",args[1]};
            var preview=NnmAssets.Json().DeserializeObject(Run(shell,script,baseArgs,temp,0)) as IDictionary<string,object>;
            Check(preview.Str("status")=="Ready"&&preview.Str("token").Length==64,"native actual transaction preview");
            baseArgs[1]="Apply";
            Run(shell,script,baseArgs.Concat(new[]{"-ExpectedPlan",preview.Str("token"),"-Yes","-TestInterruptAfter","2"}).ToArray(),temp,73);
            Check(!Equal(before,Snapshot(dir)),"real interrupted deployment changed files");
            if(offlineOwner)manager=new NnmInstallService(args[0],args[1],args[2],true,Path.Combine(args[1],"empty-offline"));
            var pending=manager.Plan(exe,offlineOwner?null:version);
            Check(pending.State=="Pending","manager identifies actual pending journal");
            var recovered=manager.Execute(pending,"Recover");
            Check(recovered.Success&&recovered.Status=="NotInstalled"&&Equal(before,Snapshot(dir)),"manager recovers all preimage");
        }
        static void TestAmbiguous(NnmInstallService manager,string[] args) {
                var ambiguous=Path.Combine(args[1],"ambiguous","game.exe");var ambiguousDir=Path.GetDirectoryName(ambiguous);var ambiguousBefore=Snapshot(ambiguousDir);
                var noRenderer=manager.Plan(ambiguous,version);Check(noRenderer.State=="NeedsChoice","delayed renderer requires explicit selection");
                var selected=manager.Plan(ambiguous,version,"D3D11");Check(manager.Execute(selected,"Install").Success,"delayed renderer explicit bridge installation");
                var existing=manager.Plan(ambiguous,version);Check(existing.State=="Installed"&&existing.EffectiveApi=="D3D11"&&String.IsNullOrEmpty(existing.Reason),"owned bridge supplies renderer on another Manager launch");
                var removed=manager.Execute(existing,"Uninstall");Check(removed.Success&&removed.Status=="NotInstalled"&&removed.Plan.State=="NeedsChoice","uninstall success despite renewed renderer choice");
                Check(Equal(ambiguousBefore,Snapshot(ambiguousDir)),"delayed import preimage restored");
        }
        static void TestSharedAndOffline(NnmInstallService manager,string[] args){
            string dir=Path.Combine(args[1],"native"),exe=Path.Combine(dir,"game.exe"),shared=Path.Combine(args[1],"shared-addons");
            Directory.CreateDirectory(shared);
            string ini=Path.Combine(dir,"ReShade.ini");File.WriteAllText(ini,"[ADDON]\r\nAddonPath=..\\shared-addons\r\n");
            var original=Snapshot(dir);var originalShared=Snapshot(shared);
            var preview=manager.Plan(exe,version);Check(preview.State=="NotInstalled","shared original plan");
            var first=manager.Execute(preview,"Install");Check(!first.Success&&first.Status=="NeedsConfirmation"&&first.Raw.Str("addonDir")==shared&&first.Raw.Str("token").Length==64,"real shared path preview/token: "+first.Reason);
            Check(Equal(original,Snapshot(dir))&&Equal(originalShared,Snapshot(shared)),"no approval leaves all actual files unchanged");
            var wrong=manager.Execute(preview,"Install",null,CancellationToken.None,new string('0',64));Check(!wrong.Success&&wrong.Status=="PlanChanged"&&Equal(original,Snapshot(dir))&&Equal(originalShared,Snapshot(shared)),"wrong shared preview token leaves files unchanged");
            var accepted=manager.Execute(preview,"Install",null,CancellationToken.None,first.Raw.Str("token"));Check(accepted.Success&&File.Exists(Path.Combine(shared,"renodx-dlss5.addon64")),"exact shared token permits actual native installation: "+accepted.Reason);
            string empty=Path.Combine(args[1],"empty-offline");Directory.CreateDirectory(empty);
            var restarted=new NnmInstallService(args[0],args[1],args[2],true,empty);
            var status=restarted.Status(exe);Check(status.Success&&status.Status=="Installed"&&status.Plan.InstalledVersion==version,"offline restart retains actual installed identity: "+status.Status+" "+status.Reason);
            var plan=restarted.Plan(exe);Check(plan.State=="Installed"&&plan.Version==version,"offline owner plan with newer installed version unsupported by metadata");
            var missing=restarted.Plan(exe,"99.0.0");Check(missing.State=="Installed"&&missing.Version==version&&missing.Release==null&&!String.IsNullOrEmpty(missing.Reason),"explicit missing version preserves actual owner operations with error detail");
            var remove=restarted.Execute(missing,"Uninstall");Check(remove.Success&&remove.Status=="NotInstalled","offline uninstall from actual owner: "+remove.Reason);
            Check(Equal(original,Snapshot(dir))&&Equal(originalShared,Snapshot(shared)),"shared game and outside destination restored byte-identically");
        }
        static int Main(string[] args) {
            try {
                if(args.Length>6)version=args[6];
                var manager=new NnmInstallService(args[0],args[1],args[2],args[4]=="1",args[3]);
                if(args.Length>8&&args[8]=="1"){RecoverNative(manager,args,true);Console.WriteLine("PASSED "+tests);return 0;}
                if(args.Length>7&&args[7]=="1"){TestSharedAndOffline(manager,args);Console.WriteLine("PASSED "+tests);return 0;}
                if(args.Length>5&&args[5]=="1"){TestAmbiguous(manager,args);Console.WriteLine("PASSED "+tests);return 0;}
                Test(manager,Path.Combine(args[1],"native","game.exe"),true);
                Test(manager,Path.Combine(args[1],"bridge","game.exe"),false);
                TestAmbiguous(manager,args);
                var privateVulkan=new NnmInstallService(args[0],args[1],args[2],args[4]=="1",args[3],true);
                Test(privateVulkan,Path.Combine(args[1],"native-vulkan","game.exe"),true,true);
                if(args[4]=="1")RecoverNative(manager,args);
                if(version!="2.3.0")TestPublishedUpgrade(manager,Path.Combine(args[1],"native","game.exe"));
                Console.WriteLine("PASSED "+tests);return 0;
            }catch(Exception e){Console.Error.WriteLine(e);return 1;}
        }
    }
}
