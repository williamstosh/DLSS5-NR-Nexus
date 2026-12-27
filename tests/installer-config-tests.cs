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
    var csdoc=svc.Open(exe,"2.3.0",ini);
    var iniBefore=File.ReadAllBytes(ini);
    Check(svc.SaveCustomSlot(csdoc,"custom_slot_1","My quality",Change("NRIntensity","1.4")).Status=="Saved","create custom profile from edited NR values");
    Check(iniBefore.SequenceEqual(File.ReadAllBytes(ini)),"custom slot does not apply settings");
    csdoc=svc.Open(exe,"2.3.0",ini);
    Check(csdoc.Presets.Any(x=>x.Id=="custom_slot_1"&&x.Available&&x.Label=="My quality"),"custom profile appears on re-open");
    var slotValues=svc.PresetValues(csdoc,"custom_slot_1");
    Check(Math.Abs(Double.Parse(slotValues["NRIntensity"],System.Globalization.CultureInfo.InvariantCulture)-1.4)<0.00001&&!slotValues.ContainsKey("NRHdrBackend"),"custom quality scope");
    Check(svc.RenameCustomSlot(csdoc,"custom_slot_1","My renamed quality").Status=="Saved","rename populated slot");
    csdoc=svc.Open(exe,"2.3.0",ini);
    Check(Math.Abs(Double.Parse(svc.PresetValues(csdoc,"custom_slot_1")["NRIntensity"],System.Globalization.CultureInfo.InvariantCulture)-1.4)<0.00001,"rename preserves snapshot");
    Check(svc.SaveCustomSlot(csdoc,"custom_slot_2","Invalid",Change("NRHdrBackend","1")).Status=="Error","reject nonquality custom settings");
    var stale=svc.Open(exe,"2.3.0",ini);
    Check(svc.SaveCustomSlot(csdoc,"custom_slot_2","Other quality").Status=="Saved","second slot saves independently");
    Check(svc.RenameCustomSlot(stale,"custom_slot_1","Stale").Status=="Error","stale profile transaction protected");
    var renamed=svc.Open(exe,"2.3.0",ini);
    Check(renamed.Presets.Any(x=>x.Id=="custom_slot_1"&&x.Label=="My renamed quality")&&renamed.Presets.Any(x=>x.Id=="custom_slot_2"&&x.Available),"independent slot names and snapshots");
    Check(svc.SaveCustomSlot(svc.Open(exe,"2.3.0",ini,null,null,true),"custom_slot_3","Running").Status=="Pending","running slot edit requires close");
    Check(svc.SaveCustomSlot(svc.Open(exe,"2.3.0",ini),"official_max","Invalid").Status=="Error","official slot cannot be replaced");
    const string guide="NRPresentGuides";
    Check(Field(renamed,guide).Choices["1"]=="Required"&&quality.ContainsKey(guide),"2.3 retains its active guide policy");
    // Exercise the newer field contract without making a synthetic installable version.
    var archiveIni=Path.Combine(root,"archive.ini");
    File.WriteAllText(archiveIni,"[RenoDX.DLSS5]\nNRPasses=2\n");
    svc=new NnmConfigService(Path.Combine(root,"archive-state"),Path.Combine(root,"archive-profiles"));
    var modern=svc.Open(exe,"2.3.0",archiveIni);
    var meta=Field(modern,guide);meta.Scope="internal";meta.Default=null;meta.Value=null;meta.Choices.Clear();
    var recipes=NnmConfigService.Obj(modern.Contract["presets"]);
    foreach(var recipe in recipes.Values)NnmConfigService.Obj(recipe).Remove(guide);
    Check(!svc.ResetValues(modern,"full").ContainsKey(guide),"full reset leaves archived metadata alone");
    svc.ExportPreset(modern,outFile,"full");
    Check(!File.ReadAllText(outFile).Contains(guide),"missing guide is not exported as zero");
    foreach(var scope in new[]{"quality","quality-multipass","full"})foreach(int n in new[]{0,1,2}){
        var fields=new Dictionary<string,object>{{guide,n},{"NRPass4Stage",1},{"NRTemporalGuideEstimation",true}};
        var sample=new Dictionary<string,object>{{"format","nr-nexus-preset"},{"schema_version",1},{"scope",scope},{"settings",fields}};
        File.WriteAllText(file,new JavaScriptSerializer().Serialize(sample));
        var edits=svc.ImportPreset(modern,file);
        Check(edits[guide]==n.ToString()&&!edits.ContainsKey("NRTemporalGuideEstimation")&&edits.ContainsKey("NRPass4Stage")== (scope=="full"),"legacy integer and sparse pass scope");
        meta.Value=edits[guide];
        svc.ExportPreset(modern,outFile,"full");
        var exported=NnmConfigService.Obj(new JavaScriptSerializer().DeserializeObject(File.ReadAllText(outFile)));
        Check((int)NnmConfigService.Obj(exported["settings"])[guide]==n,"explicit legacy integer survives Full export");
        svc.ExportPreset(modern,outFile,"quality-multipass");
        Check(!File.ReadAllText(outFile).Contains(guide),"ordinary picture export excludes archived guide");
    }
    File.WriteAllText(file,"{\"format\":\"nr-nexus-preset\",\"schema_version\":1,\"scope\":\"full\",\"settings\":{\"NRTemporalGuideEstimation\":false}}");
    Check(svc.ImportPreset(modern,file).Count==0,"local estimation cannot be imported from Full");
    svc.ExportPreset(modern,outFile,"full");
    Check(!File.ReadAllText(outFile).Contains("NRTemporalGuideEstimation")&&meta.Value=="2","excluded estimation cannot leak through unknown fields, missing guide keeps its value");
    Check(svc.Save(modern,Change(guide,"0")).Status=="Saved"&&File.ReadAllText(archiveIni).Contains("NRPresentGuides=0"),"save archived zero to missing game INI");
    Check(svc.SaveCustomSlot(modern,"custom_slot_1","Legacy").Status=="Saved","new slot with archived game value");
    var custom=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["custom_slot_1"]);
    Check(!NnmConfigService.Obj(custom["snapshot"]).ContainsKey(guide),"new quality slot omits archived game metadata");
    var slotBytes=File.ReadAllBytes(modern.ProfilePath);
    NnmConfigService.Obj(custom["snapshot"])[guide]="2";
    Check(svc.SaveCustomSlot(modern,"custom_slot_1","Legacy").Status=="Error"&&slotBytes.SequenceEqual(File.ReadAllBytes(modern.ProfilePath)),"reject malformed archived value without rewriting slot");
    NnmConfigService.Obj(custom["snapshot"])[guide]=0;
    Check(!svc.PresetValues(modern,"custom_slot_1").ContainsKey(guide),"selecting old custom slot cannot write game guide");
    Check(svc.SaveCustomSlot(modern,"custom_slot_1","Legacy",Change(guide,"2")).Status=="Saved","save without importing game metadata");
    custom=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["custom_slot_1"]);
    Check((int)NnmConfigService.Obj(custom["snapshot"])[guide]==0,"custom picture resave preserves archived zero");
    var official=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["official_balanced"]);
    NnmConfigService.Obj(official["snapshot"])[guide]=1;
    NnmConfigService.Obj(official["overrides"])[guide]=2;
    var balanced=svc.PresetValues(modern,"official_balanced");
    Check(!balanced.ContainsKey(guide)&&svc.Save(modern,balanced).Status=="Saved","official overrides do not edit the game guide");
    official=NnmConfigService.Obj(NnmConfigService.Obj(modern.Profile["slots"])["official_balanced"]);
    Check((int)NnmConfigService.Obj(official["snapshot"])[guide]==2&&!NnmConfigService.Obj(modern.Profile["last_applied"]).ContainsKey(guide)&&File.ReadAllText(archiveIni).Contains("NRPresentGuides=0"),"official archive precedence is independent of last_applied and INI");
    Check(Field(d,"NRFrameGenerationInput").Maximum==4&&Field(d,"NRFrameGenerationInput").Default=="0"
          &&Field(d,"NRNativeDlaa").Scope=="quality"&&!d.UnifiedScene,"2.3 retains its original FG and quality contract");
    if(a.Length>1)CheckUnified(root,exe,a[1]);
    Console.WriteLine("PASS TOTAL "+count);
 }
 static void CheckUnified(string root,string exe,string version){
    var svc=new NnmConfigService(Path.Combine(root,"scene-state"),Path.Combine(root,"scene-profiles"));
    var ini=Path.Combine(root,"scene.ini");var file=Path.Combine(root,"scene.nrnexus.json");
    const string feed="NRSceneFeed",sr="NRUnifiedDLSSSR",mode="NRDLSSSRMode",input="NRFrameGenerationInput";
    const string old="NRNativeDlaa",estimation="NRTemporalGuideEstimation";
    var json=new JavaScriptSerializer();
    Func<NnmConfigDocument> open=()=>svc.Open(exe,version,ini);
    Func<NnmConfigDocument,string,Dictionary<string,object>,Dictionary<string,string>> import=(doc,scope,settings)=>{
        File.WriteAllText(file,json.Serialize(new Dictionary<string,object>{{"format","nr-nexus-preset"},{"schema_version",1},{"scope",scope},{"settings",settings}}));
        return svc.ImportPreset(doc,file);
    };
    File.WriteAllText(ini,"[RenoDX.DLSS5]\n");
    var d=open();
    Check(d.UnifiedScene&&Field(d,feed).Value=="1"&&Field(d,sr).Kind=="boolean"&&Field(d,mode).Value=="0"
        &&Field(d,mode).Choices["6"].Contains("DLAA")&&Field(d,"NRDLSSSRQuality").Choices["0"]!=Field(d,mode).Choices["0"],"scene defaults and independent ratio editor");
    Check(Field(d,input).Value=="5"&&Field(d,input).Choices.Count==6&&Field(d,input).Maximum==5,"Auto is a request distinct from the five sources");
    Check(Field(d,"NRMotionEstimator").Choices["1"]=="NVIDIA Optical Flow"&&Field(d,"NRMotionEstimator").Choices["0"]=="AMD FidelityFX"
        &&Field(d,"NRDLSSSRPreset").Choices["13"]=="M"&&Field(d,"NRDLSSSRPreset").Choices["11"]=="K","shared provider and preset names keep runtime IDs");
    Check(Field(d,"NRHookPoint").Choices["0"]=="After SR"&&Field(d,"NRHookPoint").Choices["1"]=="Before SR"
        &&Field(d,"NRPass2Stage").Choices["2"]=="After SR"&&Field(d,"NRPass4Stage").Choices["3"]=="Present","hook and multipass retain distinct numeric domains");
    var fgSwitch=Field(d,"NRIndependentFG");
    Check(NnmConfigService.FgSwitch(d,fgSwitch)&&NnmConfigService.SwitchOn(d,fgSwitch,"2")
        &&NnmConfigService.SwitchOn(d,fgSwitch,"1")&&!NnmConfigService.SwitchOn(d,fgSwitch,"0")
        &&!NnmConfigService.SwitchOn(d,Field(d,feed),"2"),"one FG checkbox accepts both enabled legacy integers and preserves Off");
    Check(!d.Fields.Any(f=>new[]{old,estimation,"NRSceneTAA","NRSceneMotionPolicy"}.Contains(f.Key))&&d.Fields.Count(f=>f.SlotArchive)==10,"retired controls absent and motion parameters shared");
    svc.ExportPreset(d,file,"full");
    Check(!File.ReadAllText(file).Contains(input)&&!File.ReadAllText(file).Contains("NRPresentGuides"),"no invented source or legacy value in Full");
    Check(new[]{feed,sr,mode,input}.All(k=>NnmConfigService.ExplicitChoice(d,Field(d,k))),"explicit default choices survive preview");
    Check(svc.Save(d,Change("NRIntensity","0.5")).Status=="Saved"&&!File.ReadAllText(ini).Contains(input),"unrelated save leaves Auto implicit");
    Check(svc.Save(d,new Dictionary<string,string>{{feed,"1"},{mode,"0"},{input,"5"}}).Status=="Saved"&&open().Baseline[input]=="5"&&open().Baseline[feed]=="1"&&open().Baseline[mode]=="0","explicit defaults persist");
    foreach(var n in Enumerable.Range(0,5))Check(svc.Save(d,Change(input,n.ToString())).Status=="Saved"&&open().Baseline[input]==n.ToString(),"historical source "+n);
    Check(svc.Save(d,Change(input,"6")).Status=="Error"&&svc.Save(d,Change(mode,"8")).Status=="Error","reject undefined requests");
    const string effective="[RenoDX.DLSS5]\nNRNativeDlaa=1\nNRTemporalGuideEstimation=1\nNRUnifiedDLSSSR=0\nNRDLSSSRQuality=3\n";
    foreach(var marker in new[]{"NRSceneFeed=0\n","NRSceneFeed=1\n","NRDLSSSRMode=0\n","NRDLSSSRMode=2\n"}){
        File.WriteAllText(ini,effective+marker);Check(!open().LegacyDlaa,"explicit marker stops migration "+marker.Trim());
    }
    File.WriteAllText(ini,effective.Replace("Estimation=1","Estimation=0"));
    Check(!open().LegacyDlaa,"dormant legacy request stays dormant");
    const string unified="NRDLSSSRUnifiedRatio",globalScale="NRDLSSSRGlobalRatio",native="NRDLSSSRRatioNativeAA";
    const string reduced="NRDLSSSRUnifiedRatio=1\nNRDLSSSRGlobalRatio=5000\nNRDLSSSRRatioNativeAA=7500\n";
    File.WriteAllText(ini,effective+reduced);d=open();
    Check(Field(d,sr).Value=="1"&&Field(d,mode).Value=="0"&&Field(d,unified).Value=="0"
        &&File.ReadAllText(ini)==effective+reduced,"preview standalone DLAA with both scales reduced without writing");
    Check(svc.Save(d,Change(feed,"1")).Status=="Saved","save projected scene controls");
    var projected=open();
    Check(projected.Baseline[unified]=="0"&&projected.Baseline[mode]=="0"&&projected.Baseline[globalScale]=="5000"
        &&projected.Baseline[native]=="7500","both scale values survive the scope change");
    File.WriteAllText(ini,effective.Replace("NRUnifiedDLSSSR=0","NRUnifiedDLSSSR=1")+reduced);d=open();
    Check(Field(d,mode).Value=="0"&&Field(d,unified).Value=="1"&&Field(d,globalScale).Value=="5000",
          "enabled SR keeps its global ratio and game target");
    Check(!import(d,"full",new Dictionary<string,object>{{old,1}}).Any(),
          "a sparse legacy Full does not retarget local SR");
    File.WriteAllText(ini,effective+reduced);d=open();
    File.AppendAllText(ini,"NRDLSSSRMode=2\n");
    Check(svc.Save(d,Change(feed,"1")).Status=="Conflict"&&open().Baseline[mode]=="2",
          "a concurrent player edit survives a pending migration");
    File.WriteAllText(ini,effective);d=open();
    Check(d.LegacyDlaa&&Field(d,sr).Value=="1"&&Field(d,mode).Value=="6"&&Field(d,"NRDLSSSRQuality").Value=="3"&&File.ReadAllText(ini)==effective,"project legacy DLAA without writing");
    Check(svc.Save(d,Change(sr,"0")).Status=="Saved"&&!open().LegacyDlaa&&Field(open(),sr).Value=="0","explicit SR off survives restart");
    var backup=new Dictionary<string,object>{{old,1}};
    Check(!import(d,"quality",backup).Any()&&!import(d,"quality-multipass",backup).Any(),"old Slot files cannot enable SR");
    Check(import(d,"full",backup)[mode]=="6","old Full may use the original local estimation setting");
    var full=new Dictionary<string,object>{{old,1},{estimation,true},{sr,false},{unified,true},{globalScale,5000},{native,7500}};
    var migrated=import(d,"full",full);
    Check(migrated[sr]=="1"&&migrated[mode]=="0"&&migrated[unified]=="0"&&migrated[globalScale]=="5000"&&migrated[native]=="7500",
          "Full imports preserve the two ratio numbers while allowing Present DLAA");
    full[sr]=true;
    Check(import(d,"full",full)[unified]=="1"&&import(d,"full",full)[mode]=="0","Full keeps active SR settings");
    full[sr]=false;full[globalScale]=10000;
    Check(import(d,"full",full)[mode]=="6"&&import(d,"full",full)[unified]=="1","a native global scale remains selected");
    backup[estimation]=false;
    Check(!import(d,"full",backup).Any(),"explicit old off overrides inherited estimation");
    backup[estimation]=true;backup[mode]=0;
    Check(import(d,"full",backup).Count==1&&import(d,"full",backup)[mode]=="0","Full explicit follow-game prevents migration");
    Check(!svc.ResetValues(d,"quality").Keys.Any(k=>d.Fields.Any(f=>f.Key==k&&f.SlotArchive)),"quality reset leaves motion settings alone");
    Check(svc.SaveCustomSlot(d,"custom_slot_1","Scene").Status=="Saved","create isolated scene fixture");
    Func<IDictionary<string,object>> snapshot=()=>NnmConfigService.Obj(NnmConfigService.Obj(NnmConfigService.Obj(d.Profile["slots"])["custom_slot_1"])["snapshot"]);
    var saved=snapshot();saved[old]=1;
    foreach(var f in d.Fields.Where(f=>f.SlotArchive))saved[f.Key]=Int32.Parse(f.Default);
    var selected=svc.PresetValues(d,"custom_slot_1");
    Check(!selected.ContainsKey(old)&&!d.Fields.Any(f=>f.SlotArchive&&selected.ContainsKey(f.Key)),"archived fields cannot enter game settings");
    Check(svc.SaveCustomSlot(d,"custom_slot_1","Scene").Status=="Saved"&&(int)snapshot()[old]==1
        &&d.Fields.Where(f=>f.SlotArchive).All(f=>Object.Equals(snapshot()[f.Key],saved[f.Key])),"preserve all eleven legacy Slot fields");
 }
}
