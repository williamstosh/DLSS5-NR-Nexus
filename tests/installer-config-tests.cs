// SPDX-License-Identifier: MIT
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;
using NexusSetup;
class NnmConfigHarness {
 static int count=0;
 static void Check(bool value,string name){if(!value)throw new Exception("FAILED: "+name);++count;Console.WriteLine("PASS "+name);}
 static Dictionary<string,string> Change(string key,string value){return new Dictionary<string,string>{{key,value}};}
 static NnmConfigField Field(NnmConfigDocument d,string key){return d.Fields.Single(f=>f.Key==key);}
 static void Main(string[] a){
    var root=a[0];var state=Path.Combine(root,"state");var profiles=Path.Combine(root,"profiles");
    var svc=new NnmConfigService(state,profiles);
    var dir=Path.Combine(root,"native");Directory.CreateDirectory(dir);var exe=Path.Combine(dir,"nnmfixture-native.exe");File.WriteAllBytes(exe,new byte[]{1});
    var ini=Path.Combine(dir,"ReShade.ini");
    File.WriteAllText(ini,"; preserved\r\n[RenoDX.DLSS5]\r\nNRIntensity=0.75\r\nNRHdrBackend=2\r\nFutureUnknown=42\r\n[Other]\r\nfoo=bar\r\n",new UTF8Encoding(true));
    var d=svc.Open(exe,"2.3.0",ini);
    Check(d.Fields.Count>200,"historical field contract");
    Check(Field(d,"NRIntensity").Value=="0.75","read live native value");
    Check(Field(d,"NRFullscreenMode").Availability=="NotApplicable","native no source-only fullscreen");
    Check(!d.Fields.Any(x=>x.Key=="NRSceneMotionPolicy"),"historical no unreleased scene policy");
    Check(svc.Open(exe,"99.9.9",ini).Fields.Count==0,"unknown version no editable controls");
    File.AppendAllText(ini,"newer=other\r\n");
    var r=svc.Save(d,Change("NRIntensity","1.25"));Check(r.Status=="Saved",r.Reason);
    var result=File.ReadAllText(ini);Check(result.Contains("NRIntensity=1.25")&&result.Contains("FutureUnknown=42")&&result.Contains("newer=other")&&result.Contains("; preserved"),"save preserves unrelated edits");
    Check(File.ReadAllBytes(ini).Take(3).SequenceEqual(new byte[]{239,187,191}),"preserves UTF8 BOM");
    var collision=svc.Open(exe,"2.3.0",ini);File.WriteAllText(ini,result.Replace("NRIntensity=1.25","NRIntensity=0.9"),new UTF8Encoding(true));
    var conflict=svc.Save(collision,Change("NRIntensity","1.5"));Check(conflict.Status=="Conflict"&&conflict.Conflicts[0].Current=="0.9","same field conflict");
    Check(File.ReadAllText(ini).Contains("NRIntensity=0.9"),"conflict no write");
    Check(svc.Save(collision,Change("NRIntensity","1.5"),true).Status=="Saved","explicit prefer edit");
    Check(svc.Save(collision,Change("NRHdrPeakNits","200")).Status=="Error","peak invalid minimum");
    var quality=svc.PresetValues(collision,"official_max");
    Check(quality["NRPasses"]=="2"&&Double.Parse(quality["NRResolutionScale"],System.Globalization.CultureInfo.InvariantCulture)==1&&!quality.ContainsKey("NRHdrBackend"),"real Max template independent HDR");
    var p=svc.Save(collision,quality);Check(p.Status=="Saved",p.Reason);
    var fresh=svc.Open(exe,"2.3.0",ini);
    Check(Field(fresh,"NRHdrBackend").Value=="2"&&Field(fresh,"NRPasses").Value=="2","quality saved and independent");
    Check(Directory.GetFiles(profiles,"slots.json",SearchOption.AllDirectories).Length==1,"slot metadata actual owner");
    var bridge=Path.Combine(root,"bridge");Directory.CreateDirectory(bridge);var bexe=Path.Combine(bridge,"nnmfixture-bridge.exe");File.WriteAllBytes(bexe,new byte[]{2});var src=Path.Combine(bridge,"ReShade.ini");var cdir=Path.Combine(bridge,"NR-Nexus-Carrier");Directory.CreateDirectory(cdir);File.WriteAllBytes(Path.Combine(cdir,"nexus-carrier.exe"),new byte[]{3});var carrier=Path.Combine(cdir,"ReShade.ini");
    File.WriteAllText(src,"[RenoDX.DLSS5]\nNRFullscreenMode=0\nOtherSource=keep\n[NR-Nexus-Bridge]\nEnabled=1\n");
    File.WriteAllText(carrier,"[RenoDX.DLSS5]\nNRIntensity=0.5\nOtherCarrier=keep\n");
    var b=svc.Open(bexe,"2.3.0",null,src,carrier);
    r=svc.Save(b,new Dictionary<string,string>{{"NRFullscreenMode","1"},{"NRIntensity","1.1"}});Check(r.Status=="Saved",r.Reason);
    Check(File.ReadAllText(src).Contains("NRFullscreenMode=1")&&!File.ReadAllText(src).Contains("NRIntensity"),"source owner");
    Check(File.ReadAllText(carrier).Contains("NRIntensity=1.1")&&!File.ReadAllText(carrier).Contains("NRFullscreenMode"),"carrier owner");
    Check(File.ReadAllText(ini).Contains("NRPasses=2"),"separate games");
    var draft=svc.Open(bexe,"2.3.0",null);
    r=svc.Save(draft,Change("NRIntensity","1.4"));Check(r.Status=="Pending","uninstalled draft");
    r=svc.Save(draft,Change("NRHdrBackend","1"));Check(r.Status=="Pending","repeat draft merges");
    Check(!File.ReadAllText(carrier).Contains("NRIntensity=1.4"),"draft doesn't modify game");
    r=svc.ApplyDraft(svc.Open(bexe,"2.3.0",null,src,carrier));Check(r.Status=="Saved",r.Reason);
    Check(File.ReadAllText(carrier).Contains("NRIntensity=1.4")&&File.ReadAllText(carrier).Contains("NRHdrBackend=1"),"draft applies verified owner and both fields");
    var running=svc.Open(bexe,"2.3.0",null,src,carrier,true);
    r=svc.Save(running,Change("NRIntensity","1.7"));Check(r.Status=="Pending","running defers write");
    File.WriteAllText(carrier,File.ReadAllText(carrier).Replace("NRIntensity=1.4","NRIntensity=0.6"));
    r=svc.ApplyDraft(svc.Open(bexe,"2.3.0",null,src,carrier));Check(r.Status=="Conflict","pending preserves baseline");
    Check(svc.ApplyDraft(svc.Open(bexe,"2.3.0",null,src,carrier),true).Status=="Saved","deferred conflict user choice");
    var file=Path.Combine(root,"example.nrnexus.json");
    File.WriteAllText(file,"{\"format\":\"nr-nexus-preset\",\"schema_version\":1,\"scope\":\"quality\",\"settings\":{\"NRIntensity\":1.3,\"UnknownFuture\":\"保留\"}}",new UTF8Encoding(false));
    var imported=svc.ImportPreset(fresh,file);Check(imported.Count==1&&imported["NRIntensity"]=="1.3","preset import typed and unknown separated");
    Check(svc.Save(fresh,imported).Status=="Saved","imported known values save");
    var outFile=Path.Combine(root,"export.nrnexus.json");svc.ExportPreset(fresh,outFile,"quality");Check(File.ReadAllText(outFile).Contains("UnknownFuture"),"preserve unknown preset field");
    Check(File.ReadAllText(outFile).Contains("NRIntensity"),"preset scope export");
    var previewDraft=svc.PreviewDraft(svc.Open(bexe,"2.3.0",null,src,carrier));Check(previewDraft.Count==0,"applied draft removed");
    var pre=File.ReadAllBytes(carrier);var after=Encoding.UTF8.GetBytes(File.ReadAllText(carrier)+"\nInterrupted=1\n");File.WriteAllBytes(carrier,after);
    var pending=Path.Combine(state,"config-pending",NnmConfigService.Hash(Encoding.Unicode.GetBytes(bexe.ToLowerInvariant()))+".json");Directory.CreateDirectory(Path.GetDirectoryName(pending));
    var record=new Dictionary<string,object>{{"format","nr-nexus-nnm-config-transaction"},{"exe",bexe},{"version","2.3.0"},{"entries",new[]{new Dictionary<string,object>{{"path",carrier},{"beforeHash",NnmConfigService.Hash(pre)},{"before",Convert.ToBase64String(pre)},{"afterHash",NnmConfigService.Hash(after)}}}}};
    File.WriteAllText(pending,new JavaScriptSerializer().Serialize(record));
    var recover=svc.Open(bexe,"2.3.0",null,src,carrier);Check(recover.RecoveryRequired,"interrupted configuration detected");
    Check(svc.Save(recover,Change("NRIntensity","0.5")).Status=="RecoveryRequired","pending transaction not overwritten");
    Check(svc.RecoverConfiguration(recover).Status=="Restored"&&pre.SequenceEqual(File.ReadAllBytes(carrier)),"configuration recovery restores exact bytes");
    Check(svc.Save(svc.Open(exe,"2.3.0",ini),Change("NRDLSSSRPreset","4")).Status=="Error","SR preset discrete validation");
    Check(svc.Save(svc.Open(exe,"2.3.0",ini),Change("NRDLSSSRGlobalRatio","1000")).Status=="Error","SR ratio validation");
    Check(svc.Save(svc.Open(exe,"2.3.0",ini),Change("NRIndependentXeFGHighMultiplierPacing","2")).Status=="Error","pacing discrete validation");
    Console.WriteLine("PASS TOTAL "+count);
 }
}
